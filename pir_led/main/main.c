#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "board.h"

// How often the PIR output is sampled. The sensor holds its output for
// seconds, so 50 ms is far faster than needed and keeps the LED responsive.
#define POLL_MS 50

static const char *TAG = "pir";

void app_main(void)
{
    ESP_LOGI(TAG, "PIR motion -> LED");
    board_log_chip_info();
    board_leds_init();

    const gpio_config_t pir_cfg = {
        .pin_bit_mask = 1ULL << BOARD_PIR_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,  // reads LOW if the sensor is unplugged
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&pir_cfg));

    ESP_LOGI(TAG, "PIR on GPIO%d, LEDs on GPIO%d / GPIO%d",
             BOARD_PIR_GPIO, BOARD_LED_GPIO, BOARD_EXT_LED_GPIO);
    ESP_LOGI(TAG, "Sensor needs ~30-60 s to warm up after power-on; false triggers are normal until then");

    int last = -1;
    int64_t motion_start_us = 0;
    while (true) {
        int level = gpio_get_level(BOARD_PIR_GPIO);
        if (level != last) {
            board_leds_set(level);
            if (level) {
                motion_start_us = esp_timer_get_time();
                ESP_LOGI(TAG, "Motion detected");
            } else if (last == 1) {
                int64_t ms = (esp_timer_get_time() - motion_start_us) / 1000;
                ESP_LOGI(TAG, "Motion ended (lasted %" PRId64 ".%" PRId64 " s)", ms / 1000, (ms % 1000) / 100);
            } else {
                ESP_LOGI(TAG, "No motion");
            }
            last = level;
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}
