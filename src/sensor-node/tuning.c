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

int nearest_string(float freq)
{
    int nearest = 0;
    for (int i = 1; i < NUM_STRINGS; i++)
        if (fabsf(cents_off(freq, GUITAR_STRINGS[i].freq)) < fabsf(cents_off(freq, GUITAR_STRINGS[nearest].freq)))
            nearest = i;
    return nearest;
}

float nearest_note(float freq, char *name, int size)
{
    float midi = 69.0f + 12.0f * log2f(freq / 440.0f);
    int note = (int)lroundf(midi);
    snprintf(name, size, "%s%d", NOTE_NAMES[note % 12], note / 12 - 1);
    return (midi - note) * 100.0f;
}
