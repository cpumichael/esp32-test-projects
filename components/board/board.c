#include <inttypes.h>
#include "board.h"
#include "driver/gpio.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_private/esp_gpio_reserve.h"
#if CONFIG_IDF_TARGET_ESP32S3 && CONFIG_SPIRAM_MODE_OCT
#include "esp_private/spi_flash_os.h"
#endif
#if CONFIG_BOARD_LED_TYPE_WS2812
#include "driver/rmt_tx.h"
#include "hal/rmt_ll.h"
#include "soc/soc_caps.h"
#endif

static const char *TAG = "board";

typedef enum {
    PIN_LED,
    PIN_EXT_LED,
    PIN_RF_ENABLE,
    PIN_RF_SELECT,
} output_pin_t;

static const struct {
    int gpio;
    const char *name;
} s_pins[] = {
    [PIN_LED] = { BOARD_LED_GPIO, "Onboard LED" },
    [PIN_EXT_LED] = { BOARD_EXT_LED_GPIO, "External LED" },
    [PIN_RF_ENABLE] = { BOARD_RF_ENABLE_GPIO, "RF switch enable" },
    [PIN_RF_SELECT] = { BOARD_RF_SELECT_GPIO, "RF antenna select" },
    { BOARD_PIR_GPIO, "PIR input" },
    { BOARD_ADC_GPIO, "ADC input" },
    { BOARD_ADC_CAL_BUTTON_GPIO, "ADC calibration button" },
    { BOARD_I2C_SDA_GPIO, "I2C SDA" },
    { BOARD_I2C_SCL_GPIO, "I2C SCL" },
#if CONFIG_BOARD_LCD_ILI9341
    { BOARD_LCD_SCLK_GPIO, "LCD SCLK" },
    { BOARD_LCD_MOSI_GPIO, "LCD MOSI" },
    { BOARD_LCD_MISO_GPIO, "LCD MISO" },
    { BOARD_LCD_CS_GPIO, "LCD chip select" },
    { BOARD_LCD_DC_GPIO, "LCD data/command" },
    { BOARD_LCD_RST_GPIO, "LCD reset" },
    { BOARD_LCD_BL_GPIO, "LCD backlight" },
#endif
#if CONFIG_BOARD_TOUCH_FT6336
    { BOARD_TOUCH_INT_GPIO, "Touch interrupt" },
    { BOARD_TOUCH_RST_GPIO, "Touch reset" },
#endif
};

typedef enum { LED_UNKNOWN, LED_OFF, LED_ON } led_state_t;

#if CONFIG_BOARD_LED_TYPE_GPIO || CONFIG_BOARD_LED_TYPE_WS2812
static bool s_led_ready;
static led_state_t s_led_state;
#endif
static bool s_ext_led_ready;
static led_state_t s_ext_led_state;

static esp_err_t validate_output(output_pin_t output)
{
    const int pin = s_pins[output].gpio;
    const char *name = s_pins[output].name;
    if (pin < 0 || !GPIO_IS_VALID_OUTPUT_GPIO(pin)) {
        ESP_LOGE(TAG, "%s: GPIO%d is not a valid output on %s (%s)",
                 name, pin, CONFIG_IDF_TARGET, BOARD_NAME);
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < sizeof(s_pins) / sizeof(s_pins[0]); i++) {
        if (i != output && pin == s_pins[i].gpio) {
            ESP_LOGE(TAG, "%s and %s are both assigned to GPIO%d", name, s_pins[i].name, pin);
            return ESP_ERR_INVALID_ARG;
        }
    }
    bool reserved = esp_gpio_is_reserved(UINT64_C(1) << pin);
#if CONFIG_IDF_TARGET_ESP32S3 && CONFIG_SPIRAM_MODE_OCT
    // IDF's flash startup reserves the extra MSPI signals only for octal flash.
    // Octal PSRAM also needs them on boards with quad flash.
    for (esp_mspi_io_t signal = ESP_MSPI_IO_DQS; !reserved && signal <= ESP_MSPI_IO_D7; signal++) {
        reserved = pin == esp_mspi_get_io(signal);
    }
#endif
    if (reserved) {
        ESP_LOGE(TAG, "%s: GPIO%d is already reserved", name, pin);
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

static esp_err_t gpio_output_init(int pin, bool level)
{
    const esp_err_t err = gpio_set_level(pin, level);
    if (err != ESP_OK) return err;

    // Preload the level before enabling the output.
    const gpio_config_t cfg = {
        .pin_bit_mask = UINT64_C(1) << pin,
        .mode = GPIO_MODE_OUTPUT,
    };
    return gpio_config(&cfg);
}

#if CONFIG_BOARD_LED_TYPE_WS2812
#define WS2812_LEVEL 24
#define WS2812_RESOLUTION_HZ 10000000
#define WS2812_TIMEOUT_MS 20
#define WS2812_DATA_BITS 24

static rmt_channel_handle_t s_ws_channel;
static rmt_encoder_handle_t s_ws_encoder;
static bool s_ws_enabled;
// RMT can still reference its payload if a wait times out.
static rmt_symbol_word_t s_ws_symbols[WS2812_DATA_BITS + 1];

static esp_err_t ws2812_stop(void)
{
    if (!s_ws_enabled) return ESP_OK;
#if !RMT_LL_SUPPORT(ASYNC_STOP)
    // On classic ESP32, disabling an active TX busy-waits in the driver.
    const esp_err_t pending = rmt_tx_wait_all_done(s_ws_channel, 0);
    if (pending != ESP_OK) return pending;
#endif
    const esp_err_t err = rmt_disable(s_ws_channel);
    if (err == ESP_OK) s_ws_enabled = false;
    return err;
}

static esp_err_t ws2812_set(bool on)
{
    esp_err_t err = ws2812_stop();
    if (err != ESP_OK) return err;

    const uint8_t level = on ? WS2812_LEVEL : 0;
    for (size_t bit = 0; bit < WS2812_DATA_BITS; bit++) {
        const bool one = (level & (0x80U >> (bit % 8))) != 0;
        s_ws_symbols[bit] = (rmt_symbol_word_t) {
            .level0 = 1,
            .duration0 = one ? 9 : 3,
            .duration1 = one ? 6 : 9,
        };
    }
    // One GRB pixel (equal components), then 280 us low to latch it.
    s_ws_symbols[WS2812_DATA_BITS] = (rmt_symbol_word_t) {
        .duration0 = 1400, .duration1 = 1400,
    };

    err = rmt_enable(s_ws_channel);
    if (err != ESP_OK) return err;
    s_ws_enabled = true;

    const rmt_transmit_config_t cfg = { .flags.queue_nonblocking = true };
    err = rmt_transmit(s_ws_channel, s_ws_encoder, s_ws_symbols, sizeof(s_ws_symbols), &cfg);
    if (err == ESP_OK) err = rmt_tx_wait_all_done(s_ws_channel, WS2812_TIMEOUT_MS);

    const esp_err_t stop_err = ws2812_stop();
    return err == ESP_OK ? stop_err : err;
}

static esp_err_t ws2812_release(void)
{
    esp_err_t err = ws2812_stop();
    if (err != ESP_OK) return err;
    if (s_ws_channel) {
        err = rmt_del_channel(s_ws_channel);
        if (err != ESP_OK) return err;
        s_ws_channel = NULL;
    }
    if (s_ws_encoder) {
        err = rmt_del_encoder(s_ws_encoder);
        if (err != ESP_OK) return err;
        s_ws_encoder = NULL;
    }
    return ESP_OK;
}

static esp_err_t ws2812_init(void)
{
    // Finish any cleanup deferred while a previous transmission was active.
    esp_err_t err = ws2812_release();
    if (err != ESP_OK) return err;
    err = validate_output(PIN_LED);
    if (err != ESP_OK) return err;

    const rmt_tx_channel_config_t tx_cfg = {
        .gpio_num = BOARD_LED_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = WS2812_RESOLUTION_HZ,
        .mem_block_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL,
        .trans_queue_depth = 1,
    };
    const rmt_copy_encoder_config_t encoder_cfg = {};
    err = rmt_new_tx_channel(&tx_cfg, &s_ws_channel);
    if (err == ESP_OK) err = rmt_new_copy_encoder(&encoder_cfg, &s_ws_encoder);
    if (err == ESP_OK) err = ws2812_set(false);
    if (err != ESP_OK) {
        const esp_err_t cleanup = ws2812_release();
        if (cleanup != ESP_OK) {
            ESP_LOGW(TAG, "WS2812 cleanup deferred: %s", esp_err_to_name(cleanup));
        }
    }
    return err;
}
#endif

#if CONFIG_BOARD_LED_TYPE_GPIO
#ifdef CONFIG_BOARD_LED_ACTIVE_LOW
static const bool s_led_active_low = true;
#else
static const bool s_led_active_low = false;
#endif
#endif

void board_leds_init(void)
{
#if CONFIG_BOARD_LED_TYPE_GPIO || CONFIG_BOARD_LED_TYPE_WS2812
    if (!s_led_ready) {
#if CONFIG_BOARD_LED_TYPE_GPIO
        esp_err_t err = validate_output(PIN_LED);
        if (err == ESP_OK) err = gpio_output_init(BOARD_LED_GPIO, s_led_active_low);
#else
        const esp_err_t err = ws2812_init();
#endif
        if (err == ESP_OK) {
            board_gpio_keep_in_sleep(BOARD_LED_GPIO);   // a floating WS2812 data line latches noise
            s_led_ready = true;
            s_led_state = LED_OFF;
        } else {
            ESP_LOGE(TAG, "Onboard LED init failed: %s", esp_err_to_name(err));
        }
    }
#endif
    if (!s_ext_led_ready && BOARD_EXT_LED_GPIO >= 0) {
        esp_err_t err = validate_output(PIN_EXT_LED);
        if (err == ESP_OK) err = gpio_output_init(BOARD_EXT_LED_GPIO, false);
        if (err == ESP_OK) {
            board_gpio_keep_in_sleep(BOARD_EXT_LED_GPIO);
            s_ext_led_ready = true;
            s_ext_led_state = LED_OFF;
        } else {
            ESP_LOGE(TAG, "External LED init failed: %s", esp_err_to_name(err));
        }
    }
}

void board_leds_set(bool on)
{
    const led_state_t requested = on ? LED_ON : LED_OFF;
#if CONFIG_BOARD_LED_TYPE_GPIO || CONFIG_BOARD_LED_TYPE_WS2812
    if (s_led_ready && s_led_state != requested) {
#if CONFIG_BOARD_LED_TYPE_GPIO
        const esp_err_t err = gpio_set_level(BOARD_LED_GPIO, on != s_led_active_low);
#else
        const esp_err_t err = ws2812_set(on);
#endif
        s_led_state = err == ESP_OK ? requested : LED_UNKNOWN;
        if (err != ESP_OK) ESP_LOGW(TAG, "Onboard LED update failed: %s", esp_err_to_name(err));
    }
#endif
    if (s_ext_led_ready && s_ext_led_state != requested) {
        const esp_err_t err = gpio_set_level(BOARD_EXT_LED_GPIO, on);
        s_ext_led_state = err == ESP_OK ? requested : LED_UNKNOWN;
        if (err != ESP_OK) ESP_LOGW(TAG, "External LED update failed: %s", esp_err_to_name(err));
    }
}

esp_err_t board_radio_init(void)
{
    static bool initialized;
    if (initialized || (BOARD_RF_ENABLE_GPIO < 0 && BOARD_RF_SELECT_GPIO < 0)) return ESP_OK;

    esp_err_t err = validate_output(PIN_RF_ENABLE);
    if (err != ESP_OK) return err;
    err = validate_output(PIN_RF_SELECT);
    if (err != ESP_OK) return err;

    err = gpio_output_init(BOARD_RF_ENABLE_GPIO, false);
    if (err != ESP_OK) return err;

    err = gpio_output_init(BOARD_RF_SELECT_GPIO, false);
    if (err != ESP_OK) {
        const esp_err_t cleanup = gpio_reset_pin(BOARD_RF_ENABLE_GPIO);
        if (cleanup != ESP_OK) {
            ESP_LOGE(TAG, "Could not release RF switch enable: %s", esp_err_to_name(cleanup));
        }
        return err;
    }

    initialized = true;
    return ESP_OK;
}

void board_log_chip_info(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    ESP_LOGI(TAG, "Board: %s", BOARD_NAME);
    ESP_LOGI(TAG, "Chip: %s, %d core(s), revision v%d.%d",
             CONFIG_IDF_TARGET, chip.cores, chip.revision / 100, chip.revision % 100);

    uint32_t flash_size;
    const esp_err_t err = esp_flash_get_size(NULL, &flash_size);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Flash: %" PRIu32 " MB", flash_size / (1024 * 1024));
    } else {
        ESP_LOGW(TAG, "Flash size unavailable: %s", esp_err_to_name(err));
    }
}

void board_gpio_keep_in_sleep(int pin)
{
#if SOC_GPIO_SUPPORT_SLP_SWITCH
    if (pin >= 0 && GPIO_IS_VALID_GPIO(pin)) gpio_sleep_sel_dis(pin);
#else
    (void)pin;
#endif
}
