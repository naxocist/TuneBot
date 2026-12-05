#include "driver/gpio.h"
#include "esp_attr.h"
#include "panel.h"

#define KNOB_CLK GPIO_NUM_32
#define KNOB_DT GPIO_NUM_33
#define KNOB_SW GPIO_NUM_27
#define BUTTON GPIO_NUM_13
#define ENCODER_C1 GPIO_NUM_35 // input-only pin: the 10 kOhm pull-up is on the breadboard
#define ENCODER_C2 GPIO_NUM_36

#define LED_RED GPIO_NUM_4
#define LED_GREEN GPIO_NUM_16
#define LED_BLUE GPIO_NUM_17
#define BUZZER GPIO_NUM_23
#define MOTOR_PWMA GPIO_NUM_25
#define MOTOR_AIN1 GPIO_NUM_26
#define MOTOR_AIN2 GPIO_NUM_14

#define PRESSED 0 // switches pull the pin to GND

static volatile int32_t knob_steps;
static volatile int32_t encoder_count;

static void IRAM_ATTR on_knob_click(void *arg)
{
    knob_steps += gpio_get_level(KNOB_DT) ? 1 : -1;
}

static void IRAM_ATTR on_encoder_edge(void *arg)
{
    encoder_count += gpio_get_level(ENCODER_C1) != gpio_get_level(ENCODER_C2) ? 1 : -1;
}

static void inputs_init(void)
{
    gpio_config_t switches = {
        .pin_bit_mask = 1ULL << KNOB_CLK | 1ULL << KNOB_DT | 1ULL << KNOB_SW | 1ULL << BUTTON,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&switches));

    gpio_config_t encoder = {
        .pin_bit_mask = 1ULL << ENCODER_C1 | 1ULL << ENCODER_C2,
        .mode = GPIO_MODE_INPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&encoder));

    ESP_ERROR_CHECK(gpio_set_intr_type(KNOB_CLK, GPIO_INTR_NEGEDGE));
    ESP_ERROR_CHECK(gpio_set_intr_type(ENCODER_C1, GPIO_INTR_ANYEDGE));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(KNOB_CLK, on_knob_click, NULL));
    ESP_ERROR_CHECK(gpio_isr_handler_add(ENCODER_C1, on_encoder_edge, NULL));
}

static void outputs_init(void)
{
    const gpio_num_t pins[] = {LED_RED, LED_GREEN, LED_BLUE, BUZZER, MOTOR_PWMA, MOTOR_AIN1, MOTOR_AIN2};
    uint64_t mask = 0;
    for (int i = 0; i < sizeof pins / sizeof pins[0]; i++)
    {
        gpio_set_level(pins[i], 0); // preset low so no pin glitches high when it becomes an output
        mask |= 1ULL << pins[i];
    }
    // input + output so panel_read_outputs() reports the level actually on the pin
    gpio_config_t outputs = {.pin_bit_mask = mask, .mode = GPIO_MODE_INPUT_OUTPUT};
    ESP_ERROR_CHECK(gpio_config(&outputs));
}

void panel_init(void)
{
    outputs_init();
    inputs_init();
}

void panel_read_inputs(panel_inputs_t *in)
{
    in->knob_steps = knob_steps;
    in->knob_pressed = gpio_get_level(KNOB_SW) == PRESSED;
    in->button_pressed = gpio_get_level(BUTTON) == PRESSED;
    in->encoder_count = encoder_count;
    in->encoder_c1 = gpio_get_level(ENCODER_C1);
    in->encoder_c2 = gpio_get_level(ENCODER_C2);
}

void panel_read_outputs(panel_outputs_t *out)
{
    out->red = gpio_get_level(LED_RED);
    out->green = gpio_get_level(LED_GREEN);
    out->blue = gpio_get_level(LED_BLUE);
    out->buzzer = gpio_get_level(BUZZER);
    out->pwma = gpio_get_level(MOTOR_PWMA);
    out->ain1 = gpio_get_level(MOTOR_AIN1);
    out->ain2 = gpio_get_level(MOTOR_AIN2);
}
