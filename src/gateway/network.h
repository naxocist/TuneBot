#pragma once
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_now.h"
#include "packet.h"

typedef struct
{
    uint8_t mac[ESP_NOW_ETH_ALEN];
    tunebot_packet_t packet;
} node_message_t;

// Joins Wi-Fi, starts internet time, and puts every ESP-NOW packet from a node into packet_queue as a node_message_t.
void network_start(QueueHandle_t packet_queue);
void network_wait_until_online(void);
bool network_is_online(void);
bool network_clock_is_set(void);
void network_send_ack(const uint8_t *mac, uint8_t node_id, uint32_t seq);
