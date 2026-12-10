#pragma once
// Lightweight CPU/heap/task statistics, sampled once per second by a FreeRTOS software timer.
// Needs CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS (esp_timer clock, 32-bit counter) and
// CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID in the app's sdkconfig.defaults.

#include "esp_err.h"
#include "sysstats_core.h"

#define SYSSTATS_PERIOD_MS 1000

// Takes the first (baseline) sample and starts the periodic timer. Safe to call once.
esp_err_t sysstats_start(void);

// Copies the latest snapshot. Never waits for a sample and doesn't affect the interval.
void sysstats_get(sysstats_snapshot_t *out);
