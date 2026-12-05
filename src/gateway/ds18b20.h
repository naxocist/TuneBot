#pragma once
#include <stdbool.h>

void ds18b20_init(void);
bool ds18b20_read(float *temp_c); // blocks ~750 ms while the sensor converts
