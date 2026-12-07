#include "driver/gpio.h"
#include "panel.h"

#define BUTTON GPIO_NUM_13

#define LED_RED GPIO_NUM_4
#define LED_GREEN GPIO_NUM_16
#define LED_BLUE GPIO_NUM_17
#define BUZZER GPIO_NUM_23

#define PRESSED 0

static void inputs_init(void)
{
    gpio_config_t button = {
        .pin_bit_mask = 1ULL << BUTTON,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&button));
}

static void outputs_init(void)
{
    const gpio_num_t pins[] = {LED_RED, LED_GREEN, LED_BLUE, BUZZER};
    uint64_t mask = 0;
    for (int i = 0; i < sizeof pins / sizeof pins[0]; i++)
    {
        gpio_set_level(pins[i], 0); // preset low so no pin glitches high
        mask |= 1ULL << pins[i];
    }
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
    in->button_pressed = gpio_get_level(BUTTON) == PRESSED;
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
