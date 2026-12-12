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

// Touch interrupt (INT pin, CONFIG_BOARD_TOUCH_INT_GPIO), so a caller can block instead of
// polling and the chip can light-sleep. The FT6336 is put in interrupt polling mode (G_MODE 0):
// INT stays low while a finger is down. touch_irq_init installs a level ISR that disables
// itself and calls cb (from the ISR: it must be ISR-safe and must not block), and enables the
// pin as a light-sleep GPIO wakeup source. touch_irq_arm re-enables the ISR before blocking;
// if the finger is already down it fires at once, so no touch is lost.
// ESP_ERR_NOT_SUPPORTED without touch or without an INT pin.
esp_err_t touch_irq_init(void (*cb)(void *arg), void *arg);
void touch_irq_arm(void);
bool touch_irq_ready(void);
// Diagnostics: interrupts taken since boot, and the INT level (true = low = touched).
unsigned touch_irq_count(void);
bool touch_int_active(void);

// Poll the controller. Returns true while a finger is down and fills x/y (screen) and,
// if non-NULL, raw_x/raw_y (controller coordinates, portrait 240x320) for calibration.
bool touch_read(int *x, int *y, int *raw_x, int *raw_y);
