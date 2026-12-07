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

// Light controls an entity opts into with "controls" in ha_entities.json (lights only).
enum {
    HA_CTL_BRIGHTNESS = 1 << 0,   // "brightness": 1-100 %
    HA_CTL_COLOR_TEMP = 1 << 1,   // "color_temp": white temperature in Kelvin
    HA_CTL_COLOR      = 1 << 2,   // "color": hue/saturation
};

typedef enum { HA_LIGHT_MODE_NONE, HA_LIGHT_MODE_TEMP, HA_LIGHT_MODE_COLOR } ha_light_mode_t;

// A light's details, for entities with controls. Kelvin range falls back to 2000-6500
// when HA doesn't report it.
typedef struct {
    bool has_brightness;     // absent while off
    int brightness_pct;      // 1-100
    bool has_kelvin;         // reported, or estimated from xy_color in color mode
    bool kelvin_estimated;   // kelvin is the nearest white to the current color
    int kelvin;
    int min_kelvin, max_kelvin;
    bool has_hs;
    float hue;               // 0-360
    float sat;               // 0-100
    ha_light_mode_t mode;    // from color_mode: color_temp -> TEMP; hs/xy/rgb* -> COLOR
} ha_light_t;

// A light change for ha_light_set; only the fields in `set` are sent (light.turn_on).
enum { HA_LIGHT_SET_BRIGHTNESS = 1 << 0, HA_LIGHT_SET_KELVIN = 1 << 1, HA_LIGHT_SET_HS = 1 << 2 };
typedef struct {
    uint8_t set;
    int brightness_pct;
    int kelvin;
    float hue, sat;
} ha_light_cmd_t;

typedef struct {
    // From ha_entities.json
    char id[64];             // entity_id, e.g. "light.kitchen"
    char name[32];           // label (defaults to the entity_id)
    ha_type_t type;
    char get[48];            // "state" or "attributes.<name>"
    char unit[12];
    char set_service[48];    // "<domain>.<service>" for ha_set_value, "" if not settable
    char set_field[32];      // service data field that takes the value
    uint8_t controls;        // HA_CTL_* bits ("controls"), 0 = none
    // Cached state, updated from the WebSocket subscription
    bool valid;              // at least one successful read
    bool on;                 // state is on/open/heat/...
    bool has_value;          // the `get` field parsed as a number
    float value;
    char text[24];           // the `get` field as text, for display
    int64_t updated_us;      // esp_timer time of the last successful read
    bool pending;            // ha_toggle sent; `on` shows the expected state until HA confirms
    ha_light_t light;        // entities with controls
} ha_entity_t;

// One reading of an entity's state (on/off, number, display text).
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
