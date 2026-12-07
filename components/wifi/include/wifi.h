#pragma once

#include <stdbool.h>
#include "esp_err.h"

#define WIFI_IP_STR_SIZE 16

// Start Wi-Fi in station mode using CONFIG_WIFI_SSID / CONFIG_WIFI_PASSWORD.
// Call from app startup. Connection and retries run in the background.
// ESP_ERR_NOT_FOUND means no SSID is configured.
esp_err_t wifi_start(void);

// True while the board has an IP address.
bool wifi_is_connected(void);

// Copy the board's IPv4 address as text. Returns false and writes "" when offline.
bool wifi_ip_copy(char out[WIFI_IP_STR_SIZE]);
