#include <math.h>
#include "dsp.h"

#define HIGHPASS_HZ 60.0f
#define LOWPASS_HZ 600.0f
#define HUM_HZ 1000.0f
#define HUM_NOTCH_Q 4.0f
#define BUTTERWORTH_Q 0.7071f

typedef struct
{
    float b0, b1, b2, a1, a2;
    float z1, z2;
} biquad_t;

static biquad_t highpass, lowpass1, lowpass2, notch;

// Coefficients from the Audio EQ Cookbook (R. Bristow-Johnson)
static void biquad_set(biquad_t *f, float b0, float b1, float b2, float a0, float a1, float a2)
{
    *f = (biquad_t){b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0, 0.0f, 0.0f};
}

static void make_lowpass(biquad_t *f, float fs, float hz, float q)
{
    float w = 2.0f * (float)M_PI * hz / fs, c = cosf(w), alpha = sinf(w) / (2.0f * q);
    biquad_set(f, (1.0f - c) / 2.0f, 1.0f - c, (1.0f - c) / 2.0f, 1.0f + alpha, -2.0f * c, 1.0f - alpha);
}

static void make_highpass(biquad_t *f, float fs, float hz, float q)
{
    float w = 2.0f * (float)M_PI * hz / fs, c = cosf(w), alpha = sinf(w) / (2.0f * q);
    biquad_set(f, (1.0f + c) / 2.0f, -(1.0f + c), (1.0f + c) / 2.0f, 1.0f + alpha, -2.0f * c, 1.0f - alpha);
}

static void make_notch(biquad_t *f, float fs, float hz, float q)
{
    float w = 2.0f * (float)M_PI * hz / fs, c = cosf(w), alpha = sinf(w) / (2.0f * q);
    biquad_set(f, 1.0f, -2.0f * c, 1.0f, 1.0f + alpha, -2.0f * c, 1.0f - alpha);
}

static float biquad_run(biquad_t *f, float x)
{
    float y = f->b0 * x + f->z1;
    f->z1 = f->b1 * x - f->a1 * y + f->z2;
    f->z2 = f->b2 * x - f->a2 * y;
    return y;
}

void dsp_init(float fs)
{
    make_highpass(&highpass, fs, HIGHPASS_HZ, BUTTERWORTH_Q);
    make_lowpass(&lowpass1, fs, LOWPASS_HZ, BUTTERWORTH_Q);
    make_lowpass(&lowpass2, fs, LOWPASS_HZ, BUTTERWORTH_Q);
    make_notch(&notch, fs, HUM_HZ, HUM_NOTCH_Q);
}

void dsp_clean(const uint16_t *in, float *out, int n)
{
    float mean = 0.0f;
    for (int i = 0; i < n; i++)
        mean += in[i];
    mean /= n;

    for (int i = 0; i < n; i++)
    {
        float x = in[i] - mean;
        x = biquad_run(&highpass, x);
        x = biquad_run(&notch, x);
        x = biquad_run(&lowpass1, x);
        out[i] = biquad_run(&lowpass2, x);
    }
}

float dsp_level(const float *x, int n)
{
    float sum = 0.0f;
    for (int i = 0; i < n; i++)
        sum += x[i] * x[i];
    return sqrtf(sum / n);
}
