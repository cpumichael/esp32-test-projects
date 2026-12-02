#pragma once

#include <stdbool.h>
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
#define BOARD_PIR_GPIO     CONFIG_BOARD_PIR_GPIO
#define BOARD_ADC_GPIO     CONFIG_BOARD_ADC_GPIO
#define BOARD_I2C_SDA_GPIO CONFIG_BOARD_I2C_SDA_GPIO
#define BOARD_I2C_SCL_GPIO CONFIG_BOARD_I2C_SCL_GPIO

// Configure the onboard LED (plain GPIO or WS2812, per the board profile) and
// the external LED, initially off. Invalid pins are logged and skipped.
void board_leds_init(void);

// Turn all configured LEDs on or off together.
void board_leds_set(bool on);

// Log board name, chip model, core count, revision and flash size.
void board_log_chip_info(void);
