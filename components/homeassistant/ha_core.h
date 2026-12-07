#pragma once

// Pure Home Assistant logic: entity-list parsing, state parsing and the WebSocket API
// messages. No ESP-IDF dependencies (only cJSON and libc), so tools/test_ha.sh can test it
// on the host.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ha_types.h"

#define HA_MAX_ENTITIES 24

// Warnings (skipped entries, ...) go here; NULL drops them.
typedef void (*ha_core_log_fn)(const char *msg);
void ha_core_set_log(ha_core_log_fn fn);

// Parse {"entities":[...]} into out (configuration fields only; cached state cleared,
// text "--"). Returns the number of entities, or -1 if the JSON is invalid.
int ha_core_parse_entities(const char *json, ha_entity_t *out, int max);

// The parts of an entity's state that its reading is derived from: the state string and
// the entity's `get` field. subscribe_entities sends diffs, so these are kept per entity.
typedef enum { HA_FIELD_NONE, HA_FIELD_NUMBER, HA_FIELD_STRING } ha_field_kind_t;
typedef struct {
    bool has_state;          // false until the first state arrives (or after removal)
    char state[32];
    ha_field_kind_t kind;    // the `get` attribute (unused when get is "state")
    double num;
    char str[32];
    // Light attributes, tracked for entities with controls (has_* false = absent)
    bool has_brightness, has_kelvin, has_min_k, has_max_k, has_hs, has_xy;
    int brightness;          // 0-255
    int kelvin, min_k, max_k;
    float hue, sat;
    float x, y;              // CIE xy (xy_color)
    char color_mode[16];
} ha_raw_t;

// Derive on/value/text from raw. Text is "--" without a state.
void ha_core_reading(const ha_entity_t *cfg, const ha_raw_t *raw, ha_reading_t *out);

// Derive the light details from raw (entities with controls).
void ha_core_light(const ha_entity_t *cfg, const ha_raw_t *raw, ha_light_t *out);

// Parse a full state object ({"state":..., "attributes":{...}}, as GET /api/states/<id>
// returns it). Returns false if it isn't valid JSON.
bool ha_core_parse_state(const ha_entity_t *cfg, const char *body, ha_reading_t *out);

// ---- WebSocket API (/api/websocket)

// CONFIG_HA_URL ("http(s)://host:port", optional trailing '/') -> "ws(s)://host:port/api/websocket".
// Returns false for another scheme or if out is too small.
bool ha_core_ws_url(const char *base, char *out, size_t size);

// Outgoing messages. Each returns a malloc'd, NUL-terminated JSON string (free() it), or
// NULL if the request is not possible (type can't be switched, entity not settable, ...).
char *ha_core_auth_msg(const char *token);
char *ha_core_subscribe_msg(int id, const ha_entity_t *entities, int n);   // subscribe_entities
char *ha_core_toggle_msg(int id, const ha_entity_t *cfg, bool on);         // turn_on/off, open/close_cover
char *ha_core_flip_msg(int id, const ha_entity_t *cfg);                   // <domain>.toggle (HA decides)
char *ha_core_value_msg(int id, const ha_entity_t *cfg, float value);      // set_service with set_field
char *ha_core_light_msg(int id, const ha_entity_t *cfg, const ha_light_cmd_t *cmd);   // light.turn_on

typedef enum {
    HA_WS_INVALID,           // not JSON / no type
    HA_WS_OTHER,
    HA_WS_AUTH_REQUIRED,
    HA_WS_AUTH_OK,
    HA_WS_AUTH_INVALID,
    HA_WS_RESULT,
    HA_WS_EVENT,
} ha_ws_kind_t;

typedef struct {
    ha_ws_kind_t kind;
    int id;                  // result/event id (0 if absent)
    bool success;            // result
    char error[96];          // result error message, or auth_invalid message
    uint32_t changed;        // event: bit i set for each entity i the event touched
} ha_ws_msg_t;

// Classify one incoming message. For a subscribe_entities event ("a" full states, "c"
// diffs with "+"/"-", "r" removals) it also updates raw[] for the entities in cfg[0..n)
// that it names, and sets their bits in msg->changed. n must be at most 32.
void ha_core_ws_message(const char *json, const ha_entity_t *cfg, int n, ha_raw_t *raw, ha_ws_msg_t *msg);
