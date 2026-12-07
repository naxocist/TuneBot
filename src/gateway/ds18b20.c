#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "ds18b20.h"

#define PIN GPIO_NUM_4

#define SKIP_ROM 0xCC
#define CONVERT_T 0x44
#define READ_SCRATCHPAD 0xBE
#define CONVERSION_MS 750
#define SCRATCHPAD_LEN 9

static portMUX_TYPE bit_timing = portMUX_INITIALIZER_UNLOCKED;

void ds18b20_init(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << PIN,
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&cfg);
    gpio_set_level(PIN, 1);
}

static bool reset_and_detect(void)
{
    portENTER_CRITICAL(&bit_timing);
    gpio_set_level(PIN, 0);
    esp_rom_delay_us(480);
    gpio_set_level(PIN, 1);
    esp_rom_delay_us(70);
    bool present = gpio_get_level(PIN) == 0;
    portEXIT_CRITICAL(&bit_timing);
    esp_rom_delay_us(410);
    return present;
}

static void write_bit(int bit)
{
    portENTER_CRITICAL(&bit_timing);
    gpio_set_level(PIN, 0);
    esp_rom_delay_us(bit ? 6 : 60);
    gpio_set_level(PIN, 1);
    esp_rom_delay_us(bit ? 64 : 10);
    portEXIT_CRITICAL(&bit_timing);
}

static int read_bit(void)
{
    portENTER_CRITICAL(&bit_timing);
    gpio_set_level(PIN, 0);
    esp_rom_delay_us(3);
    gpio_set_level(PIN, 1);
    esp_rom_delay_us(10);
    int bit = gpio_get_level(PIN); // sample before 15 us
    esp_rom_delay_us(57);
    portEXIT_CRITICAL(&bit_timing);
    return bit;
}

static void write_byte(uint8_t value)
{
    for (int i = 0; i < 8; i++)
        write_bit((value >> i) & 1);
}

static uint8_t read_byte(void)
{
    uint8_t value = 0;
    for (int i = 0; i < 8; i++)
        value |= read_bit() << i;
    return value;
}

static uint8_t crc8(const uint8_t *data, int n)
{
    uint8_t crc = 0;
    for (int i = 0; i < n; i++)
    {
        uint8_t byte = data[i];
        for (int bit = 0; bit < 8; bit++)
        {
            bool mix = (crc ^ byte) & 1;
            crc >>= 1;
            if (mix)
                crc ^= 0x8C;
            byte >>= 1;
        }
    }
    return crc;
}

static bool send_command(uint8_t command)
{
    if (!reset_and_detect())
        return false;
    write_byte(SKIP_ROM);
    write_byte(command);
    return true;
}

bool ds18b20_read(float *temp_c)
{
    if (!send_command(CONVERT_T))
        return false;
    vTaskDelay(pdMS_TO_TICKS(CONVERSION_MS));
    if (!send_command(READ_SCRATCHPAD))
        return false;

    uint8_t scratchpad[SCRATCHPAD_LEN];
    for (int i = 0; i < SCRATCHPAD_LEN; i++)
        scratchpad[i] = read_byte();
    if (crc8(scratchpad, SCRATCHPAD_LEN - 1) != scratchpad[SCRATCHPAD_LEN - 1])
        return false;

    *temp_c = (int16_t)(scratchpad[1] << 8 | scratchpad[0]) / 16.0f;
    return true;
}
