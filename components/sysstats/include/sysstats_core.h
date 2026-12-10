#pragma once
// System statistics core: utilization from two consecutive samples, and the JSON for /api/stats.
// No ESP-IDF or FreeRTOS headers, so tools/test_sysstats.sh can test it on the host.
//
// Utilization is in tenths of a percent (0..1000), computed with integer math only.
// Run-time counters and the sample timestamp are 32-bit microsecond counters that wrap
// (FreeRTOS run-time stats on esp_timer): deltas use modular subtraction, which is exact
// as long as samples are less than 2^32 us (~71.6 min) apart.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SYSSTATS_MAX_TASKS 32
#define SYSSTATS_MAX_CORES 2
#define SYSSTATS_NAME_LEN 16
#define SYSSTATS_UNKNOWN 0xFFFF   // utilization not available (initial sample, missing idle task)
#define SYSSTATS_NO_AFFINITY (-1)

typedef struct {
    char name[SYSSTATS_NAME_LEN];
    uint32_t number;      // FreeRTOS xTaskNumber: unique per task, never reused
    uint32_t runtime;     // ulRunTimeCounter (us, wraps at 2^32)
    uint32_t stack_hwm;   // least free stack since the task started, bytes
    uint16_t cpu_x10;     // share of one core over the interval, 0.1 % units, or SYSSTATS_UNKNOWN
    uint8_t priority;
    int8_t core;          // pinned core, or SYSSTATS_NO_AFFINITY
    int8_t idle_core;     // core whose idle task this is, or -1
} sysstats_task_t;

typedef struct {
    uint32_t sample;          // number of samples taken; 0 = none yet
    uint32_t time;            // run-time counter when the task list was read (us, wraps)
    uint32_t interval_us;     // time since the previous sample; 0 when !valid
    bool complete;            // tasks[] holds every task in the system
    bool valid;               // utilization fields are set
    uint8_t ncores;
    uint16_t task_count;
    uint16_t core_cpu_x10[SYSSTATS_MAX_CORES];
    uint16_t total_cpu_x10;
    uint16_t cpu_mhz;
    uint32_t heap_free;
    uint32_t heap_min_free;
    uint64_t uptime_us;
    sysstats_task_t tasks[SYSSTATS_MAX_TASKS];
} sysstats_snapshot_t;

// now - before on a wrapping 32-bit counter.
static inline uint32_t sysstats_delta(uint32_t now, uint32_t before) { return now - before; }

// part / whole in tenths of a percent, rounded, clamped to 1000; SYSSTATS_UNKNOWN if whole is 0.
uint16_t sysstats_permille(uint32_t part, uint32_t whole);

// Fills cur's utilization fields from its raw counters (time, tasks[].number/runtime/idle_core,
// ncores, task_count, complete) and the previous sample. prev may be NULL. Without a complete
// previous sample (the first one, or after an overflow) or with no time elapsed, cur->valid is
// false and every utilization is SYSSTATS_UNKNOWN.
void sysstats_compute(const sysstats_snapshot_t *prev, sysstats_snapshot_t *cur);

// Writes the snapshot as JSON, snprintf-style: returns the full length (without the NUL) even
// when buf is NULL or too small, so a caller can size the buffer with a first call.
size_t sysstats_format_json(const sysstats_snapshot_t *s, char *buf, size_t size);
