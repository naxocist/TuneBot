#pragma once
#include <stdbool.h>

typedef enum
{
    STAND_UNCHANGED,
    GUITAR_PICKED_UP,
    GUITAR_PUT_BACK,
} stand_change_t;

stand_change_t stand_update(float distance_cm);
bool guitar_on_stand(void);
