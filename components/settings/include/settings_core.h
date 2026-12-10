#pragma once
// Settings core: value validation and write debouncing. No ESP-IDF headers, so
// tools/test_settings.sh can test it on the host. Times are microseconds.

#include <stdbool.h>
#include <stdint.h>

// One persisted integer setting. key is the NVS key (at most 15 characters).
typedef struct {
    const char *key;
    int32_t min;
    int32_t max;
    int32_t def;
} settings_def_t;

static inline bool settings_in_range(const settings_def_t *d, int32_t v) { return v >= d->min && v <= d->max; }

// The value to use at startup: the stored one if it was found and is in range, else the default.
int32_t settings_restore(const settings_def_t *d, bool found, int32_t stored);

// Debounce state for one setting.
typedef struct {
    int32_t persisted;      // what flash holds, when persisted_known
    bool persisted_known;   // false after a read error or an invalid stored value
    bool pending;
    int32_t pending_value;
    int64_t due_us;
} settings_debounce_t;

// persisted_known: flash is known to hold `persisted` (or nothing, with persisted = the default,
// which restores to the same value).
void settings_debounce_init(settings_debounce_t *d, int32_t persisted, bool persisted_known);

// A new value: (re)starts the delay, so a run of changes produces one write delay_us after the last.
void settings_debounce_note(settings_debounce_t *d, int32_t value, int64_t now_us, int64_t delay_us);

// True when a write is due now, with the value in *value. Clears the pending change either way;
// a value that equals what flash already holds is dropped without a write.
bool settings_debounce_take(settings_debounce_t *d, int64_t now_us, int32_t *value);

// Record the outcome of a write. On failure flash is no longer known to hold the old value, so the
// next change is written even if it equals it. There is no automatic retry.
void settings_debounce_done(settings_debounce_t *d, int32_t value, bool ok);

// Microseconds until the pending write is due (0 if overdue), or -1 when nothing is pending.
int64_t settings_debounce_wait_us(const settings_debounce_t *d, int64_t now_us);
