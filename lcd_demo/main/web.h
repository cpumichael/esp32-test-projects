#pragma once

#include "esp_err.h"

// Start the HTTP server: GET / (viewer page), GET /screenshot.bmp (current screen) and
// GET /api/stats (CPU, heap and task statistics from sysstats, as JSON), GET /api/power and
// /api/power/locks (power management diagnostics) and POST /api/power?auto=&timeout=.
esp_err_t web_set_online(bool online);
void web_private_frame(bool hidden);

// Implemented in main.c: change and save the power settings (auto_on, timeout_s < 0: keep).
esp_err_t app_power_configure(int auto_on, int timeout_s);
