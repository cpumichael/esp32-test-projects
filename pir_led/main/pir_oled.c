#include <inttypes.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "oled.h"
#include "pir_oled.h"
#include "pir_state.h"

#define FRAME_MS 100
#define PULSE_FRAMES 7
#define RETRY_MS 1000

static const char *TAG = "pir_oled";

static void draw_ring(int cx, int cy, int radius)
{
    // Midpoint circle. Calculate one octant and mirror it around the center.
    int y = radius;
    int error = 1 - radius;
    for (int x = 0; x <= y; x++) {
        oled_pixel(cx + x, cy + y, true);
        oled_pixel(cx - x, cy + y, true);
        oled_pixel(cx + x, cy - y, true);
        oled_pixel(cx - x, cy - y, true);
        oled_pixel(cx + y, cy + x, true);
        oled_pixel(cx - y, cy + x, true);
        oled_pixel(cx + y, cy - x, true);
        oled_pixel(cx - y, cy - x, true);

        if (error < 0) {
            error += 2 * x + 3;
        } else {
            error += 2 * (x - y) + 5;
            y--;
        }
    }
}

static void draw_status(pir_state_t state, int frame)
{
    // Leave a line of text above and below the radar, including on 32-row panels.
    int cx = OLED_WIDTH / 2;
    int cy = OLED_HEIGHT / 2;
    int max_radius = cy - 10;
    if (max_radius > 18) max_radius = 18;

    const char *heading = state.motion ? "MOTION" : "SCANNING";
    int scale = OLED_HEIGHT >= 64 ? 2 : 1;
    char count[sizeof("Events 4294967295")];
    snprintf(count, sizeof(count), "Events %" PRIu32, state.motion_count);

    oled_clear();
    oled_text((OLED_WIDTH - oled_text_width(heading, scale)) / 2, 0, heading, scale);
    oled_rect(cx - 2, cy, 5, 1, true);
    oled_rect(cx, cy - 2, 1, 5, true);
    if (state.motion) {
        int radius = 3 + frame * (max_radius - 3) / (PULSE_FRAMES - 1);
        draw_ring(cx, cy, radius);
    }
    oled_text((OLED_WIDTH - oled_text_width(count, 1)) / 2, OLED_HEIGHT - 7, count, 1);
}

static void display_task(void *arg)
{
    esp_err_t err = oled_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "OLED disabled: %s", esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }

    int last_frame = -2;  // Force the first draw. Idle uses -1.
    uint32_t last_count = 0;
    TickType_t wake = xTaskGetTickCount();
    while (true) {
        pir_state_t state = pir_state_get();
        int frame = -1;
        if (state.motion) {
            int64_t elapsed_us = esp_timer_get_time() - state.last_motion_us;
            frame = (int)((elapsed_us / (FRAME_MS * 1000)) % PULSE_FRAMES);
        }

        if (frame != last_frame || state.motion_count != last_count) {
            draw_status(state, frame);
            err = oled_show();
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "OLED update failed: %s", esp_err_to_name(err));
                last_frame = -2;
                vTaskDelay(pdMS_TO_TICKS(RETRY_MS));
                wake = xTaskGetTickCount();
                continue;
            }
            last_frame = frame;
            last_count = state.motion_count;
        }
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(FRAME_MS));
    }
}

void pir_oled_start(void)
{
    if (xTaskCreate(display_task, "pir_oled", 4096, NULL, 1, NULL) != pdPASS) {
        ESP_LOGW(TAG, "Could not create OLED task");
    }
}
