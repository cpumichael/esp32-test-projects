#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "ha_types.h"

// Home Assistant over its REST API. Entities come from ha_entities.json at the repo root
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

// Start a task that refreshes every entity every CONFIG_HA_POLL_MS once Wi-Fi is up.
void ha_start_polling(void);

// Read one entity now (blocking HTTP GET) and update its cache.
esp_err_t ha_refresh(int i);

// Turn on/off (switch, light, climate, fan, ...) or open/close (cover). Blocking.
esp_err_t ha_set_on(int i, bool on);

// Toggle based on the cached state. Blocking.
esp_err_t ha_toggle(int i);

// Call the entity's set service with value in its set field (brightness_pct, value,
// temperature, position, ...). Blocking.
esp_err_t ha_set_value(int i, float value);
