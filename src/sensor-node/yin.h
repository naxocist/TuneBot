#pragma once

#define NO_PITCH -1.0f

// YIN pitch detector (de Cheveigne & Kawahara, 2002). Returns the pitch in Hz between fmin and fmax,
// or NO_PITCH when the frame has no clear repeating pattern.
float yin_pitch_hz(const float *x, int n, float fs, float fmin, float fmax);
