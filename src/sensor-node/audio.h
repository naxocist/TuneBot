#pragma once
#include <stdint.h>

#define AUDIO_SAMPLE_RATE_HZ 20000
#define FRAME_LEN 2048

void audio_init(void);
void audio_read_frame(uint16_t *frame);
