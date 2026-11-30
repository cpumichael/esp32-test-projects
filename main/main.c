#include <stdio.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_log.h"

// Onboard LED on most ESP-32S dev boards. Change if yours differs.
#define BLINK_GPIO 2

static const char *TAG = "hello";

void app_main(void)
{
    ESP_LOGI(TAG, "Hello world!");

    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t flash_size = 0;
    esp_flash_get_size(NULL, &flash_size);
    ESP_LOGI(TAG, "Chip: %s, %d core(s), revision v%d.%d, %" PRIu32 " MB flash",
             CONFIG_IDF_TARGET, chip.cores,
             chip.revision / 100, chip.revision % 100,
             flash_size / (1024 * 1024));

    gpio_reset_pin(BLINK_GPIO);
    gpio_set_direction(BLINK_GPIO, GPIO_MODE_OUTPUT);

    bool led_on = false;
    for (uint32_t tick = 0;; tick++) {
        led_on = !led_on;
        gpio_set_level(BLINK_GPIO, led_on);
        ESP_LOGI(TAG, "tick %" PRIu32 " (LED %s)", tick, led_on ? "on" : "off");
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
