#pragma once
#include "packet.h"
#include "room_sensors.h"

void thingspeak_upload(const room_t *room, const tunebot_packet_t *tuning); // tuning may be NULL
void discord_post(const char *message);
