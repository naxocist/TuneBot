#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "packet.h"
#include "room_sensors.h"

#define BACKLOG_SIZE 200 // 200 readings x 20 s = about 66 minutes without internet

typedef struct
{
    int64_t taken_us; // esp_timer time when the reading was taken, turned into a clock time at upload
    room_t room;
    bool node_heard;  // at least one packet from a node arrived in this period
    bool moved;       // a node reported the guitar moving at any time in this period
    bool has_tuning;
    tunebot_packet_t tuning;
} reading_t;

// Store-and-forward buffer, oldest first. Used by the upload task only.
bool backlog_push(const reading_t *reading); // false if full and the oldest reading was overwritten
int backlog_peek(reading_t *out, int max);   // copies up to max oldest readings, does not remove them
void backlog_remove(int count);              // call only after the cloud confirmed those readings
int backlog_count(void);
