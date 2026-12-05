// tuning.h - guitar string table and cents maths, Chapter 5
#pragma once
#include <stdint.h>

// >>> Stage B calibration: paste the rate measured in Stage A (TUNEBOT_STAGE 3) here <<<
#define TRUE_SAMPLE_RATE 20001.5f
// >>> Set halfway between silent-room RMS and decaying-string RMS (printed in TUNEBOT_STAGE 4) <<<
// The gate now follows the room's noise floor (see tuner_task). MIN_RMS is only the lowest it may go,
// measured AFTER the band-pass filter, so it is much smaller than the old raw value of 20.
#define MIN_RMS 3.0f
#define GATE_FACTOR 2.0f      // a frame must be this many times louder than the noise floor

// Band-pass in front of YIN: removes DC/handling rumble and the ADC's hiss above the guitar range.
#define BP_LOW_HZ  60.0f
#define BP_HIGH_HZ 1500.0f

#define YIN_THRESHOLD 0.15f
#define GUITAR_FMIN 70.0f
#define GUITAR_FMAX 400.0f
#define NUM_STRINGS 6

typedef struct
{
    const char *name;
    float freq;
} guitar_string_t;

extern const guitar_string_t GUITAR_STRINGS[NUM_STRINGS]; // E2 A2 D3 G3 B3 E4

float cents_off(float freq, float ref); // + sharp / - flat
int nearest_string(float freq);         // index into GUITAR_STRINGS
void remove_dc(const uint16_t *in, float *out, int n);
void bandpass_init(float fs);                           // call once before bandpass_frame
void bandpass_frame(const uint16_t *in, float *out, int n); // keeps state between frames
float frame_rms(const float *x, int n); // x must be DC-removed
