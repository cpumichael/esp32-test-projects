#pragma once
#include "ui_events.h"
#include "esp_err.h"

enum { UPDATE_HA = 1, UPDATE_WIFI = 2, UPDATE_POWER = 4 };

bool ui_events_init(void);
void ui_signal(unsigned flags);
unsigned ui_changes(void);
bool ui_next(input_t *e);
void ui_wait(int64_t deadline_us);
esp_err_t ui_input_start(void);
