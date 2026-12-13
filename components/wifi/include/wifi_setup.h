#pragma once
#include "wifi.h"
#include "wifi_setup_types.h"

// Available with CONFIG_WIFI_RUNTIME_SETUP. Only the physical UI may read
// this snapshot. Never log or serialize it (it includes the temporary PSK).
typedef struct {
    wifi_phase_t phase;
    bool configured;
    char ssid[33], ip[WIFI_IP_STR_SIZE];
    int rssi;
    char hotspot[33], key[17], url[32];
    const char *message; // static, non-sensitive
} wifi_setup_info_t;

void wifi_setup_get(wifi_setup_info_t *out);
// Called after local confirmation for WIFI_FORGET. Returns immediately.
esp_err_t wifi_request(wifi_action_t action);
// Install before wifi_start. Serialized on the manager task. On false,
// quiesce network services before the hotspot may start.
void wifi_set_services(esp_err_t (*services)(bool online));
