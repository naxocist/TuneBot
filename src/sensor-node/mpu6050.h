#pragma once
#include "esp_err.h"

typedef struct
{
    float ax, ay, az; // g
    float gx, gy, gz; // degrees per second
} mpu6050_sample_t;

esp_err_t mpu6050_init(void);
esp_err_t mpu6050_read(mpu6050_sample_t *sample);
