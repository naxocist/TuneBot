// packet.h - one ESP-NOW packet per reading (Build Guide, "Message from node to gateway").
// Shared by both apps; the sensor node and gateway must agree on this layout.
#pragma once
#include <stdint.h>

typedef struct __attribute__((packed)) {
    uint8_t  node_id;       /* 1 for the first guitar node */
    uint32_t seq;           /* +1 per packet: gaps = lost packets */
    uint8_t  string_index;  /* 0 = low E ... 5 = high E */
    uint8_t  state;         /* 0 no signal, 1 flat, 2 sharp, 3 in tune */
    float    hz;
    float    cents;
    uint8_t  moving;        /* 1 if the MPU6050 sees the guitar moving */
} tunebot_packet_t;

_Static_assert(sizeof(tunebot_packet_t) == 16, "packet must stay 16 bytes");

// Gateway -> node reply: "packet seq from node_id arrived". Retries reuse the same seq.
typedef struct __attribute__((packed)) {
    uint8_t  node_id;
    uint32_t seq;
} tunebot_ack_t;

_Static_assert(sizeof(tunebot_ack_t) != sizeof(tunebot_packet_t), "lengths tell the two messages apart");

enum { ST_NO_SIGNAL = 0, ST_FLAT = 1, ST_SHARP = 2, ST_IN_TUNE = 3 };
