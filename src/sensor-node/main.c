#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "esp_timer.h"
#include "esp_log.h"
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
#define PLUCK_MIN_RMS 3.0f
#define PLUCK_OVER_NOISE 2.0f
#define NOISE_FLOOR_RISE 1.01f

// Motion: every GY-521 has its own gyro zero offset (often several degrees/s, up to 20 degrees/s)
// and accelerometer offset (tens of milli-g), so raw readings never look "still". Measure the
// offsets at boot and judge motion by the change from them.
#define SHAKE_GYRO_DPS 8.0f         // rotation above the measured gyro offset
#define SHAKE_ACCEL_G 0.06f         // change of the acceleration vector from its recent average
#define SHAKE_SAMPLES_NEEDED 3      // in a row, so one noisy sample is not "moving"
#define CALIBRATION_SAMPLES 100     // 2 s at one sample every 20 ms
#define CALIBRATION_MAX_SPREAD_DPS 4.0f
#define CALIBRATION_ATTEMPTS 5
#define GRAVITY_FOLLOW 0.02f        // accelerometer average follows slow tilt in about 1 s
#define GYRO_OFFSET_FOLLOW 0.002f   // gyro offset follows temperature drift while still
#define MOVING_HOLD_US 1500000
#define MOTION_PERIOD_MS 20

#define HEARTBEAT_MS 1000
#define NO_AI_GUESS 255

#define GUITAR_MOVING BIT0

#define STATUS_PERIOD_MS 1000

#define CONTROL_PERIOD_MS 20
#define COUNTS_PER_CENT 0.5f // calibrate: encoder edges per cent of pitch
#define MAX_STEP_COUNTS 150
#define DEADBAND_COUNTS 3
#define MOTOR_DUTY 100 // a tuning peg needs full torque
#define STALL_US 3000000
#define SETTLE_US 500000
#define MAX_CENTS 600.0f
#define CONFIRM_CENTS 10.0f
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
    float rotation_peak_dps;    // largest rotation since the last status line, offset removed
    float accel_change_peak_g;  // largest acceleration change since the last status line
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
        status.piezo_avg = average;
        status.piezo_rms = rms;
        status.noise_floor = noise_floor;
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

static const char *tuning_words(const tunebot_packet_t *p, char *text, size_t size)
{
    if (p->state == ST_IN_TUNE)
        snprintf(text, size, "in tune (%+.1f cents)", p->cents);
    else
        snprintf(text, size, "%.1f cents %s", fabsf(p->cents), p->cents < 0 ? "flat" : "sharp");
    return text;
}

static void print_reading(const tunebot_packet_t *p)
{
    char state[32];
    printf("[pitch]  string %s, %.2f Hz, %s%s\n", GUITAR_STRINGS[p->string_index].name, p->hz,
           tuning_words(p, state, sizeof state), p->moving ? ", guitar moving" : "");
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

static int clamp(int x, int lo, int hi)
{
    return x < lo ? lo : x > hi ? hi
                                : x;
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

// Turn the peg by `counts` encoder edges. False if the motor stalls.
static bool rotate(int32_t counts)
{
    int32_t start_count = panel_encoder_count(), target = start_count + counts;
    int64_t start = esp_timer_get_time();
    bool reached = false;
    while (!reached && esp_timer_get_time() - start < STALL_US)
    {
        int32_t error = target - panel_encoder_count();
        reached = abs(error) <= DEADBAND_COUNTS;
        panel_set_motor(reached ? 0 : error > 0 ? MOTOR_DUTY
                                                : -MOTOR_DUTY);
        vTaskDelay(1);
    }
    panel_set_motor(0);
    printf("[motor]  asked to turn %ld steps, turned %ld steps%s\n", (long)counts,
           (long)(panel_encoder_count() - start_count), reached ? "" : ", stalled after 3 s");
    return reached;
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

// Button: pick the string to tune (off, E2 ... E4, off).
// With a string picked, two agreeing readings turn the peg toward that string's pitch.
static void control_task(void *arg)
{
    int string = -1;
    int64_t after = 0;
    float last_cents = NAN;
    while (1)
    {
        if (button_clicked())
        {
            string = string == NUM_STRINGS - 1 ? -1 : string + 1;
            string < 0 ? beep(600) : beeps(string + 1);
            if (string < 0)
                printf("[tune]   tuning off\n");
            else
                printf("[tune]   target string %s\n", GUITAR_STRINGS[string].name);
            after = esp_timer_get_time();
            last_cents = NAN;
        }

        tunebot_packet_t r;
        if (latest_reading(&r) > after)
        {
            after = esp_timer_get_time();
            float cents = r.cents;
            if (string >= 0)
            {
                cents = cents_off(r.hz, GUITAR_STRINGS[string].freq);
                if (fabsf(cents - 1200.0f) < 100.0f)
                    cents -= 1200.0f; // YIN locked one octave high
            }
            if (fabsf(cents) < MAX_CENTS) // further off = another string or a harmonic
            {
                panel_set_led(cents<-IN_TUNE_CENTS, fabsf(cents) <= IN_TUNE_CENTS, cents> IN_TUNE_CENTS);
                bool confirmed = fabsf(cents - last_cents) < CONFIRM_CENTS; // false while last_cents is NAN
                float average = (cents + last_cents) / 2;
                last_cents = cents;
                if (string >= 0 && confirmed && fabsf(average) > IN_TUNE_CENTS)
                {
                    rotate(clamp(-average * COUNTS_PER_CENT, -MAX_STEP_COUNTS, MAX_STEP_COUNTS));
                    last_cents = NAN;
                    after = esp_timer_get_time() + SETTLE_US; // skip readings taken while the peg moved
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(CONTROL_PERIOD_MS));
    }
}

static void print_status(const node_status_t *s, float frames_per_s, bool moving)
{
    panel_inputs_t in;
    panel_outputs_t out;
    panel_read_inputs(&in);
    panel_read_outputs(&out);
    uint32_t sent, failed;
    espnow_link_counts(&sent, &failed);

    char dropped[32] = "";
    if (frames_dropped > 0)
        snprintf(dropped, sizeof dropped, ", dropped frames %lu", (unsigned long)frames_dropped);
    const char *motion = !s->mpu_found ? "not found" : s->mpu_ok ? "ok"
                                                                 : "read error";

    printf("[status] uptime %.0f s | piezo level %.0f (raw ADC, expect 1300-1400), signal %.1f, noise floor %.1f, "
           "%.1f frames/s%s | motion sensor %s, guitar %s (peak rotation %.1f degrees/s, peak acceleration change %.3f g) | btn %s | encoder %ld steps | motor %d %% | "
           "ESP-NOW sent %lu, failed %lu\n",
           esp_timer_get_time() / US_PER_SECOND, s->piezo_avg, s->piezo_rms, s->noise_floor, frames_per_s, dropped, motion,
           moving ? "moving" : "still", s->rotation_peak_dps, s->accel_change_peak_g, in.button_pressed ? "pressed" : "released", (long)in.encoder_count, out.motor,
           (unsigned long)sent, (unsigned long)failed);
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

#define MOTOR_SPIN_TEST 0 // 1 = only spin the N20 forever
#if MOTOR_SPIN_TEST
#include "driver/gpio.h"
static void motor_spin_test(void)
{
    const gpio_num_t pins[] = {GPIO_NUM_25, GPIO_NUM_26, GPIO_NUM_14}; // PWMA, AIN1, AIN2
    for (int i = 0; i < 3; i++)
    {
        gpio_reset_pin(pins[i]);
        gpio_set_direction(pins[i], GPIO_MODE_OUTPUT);
    }
    gpio_set_level(GPIO_NUM_25, 1);
    gpio_set_level(GPIO_NUM_26, 1);
    gpio_set_level(GPIO_NUM_14, 0);
    while (1)
    {
        printf("[spin]   motor test: PWMA high, AIN1 high, AIN2 low, encoder %ld steps\n", (long)panel_encoder_count());
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}
#endif

#define PIEZO_RAW_TEST 1 // 1 = only print raw piezo ADC (min / max / swing), no filtering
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

    panel_init(); // first: holds the motor driver off
#if MOTOR_SPIN_TEST
    motor_spin_test();
#endif
    espnow_link_init();
    audio_init();
#if PIEZO_RAW_TEST
    piezo_raw_test();
#endif
    bandpass_init(TRUE_SAMPLE_RATE);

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
