#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

// Built-in ILI9341 colour LCD (boards with CONFIG_BOARD_LCD_ILI9341), landscape 320x240.
// Drawing streams through two DMA buffers by default. Call the drawing API from one task.

// RGB565 colour from 8-bit components.
#define LCD_RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define LCD_BLACK   LCD_RGB(0, 0, 0)
#define LCD_WHITE   LCD_RGB(255, 255, 255)
#define LCD_RED     LCD_RGB(255, 0, 0)
#define LCD_GREEN   LCD_RGB(0, 255, 0)
#define LCD_BLUE    LCD_RGB(0, 0, 255)
#define LCD_YELLOW  LCD_RGB(255, 255, 0)
#define LCD_CYAN    LCD_RGB(0, 255, 255)
#define LCD_MAGENTA LCD_RGB(255, 0, 255)
#define LCD_GREY    LCD_RGB(128, 128, 128)

// Set up the SPI bus and panel and turn the backlight on.
// ESP_ERR_NOT_SUPPORTED if the board profile has no built-in LCD.
esp_err_t lcd_init(void);

int lcd_width(void);    // 320
int lcd_height(void);   // 240

void lcd_backlight(bool on);
void lcd_fill(uint16_t color);
void lcd_rect(int x, int y, int w, int h, uint16_t color);                 // filled, clipped
void lcd_frame(int x, int y, int w, int h, int thick, uint16_t color);     // outline

// Draw one full-screen RGB565 image, high byte first and rows top to bottom.
// Copies every pixel before returning. Call lcd_flush() to finish presentation.
esp_err_t lcd_draw_rgb565_frame(const uint16_t *pixels, size_t size_bytes);

// 5x7 font scaled by `scale`; each character cell is 6*scale x 7*scale, background filled.
// Returns the x after the text.
int lcd_text(int x, int y, const char *s, int scale, uint16_t fg, uint16_t bg);
int lcd_text_width(const char *s, int scale);

// Start a black RGB565 framebuffer in PSRAM. Call lcd_flush() to present a drawing update.
// A failed allocation leaves direct drawing active.
esp_err_t lcd_enable_framebuffer(void);

// Present changed framebuffer regions, wait for DMA, and return any latched transfer error.
esp_err_t lcd_flush(void);

// Number of display windows opened since initialization (for benchmarking).
uint32_t lcd_window_count(void);
