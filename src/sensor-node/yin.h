#pragma once

#define NO_PITCH -1.0f

// YIN pitch detector (de Cheveigne & Kawahara). Looks for a pitch between fmin and fmax.
float yin_pitch_hz(const float *x, int n, float fs, float fmin, float fmax, float threshold);
