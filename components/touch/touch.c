#include "touch.h"
#include "board.h"
#include "esp_log.h"

static const char *TAG = "touch";

#if CONFIG_BOARD_TOUCH_FT6336

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_sleep.h"
#include "soc/soc_caps.h"

// The FNK0104B touch controller reports portrait coordinates (240x320).
// Swap the axes and mirror screen Y to match the landscape LCD (320x240).
#define RAW_W 240
#define RAW_H 320
#define FT6336_ADDRESS 0x38
#define FT6336_TD_STATUS 0x02
#define FT6336_G_MODE 0xA4        // 0: INT low while touched (polling mode), 1: pulse per report
#define FT6336_MAX_CONTACTS 2
#define I2C_PROBE_TIMEOUT_MS 50
#define I2C_TRANSFER_TIMEOUT_MS 20

static i2c_master_dev_handle_t s_touch;

static esp_err_t configure_controller(i2c_master_dev_handle_t touch)
{
    // Preserve the FT5x06 driver's threshold and scan settings.
    static const uint8_t settings[][2] = {
        {0x80, 70}, // Touch threshold
        {0x81, 60}, // Peak threshold
        {0x82, 16}, // Focus threshold
        {0x83, 60}, // Surface water threshold
        {0x84, 10}, // Temperature compensation threshold
        {0x85, 20}, // Touch difference threshold
        {0x87, 2},  // Delay before Monitor mode
        {0x88, 12}, // Active scan period
        {0x89, 40}, // Monitor scan period
        {FT6336_G_MODE, 0}, // INT held low while a finger is down (level, for light-sleep wakeup)
    };
    for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); i++) {
        ESP_RETURN_ON_ERROR(i2c_master_transmit(touch, settings[i], sizeof(settings[i]),
                                               I2C_TRANSFER_TIMEOUT_MS),
                            TAG, "FT6336U register 0x%02X write failed", settings[i][0]);
    }
    return ESP_OK;
}

esp_err_t touch_init(void)
{
    if (s_touch) return ESP_OK;

    i2c_master_bus_handle_t bus;
    const i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .i2c_port = -1,
        .sda_io_num = BOARD_I2C_SDA_GPIO,
        .scl_io_num = BOARD_I2C_SCL_GPIO,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &bus), TAG, "I2C bus init failed");

    esp_err_t ret;
    const gpio_num_t reset_pin = BOARD_TOUCH_RST_GPIO;
    if (reset_pin != GPIO_NUM_NC) {
        const gpio_config_t reset_cfg = {
            .pin_bit_mask = BIT64(reset_pin),
            .mode = GPIO_MODE_OUTPUT,
        };
        ESP_GOTO_ON_ERROR(gpio_config(&reset_cfg), delete_bus, TAG, "Touch reset GPIO config failed");
        ESP_GOTO_ON_ERROR(gpio_set_level(reset_pin, 0), release_reset, TAG, "Touch reset failed");
        // Allow a full tick even when the delay starts just before a tick boundary.
        vTaskDelay(pdMS_TO_TICKS(10) + 1);
        ESP_GOTO_ON_ERROR(gpio_set_level(reset_pin, 1), release_reset, TAG, "Touch reset release failed");
        vTaskDelay(pdMS_TO_TICKS(10) + 1);
    }

    ESP_GOTO_ON_ERROR(i2c_master_probe(bus, FT6336_ADDRESS, I2C_PROBE_TIMEOUT_MS),
                      release_reset, TAG, "FT6336U probe failed at 0x%02X (SDA GPIO%d, SCL GPIO%d)",
                      FT6336_ADDRESS, BOARD_I2C_SDA_GPIO, BOARD_I2C_SCL_GPIO);

    i2c_master_dev_handle_t touch;
    const i2c_device_config_t device_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = FT6336_ADDRESS,
        .scl_speed_hz = 400000,
    };
    ESP_GOTO_ON_ERROR(i2c_master_bus_add_device(bus, &device_cfg, &touch), release_reset,
                      TAG, "FT6336U I2C device setup failed");
    ret = configure_controller(touch);
    if (ret != ESP_OK) goto remove_device;

    // Light sleep isolates pins by default: a floating reset line could reset the controller
    // (losing G_MODE), and the I2C lines would lose their pull-ups.
    board_gpio_keep_in_sleep(reset_pin);
    board_gpio_keep_in_sleep(BOARD_I2C_SDA_GPIO);
    board_gpio_keep_in_sleep(BOARD_I2C_SCL_GPIO);
    s_touch = touch;
    uint8_t mode = 0xFF;
    const uint8_t mode_reg = FT6336_G_MODE;
    if (i2c_master_transmit_receive(touch, &mode_reg, 1, &mode, 1, I2C_TRANSFER_TIMEOUT_MS) != ESP_OK) mode = 0xFF;
    ESP_LOGI(TAG, "FT6336U ready at 0x%02X, G_MODE %u", FT6336_ADDRESS, mode);
    return ESP_OK;

remove_device:
    ESP_ERROR_CHECK_WITHOUT_ABORT(i2c_master_bus_rm_device(touch));
release_reset:
    if (reset_pin != GPIO_NUM_NC) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(gpio_reset_pin(reset_pin));
    }
delete_bus:
    ESP_ERROR_CHECK_WITHOUT_ABORT(i2c_del_master_bus(bus));
    return ret;
}

touch_state_t touch_poll(int *x, int *y, int *raw_x, int *raw_y)
{
    if (!s_touch || !x || !y) return TOUCH_ERROR;

    // Read TD_STATUS and P1_XH through P1_YL in a single transaction.
    const uint8_t reg = FT6336_TD_STATUS;
    uint8_t report[5];
    if (i2c_master_transmit_receive(s_touch, &reg, sizeof(reg), report, sizeof(report),
                                    I2C_TRANSFER_TIMEOUT_MS) != ESP_OK) {
        return TOUCH_ERROR;
    }
    if (report[0] > FT6336_MAX_CONTACTS) return TOUCH_ERROR;
    if (report[0] == 0) return TOUCH_UP;

    const int rx = ((report[1] & 0x0f) << 8) | report[2];
    const int ry = ((report[3] & 0x0f) << 8) | report[4];
    if (rx >= RAW_W || ry >= RAW_H) return TOUCH_ERROR;

    if (raw_x) *raw_x = rx;
    if (raw_y) *raw_y = ry;
    *x = ry;
    *y = RAW_W - 1 - rx;
    return TOUCH_DOWN;
}

static void (*s_irq_cb)(void *);
static void *s_irq_arg;
static volatile unsigned s_irq_count;
static bool s_irq_ready;

static void irq_handler(void *arg)
{
    // Level interrupt: mask it until the caller re-arms, or it would fire continuously.
    gpio_intr_disable(BOARD_TOUCH_INT_GPIO);
    s_irq_count++;
    if (s_irq_cb) s_irq_cb(s_irq_arg);
}

esp_err_t touch_irq_init(void (*cb)(void *arg), void *arg)
{
    const int pin = BOARD_TOUCH_INT_GPIO;
    if (!s_touch || pin < 0) return ESP_ERR_NOT_SUPPORTED;
    if (s_irq_ready) return ESP_ERR_INVALID_STATE;
    s_irq_cb = cb;
    s_irq_arg = arg;
    const gpio_config_t cfg = {
        .pin_bit_mask = BIT64(pin),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,   // the controller drives INT low; idle is high
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&cfg), TAG, "INT GPIO%d config failed", pin);
    esp_err_t err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;   // already installed is fine
    // Low level for both the ISR and light-sleep wakeup (GPIO wakeup is level-only; this also
    // sets the pin's interrupt type).
    ESP_RETURN_ON_ERROR(gpio_wakeup_enable(pin, GPIO_INTR_LOW_LEVEL), TAG, "INT wakeup enable failed");
#if SOC_LIGHT_SLEEP_SUPPORTED
    ESP_RETURN_ON_ERROR(esp_sleep_enable_gpio_wakeup(), TAG, "GPIO wakeup source failed");
#endif
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(pin, irq_handler, NULL), TAG, "INT handler failed");
    gpio_intr_disable(pin);
    s_irq_ready = true;
    ESP_LOGI(TAG, "INT on GPIO%d (light-sleep wakeup), idle level %d", pin, gpio_get_level(pin));
    return ESP_OK;
}

void touch_irq_arm(void)
{
    if (s_irq_ready) gpio_intr_enable(BOARD_TOUCH_INT_GPIO);
}

bool touch_irq_ready(void) { return s_irq_ready; }
unsigned touch_irq_count(void) { return s_irq_count; }
bool touch_int_active(void) { return BOARD_TOUCH_INT_GPIO >= 0 && s_touch && gpio_get_level(BOARD_TOUCH_INT_GPIO) == 0; }

#else  // no built-in touch on this board

esp_err_t touch_irq_init(void (*cb)(void *arg), void *arg) { return ESP_ERR_NOT_SUPPORTED; }
void touch_irq_arm(void) {}
bool touch_irq_ready(void) { return false; }
unsigned touch_irq_count(void) { return 0; }
bool touch_int_active(void) { return false; }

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
