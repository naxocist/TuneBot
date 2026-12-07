#include <stdio.h>
#include <math.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "audio.h"
#include "yin.h"
#include "dsp.h"
#include "tuning.h"
#include "mpu6050.h"
#include "espnow_link.h"
#include "panel.h"

// Higher runs first. The ADC can't wait or its DMA buffer overflows; a late packet costs nothing.
enum
{
    PRIO_STATUS = 1,
    PRIO_CONTROL = 2,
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
#define PLUCK_MIN_RMS 2.0f
#define PLUCK_OVER_NOISE 1.4f   // a new pluck: this many times the quiet level
#define RING_OVER_NOISE 1.1f    // keep listening while the note rings down to this
#define RING_HOLD_US 2000000    // how long after a pluck the ringing note is still analysed
#define NOISE_FLOOR_RISE 1.003f // quiet level creeps up slowly so a ringing note is not mistaken for noise
#define AGREE_CENTS 30.0f       // two frames in a row must agree before a reading is reported

// Motion: every GY-521 has its own gyro zero offset (often several degrees/s, up to 20 degrees/s)
// and accelerometer offset (tens of milli-g), so raw readings never look "still". Measure the
// offsets at boot and judge motion by the change from them.
#define SHAKE_GYRO_DPS 8.0f     // rotation above the measured gyro offset
#define SHAKE_ACCEL_G 0.06f     // change of the acceleration vector from its recent average
#define SHAKE_SAMPLES_NEEDED 3  // in a row, so one noisy sample is not "moving"
#define CALIBRATION_SAMPLES 100 // 2 s at one sample every 20 ms
#define CALIBRATION_MAX_SPREAD_DPS 4.0f
#define CALIBRATION_ATTEMPTS 5
#define GRAVITY_FOLLOW 0.02f      // accelerometer average follows slow tilt in about 1 s
#define GYRO_OFFSET_FOLLOW 0.002f // gyro offset follows temperature drift while still
#define MOVING_HOLD_US 1500000
#define MOTION_PERIOD_MS 20

#define HEARTBEAT_MS 1000

#define GUITAR_MOVING BIT0

#define STATUS_PERIOD_MS 1000

#define CONTROL_PERIOD_MS 20
#define MAX_CENTS 600.0f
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
    float piezo_avg; // raw ADC average: the preamp bias, about 1300-1400 when wired right
    float piezo_rms; // after the band-pass
    float noise_floor;
    uint32_t frames; // frames the tuner analysed
    bool have_reading;
    tunebot_packet_t reading;
    int64_t reading_us;
    bool mpu_found, mpu_ok;
    float rotation_peak_dps;   // largest rotation since the last status line, offset removed
    float accel_change_peak_g; // largest acceleration change since the last status line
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

static int64_t ring_until_us;

// True on a new pluck, and afterwards while the note is still ringing
static bool should_listen(float rms)
{
    noise_floor = rms < noise_floor ? rms : noise_floor * NOISE_FLOOR_RISE;
    int64_t now = esp_timer_get_time();
    if (rms >= fmaxf(noise_floor * PLUCK_OVER_NOISE, PLUCK_MIN_RMS))
    {
        ring_until_us = now + RING_HOLD_US;
        return true;
    }
    return now < ring_until_us && rms >= fmaxf(noise_floor * RING_OVER_NOISE, PLUCK_MIN_RMS);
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
    float cents;
    int string = nearest_string(hz, &cents);
    return (tunebot_packet_t){
        .string_index = string,
        .state = tuning_state(cents),
        .hz = hz,
        .cents = cents,
    };
}

static void tuner_task(void *arg)
{
    static audio_frame_t frame;
    static float signal[FRAME_LEN];
    float last_hz = 0.0f;
    while (1)
    {
        xQueueReceive(frame_queue, &frame, portMAX_DELAY);
        dsp_clean(frame.samples, signal, FRAME_LEN);
        float rms = dsp_level(signal, FRAME_LEN);
        bool listening = should_listen(rms);
        float average = frame_average(frame.samples);

        taskENTER_CRITICAL(&status_lock);
        status.piezo_avg = average;
        status.piezo_rms = rms;
        status.noise_floor = noise_floor;
        status.frames++;
        taskEXIT_CRITICAL(&status_lock);

        if (!listening)
        {
            last_hz = 0.0f;
            continue;
        }

        float hz = yin_pitch_hz(signal, FRAME_LEN, TRUE_SAMPLE_RATE, GUITAR_FMIN, GUITAR_FMAX);
        if (hz == NO_PITCH)
        {
            last_hz = 0.0f;
            continue;
        }

        // A single frame can be a knock or a burst of electrical noise: report only when two frames agree
        bool agrees = last_hz > 0.0f && fabsf(cents_off(hz, last_hz)) <= AGREE_CENTS;
        last_hz = hz;
        if (!agrees)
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

typedef struct
{
    float gx, gy, gz; // gyro offset, degrees per second
    float ax, ay, az; // recent average acceleration (gravity and sensor offset), g
} motion_reference_t;

// Average the sensor while the guitar is still. Retries if it moved during the measurement.
static bool calibrate_motion(motion_reference_t *ref)
{
    for (int attempt = 1; attempt <= CALIBRATION_ATTEMPTS; attempt++)
    {
        motion_reference_t sum = {0};
        float low[3] = {1e9f, 1e9f, 1e9f}, high[3] = {-1e9f, -1e9f, -1e9f};
        int good = 0;
        for (int i = 0; i < CALIBRATION_SAMPLES; i++)
        {
            mpu6050_sample_t m;
            vTaskDelay(pdMS_TO_TICKS(MOTION_PERIOD_MS));
            if (mpu6050_read(&m) != ESP_OK)
                continue;
            good++;
            sum.gx += m.gx, sum.gy += m.gy, sum.gz += m.gz;
            sum.ax += m.ax, sum.ay += m.ay, sum.az += m.az;
            float g[3] = {m.gx, m.gy, m.gz};
            for (int k = 0; k < 3; k++)
                low[k] = fminf(low[k], g[k]), high[k] = fmaxf(high[k], g[k]);
        }
        if (good < CALIBRATION_SAMPLES / 2)
        {
            printf("[motion] calibration failed: only %d of %d readings worked, check SDA GPIO21 and SCL GPIO22\n",
                   good, CALIBRATION_SAMPLES);
            continue;
        }
        float spread = fmaxf(high[0] - low[0], fmaxf(high[1] - low[1], high[2] - low[2]));
        *ref = (motion_reference_t){sum.gx / good, sum.gy / good, sum.gz / good,
                                    sum.ax / good, sum.ay / good, sum.az / good};
        float gravity = sqrtf(ref->ax * ref->ax + ref->ay * ref->ay + ref->az * ref->az);
        if (spread > CALIBRATION_MAX_SPREAD_DPS && attempt < CALIBRATION_ATTEMPTS)
        {
            printf("[motion] guitar moved during calibration (gyro spread %.1f degrees/s), keep it still, trying again\n",
                   spread);
            continue;
        }
        printf("[motion] calibrated: gyro offset x %.2f, y %.2f, z %.2f degrees/s, gravity %.3f g, gyro spread %.1f degrees/s\n",
               ref->gx, ref->gy, ref->gz, gravity, spread);
        return true;
    }
    return false;
}

static void motion_task(void *arg)
{
    motion_reference_t ref = {0};
    if (!calibrate_motion(&ref))
        printf("[motion] calibration gave up, motion readings may be wrong\n");

    int64_t last_shake_us = -MOVING_HOLD_US;
    int shaking_in_a_row = 0;
    while (1)
    {
        mpu6050_sample_t m;
        bool ok = mpu6050_read(&m) == ESP_OK;
        float rotation = 0, accel_change = 0;
        if (ok)
        {
            float dgx = m.gx - ref.gx, dgy = m.gy - ref.gy, dgz = m.gz - ref.gz;
            float dax = m.ax - ref.ax, day = m.ay - ref.ay, daz = m.az - ref.az;
            rotation = sqrtf(dgx * dgx + dgy * dgy + dgz * dgz);
            accel_change = sqrtf(dax * dax + day * day + daz * daz);

            bool shaking = rotation > SHAKE_GYRO_DPS || accel_change > SHAKE_ACCEL_G;
            shaking_in_a_row = shaking ? shaking_in_a_row + 1 : 0;
            if (shaking_in_a_row >= SHAKE_SAMPLES_NEEDED)
                last_shake_us = esp_timer_get_time();

            // Follow slow tilt always; follow gyro drift only while still, so a turn is not learned as offset.
            ref.ax += GRAVITY_FOLLOW * dax, ref.ay += GRAVITY_FOLLOW * day, ref.az += GRAVITY_FOLLOW * daz;
            if (!shaking)
                ref.gx += GYRO_OFFSET_FOLLOW * dgx, ref.gy += GYRO_OFFSET_FOLLOW * dgy, ref.gz += GYRO_OFFSET_FOLLOW * dgz;
        }

        taskENTER_CRITICAL(&status_lock);
        status.mpu_ok = ok;
        status.rotation_peak_dps = fmaxf(status.rotation_peak_dps, rotation);
        status.accel_change_peak_g = fmaxf(status.accel_change_peak_g, accel_change);
        taskEXIT_CRITICAL(&status_lock);

        if (esp_timer_get_time() - last_shake_us < MOVING_HOLD_US)
            xEventGroupSetBits(guitar_events, GUITAR_MOVING);
        else
            xEventGroupClearBits(guitar_events, GUITAR_MOVING);

        vTaskDelay(pdMS_TO_TICKS(MOTION_PERIOD_MS));
    }
}

#define CHROMATIC -1

static volatile int tune_mode = CHROMATIC;

static float string_cents(float hz, int string)
{
    float cents = cents_off(hz, GUITAR_STRINGS[string].freq);
    if (fabsf(cents - 1200.0f) < 100.0f)
        cents -= 1200.0f;
    return cents;
}

static const char *tuning_words(float cents, char *text, size_t size)
{
    if (fabsf(cents) <= IN_TUNE_CENTS)
        snprintf(text, size, "in tune (%+.1f cents)", cents);
    else
        snprintf(text, size, "%.1f cents %s", fabsf(cents), cents < 0 ? "flat" : "sharp");
    return text;
}

static const char *mode_words(int mode, char *text, size_t size)
{
    if (mode == CHROMATIC)
        snprintf(text, size, "chromatic");
    else
        snprintf(text, size, "string %s", GUITAR_STRINGS[mode].name);
    return text;
}

static void print_reading(const tunebot_packet_t *p, int mode)
{
    char words[32];
    const char *moving = p->moving ? ", guitar moving" : "";
    if (mode == CHROMATIC)
    {
        char note[8];
        float cents = nearest_note(p->hz, note, sizeof note);
        printf("[pitch]  note %s, %.2f Hz, %s%s\n", note, p->hz, tuning_words(cents, words, sizeof words), moving);
    }
    else
        printf("[pitch]  string %s, %.2f Hz, %s%s\n", GUITAR_STRINGS[p->string_index].name, p->hz,
               tuning_words(p->cents, words, sizeof words), moving);
}

static void radio_task(void *arg)
{
    while (1)
    {
        tunebot_packet_t packet;
        bool heard = xQueueReceive(reading_queue, &packet, pdMS_TO_TICKS(HEARTBEAT_MS)) == pdTRUE;
        if (!heard)
            packet = (tunebot_packet_t){.state = ST_NO_SIGNAL};

        int mode = tune_mode;
        if (heard && mode != CHROMATIC)
        {
            packet.string_index = mode;
            packet.cents = string_cents(packet.hz, mode);
            packet.state = tuning_state(packet.cents);
        }
        packet.moving = (xEventGroupGetBits(guitar_events) & GUITAR_MOVING) != 0;
        espnow_link_send(&packet);

        if (heard)
            print_reading(&packet, mode);
    }
}

static void beep(int ms)
{
    panel_set_buzzer(true);
    vTaskDelay(pdMS_TO_TICKS(ms));
    panel_set_buzzer(false);
}

static bool button_clicked(void)
{
    static bool last;
    panel_inputs_t in;
    panel_read_inputs(&in);
    bool clicked = in.button_pressed && !last;
    last = in.button_pressed;
    return clicked;
}

static int64_t latest_reading(tunebot_packet_t *reading)
{
    taskENTER_CRITICAL(&status_lock);
    *reading = status.reading;
    int64_t at = status.have_reading ? status.reading_us : 0;
    taskEXIT_CRITICAL(&status_lock);
    return at;
}

static void beeps(int n)
{
    for (int i = 0; i < n; i++)
    {
        beep(80);
        vTaskDelay(pdMS_TO_TICKS(120));
    }
}

// Button: chromatic, then E2 ... E4, then chromatic again.
static void control_task(void *arg)
{
    int64_t after = 0;
    while (1)
    {
        if (button_clicked())
        {
            int next = tune_mode == NUM_STRINGS - 1 ? CHROMATIC : tune_mode + 1;
            tune_mode = next;
            next == CHROMATIC ? beep(600) : beeps(next + 1);
            if (next == CHROMATIC)
                printf("[tune]   chromatic mode\n");
            else
                printf("[tune]   string mode, target %s\n", GUITAR_STRINGS[next].name);
            after = esp_timer_get_time();
        }

        tunebot_packet_t r;
        if (latest_reading(&r) > after)
        {
            after = esp_timer_get_time();
            int mode = tune_mode;
            char note[8];
            float cents = mode == CHROMATIC ? nearest_note(r.hz, note, sizeof note) : string_cents(r.hz, mode);
            if (fabsf(cents) < MAX_CENTS) // further off = another string or a harmonic
                panel_set_led(cents<-IN_TUNE_CENTS, fabsf(cents) <= IN_TUNE_CENTS, cents> IN_TUNE_CENTS);
        }
        vTaskDelay(pdMS_TO_TICKS(CONTROL_PERIOD_MS));
    }
}

static void print_status(const node_status_t *s, float frames_per_s, bool moving)
{
    panel_inputs_t in;
    panel_read_inputs(&in);
    uint32_t sent, retried, failed;
    espnow_link_counts(&sent, &retried, &failed);

    char dropped[32] = "";
    char mode_text[16];
    if (frames_dropped > 0)
        snprintf(dropped, sizeof dropped, ", dropped frames %lu", (unsigned long)frames_dropped);
    const char *motion = !s->mpu_found ? "not found" : s->mpu_ok ? "ok"
                                                                 : "read error";

    printf("[status] uptime %.0f s | piezo level %.0f (raw ADC, expect 1300-1400), signal %.1f, noise floor %.1f, "
           "%.1f frames/s%s | motion sensor %s, guitar %s (peak rotation %.1f degrees/s, peak acceleration change %.3f g) | mode %s | btn %s | "
           "packets sent %lu, retried %lu, failed %lu\n",
           esp_timer_get_time() / US_PER_SECOND, s->piezo_avg, s->piezo_rms, s->noise_floor, frames_per_s, dropped, motion,
           moving ? "moving" : "still", s->rotation_peak_dps, s->accel_change_peak_g, mode_words(tune_mode, mode_text, sizeof mode_text), in.button_pressed ? "pressed" : "released",
           (unsigned long)sent, (unsigned long)retried, (unsigned long)failed);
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
        status.rotation_peak_dps = 0;
        status.accel_change_peak_g = 0;
        taskEXIT_CRITICAL(&status_lock);

        float frames_per_s = (snapshot.frames - last_frames) * 1000.0f / STATUS_PERIOD_MS;
        last_frames = snapshot.frames;
        bool moving = (xEventGroupGetBits(guitar_events) & GUITAR_MOVING) != 0;
        print_status(&snapshot, frames_per_s, moving);
    }
}

#define PIEZO_RAW_TEST 0 // 1 = only print raw piezo ADC (min / max / swing), no filtering
#if PIEZO_RAW_TEST
static void piezo_raw_test(void)
{
    static uint16_t samples[FRAME_LEN];
    while (1)
    {
        audio_read_frame(samples);
        uint16_t low = 4095, high = 0;
        uint32_t sum = 0;
        for (int i = 0; i < FRAME_LEN; i++)
        {
            low = samples[i] < low ? samples[i] : low;
            high = samples[i] > high ? samples[i] : high;
            sum += samples[i];
        }
        printf("[raw]    avg %4lu  min %4u  max %4u  swing %4u\n", (unsigned long)(sum / FRAME_LEN), (unsigned)low, (unsigned)high,
               (unsigned)(high - low));
    }
}
#endif

void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_WARN);

    frame_queue = xQueueCreate(2, sizeof(audio_frame_t));
    reading_queue = xQueueCreate(4, sizeof(tunebot_packet_t));
    guitar_events = xEventGroupCreate();

    panel_init();
    espnow_link_init();
    audio_init();
#if PIEZO_RAW_TEST
    piezo_raw_test();
#endif
    dsp_init(TRUE_SAMPLE_RATE);

    xTaskCreatePinnedToCore(audio_task, "audio", STACK_SIZE, NULL, PRIO_AUDIO, NULL, DSP_CORE);
    xTaskCreatePinnedToCore(tuner_task, "tuner", STACK_SIZE, NULL, PRIO_TUNER, NULL, DSP_CORE);
    xTaskCreatePinnedToCore(radio_task, "radio", STACK_SIZE, NULL, PRIO_RADIO, NULL, WIFI_CORE);

    status.mpu_found = mpu6050_init() == ESP_OK;
    printf("\n[boot]   TuneBot guitar node %d, ESP-NOW channel %d, MPU6050 %s\n", NODE_ID, ESPNOW_CHANNEL,
           status.mpu_found ? "found" : "missing, check SDA GPIO21 and SCL GPIO22");
    if (status.mpu_found)
        xTaskCreatePinnedToCore(motion_task, "motion", STACK_SIZE, NULL, PRIO_MOTION, NULL, WIFI_CORE);

    xTaskCreatePinnedToCore(control_task, "control", STACK_SIZE, NULL, PRIO_CONTROL, NULL, WIFI_CORE);
    xTaskCreatePinnedToCore(status_task, "status", STACK_SIZE, NULL, PRIO_STATUS, NULL, WIFI_CORE);
}
