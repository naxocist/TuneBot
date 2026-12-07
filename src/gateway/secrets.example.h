// Copy this file to secrets.h and fill in all values (gitignored)
#pragma once

#define WIFI_SSID "your-2.4GHz-hotspot"
#define WIFI_PASS "your-hotspot-password"

#define THINGSPEAK_WRITE_KEY "XXXXXXXXXXXXXXXX"
#define THINGSPEAK_CHANNEL_ID "1234567" // shown at the top of the channel page, needed for bulk upload
#define DISCORD_WEBHOOK_URL "https://discord.com/api/webhooks/..."

// Required in the X-OTA-Token header to upload new firmware (any long random string)
#define OTA_TOKEN            "change-me-to-a-long-random-string"
