#pragma once
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

// Joins Wi-Fi and puts every ESP-NOW packet from the node into packet_queue.
void network_start(QueueHandle_t packet_queue);
void network_wait_until_online(void);
