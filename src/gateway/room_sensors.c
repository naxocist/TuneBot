#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_adc/adc_oneshot.h"
#include "ds18b20.h"
#include "room_sensors.h"

#define TRIG_PIN GPIO_NUM_18
#define ECHO_PIN GPIO_NUM_19
#define LDR_CHANNEL ADC_CHANNEL_6 // GPIO34
#define ADC_FULL_SCALE 4095      // 12-bit reading

#define ECHO_TIMEOUT_MS 50 // HC-SR04 gives up after ~38 ms when nothing is in range
#define ECHO_US_PER_CM 58.0f

static adc_oneshot_unit_handle_t adc;
static QueueHandle_t echo_widths;

static void IRAM_ATTR on_echo_edge(void *arg)
{
    static int64_t rise_us;
    int64_t now_us = esp_timer_get_time();
    if (gpio_get_level(ECHO_PIN))
    {
        rise_us = now_us;
        return;
    }
    int64_t width_us = now_us - rise_us;
    BaseType_t woke_higher_priority_task = pdFALSE;
    xQueueOverwriteFromISR(echo_widths, &width_us, &woke_higher_priority_task);
    portYIELD_FROM_ISR(woke_higher_priority_task);
}

static void ultrasonic_init(void)
{
    gpio_config_t trig = {.pin_bit_mask = 1ULL << TRIG_PIN, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&trig);
    gpio_set_level(TRIG_PIN, 0);

    echo_widths = xQueueCreate(1, sizeof(int64_t));
    gpio_config_t echo = {.pin_bit_mask = 1ULL << ECHO_PIN, .mode = GPIO_MODE_INPUT, .intr_type = GPIO_INTR_ANYEDGE};
    gpio_config(&echo);
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(ECHO_PIN, on_echo_edge, NULL));
}

static void light_sensor_init(void)
{
    adc_oneshot_unit_init_cfg_t unit = {.unit_id = ADC_UNIT_1};
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit, &adc));
    adc_oneshot_chan_cfg_t channel = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12};
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc, LDR_CHANNEL, &channel));
}

void room_sensors_init(void)
{
    ds18b20_init();
    ultrasonic_init();
    light_sensor_init();
}

static float distance_cm(void)
{
    xQueueReset(echo_widths);
    gpio_set_level(TRIG_PIN, 1);
    esp_rom_delay_us(10);
    gpio_set_level(TRIG_PIN, 0);

    int64_t width_us;
    if (xQueueReceive(echo_widths, &width_us, pdMS_TO_TICKS(ECHO_TIMEOUT_MS)) != pdTRUE)
        return NO_DISTANCE;
    return width_us / ECHO_US_PER_CM;
}

// The KY-018 photoresistor's resistance rises in the dark, so the raw ADC reading rises as the
// room gets darker. Invert and scale it so 0.0 means dark and 1.0 means fully bright.
static float light_level(void)
{
    int raw;
    if (adc_oneshot_read(adc, LDR_CHANNEL, &raw) != ESP_OK)
        return NO_LIGHT;
    if (raw < 0)
        raw = 0;
    if (raw > ADC_FULL_SCALE)
        raw = ADC_FULL_SCALE;
    return 1.0f - (float)raw / ADC_FULL_SCALE;
}

void room_sensors_read(room_t *room)
{
    room->temp_ok = ds18b20_read(&room->temp_c);
    room->distance_cm = distance_cm();
    room->light = light_level();
}
