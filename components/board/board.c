#include <inttypes.h>
#include "board.h"
#include "driver/gpio.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_log.h"
#if CONFIG_BOARD_LED_TYPE_WS2812
#include "led_strip.h"
#endif

static const char *TAG = "board";

// WS2812 "on" colour: dim white, so it isn't blinding up close.
#define WS2812_LEVEL 24

static bool s_led_ok;      // onboard LED initialised
static bool s_ext_led_ok;  // external LED initialised
#if CONFIG_BOARD_LED_TYPE_GPIO
#ifdef CONFIG_BOARD_LED_ACTIVE_LOW
static const bool s_led_active_low = true;
#else
static const bool s_led_active_low = false;
#endif
#endif
#if CONFIG_BOARD_LED_TYPE_WS2812
static led_strip_handle_t s_strip;
#endif

static bool pin_ok(int pin, const char *what)
{
    if (pin < 0) {
        return false;
    }
    if (!GPIO_IS_VALID_OUTPUT_GPIO(pin)) {
        ESP_LOGE(TAG, "%s: GPIO%d is not a valid output on %s (%s); check boards/<board>/board.defaults",
                 what, pin, CONFIG_IDF_TARGET, BOARD_NAME);
        return false;
    }
    return true;
}

static void gpio_output_init(int pin, bool level)
{
    gpio_reset_pin(pin);
    gpio_set_level(pin, level);
    gpio_set_direction(pin, GPIO_MODE_OUTPUT);
}

void board_leds_init(void)
{
#if CONFIG_BOARD_LED_TYPE_GPIO
    if (pin_ok(BOARD_LED_GPIO, "Onboard LED")) {
        gpio_output_init(BOARD_LED_GPIO, s_led_active_low);
        s_led_ok = true;
    }
#elif CONFIG_BOARD_LED_TYPE_WS2812
    if (pin_ok(BOARD_LED_GPIO, "Onboard RGB LED")) {
        const led_strip_config_t strip_cfg = {
            .strip_gpio_num = BOARD_LED_GPIO,
            .max_leds = 1,
            .led_model = LED_MODEL_WS2812,
            .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        };
        const led_strip_rmt_config_t rmt_cfg = {
            .clk_src = RMT_CLK_SRC_DEFAULT,
            .resolution_hz = 10 * 1000 * 1000,
        };
        esp_err_t err = led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_strip);
        if (err == ESP_OK) {
            led_strip_clear(s_strip);
            s_led_ok = true;
        } else {
            ESP_LOGE(TAG, "WS2812 init on GPIO%d failed: %s", BOARD_LED_GPIO, esp_err_to_name(err));
        }
    }
#endif
    if (pin_ok(BOARD_EXT_LED_GPIO, "External LED")) {
        gpio_output_init(BOARD_EXT_LED_GPIO, false);
        s_ext_led_ok = true;
    }
}

void board_leds_set(bool on)
{
    if (s_led_ok) {
#if CONFIG_BOARD_LED_TYPE_GPIO
        gpio_set_level(BOARD_LED_GPIO, on != s_led_active_low);
#elif CONFIG_BOARD_LED_TYPE_WS2812
        if (on) {
            led_strip_set_pixel(s_strip, 0, WS2812_LEVEL, WS2812_LEVEL, WS2812_LEVEL);
            led_strip_refresh(s_strip);
        } else {
            led_strip_clear(s_strip);
        }
#endif
    }
    if (s_ext_led_ok) {
        gpio_set_level(BOARD_EXT_LED_GPIO, on);
    }
}

void board_radio_init(void)
{
    static bool initialized;
    if (!initialized && pin_ok(BOARD_RF_ENABLE_GPIO, "RF switch enable") &&
        pin_ok(BOARD_RF_SELECT_GPIO, "RF antenna select")) {
        gpio_output_init(BOARD_RF_ENABLE_GPIO, false);
        gpio_output_init(BOARD_RF_SELECT_GPIO, false);
        initialized = true;
    }
}

void board_log_chip_info(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t flash_size = 0;
    esp_flash_get_size(NULL, &flash_size);
    ESP_LOGI(TAG, "Board: %s", BOARD_NAME);
    ESP_LOGI(TAG, "Chip: %s, %d core(s), revision v%d.%d, %" PRIu32 " MB flash",
             CONFIG_IDF_TARGET, chip.cores,
             chip.revision / 100, chip.revision % 100,
             flash_size / (1024 * 1024));
}
