#include "audio.h"
#include "esp_adc/adc_continuous.h"

#define PIEZO_CHANNEL ADC_CHANNEL_6 // GPIO34
#define BYTES_PER_SAMPLE SOC_ADC_DIGI_RESULT_BYTES

static adc_continuous_handle_t adc;
static uint8_t raw[FRAME_LEN * BYTES_PER_SAMPLE];

void audio_init(void)
{
    adc_continuous_handle_cfg_t handle_cfg = {
        .max_store_buf_size = sizeof(raw) * 4,
        .conv_frame_size = sizeof(raw),
    };
    ESP_ERROR_CHECK(adc_continuous_new_handle(&handle_cfg, &adc));

    adc_digi_pattern_config_t piezo = {
        .atten = ADC_ATTEN_DB_12,
        .channel = PIEZO_CHANNEL,
        .unit = ADC_UNIT_1,
        .bit_width = SOC_ADC_DIGI_MAX_BITWIDTH,
    };
    adc_continuous_config_t cfg = {
        .sample_freq_hz = AUDIO_SAMPLE_RATE_HZ,
        .conv_mode = ADC_CONV_SINGLE_UNIT_1,
        .format = ADC_DIGI_OUTPUT_FORMAT_TYPE1,
        .pattern_num = 1,
        .adc_pattern = &piezo,
    };
    ESP_ERROR_CHECK(adc_continuous_config(adc, &cfg));
    ESP_ERROR_CHECK(adc_continuous_start(adc));
}

void audio_read_frame(uint16_t *frame)
{
    int filled = 0;
    while (filled < FRAME_LEN)
    {
        uint32_t got = 0;
        if (adc_continuous_read(adc, raw, (FRAME_LEN - filled) * BYTES_PER_SAMPLE, &got, ADC_MAX_DELAY) != ESP_OK)
            continue;

        for (uint32_t i = 0; i + BYTES_PER_SAMPLE <= got; i += BYTES_PER_SAMPLE)
        {
            adc_digi_output_data_t *sample = (adc_digi_output_data_t *)&raw[i];
            if (sample->type1.channel == PIEZO_CHANNEL)
                frame[filled++] = sample->type1.data;
        }
    }
}
