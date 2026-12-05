#pragma once

// Accepts a new firmware image at POST http://<gateway-ip>/update (header X-OTA-Token),
// writes it to the spare app partition, and reboots into it.
void ota_server_start(void);
const char *firmware_version(void);
