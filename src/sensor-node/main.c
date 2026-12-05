#include <stdio.h>
#include <math.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "esp_timer.h"
#include "audio.h"
#include "yin.h"
#include "tuning.h"
#include "mpu6050.h"
#include "espnow_link.h"
#include "panel.h"

// Higher runs first. The ADC can't wait or its DMA buffer overflows; a late packet costs nothing.
enum
{
    PRIO_STATUS = 1,
    PRIO_RADIO = 3,
    PRIO_MOTION = 4,
    PRIO_TUNER = 5,
    PRIO_AUDIO = 6,
};

enum
{
    DSP_CORE = 1,
    WIFI_CORE = 0,
};

#define STACK_SIZE 4096

#define IN_TUNE_CENTS 2.0f
#define PLUCK_MIN_RMS 3.0f
#define PLUCK_OVER_NOISE 2.0f
#define NOISE_FLOOR_RISE 1.01f

#define SHAKE_GYRO_DPS 15.0f
#define SHAKE_ACCEL_G 0.08f
#define MOVING_HOLD_US 1500000
#define MOTION_PERIOD_MS 20

#define HEARTBEAT_MS 1000
#define NO_AI_GUESS 255

#define GUITAR_MOVING BIT0

#define STATUS_PERIOD_MS 1000
#define US_PER_SECOND 1000000.0f

typedef struct
{
    uint16_t samples[FRAME_LEN];
} audio_frame_t;

static QueueHandle_t frame_queue;
static QueueHandle_t reading_queue;
static EventGroupHandle_t guitar_events;

// What the tasks last saw, for the status print. Tasks on both cores write it: guard with the lock.
typedef struct
{
    float mic_avg; // raw ADC average: the preamp bias, about 1300-1400 when wired right
    float mic_rms; // after the band-pass
    float noise_floor;
    bool pluck;
    uint32_t frames; // frames the tuner analysed
    bool have_reading;
    tunebot_packet_t reading;
    int64_t reading_us;
    bool mpu_found, mpu_ok;
    mpu6050_sample_t motion;
} node_status_t;

static node_status_t status;
static portMUX_TYPE status_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile uint32_t frames_dropped;

static void audio_task(void *arg)
{
    static audio_frame_t frame;
    while (1)
    {
        audio_read_frame(frame.samples);
        if (xQueueSend(frame_queue, &frame, 0) != pdTRUE) // tuner busy: drop the frame, never stall the ADC
            frames_dropped++;
    }
}

static float noise_floor = PLUCK_MIN_RMS;

static bool is_pluck(float rms)
{
    noise_floor = rms < noise_floor ? rms : noise_floor * NOISE_FLOOR_RISE;
    return rms >= fmaxf(noise_floor * PLUCK_OVER_NOISE, PLUCK_MIN_RMS);
}

static uint8_t tuning_state(float cents)
{
    if (fabsf(cents) <= IN_TUNE_CENTS)
        return ST_IN_TUNE;
    return cents < 0 ? ST_FLAT : ST_SHARP;
}

static float frame_average(const uint16_t *samples)
{
    uint32_t sum = 0;
    for (int i = 0; i < FRAME_LEN; i++)
        sum += samples[i];
    return (float)sum / FRAME_LEN;
}

static tunebot_packet_t reading_for(float hz)
{
    int string = nearest_string(hz);
    float cents = cents_off(hz, GUITAR_STRINGS[string].freq);
    return (tunebot_packet_t){
        .string_index = string,
        .state = tuning_state(cents),
        .hz = hz,
        .cents = cents,
        .ai_string = NO_AI_GUESS,
    };
}

static void tuner_task(void *arg)
{
    static audio_frame_t frame;
    static float signal[FRAME_LEN];
    while (1)
    {
        xQueueReceive(frame_queue, &frame, portMAX_DELAY);
        bandpass_frame(frame.samples, signal, FRAME_LEN);
        float rms = frame_rms(signal, FRAME_LEN);
        bool pluck = is_pluck(rms);
        float average = frame_average(frame.samples);

        taskENTER_CRITICAL(&status_lock);
        status.mic_avg = average;
        status.mic_rms = rms;
        status.noise_floor = noise_floor;
        status.pluck = pluck;
        status.frames++;
        taskEXIT_CRITICAL(&status_lock);

        if (!pluck)
            continue;

        float hz = yin_pitch_hz(signal, FRAME_LEN, TRUE_SAMPLE_RATE, GUITAR_FMIN, GUITAR_FMAX, YIN_THRESHOLD);
        if (hz == NO_PITCH)
            continue;

        tunebot_packet_t reading = reading_for(hz);
        xQueueSend(reading_queue, &reading, 0);

        taskENTER_CRITICAL(&status_lock);
        status.have_reading = true;
        status.reading = reading;
        status.reading_us = esp_timer_get_time();
        taskEXIT_CRITICAL(&status_lock);
    }
}

static bool is_shaking(const mpu6050_sample_t *m)
{
    float rotation = sqrtf(m->gx * m->gx + m->gy * m->gy + m->gz * m->gz);
    float accel = sqrtf(m->ax * m->ax + m->ay * m->ay + m->az * m->az);
    return rotation > SHAKE_GYRO_DPS || fabsf(accel - 1.0f) > SHAKE_ACCEL_G;
}

static void motion_task(void *arg)
{
    int64_t last_shake_us = -MOVING_HOLD_US;
    while (1)
    {
        mpu6050_sample_t sample;
        bool ok = mpu6050_read(&sample) == ESP_OK;
        if (ok && is_shaking(&sample))
            last_shake_us = esp_timer_get_time();

        taskENTER_CRITICAL(&status_lock);
        status.mpu_ok = ok;
        if (ok)
            status.motion = sample;
        taskEXIT_CRITICAL(&status_lock);

        if (esp_timer_get_time() - last_shake_us < MOVING_HOLD_US)
            xEventGroupSetBits(guitar_events, GUITAR_MOVING);
        else
            xEventGroupClearBits(guitar_events, GUITAR_MOVING);

        vTaskDelay(pdMS_TO_TICKS(MOTION_PERIOD_MS));
    }
}

static const char *STATE_NAME[] = {
    [ST_NO_SIGNAL] = "silent",
    [ST_FLAT] = "flat",
    [ST_SHARP] = "sharp",
    [ST_IN_TUNE] = "IN TUNE",
};

static void print_reading(const tunebot_packet_t *p)
{
    printf("%7.2f Hz  %-3s %+6.1f cents  %-7s%s\n", p->hz, GUITAR_STRINGS[p->string_index].name, p->cents,
           STATE_NAME[p->state], p->moving ? "  (moving)" : "");
}

static void radio_task(void *arg)
{
    while (1)
    {
        tunebot_packet_t packet;
        bool heard = xQueueReceive(reading_queue, &packet, pdMS_TO_TICKS(HEARTBEAT_MS)) == pdTRUE;
        if (!heard)
            packet = (tunebot_packet_t){.state = ST_NO_SIGNAL, .ai_string = NO_AI_GUESS};

        packet.moving = (xEventGroupGetBits(guitar_events) & GUITAR_MOVING) != 0;
        espnow_link_send(&packet);

        if (heard)
            print_reading(&packet);
    }
}

static const char *on_off(bool on)
{
    return on ? "ON " : "off";
}

static void print_status(const node_status_t *s, float frames_per_s, bool moving)
{
    panel_inputs_t in;
    panel_outputs_t out;
    panel_read_inputs(&in);
    panel_read_outputs(&out);
    uint32_t sent, failed;
    espnow_link_counts(&sent, &failed);

    printf("---- node status  t=%llds ----\n", esp_timer_get_time() / 1000000);
    printf("mic      avg %4.0f (expect 1300-1400)  rms %5.1f  floor %5.1f  pluck %s  %4.1f frames/s  dropped %lu\n",
           s->mic_avg, s->mic_rms, s->noise_floor, s->pluck ? "YES" : "no ", frames_per_s,
           (unsigned long)frames_dropped);
    if (s->have_reading)
        printf("pitch    %7.2f Hz  %-3s %+6.1f cents  %-7s  %.1f s ago\n", s->reading.hz,
               GUITAR_STRINGS[s->reading.string_index].name, s->reading.cents, STATE_NAME[s->reading.state],
               (esp_timer_get_time() - s->reading_us) / US_PER_SECOND);
    else
        printf("pitch    none yet\n");
    if (!s->mpu_found)
        printf("motion   MPU6050 not found (check SDA 21 / SCL 22)\n");
    else
        printf("motion   MPU6050 %s  accel %+5.2f %+5.2f %+5.2f g  gyro %+6.1f %+6.1f %+6.1f dps  moving %s\n",
               s->mpu_ok ? "ok  " : "READ ERROR", s->motion.ax, s->motion.ay, s->motion.az, s->motion.gx,
               s->motion.gy, s->motion.gz, moving ? "YES" : "no");
    printf("knob     steps %+ld  pressed %s     button %s\n", (long)in.knob_steps, in.knob_pressed ? "YES" : "no",
           in.button_pressed ? "PRESSED" : "up");
    printf("encoder  count %+ld  C1 %d  C2 %d\n", (long)in.encoder_count, in.encoder_c1, in.encoder_c2);
    printf("outputs  RGB %s/%s/%s  buzzer %s  motor PWMA %d AIN1 %d AIN2 %d\n", on_off(out.red), on_off(out.green),
           on_off(out.blue), on_off(out.buzzer), out.pwma, out.ain1, out.ain2);
    printf("radio    ESP-NOW ch %d  sent %lu  failed %lu\n", ESPNOW_CHANNEL, (unsigned long)sent,
           (unsigned long)failed);
}

static void status_task(void *arg)
{
    uint32_t last_frames = 0;
    TickType_t last_print = xTaskGetTickCount();
    while (1)
    {
        vTaskDelayUntil(&last_print, pdMS_TO_TICKS(STATUS_PERIOD_MS));

        node_status_t snapshot;
        taskENTER_CRITICAL(&status_lock);
        snapshot = status;
        taskEXIT_CRITICAL(&status_lock);

        float frames_per_s = (snapshot.frames - last_frames) * 1000.0f / STATUS_PERIOD_MS;
        last_frames = snapshot.frames;
        bool moving = (xEventGroupGetBits(guitar_events) & GUITAR_MOVING) != 0;
        print_status(&snapshot, frames_per_s, moving);
    }
}

void app_main(void)
{
    printf("\nTuneBot guitar node %d, ESP-NOW channel %d\n", NODE_ID, ESPNOW_CHANNEL);

    frame_queue = xQueueCreate(2, sizeof(audio_frame_t));
    reading_queue = xQueueCreate(4, sizeof(tunebot_packet_t));
    guitar_events = xEventGroupCreate();

    panel_init(); // first: holds the motor driver off
    espnow_link_init();
    audio_init();
    bandpass_init(TRUE_SAMPLE_RATE);

    xTaskCreatePinnedToCore(audio_task, "audio", STACK_SIZE, NULL, PRIO_AUDIO, NULL, DSP_CORE);
    xTaskCreatePinnedToCore(tuner_task, "tuner", STACK_SIZE, NULL, PRIO_TUNER, NULL, DSP_CORE);
    xTaskCreatePinnedToCore(radio_task, "radio", STACK_SIZE, NULL, PRIO_RADIO, NULL, WIFI_CORE);

    status.mpu_found = mpu6050_init() == ESP_OK;
    if (status.mpu_found)
        xTaskCreatePinnedToCore(motion_task, "motion", STACK_SIZE, NULL, PRIO_MOTION, NULL, WIFI_CORE);
    else
        printf("MPU6050 not found: guitar always reported as still\n");

    xTaskCreatePinnedToCore(status_task, "status", STACK_SIZE, NULL, PRIO_STATUS, NULL, WIFI_CORE);
}
