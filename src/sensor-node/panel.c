#include <stdlib.h>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_attr.h"
#include "esp_rom_sys.h"
#include "panel.h"

#define BUTTON GPIO_NUM_13
#define ENCODER_C1 GPIO_NUM_35 // input-only pins: 10 kOhm pull-ups on the breadboard
#define ENCODER_C2 GPIO_NUM_36

#define LED_RED GPIO_NUM_4
#define LED_GREEN GPIO_NUM_16
#define LED_BLUE GPIO_NUM_17
#define BUZZER GPIO_NUM_23
#define MOTOR_PWMA GPIO_NUM_25
#define MOTOR_AIN1 GPIO_NUM_26
#define MOTOR_AIN2 GPIO_NUM_14

#define PRESSED 0

#define PWM_MODE LEDC_LOW_SPEED_MODE
#define PWM_CHANNEL LEDC_CHANNEL_0
#define PWM_FREQ_HZ 20000
#define PWM_BITS LEDC_TIMER_10_BIT
#define PWM_MAX ((1 << 10) - 1)

static volatile int32_t encoder_count;
static int motor_percent;

static int IRAM_ATTR read_c2(void)
{
    // GPIO36 can see ~80 ns low glitches while Wi-Fi/ADC run: a high on either read wins
    if (gpio_get_level(ENCODER_C2))
        return 1;
    esp_rom_delay_us(1);
    return gpio_get_level(ENCODER_C2);
}

static void IRAM_ATTR on_encoder_edge(void *arg)
{
    encoder_count += gpio_get_level(ENCODER_C1) != read_c2() ? 1 : -1;
}

static void inputs_init(void)
{
    gpio_config_t button = {
        .pin_bit_mask = 1ULL << BUTTON,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&button));

    gpio_config_t encoder = {
        .pin_bit_mask = 1ULL << ENCODER_C1 | 1ULL << ENCODER_C2,
        .mode = GPIO_MODE_INPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&encoder));

    ESP_ERROR_CHECK(gpio_set_intr_type(ENCODER_C1, GPIO_INTR_ANYEDGE));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(ENCODER_C1, on_encoder_edge, NULL));
}

static void outputs_init(void)
{
    const gpio_num_t pins[] = {LED_RED, LED_GREEN, LED_BLUE, BUZZER, MOTOR_PWMA, MOTOR_AIN1, MOTOR_AIN2};
    uint64_t mask = 0;
    for (int i = 0; i < sizeof pins / sizeof pins[0]; i++)
    {
        gpio_set_level(pins[i], 0); // preset low so no pin glitches high
        mask |= 1ULL << pins[i];
    }
    gpio_config_t outputs = {.pin_bit_mask = mask, .mode = GPIO_MODE_INPUT_OUTPUT};
    ESP_ERROR_CHECK(gpio_config(&outputs));

    ledc_timer_config_t timer = {
        .speed_mode = PWM_MODE,
        .duty_resolution = PWM_BITS,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer));
    ledc_channel_config_t pwma = {
        .gpio_num = MOTOR_PWMA,
        .speed_mode = PWM_MODE,
        .channel = PWM_CHANNEL,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&pwma));
}

void panel_init(void)
{
    outputs_init();
    inputs_init();
}

void panel_read_inputs(panel_inputs_t *in)
{
    in->button_pressed = gpio_get_level(BUTTON) == PRESSED;
    in->encoder_count = encoder_count;
    in->encoder_c1 = gpio_get_level(ENCODER_C1);
    in->encoder_c2 = read_c2();
}

int32_t panel_encoder_count(void)
{
    return encoder_count;
}

void panel_read_outputs(panel_outputs_t *out)
{
    out->red = gpio_get_level(LED_RED);
    out->green = gpio_get_level(LED_GREEN);
    out->blue = gpio_get_level(LED_BLUE);
    out->buzzer = gpio_get_level(BUZZER);
    out->motor = motor_percent;
}

void panel_set_led(bool red, bool green, bool blue)
{
    gpio_set_level(LED_RED, red);
    gpio_set_level(LED_GREEN, green);
    gpio_set_level(LED_BLUE, blue);
}

void panel_set_buzzer(bool on)
{
    gpio_set_level(BUZZER, on);
}

void panel_set_motor(int percent)
{
    if (percent > 100)
        percent = 100;
    if (percent < -100)
        percent = -100;
    motor_percent = percent;

    // TB6612: AIN1 = AIN2 = 1 is short brake, so 0 % holds the peg still
    gpio_set_level(MOTOR_AIN1, percent >= 0);
    gpio_set_level(MOTOR_AIN2, percent <= 0);
    ledc_set_duty(PWM_MODE, PWM_CHANNEL, abs(percent) * PWM_MAX / 100);
    ledc_update_duty(PWM_MODE, PWM_CHANNEL);
}
