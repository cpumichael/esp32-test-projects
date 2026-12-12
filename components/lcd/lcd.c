#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "lcd.h"
#include "board.h"
#include "esp_log.h"
#include "soc/soc_caps.h"

static const char *TAG = "lcd";

static void (*observe)(lcd_metric_t, int64_t);

void lcd_set_observer(void (*observer)(lcd_metric_t, int64_t))
{
    observe = observer;
}

#if CONFIG_BOARD_LCD_ILI9341

#include <stdatomic.h>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include <math.h>
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "font5x7.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define LCD_HOST    SPI2_HOST
#define LCD_W       320          // landscape (panel is 240x320 portrait, rotated with swap_xy)
#define LCD_H       240
#define BUF_LINES   20
#define BUF_PIXELS  (LCD_W * BUF_LINES)
#define QUEUE_DEPTH 4
#define DRAW_TIMEOUT_MS 100
// At 80 MHz, 512 pixels cost about the same as opening another small SPI window.
#define MERGE_OVERDRAW_PIXELS 512
#define MAX_DIRTY_REGIONS 4
#define BURST_MAX_HZ 40000000
#define BANDS_PER_BURST 2
#define DRAW_BAND_PIXELS 2048    // band size for row-rendered shapes (bitmaps, AA text, rounded rects)

#define ILI9341_CASET  0x2A
#define ILI9341_RASET  0x2B
#define ILI9341_RAMWR  0x2C

// Drawing streams pixels into a window: changed CASET/RASET ranges and one RAMWR, then
// color transfers with no command (lcd_cmd = -1). esp_lcd queues those without waiting,
// so the chunks go out back to back. Two DMA buffers let the CPU render the next band
// while the previous one is being sent. Transfers complete in order, so a buffer is free
// once the completion count reaches the sequence number of its last transfer.
static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;
static bool s_bus_owned;
static bool s_ready;
static int s_gamma = LCD_GAMMA_UNKNOWN;
static uint16_t *s_bufs[2];             // DMA buffers, RGB565 byte-swapped for SPI
static uint32_t s_buf_seq[2];           // s_queued after the last transfer from each buffer
static int s_cur;                       // buffer used last
static uint32_t s_queued;               // color transfers queued
static uint32_t s_completed;            // completions consumed from s_done
static bool s_first;                    // next transfer starts the window (sends RAMWR)
static SemaphoreHandle_t s_done;        // counting: given once per completed color transfer
static _Atomic esp_err_t s_draw_error;
static uint32_t s_window_count;
static uint16_t *s_frame;
static atomic_bool s_frame_available;
static bool s_frame_presented;     // guarded by s_frame_lock
// Only the display task writes s_frame and the dirty list. Snapshot readers
// see the last completed publication, even during rendering and DMA.
static uint16_t *s_published;
static bool s_open;
static int64_t s_render_start;
static uint32_t s_initial_windows;
static SemaphoreHandle_t s_frame_lock;

typedef struct {
    int left, top, right, bottom;  // exclusive right and bottom
} lcd_region_t;

static lcd_region_t s_dirty[MAX_DIRTY_REGIONS];
static int s_dirty_count;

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
    if (observe) observe(LCD_TRANSFER_ERROR, err);
    ESP_LOGE(TAG, "LCD transfer failed: %s", esp_err_to_name(err));
    return false;
}

// Wait until every transfer up to sequence number `seq` has completed.
static bool wait_seq(uint32_t seq)
{
    while ((int32_t)(s_completed - seq) < 0) {
        int64_t start = esp_timer_get_time();
        if (xSemaphoreTake(s_done, pdMS_TO_TICKS(DRAW_TIMEOUT_MS)) != pdTRUE) {
            if (observe) observe(LCD_DMA_WAIT, esp_timer_get_time() - start);
            return fail(ESP_ERR_TIMEOUT);
        }
        if (observe) observe(LCD_DMA_WAIT, esp_timer_get_time() - start);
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
    const int width = region.right - region.left;
    const int height = region.bottom - region.top;
    const int max_rows = BUF_PIXELS / width;
    // Re-address after a bounded burst to limit how far a lost panel cursor can affect pixels.
    const int burst_rows = max_rows * (BOARD_LCD_SPI_HZ <= BURST_MAX_HZ ? BANDS_PER_BURST : 1);
    for (int start = 0; start < height; start += burst_rows) {
        const int end = start + burst_rows < height ? start + burst_rows : height;
        if (!begin(region.left, region.top + start, width, end - start)) return false;
        for (int row = start; row < end; row += max_rows) {
            uint16_t *buf = next_buf();
            if (!buf) return false;
            const int rows = end - row < max_rows ? end - row : max_rows;
            if (width == stride) {
                memcpy(buf, &pixels[row * stride], rows * width * sizeof(*buf));
            } else {
                for (int i = 0; i < rows; i++) {
                    memcpy(&buf[i * width], &pixels[(row + i) * stride], width * sizeof(*buf));
                }
            }
            if (!send(rows * width)) return false;
        }
    }
    return true;
}

static bool present_dirty(void)
{
    for (int i = 0; i < s_dirty_count; i++) {
        const lcd_region_t region = s_dirty[i];
        if (!present_region(region, &s_frame[region.top * LCD_W + region.left], LCD_W)) return false;
    }
    return true;
}

static int region_pixels(lcd_region_t region)
{
    return (region.right - region.left) * (region.bottom - region.top);
}

static int64_t acquired;

static void frame_lock(void)
{
    int64_t start = esp_timer_get_time();
    xSemaphoreTake(s_frame_lock, portMAX_DELAY);
    acquired = esp_timer_get_time();
    if (observe) observe(LCD_FRAME_WAIT, acquired - start);
}

static void frame_unlock(void)
{
    int64_t elapsed = esp_timer_get_time() - acquired;
    xSemaphoreGive(s_frame_lock);
    if (observe) observe(LCD_FRAME_HOLD, elapsed);
}

static bool mark_dirty(lcd_region_t region)
{
    if (!s_open) return fail(ESP_ERR_INVALID_STATE);
    for (int i = 0; i < s_dirty_count;) {
        const lcd_region_t dirty = s_dirty[i];
        const lcd_region_t merged = {
            .left = region.left < dirty.left ? region.left : dirty.left,
            .top = region.top < dirty.top ? region.top : dirty.top,
            .right = region.right > dirty.right ? region.right : dirty.right,
            .bottom = region.bottom > dirty.bottom ? region.bottom : dirty.bottom,
        };
        if (region_pixels(merged) <= region_pixels(dirty) + region_pixels(region) + MERGE_OVERDRAW_PIXELS) {
            region = merged;
            s_dirty[i] = s_dirty[--s_dirty_count];
            i = 0;   // the larger region may now merge with an earlier entry
        } else {
            i++;
        }
    }
    // Do not publish or start DMA mid-frame. At capacity, grow the
    // rectangle that adds the fewest pixels to the transfer.
    if (s_dirty_count == MAX_DIRTY_REGIONS) {
        int best = 0, cost = INT_MAX;
        lcd_region_t combined = region;
        for (int i = 0; i < s_dirty_count; i++) {
            lcd_region_t r = s_dirty[i];
            if (region.left < r.left) r.left = region.left;
            if (region.top < r.top) r.top = region.top;
            if (region.right > r.right) r.right = region.right;
            if (region.bottom > r.bottom) r.bottom = region.bottom;
            int added = region_pixels(r) - region_pixels(s_dirty[i]);
            if (added < cost) {
                best = i;
                cost = added;
                combined = r;
            }
        }
        s_dirty[best] = combined;
        return true;
    }
    s_dirty[s_dirty_count++] = region;
    return true;
}

esp_err_t lcd_begin_frame(void)
{
    if (!s_ready || s_open) return ESP_ERR_INVALID_STATE;
    if (s_draw_error != ESP_OK) return s_draw_error;
    s_open = true;
    s_initial_windows = s_window_count;
    s_render_start = esp_timer_get_time();
    return ESP_OK;
}

static void copy_regions(uint16_t *dst, const uint16_t *src)
{
    for (int i = 0; i < s_dirty_count; ++i) {
        lcd_region_t r = s_dirty[i];
        for (int y = r.top; y < r.bottom; y++) {
            int pos = y * LCD_W + r.left;
            memcpy(dst + pos, src + pos, (r.right - r.left) * sizeof(*dst));
        }
    }
}

esp_err_t lcd_flush(void)
{
    if (!s_ready) return ESP_ERR_INVALID_STATE;
    if (s_draw_error == ESP_OK) wait_seq(s_queued);
    return s_draw_error;
}

esp_err_t lcd_end_frame(bool *changed)
{
    if (!s_open) return ESP_ERR_INVALID_STATE;
    s_open = false;
    bool dirty = s_dirty_count || s_window_count != s_initial_windows;
    if (changed) *changed = dirty;
    if (dirty && observe) observe(LCD_RENDER, esp_timer_get_time() - s_render_start);
    if (s_draw_error == ESP_OK && present_dirty() && lcd_flush() == ESP_OK && s_dirty_count) {
        frame_lock();
        copy_regions(s_published, s_frame);
        s_frame_presented = true;
        frame_unlock();
    }
    s_dirty_count = 0;
    return s_draw_error;
}

void lcd_abort_frame(void)
{
    if (!s_open) return;
    s_open = false;
    if (!s_frame) {
        lcd_flush();
        return;
    }
    // The UI is the only writer of both buffers. Concurrent readers are safe.
    copy_regions(s_frame, s_published);
    s_dirty_count = 0;
    if (!s_frame_presented) {
        s_dirty[0] = (lcd_region_t){ 0, 0, LCD_W, LCD_H };
        s_dirty_count = 1;
    }
}

// Written and read only by the snapshot caller (one HTTP task), so no locking.
static int64_t s_snap_wait_us, s_snap_copy_us;

static esp_err_t snapshot(uint16_t *dst, int timeout_ms, bool bottom_up)
{
    s_snap_wait_us = s_snap_copy_us = 0;
    if (!dst) return ESP_ERR_INVALID_ARG;
    if (!atomic_load_explicit(&s_frame_available, memory_order_acquire)) return ESP_ERR_INVALID_STATE;
    const int64_t t0 = esp_timer_get_time();
    if (xSemaphoreTake(s_frame_lock, pdMS_TO_TICKS(timeout_ms < 0 ? 0 : timeout_ms)) != pdTRUE) {
        s_snap_wait_us = esp_timer_get_time() - t0;
        if (observe) observe(LCD_SNAPSHOT_WAIT, s_snap_wait_us);
        return ESP_ERR_TIMEOUT;
    }
    const int64_t t1 = esp_timer_get_time();
    esp_err_t err = s_draw_error;
    if (err == ESP_OK && !s_frame_presented) err = ESP_ERR_INVALID_STATE;
    if (err == ESP_OK && !bottom_up) {
        for (int i = 0; i < LCD_W * LCD_H; i++) dst[i] = swap16(s_published[i]);
    } else if (err == ESP_OK) {
        for (int y = 0; y < LCD_H; y++) {
            const uint16_t *src = &s_published[y * LCD_W];
            uint16_t *out = &dst[(LCD_H - 1 - y) * LCD_W];
            for (int x = 0; x < LCD_W; x++) out[x] = swap16(src[x]);
        }
    }
    xSemaphoreGive(s_frame_lock);
    s_snap_wait_us = t1 - t0;
    s_snap_copy_us = esp_timer_get_time() - t1;
    if (observe) {
        observe(LCD_SNAPSHOT_WAIT, s_snap_wait_us);
        observe(LCD_SNAPSHOT_COPY, s_snap_copy_us);
    }
    return err;
}

esp_err_t lcd_snapshot(uint16_t *dst, int timeout_ms) { return snapshot(dst, timeout_ms, false); }
esp_err_t lcd_snapshot_bottom_up(uint16_t *dst, int timeout_ms) { return snapshot(dst, timeout_ms, true); }

void lcd_snapshot_timing(int64_t *wait_us, int64_t *copy_us)
{
    *wait_us = s_snap_wait_us;
    *copy_us = s_snap_copy_us;
}

esp_err_t lcd_enable_framebuffer(void)
{
    if (!s_ready) return ESP_ERR_INVALID_STATE;
    esp_err_t err = lcd_flush();
    if (err != ESP_OK || s_frame) return err;

    // Keep pixels in the panel's byte order so staging each row is a plain copy.
    if (!s_frame_lock && !(s_frame_lock = xSemaphoreCreateMutex())) return ESP_ERR_NO_MEM;
    s_frame = heap_caps_calloc(LCD_W * LCD_H, sizeof(*s_frame), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_published = heap_caps_calloc(LCD_W * LCD_H, sizeof(*s_published), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_frame || !s_published) {
        free(s_published);
        free(s_frame);
        s_published = s_frame = NULL;
        vSemaphoreDelete(s_frame_lock);
        s_frame_lock = NULL;
        return ESP_ERR_NO_MEM;
    }
    s_dirty[0] = (lcd_region_t){ 0, 0, LCD_W, LCD_H };
    s_dirty_count = 1;
    atomic_store_explicit(&s_frame_available, true, memory_order_release);
    return ESP_OK;
}

uint32_t lcd_window_count(void) { return s_window_count; }

#if CONFIG_BOARD_LCD_ILI9341_ALT_INIT
// Power and VCOM settings from TFT_eSPI's ILI9341_2_DRIVER sequence (see TFT_eSPI issue 1172),
// as used by Freenove for the FNK0104B, with Espressif's gamma curve.
// MADCTL, COLMOD, SLPOUT and DISPON are sent by the esp_lcd driver itself.
static const ili9341_lcd_init_cmd_t s_alt_init[] = {
    { 0xCF, (uint8_t[]){ 0x00, 0xC1, 0x30 }, 3, 0 },               // power control B
    { 0xED, (uint8_t[]){ 0x64, 0x03, 0x12, 0x81 }, 4, 0 },         // power-on sequence
    { 0xE8, (uint8_t[]){ 0x85, 0x00, 0x78 }, 3, 0 },               // driver timing A
    { 0xCB, (uint8_t[]){ 0x39, 0x2C, 0x00, 0x34, 0x02 }, 5, 0 },   // power control A
    { 0xF7, (uint8_t[]){ 0x20 }, 1, 0 },                           // pump ratio
    { 0xEA, (uint8_t[]){ 0x00, 0x00 }, 2, 0 },                     // driver timing B
    { 0xC0, (uint8_t[]){ 0x10 }, 1, 0 },                           // power control 1 (GVDD)
    { 0xC1, (uint8_t[]){ 0x00 }, 1, 0 },                           // power control 2
    { 0xC5, (uint8_t[]){ 0x30, 0x30 }, 2, 0 },                     // VCOM control 1
    { 0xC7, (uint8_t[]){ 0xB7 }, 1, 0 },                           // VCOM control 2
    { 0xB1, (uint8_t[]){ 0x00, 0x1A }, 2, 0 },                     // frame rate
    { 0xB6, (uint8_t[]){ 0x08, 0x82, 0x27 }, 3, 0 },               // display function
    { 0xF2, (uint8_t[]){ 0x00 }, 1, 0 },                           // 3-gamma off
    { 0x26, (uint8_t[]){ 0x01 }, 1, 0 },                           // gamma curve 1
    // Gamma: Espressif's default curve. Freenove's (0F 2A 28 08 0E 08 54 A9 43 0A 0F 00 00 00 00 /
    // 00 15 17 07 11 06 2B 56 3C 05 10 0F 3F 3F 0F) made photos look washed out; the
    // power/VCOM settings above are what remove the shadows on black.
    { 0xE0, (uint8_t[]){ 0x1F, 0x36, 0x36, 0x3A, 0x0C, 0x05, 0x4F, 0x87,
                         0x3C, 0x08, 0x11, 0x35, 0x19, 0x13, 0x00 }, 15, 0 },  // positive gamma
    { 0xE1, (uint8_t[]){ 0x00, 0x09, 0x09, 0x05, 0x13, 0x0A, 0x30, 0x78,
                         0x43, 0x07, 0x0E, 0x0A, 0x26, 0x2C, 0x1F }, 15, 0 },  // negative gamma
};
#define LCD_ALT_INIT 1
static const ili9341_vendor_config_t s_alt_vendor = {
    .init_cmds = s_alt_init,
    .init_cmds_size = sizeof(s_alt_init) / sizeof(s_alt_init[0]),
};
#else
#define LCD_ALT_INIT 0
#endif

// Backlight PWM. 20 kHz is above hearing; 10-bit duty, where 1024 means fully on.
#define BL_MODE     LEDC_LOW_SPEED_MODE
#define BL_TIMER    LEDC_TIMER_3
#define BL_CHANNEL  LEDC_CHANNEL_7
#define BL_HZ       20000
#define BL_BITS     LEDC_TIMER_10_BIT
#define BL_FULL     (1u << 10)
#if CONFIG_BOARD_LCD_BL_ACTIVE_HIGH
#define BL_ON_LEVEL 1
#else
#define BL_ON_LEVEL 0
#endif

static bool s_bl_pwm;            // LEDC set up (else plain GPIO on/off)
static bool s_bl_timer_ready;
static bool s_bl_gpio_ready;
static bool s_bl_on;
static int s_brightness = LCD_DEFAULT_BRIGHTNESS;   // percent, kept while the backlight is off

static esp_err_t bl_release_timer(void)
{
    if (!s_bl_timer_ready) return ESP_OK;
    const ledc_timer_config_t timer = { .speed_mode = BL_MODE, .timer_num = BL_TIMER, .deconfigure = true };
    esp_err_t err = ledc_timer_pause(BL_MODE, BL_TIMER);
    if (err == ESP_OK) err = ledc_timer_config(&timer);
    if (err == ESP_OK) s_bl_timer_ready = false;
    return err;
}

static esp_err_t bl_init(void)
{
    if (BOARD_LCD_BL_GPIO < 0) return ESP_OK;
    const ledc_timer_config_t timer = {
        .speed_mode = BL_MODE,
        .duty_resolution = BL_BITS,
        .timer_num = BL_TIMER,
        .freq_hz = BL_HZ,
#if SOC_LEDC_SUPPORT_XTAL_CLOCK
        // The crystal doesn't change with dynamic frequency scaling (APB does).
        .clk_cfg = LEDC_USE_XTAL_CLK,
#else
        .clk_cfg = LEDC_AUTO_CLK,
#endif
    };
    const ledc_channel_config_t channel = {
        .gpio_num = BOARD_LCD_BL_GPIO,
        .speed_mode = BL_MODE,
        .channel = BL_CHANNEL,
        .timer_sel = BL_TIMER,
        .duty = 0,
#if SOC_LIGHT_SLEEP_SUPPORTED
        // Keep the PWM running through automatic light sleep (the driver keeps its clock
        // source, the crystal here, powered while asleep), so the backlight neither goes dark
        // nor freezes at full on. Without this, LEDC output stops in light sleep.
        .sleep_mode = LEDC_SLEEP_MODE_KEEP_ALIVE,
#endif
#if !CONFIG_BOARD_LCD_BL_ACTIVE_HIGH
        .flags.output_invert = 1,
#endif
    };
    esp_err_t err = ledc_timer_config(&timer);
    if (err == ESP_OK) {
        s_bl_timer_ready = true;
        err = ledc_channel_config(&channel);
    }
    if (err == ESP_OK) {
        s_bl_pwm = true;
        return ESP_OK;
    }
    ESP_LOGW(TAG, "Backlight PWM unavailable (%s); using on/off", esp_err_to_name(err));
    err = bl_release_timer();
    if (err == ESP_OK) err = gpio_reset_pin(BOARD_LCD_BL_GPIO);
    if (err != ESP_OK) return err;
    s_bl_gpio_ready = true;
    // Set the output latch to off before enabling the driver.
    err = gpio_set_level(BOARD_LCD_BL_GPIO, !BL_ON_LEVEL);
    if (err == ESP_OK) err = gpio_set_direction(BOARD_LCD_BL_GPIO, GPIO_MODE_OUTPUT);
    return err;
}

static esp_err_t bl_apply(int percent)
{
    if (BOARD_LCD_BL_GPIO < 0) return ESP_OK;
    if (!s_bl_pwm) {
        const bool on = percent > 0;
        return gpio_set_level(BOARD_LCD_BL_GPIO, on ? BL_ON_LEVEL : !BL_ON_LEVEL);
    }
    // Perceived brightness is non-linear in light output: use a 2.2 gamma curve so the
    // slider steps look even. Keep one PWM step as the floor so 1% isn't off.
    uint32_t duty = 0;
    if (percent > 0) {
        const float level = powf(percent / 100.0f, 2.2f);
        duty = (uint32_t)(level * BL_FULL + 0.5f);
        if (duty < 1) duty = 1;
    }
    esp_err_t err = ledc_set_duty(BL_MODE, BL_CHANNEL, duty);
    return err == ESP_OK ? ledc_update_duty(BL_MODE, BL_CHANNEL) : err;
}

static esp_err_t bl_release(void)
{
    if (s_bl_pwm) {
        const ledc_channel_config_t channel = { .speed_mode = BL_MODE, .channel = BL_CHANNEL, .deconfigure = true };
        esp_err_t err = ledc_channel_config(&channel);
        if (err != ESP_OK) return err;
        s_bl_pwm = false;
        s_bl_gpio_ready = true;
    }
    if (s_bl_gpio_ready) {
        esp_err_t err = gpio_reset_pin(BOARD_LCD_BL_GPIO);
        if (err != ESP_OK) return err;
        s_bl_gpio_ready = false;
    }
    return bl_release_timer();
}

static esp_err_t release_init_resources(void)
{
    const esp_err_t bl_err = bl_release();
    // The SPI I/O deletion also reaps completed transactions. Keep its callback and DMA
    // storage alive if a transfer is still in flight when the bounded wait expires.
    if (s_io && !wait_seq(s_queued)) return s_draw_error;
    if (s_panel) {
        esp_err_t err = esp_lcd_panel_del(s_panel);
        if (err != ESP_OK) return err;
        s_panel = NULL;
    }
    if (s_io) {
        esp_err_t err = esp_lcd_panel_io_del(s_io);
        if (err != ESP_OK) return err;
        s_io = NULL;
    }
    for (int i = 0; i < 2; i++) {
        free(s_bufs[i]);
        s_bufs[i] = NULL;
        s_buf_seq[i] = 0;
    }
    if (s_done) vSemaphoreDelete(s_done);
    s_done = NULL;
    s_queued = s_completed = 0;
    s_cur = 0;
    s_draw_error = ESP_OK;

    if (s_bus_owned) {
        esp_err_t err = spi_bus_free(LCD_HOST);
        if (err != ESP_OK) return err;
        s_bus_owned = false;
    }
    return bl_err;
}

static void draw_rect(int64_t x, int64_t y, int w, int h, uint16_t color);

esp_err_t lcd_init(void)
{
    if (s_ready) return ESP_OK;
    if (s_bus_owned || s_bl_timer_ready || s_bl_gpio_ready) {
        const esp_err_t err = release_init_resources();
        if (err != ESP_OK) return err;
    }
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
    s_bus_owned = true;

    s_done = xSemaphoreCreateCounting(QUEUE_DEPTH, 0);
    if (!s_done) {
        err = ESP_ERR_NO_MEM;
        goto failed;
    }
    for (int i = 0; i < 2; i++) {
        s_bufs[i] = heap_caps_malloc(BUF_PIXELS * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!s_bufs[i]) {
            err = ESP_ERR_NO_MEM;
            goto failed;
        }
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
    if (err != ESP_OK) goto failed;
    // Light sleep isolates pins by default: keep CS high and the bus lines driven so the
    // panel sees no glitches (it keeps its image while the chip sleeps).
    board_gpio_keep_in_sleep(BOARD_LCD_CS_GPIO);
    board_gpio_keep_in_sleep(BOARD_LCD_DC_GPIO);
    board_gpio_keep_in_sleep(BOARD_LCD_SCLK_GPIO);
    board_gpio_keep_in_sleep(BOARD_LCD_MOSI_GPIO);
    board_gpio_keep_in_sleep(BOARD_LCD_RST_GPIO);

    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = BOARD_LCD_RST_GPIO,
#if CONFIG_BOARD_LCD_BGR
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
#else
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
#endif
        .bits_per_pixel = 16,
#if CONFIG_BOARD_LCD_ILI9341_ALT_INIT
        .vendor_config = (void *)&s_alt_vendor,
#endif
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
    if (err != ESP_OK) goto failed;

    s_columns.start = -1;
    s_rows.start = -1;
    draw_rect(0, 0, LCD_W, LCD_H, LCD_BLACK);
    if (s_draw_error != ESP_OK || !wait_seq(s_queued)) {
        err = s_draw_error;
        goto failed;
    }
    err = esp_lcd_panel_disp_on_off(s_panel, true);
    if (err == ESP_OK) err = bl_init();
    if (err == ESP_OK) err = bl_apply(s_brightness);
    if (err != ESP_OK) goto failed;

    s_bl_on = true;
    s_gamma = 0;
    s_ready = true;
    ESP_LOGI(TAG, "ILI9341 %dx%d ready, SPI %d MHz, %s init", LCD_W, LCD_H, BOARD_LCD_SPI_HZ / 1000000,
             LCD_ALT_INIT ? "alternative (Freenove)" : "default");
    return ESP_OK;

failed:
    ESP_LOGE(TAG, "LCD init failed: %s", esp_err_to_name(err));
    const esp_err_t cleanup_err = release_init_resources();
    if (cleanup_err != ESP_OK) ESP_LOGE(TAG, "LCD init cleanup failed: %s", esp_err_to_name(cleanup_err));
    return err;
}

int lcd_width(void)  { return LCD_W; }
int lcd_height(void) { return LCD_H; }

esp_err_t lcd_backlight(bool on)
{
    if (!s_ready) return ESP_ERR_INVALID_STATE;
    const esp_err_t err = bl_apply(on ? s_brightness : 0);
    if (err == ESP_OK) s_bl_on = on;
    return err;
}

static bool s_asleep;

esp_err_t lcd_sleep(bool sleep)
{
    if (!s_ready) return ESP_ERR_INVALID_STATE;
    if (sleep == s_asleep) return ESP_OK;
    esp_err_t err;
    if (sleep) {
        err = lcd_flush();
        if (err == ESP_OK) err = lcd_backlight(false);
        if (err == ESP_OK) err = esp_lcd_panel_disp_on_off(s_panel, false);
        if (err == ESP_OK) err = esp_lcd_panel_disp_sleep(s_panel, true);
        // Asleep once SLPIN went out; on an earlier error, put the backlight back.
        if (err == ESP_OK) s_asleep = true;
        else {
            esp_lcd_panel_disp_on_off(s_panel, true);
            lcd_backlight(true);
        }
    } else {
        err = esp_lcd_panel_disp_sleep(s_panel, false);
        if (err == ESP_OK) s_asleep = false;
        if (err == ESP_OK) err = esp_lcd_panel_disp_on_off(s_panel, true);
        if (err == ESP_OK) err = lcd_backlight(true);
    }
    return err;
}

bool lcd_is_asleep(void)
{
    return s_asleep;
}

esp_err_t lcd_set_brightness(int percent)
{
    if (!s_ready) return ESP_ERR_INVALID_STATE;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    const esp_err_t err = bl_apply(percent);
    if (err == ESP_OK) {
        s_brightness = percent;
        s_bl_on = percent > 0;
    }
    return err;
}

int lcd_get_brightness(void)
{
    if (!s_bl_on || s_brightness == 0) return 0;
    return s_bl_gpio_ready ? 100 : s_brightness;
}

static void draw_rect(int64_t x, int64_t y, int w, int h, uint16_t color)
{
    if (w <= 0 || h <= 0 || s_draw_error != ESP_OK || x >= LCD_W || y >= LCD_H ||
        x + w <= 0 || y + h <= 0) return;
    const int left = x < 0 ? 0 : (int)x;
    const int top = y < 0 ? 0 : (int)y;
    const int right = x + w > LCD_W ? LCD_W : (int)(x + w);
    const int bottom = y + h > LCD_H ? LCD_H : (int)(y + h);
    w = right - left;
    h = bottom - top;
    uint16_t pixel = swap16(color);
    if (s_frame) {
        if (!mark_dirty((lcd_region_t){ left, top, right, bottom })) return;
        if (w == LCD_W) {
            fill16(&s_frame[top * LCD_W], pixel, w * h);
        } else {
            for (int row = top; row < bottom; row++) {
                uint16_t *dst = &s_frame[row * LCD_W + left];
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
    // The buffer holds one solid color, so every chunk reuses it without waiting.
    if (!begin(left, top, w, h)) return;
    for (int left = h; left > 0; left -= lines) {
        if (!send(w * (left < lines ? left : lines))) return;
    }
}

void lcd_rect(int x, int y, int w, int h, uint16_t color)
{
    if (s_ready) draw_rect(x, y, w, h, color);
}

void lcd_fill(uint16_t color)
{
    lcd_rect(0, 0, LCD_W, LCD_H, color);
}

esp_err_t lcd_draw_rgb565_frame(const uint16_t *pixels, size_t size_bytes)
{
    if (!s_ready) return ESP_ERR_INVALID_STATE;
    if (s_draw_error != ESP_OK) return s_draw_error;
    if (!pixels || size_bytes != LCD_W * LCD_H * sizeof(*pixels)) return ESP_ERR_INVALID_ARG;

    const lcd_region_t screen = { 0, 0, LCD_W, LCD_H };
    if (s_frame) {
        if (!s_open) return ESP_ERR_INVALID_STATE;
        memcpy(s_frame, pixels, size_bytes);
        s_dirty[0] = screen;
        s_dirty_count = 1;
    } else {
        present_region(screen, pixels, LCD_W);
    }
    return s_draw_error;
}

void lcd_frame(int x, int y, int w, int h, int t, uint16_t color)
{
    if (!s_ready || w <= 0 || h <= 0 || t <= 0) return;
    if (t >= w - t || t >= h - t) {
        draw_rect(x, y, w, h, color);
        return;
    }
    draw_rect(x, y, w, t, color);
    draw_rect(x, (int64_t)y + h - t, w, t, color);
    draw_rect(x, (int64_t)y + t, t, h - 2 * t, color);
    draw_rect((int64_t)x + w - t, (int64_t)y + t, t, h - 2 * t, color);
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
    if (!s_ready || s_draw_error != ESP_OK || !*s || x >= LCD_W || end <= 0 || y >= LCD_H || y <= -ch) {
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


// ---- Row-based drawing: shared by bitmaps, anti-aliased text and rounded rects ----

// Write the pixels of screen row `y` for columns [x0, x1) to dst (panel byte order).
// With the framebuffer, dst already holds the current pixels (have_pixels) and the
// function may leave pixels alone or blend with them. Direct drawing has no current
// pixels, so the function must write every pixel.
typedef void (*row_fn_t)(uint16_t *dst, int y, int x0, int x1, bool have_pixels, void *ctx);

static void draw_rows(int x, int y, int w, int h, row_fn_t fn, void *ctx)
{
    const int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    const int x1 = x + w > LCD_W ? LCD_W : x + w, y1 = y + h > LCD_H ? LCD_H : y + h;
    if (!s_ready || x0 >= x1 || y0 >= y1 || s_draw_error != ESP_OK) return;
    const int width = x1 - x0;
    if (s_frame) {
        if (!mark_dirty((lcd_region_t){ x0, y0, x1, y1 })) return;
        for (int row = y0; row < y1; row++) {
            fn(&s_frame[row * LCD_W + x0], row, x0, x1, true, ctx);
        }
        return;
    }
    // Small bands (about 2k pixels) so rendering the next band overlaps the DMA of the last.
    int max_rows = DRAW_BAND_PIXELS / width;
    if (max_rows < 1) max_rows = 1;
    if (!begin(x0, y0, width, y1 - y0)) return;
    // Alternate buffers so rendering the next band overlaps the DMA of the last one.
    for (int row = y0; row < y1; row += max_rows) {
        const int rows = y1 - row < max_rows ? y1 - row : max_rows;
        uint16_t *buf = next_buf();
        if (!buf) return;
        for (int i = 0; i < rows; i++) {
            fn(&buf[i * width], row + i, x0, x1, false, ctx);
        }
        if (!send(rows * width)) return;
    }
}

// Blend two RGB565 colors (normal order); alpha 0..32 (32 = all fg).
static inline uint16_t blend565(uint16_t fg, uint16_t bg, unsigned alpha)
{
    uint32_t f = (fg | ((uint32_t)fg << 16)) & 0x07E0F81F;
    uint32_t b = (bg | ((uint32_t)bg << 16)) & 0x07E0F81F;
    uint32_t r = ((((f - b) * alpha) >> 5) + b) & 0x07E0F81F;
    return (uint16_t)(r | (r >> 16));
}

typedef struct { const uint16_t *pixels; int x, y, w; } bitmap_ctx_t;

static void bitmap_row(uint16_t *dst, int y, int x0, int x1, bool have_pixels, void *arg)
{
    const bitmap_ctx_t *c = arg;
    const uint16_t *src = &c->pixels[(y - c->y) * c->w + (x0 - c->x)];
    for (int i = 0; i < x1 - x0; i++) dst[i] = swap16(src[i]);
}

void lcd_bitmap(int x, int y, int w, int h, const uint16_t *pixels)
{
    if (!pixels || w <= 0 || h <= 0) return;
    bitmap_ctx_t c = { pixels, x, y, w };
    draw_rows(x, y, w, h, bitmap_row, &c);
}

typedef struct { const uint8_t *bits; int x, y, stride; uint16_t fg, bg; bool transparent; } bitmap1_ctx_t;

static void bitmap1_row(uint16_t *dst, int y, int x0, int x1, bool have_pixels, void *arg)
{
    const bitmap1_ctx_t *c = arg;
    const uint8_t *row = &c->bits[(y - c->y) * c->stride];
    for (int sx = x0; sx < x1; sx++) {
        int bx = sx - c->x;
        if (row[bx >> 3] & (0x80 >> (bx & 7))) {
            dst[sx - x0] = c->fg;
        } else if (!c->transparent || !have_pixels) {
            dst[sx - x0] = c->bg;
        }
    }
}

void lcd_bitmap1(int x, int y, int w, int h, const uint8_t *bits, uint16_t fg, int bg)
{
    if (!bits || w <= 0 || h <= 0) return;
    bitmap1_ctx_t c = {
        .bits = bits, .x = x, .y = y, .stride = (w + 7) / 8,
        .fg = swap16(fg), .bg = swap16(bg < 0 ? LCD_BLACK : (uint16_t)bg), .transparent = bg < 0,
    };
    draw_rows(x, y, w, h, bitmap1_row, &c);
}

// pal: A4 coverage -> blended pixel. chan: RGB4 coverage -> that channel's bits of the blended
// pixel (same blend565 math, so equal R, G and B coverage gives exactly the pal color).
// Both hold panel byte order; byte swapping commutes with OR, so chan entries OR together.
typedef struct { const char *s; const font_t *f; int x, y; uint16_t pal[16]; uint16_t chan[3][16]; } text_ctx_t;

static inline unsigned nibble(const uint8_t *bits, unsigned index)
{
    return (bits[index >> 1] >> ((index & 1) ? 0 : 4)) & 0x0F;
}

static void text_row(uint16_t *dst, int y, int x0, int x1, bool have_pixels, void *arg)
{
    const text_ctx_t *c = arg;
    const int line_y = y - c->y;
    const int n = x1 - x0;
    for (int i = 0; i < n; i++) dst[i] = c->pal[0];
    int64_t pen = c->x;
    for (const char *p = c->s; *p && pen + INT8_MIN < x1; p++) {
        const font_glyph_t *g = font_glyph(c->f, *p);
        const int64_t gx = pen + g->x_ofs;
        const int r = line_y - g->y_ofs;
        pen += g->advance;
        if (r < 0 || r >= g->h || gx >= x1 || gx + g->w <= x0) continue;
        const int from = gx < x0 ? (int)(x0 - gx) : 0;
        const int to = gx + g->w > x1 ? (int)(x1 - gx) : g->w;
        const uint8_t *bits = c->f->bitmap + g->offset;
        if (c->f->format == FONT_FORMAT_RGB4) {
            unsigned index = (unsigned)(r * g->w + from) * 3;
            for (int px = from; px < to; px++, index += 3) {
                const unsigned cr = nibble(bits, index), cg = nibble(bits, index + 1), cb = nibble(bits, index + 2);
                if (cr | cg | cb) dst[gx + px - x0] = c->chan[0][cr] | c->chan[1][cg] | c->chan[2][cb];
            }
            continue;
        }
        int index = r * g->w + from;
        for (int px = from; px < to; px++, index++) {
            const unsigned a = (bits[index >> 1] >> ((index & 1) ? 0 : 4)) & 0x0F;
            if (a) dst[gx + px - x0] = c->pal[a];
        }
    }
}

int lcd_text_font_width(const char *s, const font_t *f)
{
    int64_t width = 0;
    for (; *s; s++) width += font_glyph(f, *s)->advance;
    return width > INT_MAX ? INT_MAX : (int)width;
}

int lcd_font_height(const font_t *f) { return f->height; }

int lcd_text_font(int x, int y, const char *s, const font_t *f, uint16_t fg, uint16_t bg)
{
    int64_t pen = x, left = x, right = x;
    for (const char *p = s; *p; p++) {
        const font_glyph_t *g = font_glyph(f, *p);
        if (g->w && g->h) {
            const int64_t ink_left = pen + g->x_ofs;
            const int64_t ink_right = ink_left + g->w;
            if (ink_left < left) left = ink_left;
            if (ink_right > right) right = ink_right;
        }
        pen += g->advance;
    }
    if (pen > right) right = pen;
    if (left < 0) left = 0;
    if (right > LCD_W) right = LCD_W;
    if (left < right) {
        text_ctx_t c = { .s = s, .f = f, .x = x, .y = y };
        for (int a = 0; a < 16; a++) {
            const uint16_t mix = blend565(fg, bg, (unsigned)(a * 32 + 7) / 15);
            c.pal[a] = swap16(mix);
            if (f->format == FONT_FORMAT_RGB4) {
                c.chan[0][a] = swap16(mix & 0xF800);
                c.chan[1][a] = swap16(mix & 0x07E0);
                c.chan[2][a] = swap16(mix & 0x001F);
            }
        }
        draw_rows((int)left, y, (int)(right - left), f->height, text_row, &c);
    }
    return pen > INT_MAX ? INT_MAX : (int)pen;
}

typedef struct { int x, y, w, h, r, t; uint16_t color, bg; } round_ctx_t;

// Coverage (0..1) of pixel (lx, ly) by a w x h rounded rect with corner radius r.
static float round_cover(int lx, int ly, int w, int h, int r)
{
    if (lx < 0 || ly < 0 || lx >= w || ly >= h) return 0.0f;
    if (r <= 0 || (lx >= r && lx < w - r) || (ly >= r && ly < h - r)) return 1.0f;
    const float cx = lx + 0.5f, cy = ly + 0.5f;
    const float qx = cx < r ? r - cx : cx - (w - r);
    const float qy = cy < r ? r - cy : cy - (h - r);
    // Only pixels within half a pixel of the curve need the square root.
    const float d2 = qx * qx + qy * qy;
    const float inner = r - 0.5f, outer = r + 0.5f;
    if (d2 <= inner * inner) return 1.0f;
    if (d2 >= outer * outer) return 0.0f;
    return outer - sqrtf(d2);
}

// Write one pixel of a rounded shape with coverage a (0..1).
static inline void round_pixel(uint16_t *p, float a, const round_ctx_t *c, bool have_pixels)
{
    const unsigned alpha = (unsigned)(a * 32.0f + 0.5f);
    if (alpha >= 32) {
        *p = swap16(c->color);
    } else if (have_pixels) {
        if (alpha) *p = swap16(blend565(c->color, swap16(*p), alpha));
    } else {
        *p = swap16(alpha ? blend565(c->color, c->bg, alpha) : c->bg);
    }
}

static void round_row(uint16_t *dst, int y, int x0, int x1, bool have_pixels, void *arg)
{
    const round_ctx_t *c = arg;
    const int ly = y - c->y;
    const uint16_t color = swap16(c->color), bg = swap16(c->bg);
    const bool corner_row = ly < c->r || ly >= c->h - c->r;
    // Fast path: a filled rect's middle rows are one solid span.
    if (c->t == 0 && !corner_row) {
        for (int i = 0; i < x1 - x0; i++) dst[i] = color;
        return;
    }
    // Columns [e, w - e) never touch a corner or a side: solid for a fill; for an outline,
    // border on the top and bottom rows and empty in between. Only the edges need coverage.
    const int e = c->t > c->r ? c->t : c->r;
    const int ir = c->r - c->t > 0 ? c->r - c->t : 0;
    const bool mid_solid = c->t == 0 || ly < c->t || ly >= c->h - c->t;
    for (int sx = x0; sx < x1; sx++) {
        const int lx = sx - c->x;
        uint16_t *p = &dst[sx - x0];
        if (lx >= e && lx < c->w - e) {
            const int end = c->x + c->w - e < x1 ? c->x + c->w - e : x1;
            if (mid_solid) {
                for (; sx < end; sx++) dst[sx - x0] = color;
            } else if (!have_pixels) {
                for (; sx < end; sx++) dst[sx - x0] = bg;
            } else {
                sx = end;
            }
            sx--;
            continue;
        }
        float a = round_cover(lx, ly, c->w, c->h, c->r);
        if (c->t > 0 && a > 0.0f) {
            a -= round_cover(lx - c->t, ly - c->t, c->w - 2 * c->t, c->h - 2 * c->t, ir);
            if (a < 0.0f) a = 0.0f;
        }
        round_pixel(p, a, c, have_pixels);
    }
}

static void round_shape(int x, int y, int w, int h, int r, int t, uint16_t color, uint16_t bg)
{
    if (w <= 0 || h <= 0) return;
    const int half = (w < h ? w : h) / 2;
    if (r < 0) r = 0;
    if (r > half) r = half;
    if (t > half) t = half;
    round_ctx_t c = { x, y, w, h, r, t, color, bg };
    draw_rows(x, y, w, h, round_row, &c);
}

void lcd_round_rect(int x, int y, int w, int h, int r, uint16_t color, uint16_t bg)
{
    round_shape(x, y, w, h, r, 0, color, bg);
}

void lcd_round_frame(int x, int y, int w, int h, int r, int thick, uint16_t color, uint16_t bg)
{
    if (thick > 0) round_shape(x, y, w, h, r, thick, color, bg);
}

#define MAX_LAYERS 8

typedef struct { lcd_shape_t s[MAX_LAYERS]; int n; uint16_t bg; } layers_ctx_t;

static void layers_row(uint16_t *dst, int y, int x0, int x1, bool have_pixels, void *arg)
{
    const layers_ctx_t *c = arg;
    static uint16_t row[LCD_W];   // normal byte order while compositing
    const int n = x1 - x0;
    // Always start from bg, also with the framebuffer: callers redraw a whole strip in one
    // pass (the slider), so whatever was there before (an old knob) must be painted over.
    (void)have_pixels;
    for (int i = 0; i < n; i++) row[i] = c->bg;

    for (int k = 0; k < c->n; k++) {
        const lcd_shape_t *sh = &c->s[k];
        const int ly = y - sh->y;
        if (ly < 0 || ly >= sh->h) continue;
        // Columns [solid_l, solid_r) of this row are fully covered; only the corner columns
        // outside that span need the coverage test.
        const bool corner_row = ly < sh->r || ly >= sh->h - sh->r;
        const int solid_l = sh->x + (corner_row ? sh->r : 0);
        const int solid_r = sh->x + sh->w - (corner_row ? sh->r : 0);
        const int from = sh->x > x0 ? sh->x : x0;
        const int to = sh->x + sh->w < x1 ? sh->x + sh->w : x1;
        for (int sx = from; sx < to; sx++) {
            if (sx >= solid_l && sx < solid_r) {
                const int end = solid_r < to ? solid_r : to;
                for (; sx < end; sx++) row[sx - x0] = sh->color;
                sx--;
                continue;
            }
            const float a = round_cover(sx - sh->x, ly, sh->w, sh->h, sh->r);
            if (a <= 0.0f) continue;
            const unsigned alpha = (unsigned)(a * 32.0f + 0.5f);
            row[sx - x0] = alpha >= 32 ? sh->color : blend565(sh->color, row[sx - x0], alpha);
        }
    }
    for (int i = 0; i < n; i++) dst[i] = swap16(row[i]);
}

void lcd_round_layers(int x, int y, int w, int h, uint16_t bg, const lcd_shape_t *shapes, int n)
{
    if (!shapes || n <= 0 || w <= 0 || h <= 0) return;
    if (n > MAX_LAYERS) n = MAX_LAYERS;
    layers_ctx_t c = { .n = 0, .bg = bg };
    for (int i = 0; i < n; i++) {
        lcd_shape_t sh = shapes[i];
        if (sh.w <= 0 || sh.h <= 0) continue;
        const int half = (sh.w < sh.h ? sh.w : sh.h) / 2;
        if (sh.r < 0) sh.r = 0;
        if (sh.r > half) sh.r = half;
        c.s[c.n++] = sh;
    }
    draw_rows(x, y, w, h, layers_row, &c);
}

void lcd_round_box(int x, int y, int w, int h, int r, int thick, uint16_t border, uint16_t fill, uint16_t bg)
{
    if (thick <= 0) {
        round_shape(x, y, w, h, r, 0, fill, bg);
        return;
    }
    // One pass, so the fill's corners can't paint over the area outside the border's curve.
    const lcd_shape_t layers[] = {
        { x, y, w, h, r, border },
        { x + thick, y + thick, w - 2 * thick, h - 2 * thick, r - thick, fill },
    };
    lcd_round_layers(x, y, w, h, bg, layers, 2);
}


// ---- Gamma curves (positive E0 / negative E1 tables), switchable at runtime ----

static const struct { const char *name; uint8_t pos[15], neg[15]; } s_gammas[] = {
    { "Espressif",
      { 0x1F, 0x36, 0x36, 0x3A, 0x0C, 0x05, 0x4F, 0x87, 0x3C, 0x08, 0x11, 0x35, 0x19, 0x13, 0x00 },
      { 0x00, 0x09, 0x09, 0x05, 0x13, 0x0A, 0x30, 0x78, 0x43, 0x07, 0x0E, 0x0A, 0x26, 0x2C, 0x1F } },
    { "Freenove",
      { 0x0F, 0x2A, 0x28, 0x08, 0x0E, 0x08, 0x54, 0xA9, 0x43, 0x0A, 0x0F, 0x00, 0x00, 0x00, 0x00 },
      { 0x00, 0x15, 0x17, 0x07, 0x11, 0x06, 0x2B, 0x56, 0x3C, 0x05, 0x10, 0x0F, 0x3F, 0x3F, 0x0F } },
    { "Adafruit",
      { 0x0F, 0x31, 0x2B, 0x0C, 0x0E, 0x08, 0x4E, 0xF1, 0x37, 0x07, 0x10, 0x03, 0x0E, 0x09, 0x00 },
      { 0x00, 0x0E, 0x14, 0x03, 0x11, 0x07, 0x31, 0xC1, 0x48, 0x08, 0x0F, 0x0C, 0x31, 0x36, 0x0F } },
};
int lcd_gamma_count(void) { return sizeof(s_gammas) / sizeof(s_gammas[0]); }
const char *lcd_gamma_name(int curve) { return curve >= 0 && curve < lcd_gamma_count() ? s_gammas[curve].name : "Unknown"; }
int lcd_get_gamma(void) { return s_gamma; }

static esp_err_t write_gamma(int curve)
{
    esp_err_t err = esp_lcd_panel_io_tx_param(s_io, 0x26, (uint8_t[]){ 0x01 }, 1);
    if (err == ESP_OK) err = esp_lcd_panel_io_tx_param(s_io, 0xE0, s_gammas[curve].pos, 15);
    if (err == ESP_OK) err = esp_lcd_panel_io_tx_param(s_io, 0xE1, s_gammas[curve].neg, 15);
    return err;
}

esp_err_t lcd_set_gamma(int curve)
{
    if (!s_ready) return ESP_ERR_INVALID_STATE;
    if (curve < 0 || curve >= lcd_gamma_count()) return ESP_ERR_INVALID_ARG;
    esp_err_t err = lcd_flush();
    if (err != ESP_OK) return err;
    err = write_gamma(curve);
    if (err == ESP_OK) {
        s_gamma = curve;
    } else if (s_gamma != LCD_GAMMA_UNKNOWN) {
        const esp_err_t restore = write_gamma(s_gamma);
        if (restore != ESP_OK) {
            s_gamma = LCD_GAMMA_UNKNOWN;
            ESP_LOGW(TAG, "Could not restore panel gamma: %s", esp_err_to_name(restore));
        }
    }
    return err;
}

#else  // no built-in LCD on this board

esp_err_t lcd_init(void)
{
    ESP_LOGE(TAG, "Board '%s' has no built-in LCD (CONFIG_BOARD_LCD_ILI9341 not set)", BOARD_NAME);
    return ESP_ERR_NOT_SUPPORTED;
}
int lcd_width(void) { return 0; }
int lcd_height(void) { return 0; }
esp_err_t lcd_backlight(bool on) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t lcd_sleep(bool sleep) { return ESP_ERR_NOT_SUPPORTED; }
bool lcd_is_asleep(void) { return false; }
void lcd_fill(uint16_t color) {}
esp_err_t lcd_draw_rgb565_frame(const uint16_t *pixels, size_t size_bytes) { return ESP_ERR_NOT_SUPPORTED; }
void lcd_rect(int x, int y, int w, int h, uint16_t color) {}
void lcd_frame(int x, int y, int w, int h, int t, uint16_t color) {}
int lcd_text(int x, int y, const char *s, int scale, uint16_t fg, uint16_t bg) { return x; }
int lcd_text_width(const char *s, int scale) { return 0; }
esp_err_t lcd_enable_framebuffer(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t lcd_snapshot(uint16_t *dst, int timeout_ms) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t lcd_snapshot_bottom_up(uint16_t *dst, int timeout_ms) { return ESP_ERR_NOT_SUPPORTED; }
void lcd_snapshot_timing(int64_t *wait_us, int64_t *copy_us) { *wait_us = *copy_us = 0; }
esp_err_t lcd_begin_frame(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t lcd_end_frame(bool *changed) { return ESP_ERR_NOT_SUPPORTED; }
void lcd_abort_frame(void) {}
esp_err_t lcd_flush(void) { return ESP_ERR_NOT_SUPPORTED; }
uint32_t lcd_window_count(void) { return 0; }
esp_err_t lcd_set_brightness(int percent) { return ESP_ERR_NOT_SUPPORTED; }
int lcd_get_brightness(void) { return 0; }
void lcd_bitmap(int x, int y, int w, int h, const uint16_t *pixels) {}
void lcd_bitmap1(int x, int y, int w, int h, const uint8_t *bits, uint16_t fg, int bg) {}
int lcd_text_font(int x, int y, const char *s, const font_t *f, uint16_t fg, uint16_t bg) { return x; }
int lcd_text_font_width(const char *s, const font_t *f) { return 0; }
int lcd_font_height(const font_t *f) { return 0; }
void lcd_round_rect(int x, int y, int w, int h, int r, uint16_t color, uint16_t bg) {}
void lcd_round_frame(int x, int y, int w, int h, int r, int thick, uint16_t color, uint16_t bg) {}
void lcd_round_box(int x, int y, int w, int h, int r, int thick, uint16_t border, uint16_t fill, uint16_t bg) {}
void lcd_round_layers(int x, int y, int w, int h, uint16_t bg, const lcd_shape_t *shapes, int n) {}
int lcd_gamma_count(void) { return 0; }
const char *lcd_gamma_name(int curve) { return "Unknown"; }
int lcd_get_gamma(void) { return LCD_GAMMA_UNKNOWN; }
esp_err_t lcd_set_gamma(int curve) { return ESP_ERR_NOT_SUPPORTED; }

#endif
