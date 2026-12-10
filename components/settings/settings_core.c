#include "settings_core.h"

int32_t settings_restore(const settings_def_t *d, bool found, int32_t stored)
{
    return found && settings_in_range(d, stored) ? stored : d->def;
}

void settings_debounce_init(settings_debounce_t *d, int32_t persisted, bool persisted_known)
{
    *d = (settings_debounce_t){ .persisted = persisted, .persisted_known = persisted_known };
}

void settings_debounce_note(settings_debounce_t *d, int32_t value, int64_t now_us, int64_t delay_us)
{
    d->pending = true;
    d->pending_value = value;
    d->due_us = now_us + delay_us;
}

bool settings_debounce_take(settings_debounce_t *d, int64_t now_us, int32_t *value)
{
    if (!d->pending || now_us < d->due_us) return false;
    d->pending = false;
    if (d->persisted_known && d->pending_value == d->persisted) return false;
    *value = d->pending_value;
    return true;
}

void settings_debounce_done(settings_debounce_t *d, int32_t value, bool ok)
{
    d->persisted = value;
    d->persisted_known = ok;
}

int64_t settings_debounce_wait_us(const settings_debounce_t *d, int64_t now_us)
{
    if (!d->pending) return -1;
    return d->due_us > now_us ? d->due_us - now_us : 0;
}
