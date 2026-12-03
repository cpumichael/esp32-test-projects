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
#define QUEUE_DEPTH 4
#define DRAW_TIMEOUT_MS 100
// At 80 MHz, 512 pixels cost about the same as opening another small SPI window.
#define MERGE_OVERDRAW_PIXELS 512

#define ILI9341_CASET  0x2A
#define ILI9341_RASET  0x2B
#define ILI9341_RAMWR  0x2C

// Drawing streams pixels into a window: changed CASET/RASET ranges and one RAMWR, then
// colour transfers with no command (lcd_cmd = -1). esp_lcd queues those without waiting,
// so the chunks go out back to back. Two DMA buffers let the CPU render the next band
// while the previous one is being sent. Transfers complete in order, so a buffer is free
// once the completion count reaches the sequence number of its last transfer.
static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;
static uint16_t *s_bufs[2];             // DMA buffers, RGB565 byte-swapped for SPI
static uint32_t s_buf_seq[2];           // s_queued after the last transfer from each buffer
static int s_cur;                       // buffer used last
static uint32_t s_queued;               // colour transfers queued
static uint32_t s_completed;            // completions consumed from s_done
static bool s_first;                    // next transfer starts the window (sends RAMWR)
static SemaphoreHandle_t s_done;        // counting: given once per completed colour transfer
static esp_err_t s_draw_error;
static uint32_t s_window_count;
static uint16_t *s_frame;

typedef struct {
    int left, top, right, bottom;  // exclusive right and bottom
} lcd_region_t;

static lcd_region_t s_dirty;

typedef struct {
    int start;
    int end;
} lcd_range_t;

static lcd_range_t s_columns = { .start = -1 };
static lcd_range_t s_rows = { .start = -1 };

static bool on_trans_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_done, &woken);
    return woken == pdTRUE;
}

static bool fail(esp_err_t err)
{
    // Stop drawing for good so a late DMA completion cannot race reuse of a buffer.
    s_draw_error = err;
    ESP_LOGE(TAG, "LCD transfer failed: %s", esp_err_to_name(err));
    return false;
}

// Wait until every transfer up to sequence number `seq` has completed.
static bool wait_seq(uint32_t seq)
{
    while ((int32_t)(s_completed - seq) < 0) {
        if (xSemaphoreTake(s_done, pdMS_TO_TICKS(DRAW_TIMEOUT_MS)) != pdTRUE) {
            return fail(ESP_ERR_TIMEOUT);
        }
        s_completed++;
    }
    return true;
}

// Switch to the other buffer and wait until the DMA is done with it.
static uint16_t *next_buf(void)
{
    s_cur ^= 1;
    return wait_seq(s_buf_seq[s_cur]) ? s_bufs[s_cur] : NULL;
}

static bool set_range(lcd_range_t *range, int command, int start, int end)
{
    if (range->start == start && range->end == end) return true;

    const uint8_t params[] = { start >> 8, start & 0xff, end >> 8, end & 0xff };
    esp_err_t err = esp_lcd_panel_io_tx_param(s_io, command, params, sizeof(params));
    if (err != ESP_OK) return fail(err);
    *range = (lcd_range_t){ start, end };
    return true;
}

// Set the drawing window; the following send() calls fill it left to right, top to bottom.
static bool begin(int x, int y, int w, int h)
{
    // Even with both ranges cached, the next RAMWR drains the ESP-IDF queue.
    if (!wait_seq(s_queued) ||
        !set_range(&s_columns, ILI9341_CASET, x, x + w - 1) ||
        !set_range(&s_rows, ILI9341_RASET, y, y + h - 1)) return false;

    s_first = true;
    s_window_count++;
    return true;
}

// Queue pixels from the current buffer, waiting only if all queue slots are in flight.
static bool send(int pixels)
{
    if (s_queued - s_completed >= QUEUE_DEPTH && !wait_seq(s_completed + 1)) return false;

    esp_err_t err = esp_lcd_panel_io_tx_color(s_io, s_first ? ILI9341_RAMWR : -1,
                                              s_bufs[s_cur], pixels * sizeof(uint16_t));
    if (err != ESP_OK) return fail(err);
    s_first = false;
    s_buf_seq[s_cur] = ++s_queued;
    return true;
}

static inline uint16_t swap16(uint16_t c)
{
    return (uint16_t)((c >> 8) | (c << 8));  // SPI sends the high byte first
}

static void fill16(uint16_t *dst, uint16_t c, int n)
{
    // Two pixels per 32-bit store; the buffers are 4-byte aligned and have room for n + 1.
    uint32_t *p = (uint32_t *)dst;
    const uint32_t cc = c | ((uint32_t)c << 16);
    for (int i = 0; i < (n + 1) / 2; i++) {
        p[i] = cc;
    }
}

static bool present_region(lcd_region_t region, const uint16_t *pixels, int stride)
{
    int width = region.right - region.left;
    int max_rows = BUF_PIXELS / width;
    for (int row = 0; row < region.bottom - region.top; row += max_rows) {
        uint16_t *buf = next_buf();
        if (!buf) return false;
        int rows = region.bottom - region.top - row;
        if (rows > max_rows) rows = max_rows;
        if (width == stride) {
            memcpy(buf, &pixels[row * stride], rows * width * sizeof(*buf));
        } else {
            for (int i = 0; i < rows; i++) {
                memcpy(&buf[i * width], &pixels[(row + i) * stride], width * sizeof(*buf));
            }
        }
        // Re-address each band. An interrupted SPI write can leave the panel's
        // GRAM cursor out of step with the framebuffer on the next transaction.
        if (!begin(region.left, region.top + row, width, rows) || !send(rows * width)) return false;
    }
    return true;
}

static bool present_dirty(void)
{
    const lcd_region_t region = s_dirty;
    if (region.left == region.right) return true;
    if (!present_region(region, &s_frame[region.top * LCD_W + region.left], LCD_W)) return false;
    s_dirty = (lcd_region_t){0};
    return true;
}

static int region_pixels(lcd_region_t region)
{
    return (region.right - region.left) * (region.bottom - region.top);
}

// Merge nearby writes. Stage a distant region before the next draw to avoid sending the gap.
static bool mark_dirty(lcd_region_t region)
{
    if (s_dirty.right == s_dirty.left) {
        s_dirty = region;
        return true;
    }
    lcd_region_t merged = {
        .left = region.left < s_dirty.left ? region.left : s_dirty.left,
        .top = region.top < s_dirty.top ? region.top : s_dirty.top,
        .right = region.right > s_dirty.right ? region.right : s_dirty.right,
        .bottom = region.bottom > s_dirty.bottom ? region.bottom : s_dirty.bottom,
    };
    if (region_pixels(merged) <= region_pixels(s_dirty) + region_pixels(region) + MERGE_OVERDRAW_PIXELS) {
        s_dirty = merged;
    } else {
        if (!present_dirty()) return false;
        s_dirty = region;
    }
    return true;
}

esp_err_t lcd_flush(void)
{
    if (s_draw_error == ESP_OK && present_dirty()) wait_seq(s_queued);
    return s_draw_error;
}

esp_err_t lcd_enable_framebuffer(void)
{
    if (!s_panel) return ESP_ERR_INVALID_STATE;
    esp_err_t err = lcd_flush();
    if (err != ESP_OK || s_frame) return err;

    // Keep pixels in the panel's byte order so staging each row is a plain copy.
    s_frame = heap_caps_calloc(LCD_W * LCD_H, sizeof(*s_frame), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_frame) return ESP_ERR_NO_MEM;
    s_dirty = (lcd_region_t){ 0, 0, LCD_W, LCD_H };
    return ESP_OK;
}

uint32_t lcd_window_count(void) { return s_window_count; }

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

    s_done = xSemaphoreCreateCounting(1024, 0);
    for (int i = 0; i < 2; i++) {
        s_bufs[i] = heap_caps_malloc(BUF_PIXELS * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    }
    if (!s_done || !s_bufs[0] || !s_bufs[1]) {
        return ESP_ERR_NO_MEM;
    }

    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = BOARD_LCD_DC_GPIO,
        .cs_gpio_num = BOARD_LCD_CS_GPIO,
        .pclk_hz = BOARD_LCD_SPI_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = QUEUE_DEPTH,
        .on_color_trans_done = on_trans_done,
    };
    err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &s_io);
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
    err = esp_lcd_new_panel_ili9341(s_io, &panel_cfg, &s_panel);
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

    s_columns.start = -1;
    s_rows.start = -1;
    lcd_fill(LCD_BLACK);  // clear RAM garbage before the panel and backlight come on
    err = lcd_flush();
    if (err != ESP_OK) return err;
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
    uint16_t pixel = swap16(color);
    if (s_frame) {
        if (!mark_dirty((lcd_region_t){ x, y, x + w, y + h })) return;
        if (w == LCD_W) {
            fill16(&s_frame[y * LCD_W], pixel, w * h);
        } else {
            for (int row = y; row < y + h; row++) {
                uint16_t *dst = &s_frame[row * LCD_W + x];
                for (int col = 0; col < w; col++) dst[col] = pixel;
            }
        }
        return;
    }
    int lines = BUF_PIXELS / w;
    if (lines > h) lines = h;
    uint16_t *buf = next_buf();
    if (!buf) return;
    fill16(buf, pixel, w * lines);
    // The buffer holds one solid colour, so every chunk reuses it without waiting.
    if (!begin(x, y, w, h)) return;
    for (int left = h; left > 0; left -= lines) {
        if (!send(w * (left < lines ? left : lines))) return;
    }
}

void lcd_fill(uint16_t color)
{
    lcd_rect(0, 0, LCD_W, LCD_H, color);
}

esp_err_t lcd_draw_rgb565_frame(const uint16_t *pixels, size_t size_bytes)
{
    if (!s_panel) return ESP_ERR_INVALID_STATE;
    if (s_draw_error != ESP_OK) return s_draw_error;
    if (!pixels || size_bytes != LCD_W * LCD_H * sizeof(*pixels)) return ESP_ERR_INVALID_ARG;

    const lcd_region_t screen = { 0, 0, LCD_W, LCD_H };
    if (s_frame) {
        memcpy(s_frame, pixels, size_bytes);
        s_dirty = screen;
    } else {
        present_region(screen, pixels, LCD_W);
    }
    return s_draw_error;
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

static void render_text_rows(uint16_t *pixels, int stride, int width, int rows, int glyph_y,
                             unsigned offset, const char *s, int scale, uint16_t f, uint16_t b)
{
    const int cw = FONT5X7_ADVANCE * scale;
    int prev_gy = -1;
    for (int py = 0; py < rows; py++) {
        uint16_t *dst = &pixels[py * stride];
        int gy = (glyph_y + py) / scale;
        if (gy == prev_gy) {
            // Vertical scaling: same glyph row as the line above.
            memcpy(dst, dst - stride, width * sizeof(uint16_t));
            continue;
        }
        prev_gy = gy;
        const int mask = 1 << gy;
        const char *character = s + offset / cw;
        int cell_x = (int)(offset % cw);
        for (int dx = 0; dx < width; character++) {
            const uint8_t *glyph = font5x7_glyph(*character);
            int sub = cell_x % scale;
            for (int col = cell_x / scale; col < FONT5X7_ADVANCE && dx < width; col++) {
                uint16_t v = col < FONT5X7_W && (glyph[col] & mask) ? f : b;
                int run = scale - sub;
                if (run > width - dx) run = width - dx;
                while (run--) dst[dx++] = v;
                sub = 0;
            }
            cell_x = 0;
        }
    }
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
    const unsigned offset = (unsigned)((int64_t)left - x);
    uint16_t f = swap16(fg), b = swap16(bg);

    if (s_frame) {
        if (mark_dirty((lcd_region_t){ left, top, right, bottom })) {
            render_text_rows(&s_frame[top * LCD_W + left], LCD_W, width, bottom - top,
                             top - y, offset, s, scale, f, b);
        }
        return next_x;
    }
    const int max_rows = BUF_PIXELS / width;
    if (!begin(left, top, width, bottom - top)) return next_x;
    // Render in horizontal bands, alternating buffers so rendering overlaps the DMA.
    for (int row = top; row < bottom; row += max_rows) {
        int rows = bottom - row < max_rows ? bottom - row : max_rows;
        uint16_t *buf = next_buf();
        if (!buf) break;
        render_text_rows(buf, width, width, rows, row - y, offset, s, scale, f, b);
        if (!send(rows * width)) break;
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
esp_err_t lcd_draw_rgb565_frame(const uint16_t *pixels, size_t size_bytes) { return ESP_ERR_NOT_SUPPORTED; }
void lcd_rect(int x, int y, int w, int h, uint16_t color) {}
void lcd_frame(int x, int y, int w, int h, int t, uint16_t color) {}
int lcd_text(int x, int y, const char *s, int scale, uint16_t fg, uint16_t bg) { return x; }
int lcd_text_width(const char *s, int scale) { return 0; }
esp_err_t lcd_enable_framebuffer(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t lcd_flush(void) { return ESP_ERR_NOT_SUPPORTED; }
uint32_t lcd_window_count(void) { return 0; }

#endif
