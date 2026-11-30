#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "board.h"

static const char *TAG = "hello";

void app_main(void)
{
    ESP_LOGI(TAG, "Hello world!");
    board_log_chip_info();
    board_leds_init();

    bool led_on = false;
    for (uint32_t tick = 0;; tick++) {
        led_on = !led_on;
        board_leds_set(led_on);
        ESP_LOGI(TAG, "tick %" PRIu32 " (LED %s)", tick, led_on ? "on" : "off");
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
