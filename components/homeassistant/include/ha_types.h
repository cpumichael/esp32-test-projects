#pragma once

#include <stdbool.h>
#include <stdint.h>

// Home Assistant entity types and records, shared by the firmware (homeassistant.c) and
// the host tests (ha_core.c has no ESP-IDF dependencies).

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

// One reading of an entity's state, as parsed from GET /api/states/<id>.
typedef struct {
    bool on;
    bool has_value;
    float value;
    char text[24];
} ha_reading_t;

// Whether ha_set_on/ha_toggle apply to this type (switch, light, cover, climate), and
// whether the entity has a set service for ha_set_value.
bool ha_type_switchable(ha_type_t type);
bool ha_entity_settable(const ha_entity_t *e);
const char *ha_type_name(ha_type_t type);
