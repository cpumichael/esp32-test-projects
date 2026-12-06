#pragma once

// Pure Home Assistant logic: entity-list parsing, state parsing and request building.
// No ESP-IDF dependencies (only cJSON and libc), so tools/test_ha.sh can test it on the host.

#include <stdbool.h>
#include <stddef.h>
#include "ha_types.h"

#define HA_MAX_ENTITIES 24

// Warnings (skipped entries, ...) go here; NULL drops them.
typedef void (*ha_core_log_fn)(const char *msg);
void ha_core_set_log(ha_core_log_fn fn);

// Parse {"entities":[...]} into out (configuration fields only; cached state cleared,
// text "--"). Returns the number of entities, or -1 if the JSON is invalid.
int ha_core_parse_entities(const char *json, ha_entity_t *out, int max);

// Parse a GET /api/states/<id> body for entity cfg. Returns false if it isn't valid JSON.
bool ha_core_parse_state(const ha_entity_t *cfg, const char *body, ha_reading_t *out);

// Service call for turning cfg on/off (open/close for covers): path "/api/services/<d>/<s>"
// and JSON body. Returns false if the type can't be switched or a buffer is too small.
bool ha_core_toggle_request(const ha_entity_t *cfg, bool on, char *path, size_t path_size,
                            char *body, size_t body_size);

// Service call that sets value in cfg's set field. Returns false if cfg isn't settable.
bool ha_core_value_request(const ha_entity_t *cfg, float value, char *path, size_t path_size,
                           char *body, size_t body_size);
