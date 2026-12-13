#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "ha_types.h"

// Home Assistant over its WebSocket API (/api/websocket). Entities come from ha_entities.json at the repo root
// (embedded at build time); CONFIG_HA_URL and CONFIG_HA_TOKEN come from secrets.defaults.

// Parse the embedded entity list. Safe to call without Wi-Fi or a token.
esp_err_t ha_init(void);

// True when CONFIG_HA_URL and CONFIG_HA_TOKEN are both set.
bool ha_configured(void);

int ha_entity_count(void);

// Copy entity i (configuration and cached state). Returns false if i is out of range.
bool ha_entity_get(int i, ha_entity_t *out);

// Bumped whenever a cached state changes, so a UI knows to redraw.
uint32_t ha_generation(void);
// Call cb whenever the generation bumps (state change, pending change, connect/disconnect),
// so a UI can sleep until something changes. cb runs in the HA tasks under an internal lock:
// it must be quick and must not block or call back into this component. Set before ha_start.
void ha_set_change_callback(void (*cb)(void *arg), void *arg);

// Once Wi-Fi is up, connect, authenticate and subscribe to every entity; states then
// update as Home Assistant pushes them. Reconnects on its own. A failed startup can be retried.
esp_err_t ha_start(void);

// True while connected, authenticated and subscribed. Changes bump ha_generation().
bool ha_connected(void);

// Turn on/off (switch, light, climate, fan, ...) or open/close (cover). Blocks until Home
// Assistant answers (up to 5 s); the new state arrives through the subscription.
// ESP_ERR_INVALID_STATE when not connected.
esp_err_t ha_set_on(int i, bool on);

// Toggle without blocking: the cached entity flips at once and is marked `pending`, and a
// worker task sends <domain>.toggle (so HA decides from its own state). `pending` clears
// when HA reports the expected state, or after 8 s / on failure, showing HA's real state.
// Repeated taps queue repeated toggles. ESP_ERR_INVALID_STATE when not connected.
esp_err_t ha_toggle(int i);

// Change a light (entities with "controls"): brightness, white temperature or color via
// light.turn_on. Non-blocking and coalesced: calls made while one is queued merge into it
// (newest values win; kelvin and hue/sat replace each other), so a slider can call this on
// every move. ESP_ERR_INVALID_STATE when not connected.
esp_err_t ha_light_set(int i, const ha_light_cmd_t *cmd);

// True while a light command for entity i is queued or in flight.
bool ha_light_busy(int i);

typedef struct {
    bool busy;
    uint8_t failed;  // HA_LIGHT_SET_* fields whose most recent service call failed
} ha_light_status_t;

// Read the command status for a light. Status changes bump ha_generation().
ha_light_status_t ha_light_status(int i);

// Call the entity's set service with value in its set field (brightness_pct, value,
// temperature, position, ...). Blocking.
esp_err_t ha_set_value(int i, float value);

// Alternative to ha_start for apps with a serialized network lifecycle.
// Call after ha_init from the network owner, never from an event callback.
esp_err_t ha_network_set(bool online);
