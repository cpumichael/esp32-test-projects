#pragma once

#include <stdbool.h>

// Start Wi-Fi in station mode using CONFIG_WIFI_SSID / CONFIG_WIFI_PASSWORD.
// Returns immediately; connection, reconnects and mDNS (<hostname>.local)
// happen in the background. Does nothing (logs a warning) if no SSID is set.
void wifi_start(void);

// True while the board has an IP address.
bool wifi_is_connected(void);
