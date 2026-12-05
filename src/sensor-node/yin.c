#include "yin.h"

#define MAX_LAG 1024
#define FALLBACK_THRESHOLD 0.35f // weak strings: accept the deepest dip if it is at least this clear

static float d[MAX_LAG + 2];

static void normalized_difference(const float *x, int window, int max_lag)
{
    float running_sum = 0.0f;
    d[0] = 1.0f;
    for (int lag = 1; lag <= max_lag + 1; lag++)
    {
        float diff = 0.0f;
        for (int j = 0; j < window; j++)
        {
            float delta = x[j] - x[j + lag];
            diff += delta * delta;
        }
        running_sum += diff;
        d[lag] = running_sum > 0.0f ? diff * lag / running_sum : 1.0f;
    }
}

static int first_dip_below(float threshold, int min_lag, int max_lag)
{
    for (int lag = min_lag; lag <= max_lag; lag++)
    {
        if (d[lag] < threshold)
        {
            while (lag < max_lag && d[lag + 1] < d[lag])
                lag++;
            return lag;
        }
    }
    return -1;
}

static int deepest_dip(int min_lag, int max_lag)
{
    int deepest = min_lag;
    for (int lag = min_lag + 1; lag <= max_lag; lag++)
        if (d[lag] < d[deepest])
            deepest = lag;
    return deepest;
}

static float refine_between_samples(int lag)
{
    float left = d[lag - 1], mid = d[lag], right = d[lag + 1];
    float curvature = left + right - 2.0f * mid;
    return curvature == 0.0f ? lag : lag + 0.5f * (left - right) / curvature;
}

float yin_pitch_hz(const float *x, int n, float fs, float fmin, float fmax, float threshold)
{
    int window = n / 2;
    int min_lag = (int)(fs / fmax);
    int max_lag = (int)(fs / fmin) + 1;
    if (min_lag < 2)
        min_lag = 2;
    if (max_lag > window - 1)
        max_lag = window - 1;
    if (max_lag > MAX_LAG)
        max_lag = MAX_LAG;
    if (max_lag <= min_lag + 1)
        return NO_PITCH;

    normalized_difference(x, window, max_lag);

    int lag = first_dip_below(threshold, min_lag, max_lag);
    if (lag < 0)
    {
        lag = deepest_dip(min_lag, max_lag);
        if (d[lag] >= FALLBACK_THRESHOLD)
            return NO_PITCH;
    }
    return fs / refine_between_samples(lag);
}
