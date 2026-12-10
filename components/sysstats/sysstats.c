#include "sysstats.h"

#include <string.h>
#include "esp_clk_tree.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"

#if !CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS || !CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER
#error "sysstats needs CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y with CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER=y"
#endif
#if !configTASKLIST_INCLUDE_COREID
#error "sysstats needs CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID=y"
#endif
_Static_assert(sizeof(configRUN_TIME_COUNTER_TYPE) == sizeof(uint32_t),
               "sysstats expects CONFIG_FREERTOS_RUN_TIME_COUNTER_TYPE_U32");
_Static_assert(configNUMBER_OF_CORES <= SYSSTATS_MAX_CORES, "raise SYSSTATS_MAX_CORES");

static const char *TAG = "sysstats";

// Two snapshots: the published one and the one being filled. Only the timer callback writes,
// always into the unpublished one, and it reads the published one as the previous sample.
// Readers copy the published one under s_lock, and the callback flips s_pub under s_lock,
// so a copy never sees a half-written snapshot and the callback never waits for a reader
// for longer than one memcpy.
static sysstats_snapshot_t s_snap[2];
static uint8_t s_pub;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static TaskStatus_t s_raw[SYSSTATS_MAX_TASKS];
static TimerHandle_t s_timer;
static bool s_overflow_logged;

static void sample(TimerHandle_t timer)
{
    (void)timer;
    const sysstats_snapshot_t *prev = &s_snap[s_pub];
    sysstats_snapshot_t *cur = &s_snap[s_pub ^ 1];

    configRUN_TIME_COUNTER_TYPE now = 0;
    // Returns 0 if the array is too small; `now` is read from the same counter as the tasks'.
    const UBaseType_t n = uxTaskGetSystemState(s_raw, SYSSTATS_MAX_TASKS, &now);
    TaskHandle_t idle[configNUMBER_OF_CORES];
    for (int c = 0; c < configNUMBER_OF_CORES; c++) idle[c] = xTaskGetIdleTaskHandleForCore(c);

    cur->sample = prev->sample + 1;
    cur->time = now;
    cur->complete = n > 0;
    cur->ncores = configNUMBER_OF_CORES;
    cur->task_count = n;
    for (UBaseType_t i = 0; i < n; i++) {
        const TaskStatus_t *r = &s_raw[i];
        sysstats_task_t *t = &cur->tasks[i];
        // Bounded copy: the name pointer lives in the TCB.
        size_t k = 0;
        for (; k < SYSSTATS_NAME_LEN - 1 && r->pcTaskName[k]; k++) t->name[k] = r->pcTaskName[k];
        t->name[k] = '\0';
        t->number = r->xTaskNumber;
        t->runtime = r->ulRunTimeCounter;
        t->stack_hwm = r->usStackHighWaterMark;   // StackType_t is a byte on ESP-IDF
        t->priority = r->uxCurrentPriority > UINT8_MAX ? UINT8_MAX : r->uxCurrentPriority;
        t->core = (r->xCoreID >= 0 && r->xCoreID < configNUMBER_OF_CORES) ? r->xCoreID : SYSSTATS_NO_AFFINITY;
        t->idle_core = -1;
        for (int c = 0; c < configNUMBER_OF_CORES; c++) {
            if (r->xHandle == idle[c]) t->idle_core = c;
        }
    }
    cur->heap_free = esp_get_free_heap_size();
    cur->heap_min_free = esp_get_minimum_free_heap_size();
    cur->uptime_us = esp_timer_get_time();
    uint32_t hz = 0;
    esp_clk_tree_src_get_freq_hz(SOC_MOD_CLK_CPU, ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &hz);
    cur->cpu_mhz = hz / 1000000u;

    sysstats_compute(prev, cur);

    taskENTER_CRITICAL(&s_lock);
    s_pub ^= 1;
    taskEXIT_CRITICAL(&s_lock);

    if (n == 0 && !s_overflow_logged) {
        s_overflow_logged = true;
        ESP_LOGW(TAG, "%u tasks, room for %d: raise SYSSTATS_MAX_TASKS", (unsigned)uxTaskGetNumberOfTasks(),
                 SYSSTATS_MAX_TASKS);
    }
}

esp_err_t sysstats_start(void)
{
    if (s_timer) return ESP_OK;
    s_timer = xTimerCreate("sysstats", pdMS_TO_TICKS(SYSSTATS_PERIOD_MS), pdTRUE, NULL, sample);
    if (!s_timer) return ESP_ERR_NO_MEM;
    sample(NULL);   // baseline: the first interval is measured from here
    if (xTimerStart(s_timer, portMAX_DELAY) != pdPASS) return ESP_FAIL;
    ESP_LOGI(TAG, "Sampling every %d ms (%u bytes)", SYSSTATS_PERIOD_MS,
             (unsigned)(sizeof(s_snap) + sizeof(s_raw)));
    return ESP_OK;
}

void sysstats_get(sysstats_snapshot_t *out)
{
    taskENTER_CRITICAL(&s_lock);
    memcpy(out, &s_snap[s_pub], sizeof(*out));
    taskEXIT_CRITICAL(&s_lock);
}
