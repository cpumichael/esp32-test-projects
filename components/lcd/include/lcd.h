#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "font.h"

// Built-in ILI9341 color LCD (boards with CONFIG_BOARD_LCD_ILI9341), landscape 320x240.
// Drawing streams through two DMA buffers by default. Call the drawing API from one task.

// RGB565 color from 8-bit components.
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

// Mix two RGB565 colors: amount 0 = all a, 255 = all b. Handy for pressed/hover shades.
static inline uint16_t lcd_mix(uint16_t a, uint16_t b, int amount)
{
    uint32_t x = (a | ((uint32_t)a << 16)) & 0x07E0F81F;
    uint32_t y = (b | ((uint32_t)b << 16)) & 0x07E0F81F;
    uint32_t r = ((((y - x) * (uint32_t)((amount * 32 + 127) / 255)) >> 5) + x) & 0x07E0F81F;
    return (uint16_t)(r | (r >> 16));
}

// Set up the SPI bus and panel and turn the backlight on.
// ESP_ERR_NOT_SUPPORTED if the board profile has no built-in LCD.
esp_err_t lcd_init(void);

int lcd_width(void);    // 320
int lcd_height(void);   // 240

// Backlight: PWM on boards with a backlight pin. Brightness 0..100 follows a perceptual
// curve; lcd_backlight(false/true) turns it off and back to the last brightness.
// The GPIO fallback reports 0 or 100. A failed write leaves the reported brightness unchanged.
esp_err_t lcd_backlight(bool on);
#define LCD_DEFAULT_BRIGHTNESS 100   // percent lcd_init turns the backlight on at
esp_err_t lcd_set_brightness(int percent);
int lcd_get_brightness(void);

// Screen off: waits for queued drawing, turns the backlight off, then sends DISPOFF and
// SLPIN. The panel keeps its GRAM and registers, so lcd_sleep(false) (SLPOUT, DISPON,
// backlight back to the last brightness) shows the same image without a redraw.
// Each panel command waits 120 ms. Calling it in the current state does nothing.
esp_err_t lcd_sleep(bool sleep);
bool lcd_is_asleep(void);

void lcd_fill(uint16_t color);
void lcd_rect(int x, int y, int w, int h, uint16_t color);                 // filled, clipped
void lcd_frame(int x, int y, int w, int h, int thick, uint16_t color);     // outline

// Draw one full-screen RGB565 image, high byte first and rows top to bottom.
// Copies every pixel before returning. Call lcd_end_frame() to finish presentation.
esp_err_t lcd_draw_rgb565_frame(const uint16_t *pixels, size_t size_bytes);

// 5x7 font scaled by `scale`; each character cell is 6*scale x 7*scale, background filled.
// Returns the x after the text.
int lcd_text(int x, int y, const char *s, int scale, uint16_t fg, uint16_t bg);
int lcd_text_width(const char *s, int scale);

// Anti-aliased proportional text (font.h: font_atkinson12/14/16/24, font_atkinson_bold12/16/24/40). Fills the
// text box with bg and includes glyph ink that extends beyond either end of the pen advance.
// y is the top of the line. Returns the next pen x. lcd_text_font_width returns pen advance.
int lcd_text_font(int x, int y, const char *s, const font_t *f, uint16_t fg, uint16_t bg);
int lcd_text_font_width(const char *s, const font_t *f);
int lcd_font_height(const font_t *f);

// RGB565 image in normal C order (same as LCD_RGB values), row-major, clipped to the screen.
void lcd_bitmap(int x, int y, int w, int h, const uint16_t *pixels);
// 1-bit image, MSB first, each row padded to whole bytes. Set bits draw fg, clear bits bg.
// bg < 0 leaves clear bits untouched with the framebuffer, and draws black without it.
void lcd_bitmap1(int x, int y, int w, int h, const uint8_t *bits, uint16_t fg, int bg);

// Rounded rectangles with anti-aliased corners; r is clamped to half the shorter side
// (r = h / 2 makes a pill). Without the framebuffer, pixels outside the corners are
// painted bg and the edges blend into bg. With it, they blend into what's already drawn.
void lcd_round_rect(int x, int y, int w, int h, int r, uint16_t color, uint16_t bg);
// Outline only. Without the framebuffer the inside is painted bg as well; use lcd_round_box
// for an outline around a different fill.
void lcd_round_frame(int x, int y, int w, int h, int r, int thick, uint16_t color, uint16_t bg);
// Filled box with a border of `thick` pixels (the fill's corners blend into the border).
void lcd_round_box(int x, int y, int w, int h, int r, int thick, uint16_t border, uint16_t fill, uint16_t bg);

// Overlapping rounded shapes (a knob on a track, a fill inside a border): composited in
// order over bg in one pass over the box (x, y, w, h), so no shape's corners paint over
// another. Every pixel of the box is painted (bg where no shape covers it), in both direct
// and framebuffer mode, so a redraw replaces what was there. Up to 8 shapes.
typedef struct { int x, y, w, h, r; uint16_t color; } lcd_shape_t;
void lcd_round_layers(int x, int y, int w, int h, uint16_t bg, const lcd_shape_t *shapes, int n);

// Single drawing task. Bracket each update, including the first black frame,
// with begin/end. End waits for DMA then publishes changed pixels atomically.
// Optional changed reports whether this frame drew anything. Abort discards
// buffered edits. In direct mode abort only drains already issued transfers.
esp_err_t lcd_begin_frame(void);
esp_err_t lcd_end_frame(bool *changed);
void lcd_abort_frame(void);

// Allocate working and published RGB565 frames in PSRAM.
// A failed allocation leaves direct drawing active.
esp_err_t lcd_enable_framebuffer(void);

// Copy the current screen (RGB565, normal byte order, 320x240) into dst. Waits up to
// timeout_ms for publication or another snapshot copy, never for rendering or DMA,
// so a half-drawn widget is never captured. Safe to call from another task. Needs the
// framebuffer and a successful first flush. Returns ESP_ERR_INVALID_STATE before then,
// ESP_ERR_TIMEOUT if the wait expires, or the latched display error if presentation failed.
esp_err_t lcd_snapshot(uint16_t *dst, int timeout_ms);
// Same, with the rows in reverse order (last row first), as a bottom-up BMP stores them.
esp_err_t lcd_snapshot_bottom_up(uint16_t *dst, int timeout_ms);
// Timing of the last lcd_snapshot()/lcd_snapshot_bottom_up() call, in microseconds: waiting for the frame lock, and the
// copy with byte swap. Both 0 if it returned before taking the lock.
void lcd_snapshot_timing(int64_t *wait_us, int64_t *copy_us);

// Drain queued DMA without publishing an open frame. Returns latched errors.
esp_err_t lcd_flush(void);

// Panel gamma curves: 0 Espressif (loaded at init), 1 Freenove, 2 Adafruit.
#define LCD_GAMMA_UNKNOWN (-1)
int lcd_gamma_count(void);
const char *lcd_gamma_name(int curve);
int lcd_get_gamma(void);
esp_err_t lcd_set_gamma(int curve);

// Number of display windows opened since initialization (for benchmarking).
uint32_t lcd_window_count(void);

// Optional timing observer. Install before starting the HTTP server or drawing.
// Invoked in the caller's task, sometimes under the frame lock. Must never block.
typedef enum {
    LCD_DMA_WAIT, LCD_FRAME_WAIT, LCD_FRAME_HOLD, LCD_SNAPSHOT_WAIT, LCD_SNAPSHOT_COPY,
    LCD_RENDER, LCD_TRANSFER_ERROR, LCD_METRIC_COUNT
} lcd_metric_t;
void lcd_set_observer(void (*observer)(lcd_metric_t metric, int64_t value));
