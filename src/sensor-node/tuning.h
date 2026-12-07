#pragma once
#include <stdint.h>

#define TRUE_SAMPLE_RATE 20001.5f // measured: the ADC clock is not exactly 20 kHz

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
int nearest_string(float freq, float *cents); // octave errors folded; cents = offset from that string
float nearest_note(float freq, char *name, int size);
