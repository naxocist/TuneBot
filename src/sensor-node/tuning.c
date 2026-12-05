#include <math.h>
#include <stdbool.h>
#include "tuning.h"

#define TWO_PI (2.0f * (float)M_PI)
#define BUTTERWORTH_Q ((float)M_SQRT1_2)

const guitar_string_t GUITAR_STRINGS[NUM_STRINGS] = {
    {"E2", 82.41f},
    {"A2", 110.00f},
    {"D3", 146.83f},
    {"G3", 196.00f},
    {"B3", 246.94f},
    {"E4", 329.63f},
};

float cents_off(float freq, float ref)
{
    return 1200.0f * log2f(freq / ref);
}

int nearest_string(float freq)
{
    int nearest = 0;
    for (int i = 1; i < NUM_STRINGS; i++)
        if (fabsf(cents_off(freq, GUITAR_STRINGS[i].freq)) < fabsf(cents_off(freq, GUITAR_STRINGS[nearest].freq)))
            nearest = i;
    return nearest;
}

static float highpass_pole, highpass_prev_in, highpass_prev_out;
static float lowpass_b0, lowpass_b1, lowpass_b2, lowpass_a1, lowpass_a2, lowpass_z1, lowpass_z2;
static bool primed;

void bandpass_init(float fs)
{
    highpass_pole = expf(-TWO_PI * BANDPASS_LOW_HZ / fs);

    float w0 = TWO_PI * BANDPASS_HIGH_HZ / fs;
    float cos_w0 = cosf(w0);
    float alpha = sinf(w0) / (2.0f * BUTTERWORTH_Q);
    float a0 = 1.0f + alpha;
    lowpass_b0 = (1.0f - cos_w0) / 2.0f / a0;
    lowpass_b1 = (1.0f - cos_w0) / a0;
    lowpass_b2 = lowpass_b0;
    lowpass_a1 = -2.0f * cos_w0 / a0;
    lowpass_a2 = (1.0f - alpha) / a0;

    highpass_prev_out = lowpass_z1 = lowpass_z2 = 0.0f;
    primed = false;
}

static float highpass(float x)
{
    float y = x - highpass_prev_in + highpass_pole * highpass_prev_out;
    highpass_prev_in = x;
    highpass_prev_out = y;
    return y;
}

static float lowpass(float x)
{
    float y = lowpass_b0 * x + lowpass_z1;
    lowpass_z1 = lowpass_b1 * x - lowpass_a1 * y + lowpass_z2;
    lowpass_z2 = lowpass_b2 * x - lowpass_a2 * y;
    return y;
}

void bandpass_frame(const uint16_t *in, float *out, int n)
{
    if (!primed)
    {
        highpass_prev_in = in[0];
        primed = true;
    }
    for (int i = 0; i < n; i++)
        out[i] = lowpass(highpass(in[i]));
}

float frame_rms(const float *x, int n)
{
    float sum = 0.0f;
    for (int i = 0; i < n; i++)
        sum += x[i] * x[i];
    return sqrtf(sum / n);
}
