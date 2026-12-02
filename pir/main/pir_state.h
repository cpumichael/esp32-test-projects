#pragma once

#include <stdbool.h>
#include <stdint.h>

// Snapshot of the PIR state, written by the poll loop and read by the web server and OLED task.
typedef struct {
    bool motion;              // sensor output currently HIGH
    int64_t last_motion_us;   // esp_timer time of the last motion start, -1 if none yet
    uint32_t motion_count;    // motion events since boot
} pir_state_t;

pir_state_t pir_state_get(void);
