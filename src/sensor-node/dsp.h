#pragma once
#include <stdint.h>

// Clean-up of the raw piezo samples before pitch detection:
// removes the 1.1 V offset and rumble below 60 Hz, the 1 kHz pickup, and everything above 600 Hz.
void dsp_init(float fs);
void dsp_clean(const uint16_t *in, float *out, int n);
float dsp_level(const float *x, int n); // RMS of a cleaned frame, in ADC counts
