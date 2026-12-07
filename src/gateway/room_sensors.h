#pragma once
#include <stdbool.h>

#define NO_DISTANCE -1.0f
#define NO_LIGHT -1.0f

typedef struct
{
    bool temp_ok;
    float temp_c;
    float distance_cm;
    float light; // brightness: 0.0 = dark, 1.0 = brightest the sensor reads; NO_LIGHT if the read failed
    bool on_stand;
} room_t;

void room_sensors_init(void);
void room_sensors_read(room_t *room);
