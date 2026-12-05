#pragma once
#include <stdint.h>

#define TRUE_SAMPLE_RATE 20001.5f // measured: the ADC clock is not exactly 20 kHz

#define BANDPASS_LOW_HZ 60.0f
#define BANDPASS_HIGH_HZ 1500.0f

#define YIN_THRESHOLD 0.15f
#define GUITAR_FMIN 70.0f
#define GUITAR_FMAX 400.0f
#define NUM_STRINGS 6

typedef struct
{
    const char *name;
    float freq;
} guitar_string_t;

extern const guitar_string_t GUITAR_STRINGS[NUM_STRINGS];

float cents_off(float freq, float ref); // + sharp, - flat
int nearest_string(float freq);

void bandpass_init(float fs);
void bandpass_frame(const uint16_t *in, float *out, int n);
float frame_rms(const float *x, int n);
