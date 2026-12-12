#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "sdkconfig.h"

// Pin assignments come from the board profile (boards/<board>/board.defaults);
// -1 means not present.
#define BOARD_NAME         CONFIG_BOARD_NAME
#ifdef CONFIG_BOARD_LED_GPIO
#define BOARD_LED_GPIO     CONFIG_BOARD_LED_GPIO
#else
#define BOARD_LED_GPIO     (-1)
#endif
#define BOARD_EXT_LED_GPIO CONFIG_BOARD_EXT_LED_GPIO
#define BOARD_BOOT_BUTTON_GPIO CONFIG_BOARD_BOOT_BUTTON_GPIO
#define BOARD_PIR_GPIO     CONFIG_BOARD_PIR_GPIO
#define BOARD_ADC_GPIO     CONFIG_BOARD_ADC_GPIO
#define BOARD_ADC_CAL_BUTTON_GPIO CONFIG_BOARD_ADC_CAL_BUTTON_GPIO
#define BOARD_I2C_SDA_GPIO CONFIG_BOARD_I2C_SDA_GPIO
#define BOARD_I2C_SCL_GPIO CONFIG_BOARD_I2C_SCL_GPIO
#define BOARD_RF_ENABLE_GPIO CONFIG_BOARD_RF_ENABLE_GPIO
#define BOARD_RF_SELECT_GPIO CONFIG_BOARD_RF_SELECT_GPIO

// Optional built-in display / touch (only boards whose profile enables them).
#if CONFIG_BOARD_LCD_ILI9341
#define BOARD_LCD_SCLK_GPIO CONFIG_BOARD_LCD_SCLK_GPIO
#define BOARD_LCD_MOSI_GPIO CONFIG_BOARD_LCD_MOSI_GPIO
#define BOARD_LCD_MISO_GPIO CONFIG_BOARD_LCD_MISO_GPIO
#define BOARD_LCD_CS_GPIO   CONFIG_BOARD_LCD_CS_GPIO
#define BOARD_LCD_DC_GPIO   CONFIG_BOARD_LCD_DC_GPIO
#define BOARD_LCD_RST_GPIO  CONFIG_BOARD_LCD_RST_GPIO
#define BOARD_LCD_BL_GPIO   CONFIG_BOARD_LCD_BL_GPIO
#define BOARD_LCD_SPI_HZ    CONFIG_BOARD_LCD_SPI_HZ
#endif
#if CONFIG_BOARD_TOUCH_FT6336
#define BOARD_TOUCH_INT_GPIO CONFIG_BOARD_TOUCH_INT_GPIO
#define BOARD_TOUCH_RST_GPIO CONFIG_BOARD_TOUCH_RST_GPIO
#endif

// Configure the onboard LED (plain GPIO or WS2812, per the board profile) and
// the external LED, initially off. Failed outputs are logged and can be retried.
// Call LED functions from the same task.
void board_leds_init(void);

// Turn all configured LEDs on or off together.
void board_leds_set(bool on);

// Select the onboard antenna during startup. Boards without a switch return ESP_OK.
esp_err_t board_radio_init(void);

// Log board name, chip model, core count, revision and flash size.
void board_log_chip_info(void);

// Keep a pin's normal configuration (output level, pulls, peripheral signal) during light
// sleep. With CONFIG_ESP_SLEEP_GPIO_RESET_WORKAROUND / CONFIG_PM_SLP_DISABLE_GPIO, ESP-IDF
// isolates every pin in sleep (output off, floating), which would float display control
// lines, reset lines and LED data. Drivers call this for the pins they own. No-op for
// pins < 0 and on targets without GPIO sleep switching.
void board_gpio_keep_in_sleep(int pin);
