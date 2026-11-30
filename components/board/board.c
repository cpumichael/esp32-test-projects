#include <inttypes.h>
#include "board.h"
#include "driver/gpio.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_log.h"

static const char *TAG = "board";

static const int s_led_pins[] = { BOARD_LED_GPIO, BOARD_EXT_LED_GPIO };

void board_leds_init(void)
{
    for (size_t i = 0; i < sizeof(s_led_pins) / sizeof(s_led_pins[0]); i++) {
        if (s_led_pins[i] < 0) {
            continue;
        }
        gpio_reset_pin(s_led_pins[i]);
        gpio_set_direction(s_led_pins[i], GPIO_MODE_OUTPUT);
        gpio_set_level(s_led_pins[i], 0);
    }
}

void board_leds_set(bool on)
{
    for (size_t i = 0; i < sizeof(s_led_pins) / sizeof(s_led_pins[0]); i++) {
        if (s_led_pins[i] >= 0) {
            gpio_set_level(s_led_pins[i], on);
        }
    }
}

void board_log_chip_info(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t flash_size = 0;
    esp_flash_get_size(NULL, &flash_size);
    ESP_LOGI(TAG, "Chip: %s, %d core(s), revision v%d.%d, %" PRIu32 " MB flash",
             CONFIG_IDF_TARGET, chip.cores,
             chip.revision / 100, chip.revision % 100,
             flash_size / (1024 * 1024));
}
