#pragma once
#include "packet.h"

#define ESPNOW_CHANNEL 6 // must match the channel the gateway prints: "Wi-Fi up, ..., channel X"
#define NODE_ID 1

void espnow_link_init(void);
void espnow_link_send(tunebot_packet_t *packet);
