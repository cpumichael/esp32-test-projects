#pragma once
// Persistent integer settings in NVS (namespace "settings"), with debounced writes.
//
// The app passes a table of settings_def_t and refers to each setting by its index:
//     enum { SET_BRIGHTNESS };
//     static const settings_def_t DEFS[] = { [SET_BRIGHTNESS] = { "brightness", 1, 100, 100 } };
//     settings_init(DEFS, 1);
//
// settings_set() only updates RAM and wakes a low-priority worker task. The worker writes a value to
// flash SETTINGS_DEBOUNCE_MS after its last change, and only if it differs from what flash holds,
// so callers can use it from rendering and touch code. If NVS is unavailable, settings keep
// working in RAM for the session.

#include <stddef.h>
#include "esp_err.h"
#include "settings_core.h"

#define SETTINGS_DEBOUNCE_MS 2000
#define SETTINGS_MAX 8

// Initializes NVS (nvs_flash_init, which is a no-op if another component already did it; it never
// erases) and loads every setting, falling back to the default for missing or out-of-range values.
// The table must stay valid (static). Returns the storage error, if any; settings work regardless.
esp_err_t settings_init(const settings_def_t *defs, size_t count);

// Current value (0 for an unknown id or before settings_init).
int32_t settings_get(size_t id);

// Sets a value and schedules a debounced write. ESP_ERR_INVALID_ARG if id or value is out of range.
esp_err_t settings_set(size_t id, int32_t value);
