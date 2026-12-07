#pragma once

#include <stdbool.h>
#include "esp_err.h"

// Built-in FT6336U capacitive touch (boards with CONFIG_BOARD_TOUCH_FT6336), single point.
// Coordinates are in landscape screen space matching the lcd component (320x240).

// Create the I2C bus on the board pins and set up the controller.
// ESP_ERR_NOT_SUPPORTED if the board has no touch; ESP_ERR_NOT_FOUND if it doesn't answer.
esp_err_t touch_init(void);

typedef enum { TOUCH_ERROR, TOUCH_UP, TOUCH_DOWN } touch_state_t;

// Read one sample. x and y are required, raw_x/raw_y are optional.
// Only TOUCH_DOWN changes the outputs. TOUCH_ERROR cannot establish release.
touch_state_t touch_poll(int *x, int *y, int *raw_x, int *raw_y);

// Poll the controller. Returns true while a finger is down and fills x/y (screen) and,
// if non-NULL, raw_x/raw_y (controller coordinates, portrait 240x320) for calibration.
bool touch_read(int *x, int *y, int *raw_x, int *raw_y);
