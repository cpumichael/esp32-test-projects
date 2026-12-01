#pragma once

#include <stdbool.h>
#include "sdkconfig.h"

// Pin assignments come from menuconfig ("Board pins"); -1 means not present.
#define BOARD_LED_GPIO     CONFIG_BOARD_LED_GPIO
#define BOARD_EXT_LED_GPIO CONFIG_BOARD_EXT_LED_GPIO
#define BOARD_PIR_GPIO     CONFIG_BOARD_PIR_GPIO
#define BOARD_ADC_GPIO     CONFIG_BOARD_ADC_GPIO
#define BOARD_I2C_SDA_GPIO CONFIG_BOARD_I2C_SDA_GPIO
#define BOARD_I2C_SCL_GPIO CONFIG_BOARD_I2C_SCL_GPIO

// Configure the onboard and external LED pins as outputs, initially off.
void board_leds_init(void);

// Turn all configured LEDs on or off together.
void board_leds_set(bool on);

// Log chip model, core count, revision and flash size.
void board_log_chip_info(void);
