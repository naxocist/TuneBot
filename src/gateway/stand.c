#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"
#include "stand.h"

#define ON_STAND_BELOW_CM 20.0f
#define HOLD_US 15000000 // a change must last this long, so jitter never flips the state
#define WINDOW 5

static float recent[WINDOW] = {-1, -1, -1, -1, -1};
static int next_slot;
static bool on_stand = true;
static int64_t disagreeing_since;
static int samples;

static int compare_floats(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static float median_distance(float latest)
{
    recent[next_slot] = latest;
    next_slot = (next_slot + 1) % WINDOW;

    float sorted[WINDOW];
    memcpy(sorted, recent, sizeof sorted);
    qsort(sorted, WINDOW, sizeof sorted[0], compare_floats);
    return sorted[WINDOW / 2];
}

stand_change_t stand_update(float distance_cm)
{
    float distance = median_distance(distance_cm);
    bool near = distance >= 0 && distance < ON_STAND_BELOW_CM;
    int64_t now = esp_timer_get_time();

    if (samples < WINDOW) // first full window sets the state without an alert
    {
        samples++;
        on_stand = near;
        disagreeing_since = now;
        return STAND_UNCHANGED;
    }
    if (near == on_stand)
    {
        disagreeing_since = now;
        return STAND_UNCHANGED;
    }
    if (now - disagreeing_since < HOLD_US)
        return STAND_UNCHANGED;

    on_stand = near;
    return on_stand ? GUITAR_PUT_BACK : GUITAR_PICKED_UP;
}

bool guitar_on_stand(void)
{
    return on_stand;
}
