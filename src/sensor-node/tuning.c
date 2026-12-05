// tuning.c
#include "tuning.h"
#include <math.h>

const guitar_string_t GUITAR_STRINGS[NUM_STRINGS] = {
    {"E2", 82.41f}, {"A2", 110.00f}, {"D3", 146.83f},
    {"G3", 196.00f}, {"B3", 246.94f}, {"E4", 329.63f},
};

float cents_off(float freq, float ref)
{
    return 1200.0f * log2f(freq / ref);
}

int nearest_string(float freq)
{
    int best = 0;
    float best_abs = 1e9f;
    for (int i = 0; i < NUM_STRINGS; i++) {
        float c = fabsf(cents_off(freq, GUITAR_STRINGS[i].freq));
        if (c < best_abs) { best_abs = c; best = i; }
    }
    return best;
}

void remove_dc(const uint16_t *in, float *out, int n)
{
    float mean = 0.0f;
    for (int i = 0; i < n; i++) mean += in[i];
    mean /= n;
    for (int i = 0; i < n; i++) out[i] = (float)in[i] - mean;
}

/* 1st-order high-pass (BP_LOW_HZ) then 2nd-order Butterworth low-pass (BP_HIGH_HZ).
   Frames arrive back to back, so the filter state carries over from one frame to the next. */
static float s_hp_r, s_hp_x1, s_hp_y1;
static float s_b0, s_b1, s_b2, s_a1, s_a2, s_z1, s_z2;
static int   s_bp_primed;

void bandpass_init(float fs)
{
    s_hp_r = expf(-2.0f * (float)M_PI * BP_LOW_HZ / fs);
    float w0 = 2.0f * (float)M_PI * BP_HIGH_HZ / fs;
    float c = cosf(w0), alpha = sinf(w0) / (2.0f * 0.7071f), a0 = 1.0f + alpha;
    s_b0 = (1.0f - c) / 2.0f / a0;
    s_b1 = (1.0f - c) / a0;
    s_b2 = s_b0;
    s_a1 = -2.0f * c / a0;
    s_a2 = (1.0f - alpha) / a0;
    s_hp_x1 = s_hp_y1 = s_z1 = s_z2 = 0.0f;
    s_bp_primed = 0;
}

void bandpass_frame(const uint16_t *in, float *out, int n)
{
    for (int i = 0; i < n; i++) {
        float x = (float)in[i];
        if (!s_bp_primed) { s_hp_x1 = x; s_bp_primed = 1; }
        float h = x - s_hp_x1 + s_hp_r * s_hp_y1;     /* high-pass */
        s_hp_x1 = x;
        s_hp_y1 = h;
        float y = s_b0 * h + s_z1;                     /* low-pass, transposed direct form II */
        s_z1 = s_b1 * h - s_a1 * y + s_z2;
        s_z2 = s_b2 * h - s_a2 * y;
        out[i] = y;
    }
}

float frame_rms(const float *x, int n)
{
    float acc = 0.0f;
    for (int i = 0; i < n; i++) acc += x[i] * x[i];
    return sqrtf(acc / n);
}
