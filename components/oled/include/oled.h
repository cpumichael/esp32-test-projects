#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "sdkconfig.h"

// Minimal SSD1306 driver: ESP-IDF's esp_lcd panel driver + a 1-bit framebuffer
// with a 5x7 font. Drawing calls only change the framebuffer; call oled_show()
// to send it to the display. Coordinates are clipped to the screen.
// Use the OLED API from one task.

#define OLED_WIDTH  CONFIG_OLED_WIDTH
#define OLED_HEIGHT CONFIG_OLED_HEIGHT

// Set up the I2C bus (BOARD_I2C_SDA/SCL_GPIO) and the panel. Fails with
// ESP_ERR_NOT_FOUND (and a log message) if nothing answers at CONFIG_OLED_I2C_ADDR.
esp_err_t oled_init(void);

// Reconfigure a previously initialized controller and restore the framebuffer, power
// and entire-display mode. Call after a known panel reset or independent power cycle.
esp_err_t oled_recover(void);

void oled_clear(void);                  // all pixels off
void oled_fill(bool on);                // all pixels on or off
void oled_pixel(int x, int y, bool on);
void oled_rect(int x, int y, int w, int h, bool filled);

// Draw text using the built-in 5x7 font; each character is 6*scale px wide
// (including 1 px spacing) and 7*scale px tall. Scales below 1 are treated as 1.
// Returns the x after the text. Width excludes trailing spacing. Both saturate at INT_MAX.
int oled_text(int x, int y, const char *s, int scale);
int oled_text_width(const char *s, int scale);

// Push the framebuffer to the display. After an I/O failure, the next display operation
// first restores the controller configuration and uploads the full framebuffer.
esp_err_t oled_show(void);
esp_err_t oled_power(bool on);          // display on/off (contents kept)

// Instantly light every pixel (true) or go back to showing display RAM (false).
// Normally one command without a frame transfer. Pending local drawing still needs oled_show().
esp_err_t oled_all_on(bool on);
