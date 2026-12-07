#include "yin.h"

#define MAX_LAG 512              // longest period searched (39 Hz at 20 kHz)
#define THRESHOLD 0.25f          // a dip below this counts as the period
#define FALLBACK_THRESHOLD 0.50f // otherwise accept the deepest dip only if it is at least this clear
#define SHORTER_MARGIN 0.10f     // prefer a shorter period whose dip is nearly as deep (avoids reading 1/2 or 1/3 of the pitch)

static float score[MAX_LAG + 2];

// Steps 2 and 3 of YIN: how different the signal is from itself shifted by each lag,
// divided by the running average so that 0 means a perfect repeat and about 1 means none.
static void fill_scores(const float *x, int window, int last_lag)
{
    float running_sum = 0.0f;
    score[0] = 1.0f;
    for (int lag = 1; lag <= last_lag; lag++)
    {
        float diff = 0.0f;
        for (int j = 0; j < window; j++)
        {
            float delta = x[j] - x[j + lag];
            diff += delta * delta;
        }
        running_sum += diff;
        score[lag] = running_sum > 0.0f ? diff * lag / running_sum : 1.0f;
    }
}

static int bottom_of_dip(int lag, int max_lag)
{
    while (lag < max_lag && score[lag + 1] < score[lag])
        lag++;
    return lag;
}

// Lowest score within a couple of samples of a lag
static int best_near(int lag, int min_lag, int max_lag)
{
    int best = lag;
    for (int l = lag - 2; l <= lag + 2; l++)
        if (l >= min_lag && l <= max_lag && score[l] < score[best])
            best = l;
    return best;
}

// Step 4: the first lag that dips under the threshold; if none, the deepest dip
static int find_period(int min_lag, int max_lag)
{
    int lag = -1;
    for (int l = min_lag; l <= max_lag; l++)
        if (score[l] < THRESHOLD)
        {
            lag = bottom_of_dip(l, max_lag);
            break;
        }

    if (lag < 0)
    {
        lag = min_lag;
        for (int l = min_lag + 1; l <= max_lag; l++)
            if (score[l] < score[lag])
                lag = l;
        if (score[lag] >= FALLBACK_THRESHOLD)
            return -1;
    }

    // In noise the dips at 2x and 3x the true period can come out deepest: check the shorter ones
    for (int divisor = 3; divisor >= 2; divisor--)
    {
        int shorter = best_near(lag / divisor, min_lag, max_lag);
        if (shorter > min_lag && score[shorter] < score[lag] + SHORTER_MARGIN)
            return shorter;
    }
    return lag;
}

// Step 5: fit a parabola through the dip to get the period between whole samples
static float refine(int lag)
{
    float left = score[lag - 1], mid = score[lag], right = score[lag + 1];
    float bend = left + right - 2.0f * mid;
    return bend > 0.0f ? lag + 0.5f * (left - right) / bend : (float)lag;
}

float yin_pitch_hz(const float *x, int n, float fs, float fmin, float fmax)
{
    int min_lag = (int)(fs / fmax);
    int max_lag = (int)(fs / fmin) + 1;
    if (max_lag > MAX_LAG)
        max_lag = MAX_LAG;
    int window = n - max_lag - 2; // compare as many samples as the frame allows: more samples, less noise
    if (min_lag < 2 || window < max_lag)
        return NO_PITCH;

    fill_scores(x, window, max_lag + 1);
    int lag = find_period(min_lag, max_lag);
    if (lag <= min_lag || lag >= max_lag) // a dip at the edge of the range is not a real pitch
        return NO_PITCH;
    return fs / refine(lag);
}
