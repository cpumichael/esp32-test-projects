#pragma once

#include <stdbool.h>
#include "esp_err.h"

#define WIFI_IP_STR_SIZE 16

// Start the station or runtime setup manager according to WIFI_RUNTIME_SETUP.
// Call from app startup. Connection and retries run in the background.
// Only the static station build returns ESP_ERR_NOT_FOUND for a missing SSID.
esp_err_t wifi_start(void);

// True while the board has an IP address.
bool wifi_is_connected(void);

// Copy the board's IPv4 address as text. Returns false and writes "" when offline.
bool wifi_ip_copy(char out[WIFI_IP_STR_SIZE]);

// Modem power save: true = WIFI_PS_MIN_MODEM (the radio sleeps between DTIM beacons, which
// automatic light sleep needs), false = WIFI_PS_NONE (radio always on, lowest latency).
// Needs wifi_start first. It stays in effect across reconnects.
esp_err_t wifi_set_power_save(bool on);

// Register once before wifi_start. Called after IPv4 or connection changes,
// outside the station lock. Must not block.
void wifi_set_change_callback(void (*callback)(void));

// After successful wifi_start(), block until IPv4 is available.
void wifi_wait_connected(void);
