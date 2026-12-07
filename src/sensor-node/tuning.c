#include <math.h>
#include <stdio.h>
#include "tuning.h"

static const char *NOTE_NAMES[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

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

static int closest_string(float freq, float *cents)
{
    int nearest = 0;
    for (int i = 1; i < NUM_STRINGS; i++)
        if (fabsf(cents_off(freq, GUITAR_STRINGS[i].freq)) < fabsf(cents_off(freq, GUITAR_STRINGS[nearest].freq)))
            nearest = i;
    *cents = cents_off(freq, GUITAR_STRINGS[nearest].freq);
    return nearest;
}

// The pitch detector sometimes locks onto the 2nd harmonic (A2 heard as 220 Hz) or half the
// pitch. 220 Hz sits between G3 and B3, so without this A2 was reported as G3/B3 at about
// +-190 cents. If the pitch is far from every string but half or double of it is close to one,
// use that octave instead.
#define OCTAVE_FOLD_LIMIT 50.0f  // cents: an octave-shifted match must be this close
#define FAR_FROM_STRING 100.0f   // cents: only try other octaves when the direct match is this bad

int nearest_string(float freq, float *cents)
{
    int best = closest_string(freq, cents);
    if (fabsf(*cents) < FAR_FROM_STRING)
        return best;
    const float octaves[] = {0.5f, 2.0f};
    for (int k = 0; k < 2; k++)
    {
        float c;
        int s = closest_string(freq * octaves[k], &c);
        if (fabsf(c) < OCTAVE_FOLD_LIMIT)
        {
            *cents = c;
            return s;
        }
    }
    return best;
}

float nearest_note(float freq, char *name, int size)
{
    float midi = 69.0f + 12.0f * log2f(freq / 440.0f);
    int note = (int)lroundf(midi);
    snprintf(name, size, "%s%d", NOTE_NAMES[note % 12], note / 12 - 1);
    return (midi - note) * 100.0f;
}
