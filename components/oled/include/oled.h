#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "sdkconfig.h"

// Minimal SSD1306 driver: ESP-IDF's esp_lcd panel driver + a 1-bit framebuffer
// with a 5x7 font. Drawing calls only change the framebuffer; call oled_show()
// to send it to the display. Coordinates are clipped to the screen.

#define OLED_WIDTH  CONFIG_OLED_WIDTH
#define OLED_HEIGHT CONFIG_OLED_HEIGHT

// Set up the I2C bus (BOARD_I2C_SDA/SCL_GPIO) and the panel. Fails with
// ESP_ERR_NOT_FOUND (and a log message) if nothing answers at CONFIG_OLED_I2C_ADDR.
esp_err_t oled_init(void);

void oled_clear(void);                  // all pixels off
void oled_fill(bool on);                // all pixels on or off
void oled_pixel(int x, int y, bool on);
void oled_rect(int x, int y, int w, int h, bool filled);

// Draw text using the built-in 5x7 font; each character is 6*scale px wide
// (including 1 px spacing) and 7*scale px tall. Returns the x after the text.
int oled_text(int x, int y, const char *s, int scale);
int oled_text_width(const char *s, int scale);

esp_err_t oled_show(void);              // push the framebuffer to the display
esp_err_t oled_power(bool on);          // display on/off (contents kept)

// Instantly light every pixel (true) or go back to showing the framebuffer
// (false). One 1-byte command, no frame transfer, so there is no visible paint.
esp_err_t oled_all_on(bool on);
