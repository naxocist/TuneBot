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

// Higher runs first. The ADC can't wait or its DMA buffer overflows; a late packet costs nothing.
enum
{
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

typedef struct
{
    uint16_t samples[FRAME_LEN];
} audio_frame_t;

static QueueHandle_t frame_queue;
static QueueHandle_t reading_queue;
static EventGroupHandle_t guitar_events;

static void audio_task(void *arg)
{
    static audio_frame_t frame;
    while (1)
    {
        audio_read_frame(frame.samples);
        xQueueSend(frame_queue, &frame, 0); // tuner busy: drop the frame, never stall the ADC
    }
}

static bool is_pluck(float rms)
{
    static float noise_floor = PLUCK_MIN_RMS;
    noise_floor = rms < noise_floor ? rms : noise_floor * NOISE_FLOOR_RISE;
    return rms >= fmaxf(noise_floor * PLUCK_OVER_NOISE, PLUCK_MIN_RMS);
}

static uint8_t tuning_state(float cents)
{
    if (fabsf(cents) <= IN_TUNE_CENTS)
        return ST_IN_TUNE;
    return cents < 0 ? ST_FLAT : ST_SHARP;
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
        if (!is_pluck(frame_rms(signal, FRAME_LEN)))
            continue;

        float hz = yin_pitch_hz(signal, FRAME_LEN, TRUE_SAMPLE_RATE, GUITAR_FMIN, GUITAR_FMAX, YIN_THRESHOLD);
        if (hz == NO_PITCH)
            continue;

        tunebot_packet_t reading = reading_for(hz);
        xQueueSend(reading_queue, &reading, 0);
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
        if (mpu6050_read(&sample) == ESP_OK && is_shaking(&sample))
            last_shake_us = esp_timer_get_time();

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

void app_main(void)
{
    printf("\nTuneBot guitar node %d, ESP-NOW channel %d\n", NODE_ID, ESPNOW_CHANNEL);

    frame_queue = xQueueCreate(2, sizeof(audio_frame_t));
    reading_queue = xQueueCreate(4, sizeof(tunebot_packet_t));
    guitar_events = xEventGroupCreate();

    espnow_link_init();
    audio_init();
    bandpass_init(TRUE_SAMPLE_RATE);

    xTaskCreatePinnedToCore(audio_task, "audio", STACK_SIZE, NULL, PRIO_AUDIO, NULL, DSP_CORE);
    xTaskCreatePinnedToCore(tuner_task, "tuner", STACK_SIZE, NULL, PRIO_TUNER, NULL, DSP_CORE);
    xTaskCreatePinnedToCore(radio_task, "radio", STACK_SIZE, NULL, PRIO_RADIO, NULL, WIFI_CORE);

    if (mpu6050_init() == ESP_OK)
        xTaskCreatePinnedToCore(motion_task, "motion", STACK_SIZE, NULL, PRIO_MOTION, NULL, WIFI_CORE);
    else
        printf("MPU6050 not found: guitar always reported as still\n");
}
