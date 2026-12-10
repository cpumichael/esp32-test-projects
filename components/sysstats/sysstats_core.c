#include "sysstats_core.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>

uint16_t sysstats_permille(uint32_t part, uint32_t whole)
{
    if (whole == 0) return SYSSTATS_UNKNOWN;
    // 64-bit so part * 1000 can't overflow. A running task's time is credited when it is
    // switched out, so part can exceed whole by up to one switch interval: clamp.
    const uint64_t v = ((uint64_t)part * 1000u + whole / 2) / whole;
    return v > 1000 ? 1000 : (uint16_t)v;
}

static const sysstats_task_t *find_task(const sysstats_snapshot_t *s, uint32_t number, uint16_t hint)
{
    // uxTaskGetSystemState walks the same lists each time, so the index usually matches.
    if (hint < s->task_count && s->tasks[hint].number == number) return &s->tasks[hint];
    for (uint16_t i = 0; i < s->task_count; i++) {
        if (s->tasks[i].number == number) return &s->tasks[i];
    }
    return NULL;
}

void sysstats_compute(const sysstats_snapshot_t *prev, sysstats_snapshot_t *cur)
{
    cur->valid = false;
    cur->interval_us = 0;
    cur->total_cpu_x10 = SYSSTATS_UNKNOWN;
    for (int c = 0; c < SYSSTATS_MAX_CORES; c++) cur->core_cpu_x10[c] = SYSSTATS_UNKNOWN;
    if (cur->task_count > SYSSTATS_MAX_TASKS) cur->task_count = SYSSTATS_MAX_TASKS;
    if (cur->ncores > SYSSTATS_MAX_CORES) cur->ncores = SYSSTATS_MAX_CORES;
    for (uint16_t i = 0; i < cur->task_count; i++) cur->tasks[i].cpu_x10 = SYSSTATS_UNKNOWN;

    if (!cur->complete || !prev || !prev->complete) return;
    const uint32_t elapsed = sysstats_delta(cur->time, prev->time);
    if (elapsed == 0) return;
    cur->valid = true;
    cur->interval_us = elapsed;

    uint32_t idle[SYSSTATS_MAX_CORES] = { 0 };
    bool idle_seen[SYSSTATS_MAX_CORES] = { false };
    for (uint16_t i = 0; i < cur->task_count; i++) {
        sysstats_task_t *t = &cur->tasks[i];
        const sysstats_task_t *p = find_task(prev, t->number, i);
        // A task missing from the previous sample was created since then, and its counter
        // started at 0, so all of it falls in this interval.
        const uint32_t d = p ? sysstats_delta(t->runtime, p->runtime) : t->runtime;
        t->cpu_x10 = sysstats_permille(d, elapsed);
        if (t->idle_core >= 0 && t->idle_core < cur->ncores) {
            idle[t->idle_core] = d;
            idle_seen[t->idle_core] = true;
        }
    }

    uint32_t sum = 0;
    uint8_t known = 0;
    for (uint8_t c = 0; c < cur->ncores; c++) {
        if (!idle_seen[c]) continue;
        cur->core_cpu_x10[c] = 1000 - sysstats_permille(idle[c], elapsed);
        sum += cur->core_cpu_x10[c];
        known++;
    }
    if (known && known == cur->ncores) cur->total_cpu_x10 = (sum + known / 2) / known;
}

typedef struct {
    char *buf;
    size_t size;
    size_t len;
} out_t;

static void put(out_t *o, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    const bool room = o->buf && o->len < o->size;
    const int n = vsnprintf(room ? o->buf + o->len : NULL, room ? o->size - o->len : 0, fmt, ap);
    va_end(ap);
    if (n > 0) o->len += (size_t)n;
}

static void put_pct(out_t *o, uint16_t x10)
{
    if (x10 == SYSSTATS_UNKNOWN) put(o, "null");
    else put(o, "%u.%u", x10 / 10u, x10 % 10u);
}

static void put_name(out_t *o, const char *name)
{
    put(o, "\"");
    for (size_t i = 0; i < SYSSTATS_NAME_LEN && name[i]; i++) {
        const unsigned char ch = (unsigned char)name[i];
        if (ch == '"' || ch == '\\') put(o, "\\%c", ch);
        else if (ch < 0x20 || ch > 0x7E) put(o, "\\u%04x", ch);
        else put(o, "%c", ch);
    }
    put(o, "\"");
}

size_t sysstats_format_json(const sysstats_snapshot_t *s, char *buf, size_t size)
{
    out_t o = { buf, size, 0 };
    if (buf && size) buf[0] = '\0';
    put(&o, "{\"sample\":%" PRIu32 ",\"valid\":%s,\"interval_ms\":%" PRIu32 ",\"uptime_s\":%" PRIu64
            ",\"cpu_mhz\":%u,\"cpu\":{\"total\":",
        s->sample, s->valid ? "true" : "false", s->interval_us / 1000u, s->uptime_us / 1000000u,
        (unsigned)s->cpu_mhz);
    put_pct(&o, s->total_cpu_x10);
    put(&o, ",\"cores\":[");
    for (uint8_t c = 0; c < s->ncores && c < SYSSTATS_MAX_CORES; c++) {
        if (c) put(&o, ",");
        put_pct(&o, s->core_cpu_x10[c]);
    }
    put(&o, "]},\"heap\":{\"free\":%" PRIu32 ",\"min_free\":%" PRIu32 "},\"tasks_complete\":%s,\"tasks\":[",
        s->heap_free, s->heap_min_free, s->complete ? "true" : "false");
    for (uint16_t i = 0; i < s->task_count && i < SYSSTATS_MAX_TASKS; i++) {
        const sysstats_task_t *t = &s->tasks[i];
        put(&o, i ? ",{\"name\":" : "{\"name\":");
        put_name(&o, t->name);
        put(&o, ",\"cpu\":");
        put_pct(&o, t->cpu_x10);
        if (t->core == SYSSTATS_NO_AFFINITY) put(&o, ",\"core\":null");
        else put(&o, ",\"core\":%d", t->core);
        put(&o, ",\"priority\":%u,\"stack_hwm\":%" PRIu32 "}", (unsigned)t->priority, t->stack_hwm);
    }
    put(&o, "]}");
    return o.len;
}
