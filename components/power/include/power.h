#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "esp_err.h"

// Application power states on top of ESP-IDF power management (esp_pm):
// - POWER_INTERACTIVE: ESP_PM_CPU_FREQ_MAX and ESP_PM_NO_LIGHT_SLEEP held (CPU at its maximum,
//   no light sleep). Entered on user activity; a one-shot timer moves to idle after the
//   inactivity timeout.
// - POWER_IDLE: both locks released. The CPU scales between CONFIG_POWER_IDLE_MIN_MHZ and the
//   maximum, and FreeRTOS tickless idle enters automatic light sleep whenever nothing runs.
// Only power_activity() (call it for user input) resets the timeout; background work doesn't.
// State changes are serialized and call the state callback (e.g. to switch Wi-Fi power save).
// Without CONFIG_PM_ENABLE (or with auto mode off) the state stays INTERACTIVE.
typedef enum { POWER_INTERACTIVE, POWER_IDLE } power_state_t;

// Called on every state change, in the task that caused it (the caller of power_activity or
// power_idle_now, or the esp_timer task for the timeout), with the state lock held:
// keep it short and don't call power_* functions from it.
typedef void (*power_state_cb_t)(power_state_t state, void *arg);

// Configure esp_pm, create the locks and the timer, and start INTERACTIVE. auto_on false is the
// A/B baseline: fixed maximum CPU frequency, no light sleep (and the callback sees INTERACTIVE).
esp_err_t power_init(bool auto_on, int timeout_s, power_state_cb_t cb, void *arg);

// User interaction: restart the inactivity timeout and leave IDLE. Cheap while INTERACTIVE
// (a timestamp store), so it can be called for every touch sample.
void power_activity(void);
// Enter IDLE now (e.g. the user turned the screen off). The next power_activity leaves it.
void power_idle_now(void);

power_state_t power_state(void);
static inline bool power_is_idle(void) { return power_state() == POWER_IDLE; }

esp_err_t power_set_auto(bool on);   // off: INTERACTIVE, fixed max frequency, no light sleep
bool power_auto(void);
void power_set_timeout_s(int seconds);
int power_timeout_s(void);
// Cap the maximum CPU frequency (e.g. 80 while the screen is off); 0 removes the cap.
esp_err_t power_set_cpu_cap(int mhz);

typedef struct {
    power_state_t state;
    bool auto_on;
    bool supported;               // CONFIG_PM_ENABLE
    bool light_sleep;             // automatic light sleep configured (auto on, tickless idle)
    int timeout_s;
    int cpu_cap_mhz;
    int max_mhz, min_mhz;         // current esp_pm configuration
    int cpu_mhz;                  // CPU frequency at the time of the call (the caller is running)
    bool locks_held;              // this component's CPU_FREQ_MAX + NO_LIGHT_SLEEP locks
    int64_t since_activity_us;    // time since the last power_activity()
    int64_t in_state_us;          // time in the current state
    uint32_t idle_entries;        // INTERACTIVE -> IDLE transitions
    // Automatic light sleep (CONFIG_PM_LIGHT_SLEEP_CALLBACKS): sleeps, total time asleep, and
    // the same during the current IDLE period (residency = asleep / in_state).
    uint32_t sleeps;
    int64_t slept_us;
    uint32_t sleeps_this_idle;
    int64_t slept_this_idle_us;
    int64_t longest_sleep_us;
    uint64_t uptime_us;
} power_info_t;

void power_get_info(power_info_t *out);
// The info as one JSON object (no trailing newline). Returns the length, or the size needed.
int power_info_json(char *buf, size_t size);
// esp_pm_dump_locks: every PM lock with its count (and, with CONFIG_PM_PROFILING, time held,
// time per CPU mode and light-sleep counts and rejections).
esp_err_t power_dump_locks(FILE *out);
