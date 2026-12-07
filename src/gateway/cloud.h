#pragma once
#include <stdbool.h>
#include "backlog.h"

bool thingspeak_bulk_upload(const reading_t *readings, int count); // true only when ThingSpeak confirmed all of them
void discord_post(const char *message);
