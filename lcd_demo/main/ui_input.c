#include "ui_input.h"
#include "ui_stats.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "power.h"
#include "touch.h"
#include "board.h"

#define POLL_MS 20
#define CONTACT_POLL_MS 10

static SemaphoreHandle_t wake_ui, wake_input;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static unsigned changes;
static input_queue_t queue;
static bool boot_irq;

bool ui_events_init(void)
{
    wake_ui = xSemaphoreCreateBinary();
    wake_input = xSemaphoreCreateBinary();
    return wake_ui && wake_input;
}

// The semaphore is only a doorbell. State changes remain pending independently
// of queue capacity and are consumed by the UI after the current gesture.
void ui_signal(unsigned flags)
{
    portENTER_CRITICAL(&lock);
    changes |= flags;
    portEXIT_CRITICAL(&lock);
    xSemaphoreGive(wake_ui);
}

unsigned ui_changes(void)
{
    portENTER_CRITICAL(&lock);
    unsigned flags = changes;
    changes = 0;
    portEXIT_CRITICAL(&lock);
    return flags;
}

static void post(input_t e)
{
    portENTER_CRITICAL(&lock);
    input_push(&queue, e);
    unsigned lost = queue.overflows, merged = queue.merged;
    portEXIT_CRITICAL(&lock);
    ui_queue_stats(lost, merged);
    xSemaphoreGive(wake_ui);
}

bool ui_next(input_t *e)
{
    portENTER_CRITICAL(&lock);
    bool have = input_pop(&queue, e);
    portEXIT_CRITICAL(&lock);
    return have;
}

void ui_wait(int64_t deadline_us)
{
    TickType_t ticks = portMAX_DELAY;
    if (deadline_us) {
        int64_t left = deadline_us - esp_timer_get_time();
        if (left <= 0) return;
        ticks = (left + portTICK_PERIOD_MS * 1000 - 1) / (portTICK_PERIOD_MS * 1000);
    }
    xSemaphoreTake(wake_ui, ticks);
}

static void wake_isr(void *arg)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(wake_input, &woken);
    if (woken) portYIELD_FROM_ISR();
}

static void boot_isr(void *arg)
{
    gpio_intr_disable(BOARD_BOOT_BUTTON_GPIO);
    wake_isr(arg);
}

static void input_task(void *arg)
{
    bool boot = false, cancelled = false, down = false;
    input_t first = {0}, last = {0};
    for (;;) {
        bool pressed = BOARD_BOOT_BUTTON_GPIO >= 0 && !gpio_get_level(BOARD_BOOT_BUTTON_GPIO);
        if (pressed && !boot) {
            power_activity();
            post((input_t){ .kind = CLEAR, .us = esp_timer_get_time() });
        }
        boot = pressed;
        input_t e = { .us = esp_timer_get_time() };
        touch_state_t state = touch_poll(&e.x, &e.y, &e.raw_x, &e.raw_y);
        ui_sample(e.us, state == TOUCH_DOWN, state == TOUCH_ERROR);
        if (state == TOUCH_ERROR) {
            if (down) post((input_t){ .kind = CANCEL, .us = e.us });
            down = false;
            cancelled = true;
        } else if (state == TOUCH_UP) {
            if (down) post((input_t){ .kind = UP, .us = e.us });
            down = cancelled = false;
        } else {
            power_activity();
            if (!cancelled && (!down || e.x != last.x || e.y != last.y)) {
                e.kind = down ? MOVE : DOWN;
                if (!down) first = last = e;
                e.max_motion = abs(e.x - first.x) + abs(e.y - first.y);
                if (e.max_motion < last.max_motion) e.max_motion = last.max_motion;
                post(e);
                last = e;
                down = true;
            }
        }
        if (state != TOUCH_UP || boot) {
            vTaskDelay(pdMS_TO_TICKS(state == TOUCH_DOWN ? CONTACT_POLL_MS : POLL_MS));
        } else {
            // Arm level interrupts before blocking so a racing press wakes us.
            touch_irq_arm();
            if (boot_irq) gpio_intr_enable(BOARD_BOOT_BUTTON_GPIO);
            bool armed = touch_irq_ready() && (boot_irq || BOARD_BOOT_BUTTON_GPIO < 0);
            int ms = armed ? 30000 : (power_is_idle() ? 200 : POLL_MS);
            xSemaphoreTake(wake_input, pdMS_TO_TICKS(ms));
            if (boot_irq) gpio_intr_disable(BOARD_BOOT_BUTTON_GPIO);
        }
    }
}

esp_err_t ui_input_start(void)
{
    if (BOARD_BOOT_BUTTON_GPIO >= 0) {
        gpio_reset_pin(BOARD_BOOT_BUTTON_GPIO);
        gpio_set_direction(BOARD_BOOT_BUTTON_GPIO, GPIO_MODE_INPUT);
        gpio_pullup_en(BOARD_BOOT_BUTTON_GPIO);
    }
    if (touch_irq_init(wake_isr, NULL) != ESP_OK) {
        ESP_LOGW("input", "Touch IRQ unavailable, using timed polling");
    } else if (BOARD_BOOT_BUTTON_GPIO >= 0 &&
               gpio_wakeup_enable(BOARD_BOOT_BUTTON_GPIO, GPIO_INTR_LOW_LEVEL) == ESP_OK &&
               gpio_isr_handler_add(BOARD_BOOT_BUTTON_GPIO, boot_isr, NULL) == ESP_OK) {
        gpio_intr_disable(BOARD_BOOT_BUTTON_GPIO);
        boot_irq = true;
    }
    return xTaskCreate(input_task, "input", 4096, NULL, 2, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
