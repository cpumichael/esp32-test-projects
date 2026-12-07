#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "board.h"
#include "pir_state.h"
#if PIR_OLED
#include "pir_oled.h"
#endif
#if PIR_HTTPD
#include "web.h"
#include "wifi.h"
#endif
#if PIR_ZIGBEE
#include "pir_zigbee.h"
#endif

// How often the PIR output is sampled. The sensor holds its output for
// seconds, so 50 ms is far faster than needed and keeps the LED responsive.
#define POLL_MS 50

static const char *TAG = "pir";

// Written by the poll loop, read by the HTTP server and OLED tasks; guarded by s_lock
// because a 64-bit timestamp can't be read atomically on the ESP32.
static pir_state_t s_state = { .motion = false, .last_motion_us = -1, .motion_count = 0 };
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

pir_state_t pir_state_get(void)
{
    taskENTER_CRITICAL(&s_lock);
    pir_state_t copy = s_state;
    taskEXIT_CRITICAL(&s_lock);
    return copy;
}

void app_main(void)
{
    ESP_LOGI(TAG, "PIR motion sensor");
    board_log_chip_info();
#if PIR_LED
    board_leds_init();
#endif

    const gpio_config_t pir_cfg = {
        .pin_bit_mask = 1ULL << BOARD_PIR_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,  // reads LOW if the sensor is unplugged
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&pir_cfg));

    ESP_LOGI(TAG, "PIR on GPIO%d", BOARD_PIR_GPIO);
    ESP_LOGI(TAG, "Sensor needs ~30-60 s to warm up after power-on; false triggers are normal until then");

#if PIR_HTTPD
    const esp_err_t wifi_err = wifi_start();
    if (wifi_err == ESP_OK) {
        web_start();
    } else if (wifi_err != ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "Running offline: %s", esp_err_to_name(wifi_err));
    }
#endif
#if PIR_OLED
    pir_oled_start();
#endif
#if PIR_ZIGBEE
    pir_zigbee_start();
#endif

    int last = -1;
    while (true) {
        int level = gpio_get_level(BOARD_PIR_GPIO);
        if (level != last) {
#if PIR_LED
            board_leds_set(level);
#endif
            int64_t now_us = esp_timer_get_time();

            taskENTER_CRITICAL(&s_lock);
            int64_t started_us = s_state.last_motion_us;
            s_state.motion = level;
            if (level) {
                s_state.last_motion_us = now_us;
                s_state.motion_count++;
            }
            taskEXIT_CRITICAL(&s_lock);
#if PIR_ZIGBEE
            pir_zigbee_set_motion(level);
#endif

            if (level) {
                ESP_LOGI(TAG, "Motion detected");
            } else if (last == 1) {
                int64_t ms = (now_us - started_us) / 1000;
                ESP_LOGI(TAG, "Motion ended (lasted %" PRId64 ".%" PRId64 " s)", ms / 1000, (ms % 1000) / 100);
            } else {
                ESP_LOGI(TAG, "No motion");
            }
            last = level;
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}
