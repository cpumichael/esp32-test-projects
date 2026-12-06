#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

// Home Assistant over its REST API. Entities come from ha_entities.json at the repo root
// (embedded at build time); CONFIG_HA_URL and CONFIG_HA_TOKEN come from secrets.defaults.

typedef enum {
    HA_SENSOR,          // read-only value
    HA_BINARY_SENSOR,   // read-only on/off
    HA_SWITCH,          // on/off (switch, input_boolean, fan, ...)
    HA_LIGHT,           // on/off, value = brightness
    HA_NUMBER,          // value (number, input_number)
    HA_COVER,           // open/closed, value = position
    HA_CLIMATE,         // on/off, value = target temperature
} ha_type_t;

typedef struct {
    // From ha_entities.json
    char id[64];             // entity_id, e.g. "light.kitchen"
    char name[32];           // label (defaults to the entity_id)
    ha_type_t type;
    char get[48];            // "state" or "attributes.<name>"
    char unit[12];
    char set_service[48];    // "<domain>.<service>" for ha_set_value, "" if not settable
    char set_field[32];      // service data field that takes the value
    // Cached state, updated by polling and after each set
    bool valid;              // at least one successful read
    bool on;                 // state is on/open/heat/...
    bool has_value;          // the `get` field parsed as a number
    float value;
    char text[24];           // the `get` field as text, for display
    int64_t updated_us;      // esp_timer time of the last successful read
} ha_entity_t;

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

// Whether ha_set_on/ha_toggle apply to this type, and whether ha_set_value does.
bool ha_type_switchable(ha_type_t type);
bool ha_entity_settable(const ha_entity_t *e);

const char *ha_type_name(ha_type_t type);
