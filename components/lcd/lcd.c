#include <limits.h>
#include <string.h>
#include "lcd.h"
#include "board.h"
#include "esp_log.h"

static const char *TAG = "lcd";

#if CONFIG_BOARD_LCD_ILI9341

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "font5x7.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define LCD_HOST    SPI2_HOST
#define LCD_W       320          // landscape (panel is 240x320 portrait, rotated with swap_xy)
#define LCD_H       240
#define BUF_LINES   20
#define BUF_PIXELS  (LCD_W * BUF_LINES)
#define DRAW_TIMEOUT_MS 100

static esp_lcd_panel_handle_t s_panel;
static uint16_t *s_buf;                 // DMA buffer, RGB565 byte-swapped for SPI
static SemaphoreHandle_t s_done;        // given when the DMA transfer of s_buf finishes
static esp_err_t s_draw_error;

static bool on_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_done, &woken);
    return woken == pdTRUE;
}

// Send s_buf (w*h pixels) to the panel and wait until the DMA is done with it.
static bool push(int x, int y, int w, int h)
{
    s_draw_error = esp_lcd_panel_draw_bitmap(s_panel, x, y, x + w, y + h, s_buf);
    // The ILI9341 driver can also report success when color submission failed.
    if (s_draw_error == ESP_OK && xSemaphoreTake(s_done, pdMS_TO_TICKS(DRAW_TIMEOUT_MS)) != pdTRUE) {
        s_draw_error = ESP_ERR_TIMEOUT;
    }
    if (s_draw_error != ESP_OK) {
        // Stop drawing so a late DMA completion cannot race reuse of s_buf.
        ESP_LOGE(TAG, "LCD transfer failed: %s", esp_err_to_name(s_draw_error));
        return false;
    }
    return true;
}

static inline uint16_t swap16(uint16_t c)
{
    return (uint16_t)((c >> 8) | (c << 8));  // SPI sends the high byte first
}

esp_err_t lcd_init(void)
{
    const spi_bus_config_t bus = {
        .sclk_io_num = BOARD_LCD_SCLK_GPIO,
        .mosi_io_num = BOARD_LCD_MOSI_GPIO,
        .miso_io_num = BOARD_LCD_MISO_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = BUF_PIXELS * sizeof(uint16_t),
    };
    esp_err_t err = spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SPI bus init failed: %s", esp_err_to_name(err));
        return err;
    }

    s_done = xSemaphoreCreateBinary();
    s_buf = heap_caps_malloc(BUF_PIXELS * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!s_done || !s_buf) {
        return ESP_ERR_NO_MEM;
    }

    esp_lcd_panel_io_handle_t io;
    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = BOARD_LCD_DC_GPIO,
        .cs_gpio_num = BOARD_LCD_CS_GPIO,
        .pclk_hz = BOARD_LCD_SPI_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 4,
        .on_color_trans_done = on_trans_done,
    };
    err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &io);
    if (err != ESP_OK) {
        return err;
    }

    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = BOARD_LCD_RST_GPIO,
#if CONFIG_BOARD_LCD_BGR
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
#else
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
#endif
        .bits_per_pixel = 16,
    };
    err = esp_lcd_new_panel_ili9341(io, &panel_cfg, &s_panel);
    if (err == ESP_OK) err = esp_lcd_panel_reset(s_panel);
    if (err == ESP_OK) err = esp_lcd_panel_init(s_panel);
#if CONFIG_BOARD_LCD_INVERT
    if (err == ESP_OK) err = esp_lcd_panel_invert_color(s_panel, true);
#endif
    // Landscape, matching Freenove's TFT_eSPI setRotation(1).
    if (err == ESP_OK) err = esp_lcd_panel_swap_xy(s_panel, true);
    if (err == ESP_OK) err = esp_lcd_panel_mirror(s_panel, false, false);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ILI9341 init failed: %s", esp_err_to_name(err));
        return err;
    }

    lcd_fill(LCD_BLACK);  // clear RAM garbage before the panel and backlight come on
    if (s_draw_error != ESP_OK) return s_draw_error;
    err = esp_lcd_panel_disp_on_off(s_panel, true);
    if (err != ESP_OK) return err;

    if (BOARD_LCD_BL_GPIO >= 0) {
        gpio_reset_pin(BOARD_LCD_BL_GPIO);
        gpio_set_direction(BOARD_LCD_BL_GPIO, GPIO_MODE_OUTPUT);
    }
    lcd_backlight(true);

    ESP_LOGI(TAG, "ILI9341 %dx%d ready, SPI %d MHz", LCD_W, LCD_H, BOARD_LCD_SPI_HZ / 1000000);
    return ESP_OK;
}

int lcd_width(void)  { return LCD_W; }
int lcd_height(void) { return LCD_H; }

void lcd_backlight(bool on)
{
    if (BOARD_LCD_BL_GPIO >= 0) {
#if CONFIG_BOARD_LCD_BL_ACTIVE_HIGH
        gpio_set_level(BOARD_LCD_BL_GPIO, on);
#else
        gpio_set_level(BOARD_LCD_BL_GPIO, !on);
#endif
    }
}

void lcd_rect(int x, int y, int w, int h, uint16_t color)
{
    // Clip to the screen.
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_W) w = LCD_W - x;
    if (y + h > LCD_H) h = LCD_H - y;
    if (w <= 0 || h <= 0 || s_draw_error != ESP_OK) {
        return;
    }
    int lines = BUF_PIXELS / w;
    if (lines > h) lines = h;
    uint16_t c = swap16(color);
    for (int i = 0; i < w * lines; i++) {
        s_buf[i] = c;
    }
    for (int row = y; row < y + h; row += lines) {
        int n = (y + h - row < lines) ? y + h - row : lines;
        if (!push(x, row, w, n)) return;
    }
}

void lcd_fill(uint16_t color)
{
    lcd_rect(0, 0, LCD_W, LCD_H, color);
}

void lcd_frame(int x, int y, int w, int h, int t, uint16_t color)
{
    lcd_rect(x, y, w, t, color);
    lcd_rect(x, y + h - t, w, t, color);
    lcd_rect(x, y + t, t, h - 2 * t, color);
    lcd_rect(x + w - t, y + t, t, h - 2 * t, color);
}

static int text_scale(int scale)
{
    // Use scale 1 when a single scaled character would exceed the DMA buffer.
    if (scale < 1 || scale > BUF_PIXELS / (FONT5X7_ADVANCE * FONT5X7_H) / scale) return 1;
    return scale;
}

int lcd_text(int x, int y, const char *s, int scale, uint16_t fg, uint16_t bg)
{
    scale = text_scale(scale);
    const int cw = FONT5X7_ADVANCE * scale, ch = FONT5X7_H * scale;
    const int64_t end = (int64_t)x + (int64_t)strlen(s) * cw;
    const int next_x = end > INT_MAX ? INT_MAX : (int)end;
    if (s_draw_error != ESP_OK || !*s || x >= LCD_W || end <= 0 || y >= LCD_H || y <= -ch) {
        return next_x;
    }

    const int left = x < 0 ? 0 : x;
    const int right = end > LCD_W ? LCD_W : (int)end;
    const int top = y < 0 ? 0 : y;
    const int bottom = y + ch > LCD_H ? LCD_H : y + ch;
    const int width = right - left;
    const int max_rows = BUF_PIXELS / width;
    const unsigned offset = (unsigned)((int64_t)left - x);
    uint16_t f = swap16(fg), b = swap16(bg);

    // Small labels fit in one window. Render larger labels in horizontal bands.
    for (int row = top; row < bottom; row += max_rows) {
        int rows = bottom - row < max_rows ? bottom - row : max_rows;
        const char *character = s + offset / cw;
        int cell_x = (int)(offset % cw);
        for (int dx = 0; dx < width; character++) {
            int cols = cw - cell_x;
            if (cols > width - dx) cols = width - dx;
            const uint8_t *glyph = font5x7_glyph(*character);
            for (int py = 0; py < rows; py++) {
                int mask = 1 << ((row + py - y) / scale);
                uint16_t *dst = &s_buf[py * width + dx];
                for (int px = 0; px < cols; px++) {
                    int col = (cell_x + px) / scale;
                    dst[px] = col < FONT5X7_W && (glyph[col] & mask) ? f : b;
                }
            }
            dx += cols;
            cell_x = 0;
        }
        if (!push(left, row, width, rows)) break;
    }
    return next_x;
}

int lcd_text_width(const char *s, int scale)
{
    scale = text_scale(scale);
    if (!*s) return 0;
    int64_t width = (int64_t)strlen(s) * FONT5X7_ADVANCE * scale - scale;
    return width > INT_MAX ? INT_MAX : (int)width;
}

#else  // no built-in LCD on this board

esp_err_t lcd_init(void)
{
    ESP_LOGE(TAG, "Board '%s' has no built-in LCD (CONFIG_BOARD_LCD_ILI9341 not set)", BOARD_NAME);
    return ESP_ERR_NOT_SUPPORTED;
}
int lcd_width(void) { return 0; }
int lcd_height(void) { return 0; }
void lcd_backlight(bool on) {}
void lcd_fill(uint16_t color) {}
void lcd_rect(int x, int y, int w, int h, uint16_t color) {}
void lcd_frame(int x, int y, int w, int h, int t, uint16_t color) {}
int lcd_text(int x, int y, const char *s, int scale, uint16_t fg, uint16_t bg) { return x; }
int lcd_text_width(const char *s, int scale) { return 0; }

#endif
