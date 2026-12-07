#include "touch.h"
#include "board.h"
#include "esp_log.h"

static const char *TAG = "touch";

#if CONFIG_BOARD_TOUCH_FT6336

#include "driver/i2c_master.h"
#include "esp_lcd_touch_ft5x06.h"

// The FNK0104B touch controller reports portrait coordinates (240x320).
// Swap the axes and mirror screen Y to match the landscape LCD (320x240).
#define RAW_W 240
#define RAW_H 320
#define SCREEN_W 320
#define SCREEN_H 240
#define TOUCH_SWAP_XY  1
#define TOUCH_MIRROR_X 0
#define TOUCH_MIRROR_Y 1

static esp_lcd_touch_handle_t s_tp;

esp_err_t touch_init(void)
{
    i2c_master_bus_handle_t bus;
    const i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .i2c_port = -1,
        .sda_io_num = BOARD_I2C_SDA_GPIO,
        .scl_io_num = BOARD_I2C_SCL_GPIO,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C bus init failed: %s", esp_err_to_name(err));
        return err;
    }

    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
    io_cfg.scl_speed_hz = 400000;
    err = esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io);
    if (err != ESP_OK) {
        return err;
    }

    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = RAW_W,
        .y_max = RAW_H,
        .rst_gpio_num = BOARD_TOUCH_RST_GPIO,
        .int_gpio_num = GPIO_NUM_NC,      // polled; INT (BOARD_TOUCH_INT_GPIO) not needed
        .levels = { .reset = 0, .interrupt = 0 },
        .flags = { .swap_xy = 0, .mirror_x = 0, .mirror_y = 0 },  // mapping done in touch_read
    };
    err = esp_lcd_touch_new_i2c_ft5x06(io, &tp_cfg, &s_tp);  // resets the chip, reads its ID
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FT6336U not responding at 0x%02X (SDA GPIO%d, SCL GPIO%d): %s",
                 ESP_LCD_TOUCH_IO_I2C_FT5x06_ADDRESS, BOARD_I2C_SDA_GPIO, BOARD_I2C_SCL_GPIO,
                 esp_err_to_name(err));
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "FT6336U ready at 0x%02X", ESP_LCD_TOUCH_IO_I2C_FT5x06_ADDRESS);
    return ESP_OK;
}

touch_state_t touch_poll(int *x, int *y, int *raw_x, int *raw_y)
{
    if (!s_tp || esp_lcd_touch_read_data(s_tp) != ESP_OK) {
        return TOUCH_ERROR;
    }
    esp_lcd_touch_point_data_t pt;
    uint8_t n = 0;
    if (esp_lcd_touch_get_data(s_tp, &pt, &n, 1) != ESP_OK) return TOUCH_ERROR;
    if (n == 0) return TOUCH_UP;
    int rx = pt.x, ry = pt.y;
    int sx = TOUCH_SWAP_XY ? ry : rx;
    int sy = TOUCH_SWAP_XY ? rx : ry;
    if (TOUCH_MIRROR_X) sx = SCREEN_W - 1 - sx;
    if (TOUCH_MIRROR_Y) sy = SCREEN_H - 1 - sy;
    if (raw_x) *raw_x = rx;
    if (raw_y) *raw_y = ry;
    *x = sx;
    *y = sy;
    return TOUCH_DOWN;
}

#else  // no built-in touch on this board

esp_err_t touch_init(void)
{
    ESP_LOGE(TAG, "Board '%s' has no built-in touch (CONFIG_BOARD_TOUCH_FT6336 not set)", BOARD_NAME);
    return ESP_ERR_NOT_SUPPORTED;
}

touch_state_t touch_poll(int *x, int *y, int *raw_x, int *raw_y)
{
    return TOUCH_ERROR;
}

#endif

bool touch_read(int *x, int *y, int *raw_x, int *raw_y)
{
    return touch_poll(x, y, raw_x, raw_y) == TOUCH_DOWN;
}
