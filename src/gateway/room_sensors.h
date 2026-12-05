#pragma once
#include <stdbool.h>

#define NO_DISTANCE -1.0f

typedef struct
{
    bool temp_ok;
    float temp_c;
    float distance_cm;
    int light;
    bool on_stand;
} room_t;

void room_sensors_init(void);
void room_sensors_read(room_t *room);
