#include "power.h"

#include <inttypes.h>
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"

static const char *TAG = "power";

#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
#define TICKLESS 1
#else
#define TICKLESS 0   // esp_pm_configure rejects light sleep without tickless idle
#endif

static SemaphoreHandle_t s_mutex;       // serializes state changes, esp_pm config and the timer
static esp_timer_handle_t s_timer;      // one-shot inactivity timer (re-armed from its callback)
static power_state_cb_t s_cb;
static void *s_cb_arg;

static power_state_t s_state;           // written under s_mutex, read with __atomic loads
static uint32_t s_last_activity_ms;     // esp_timer ms (wraps after 49 days; only differences used)
static bool s_auto, s_locks, s_light_sleep;
static int s_timeout_s, s_cap_mhz, s_max_mhz, s_min_mhz;
static int64_t s_state_since_us;
static uint32_t s_idle_entries;

#if CONFIG_PM_ENABLE
static esp_pm_lock_handle_t s_cpu_lock;     // ESP_PM_CPU_FREQ_MAX
static esp_pm_lock_handle_t s_awake_lock;   // ESP_PM_NO_LIGHT_SLEEP
#endif

// Light-sleep statistics, updated from the tickless idle hook (interrupts off, IRAM).
static portMUX_TYPE s_stats_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_sleeps, s_idle_base_sleeps;
static int64_t s_slept_us, s_idle_base_slept_us, s_longest_us;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static uint32_t since_activity_ms(void) { return now_ms() - __atomic_load_n(&s_last_activity_ms, __ATOMIC_SEQ_CST); }

#if CONFIG_PM_LIGHT_SLEEP_CALLBACKS
static esp_err_t IRAM_ATTR on_sleep_exit(int64_t slept_us, void *arg)
{
    if (slept_us > 0) {   // also called when the sleep was skipped or rejected (0)
        portENTER_CRITICAL_ISR(&s_stats_mux);
        s_sleeps++;
        s_slept_us += slept_us;
        if (slept_us > s_longest_us) s_longest_us = slept_us;
        portEXIT_CRITICAL_ISR(&s_stats_mux);
    }
    return ESP_OK;
}
#endif

static esp_err_t apply_pm(void)
{
    int max = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
    if (s_cap_mhz > 0 && s_cap_mhz < max) max = s_cap_mhz;
    int min = max;
    if (s_auto && CONFIG_POWER_IDLE_MIN_MHZ < max) min = CONFIG_POWER_IDLE_MIN_MHZ;
#if CONFIG_PM_ENABLE
    const bool light_sleep = s_auto && TICKLESS;
    const esp_pm_config_t cfg = { .max_freq_mhz = max, .min_freq_mhz = min, .light_sleep_enable = light_sleep };
    const esp_err_t err = esp_pm_configure(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_pm_configure(%d-%d MHz, light sleep %d): %s", min, max, light_sleep, esp_err_to_name(err));
        return err;
    }
    s_light_sleep = light_sleep;
#endif
    s_max_mhz = max;
    s_min_mhz = min;
    ESP_LOGI(TAG, "Auto %s: CPU %d-%d MHz, light sleep %s", s_auto ? "on" : "off", min, max,
             s_light_sleep ? "on" : "off");
    return ESP_OK;
}

// Hold or release both locks; the flag keeps acquire and release balanced.
static void hold_locks(bool hold)
{
    if (hold == s_locks) return;
#if CONFIG_PM_ENABLE
    if (hold) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_pm_lock_acquire(s_cpu_lock));
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_pm_lock_acquire(s_awake_lock));
    } else {
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_pm_lock_release(s_awake_lock));
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_pm_lock_release(s_cpu_lock));
    }
#endif
    s_locks = hold;
}

static void arm_timer(uint32_t ms)
{
    esp_timer_stop(s_timer);   // ESP_ERR_INVALID_STATE when not running: fine
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_timer_start_once(s_timer, (uint64_t)(ms ? ms : 1) * 1000));
}

static uint32_t timeout_ms(void) { return (uint32_t)s_timeout_s * 1000; }

// s_mutex held.
static void enter(power_state_t st)
{
    if (st == POWER_INTERACTIVE) {
        hold_locks(true);   // full speed and awake before anything else (Wi-Fi power save off)
        __atomic_store_n(&s_state, st, __ATOMIC_SEQ_CST);
        if (s_auto) {
            const uint32_t since = since_activity_ms();
            arm_timer(since >= timeout_ms() ? 0 : timeout_ms() - since);
        }
        if (s_cb) s_cb(st, s_cb_arg);
    } else {
        __atomic_store_n(&s_state, st, __ATOMIC_SEQ_CST);
        esp_timer_stop(s_timer);
        s_idle_entries++;
        portENTER_CRITICAL(&s_stats_mux);
        s_idle_base_sleeps = s_sleeps;
        s_idle_base_slept_us = s_slept_us;
        portEXIT_CRITICAL(&s_stats_mux);
        if (s_cb) s_cb(st, s_cb_arg);
        hold_locks(false);   // last: from here the chip may light-sleep
    }
    s_state_since_us = esp_timer_get_time();
}

static void on_timeout(void *arg)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_auto && s_state == POWER_INTERACTIVE) {
        const uint32_t since = since_activity_ms();
        if (since >= timeout_ms()) {
            enter(POWER_IDLE);
            // power_activity stores the time before it reads the state: if it ran after our
            // check but read INTERACTIVE, the new time is visible here, so go back.
            if (since_activity_ms() < since) enter(POWER_INTERACTIVE);
            else ESP_LOGI(TAG, "Idle after %" PRIu32 " s without interaction", since / 1000);
        } else {
            arm_timer(timeout_ms() - since);
        }
    }
    xSemaphoreGive(s_mutex);
}

esp_err_t power_init(bool auto_on, int timeout_s, power_state_cb_t cb, void *arg)
{
    if (s_mutex) return ESP_ERR_INVALID_STATE;
    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) return ESP_ERR_NO_MEM;
    s_cb = cb;
    s_cb_arg = arg;
    s_timeout_s = timeout_s > 0 ? timeout_s : CONFIG_POWER_IDLE_TIMEOUT_S;
#if CONFIG_PM_ENABLE
    s_auto = auto_on;
    esp_err_t err = esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "ui_cpu_max", &s_cpu_lock);
    if (err == ESP_OK) err = esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "ui_no_sleep", &s_awake_lock);
    if (err != ESP_OK) return err;
#if CONFIG_PM_LIGHT_SLEEP_CALLBACKS
    esp_pm_sleep_cbs_register_config_t cbs = { .exit_cb = on_sleep_exit };
    err = esp_pm_light_sleep_register_cbs(&cbs);
    if (err != ESP_OK) ESP_LOGW(TAG, "Light sleep statistics unavailable: %s", esp_err_to_name(err));
#endif
#else
    (void)auto_on;
    s_auto = false;
#endif
    const esp_timer_create_args_t timer = { .callback = on_timeout, .name = "power_idle" };
    esp_err_t terr = esp_timer_create(&timer, &s_timer);
    if (terr != ESP_OK) return terr;
    __atomic_store_n(&s_last_activity_ms, now_ms(), __ATOMIC_SEQ_CST);
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    // Locks first: the new configuration may allow light sleep, and nothing should sleep
    // before the app has seen INTERACTIVE.
    hold_locks(true);
    esp_err_t perr = apply_pm();
    enter(POWER_INTERACTIVE);
    xSemaphoreGive(s_mutex);
    ESP_LOGI(TAG, "Inactivity timeout %d s", s_timeout_s);
    return perr;
}

void power_activity(void)
{
    if (!s_mutex) return;
    __atomic_store_n(&s_last_activity_ms, now_ms(), __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&s_state, __ATOMIC_SEQ_CST) == POWER_INTERACTIVE) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_state == POWER_IDLE) {
        enter(POWER_INTERACTIVE);
        ESP_LOGI(TAG, "Interactive");
    }
    xSemaphoreGive(s_mutex);
}

void power_idle_now(void)
{
    if (!s_mutex) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_auto && s_state == POWER_INTERACTIVE) {
        enter(POWER_IDLE);
        ESP_LOGI(TAG, "Idle (requested)");
    }
    xSemaphoreGive(s_mutex);
}

power_state_t power_state(void) { return __atomic_load_n(&s_state, __ATOMIC_SEQ_CST); }
bool power_auto(void) { return s_auto; }
int power_timeout_s(void) { return s_timeout_s; }

esp_err_t power_set_auto(bool on)
{
#if !CONFIG_PM_ENABLE
    return on ? ESP_ERR_NOT_SUPPORTED : ESP_OK;
#else
    if (!s_mutex) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (on != s_auto) {
        if (!on && s_state == POWER_IDLE) enter(POWER_INTERACTIVE);   // locks before sleep goes away
        s_auto = on;
        err = apply_pm();
        if (!on) {
            esp_timer_stop(s_timer);
        } else {
            enter(POWER_INTERACTIVE);   // arms the timer from the last activity
        }
    }
    xSemaphoreGive(s_mutex);
    return err;
#endif
}

void power_set_timeout_s(int seconds)
{
    if (!s_mutex || seconds < 1) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_timeout_s = seconds;
    if (s_auto && s_state == POWER_INTERACTIVE) {
        const uint32_t since = since_activity_ms();
        arm_timer(since >= timeout_ms() ? 0 : timeout_ms() - since);
    }
    xSemaphoreGive(s_mutex);
}

esp_err_t power_set_cpu_cap(int mhz)
{
    if (!s_mutex) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    const int old = s_cap_mhz;
    s_cap_mhz = mhz > 0 ? mhz : 0;
    esp_err_t err = old == s_cap_mhz ? ESP_OK : apply_pm();
    if (err != ESP_OK) s_cap_mhz = old;
    xSemaphoreGive(s_mutex);
    return err;
}

void power_get_info(power_info_t *out)
{
    *out = (power_info_t){ 0 };
    const int64_t now = esp_timer_get_time();
    if (s_mutex) xSemaphoreTake(s_mutex, portMAX_DELAY);
    out->state = s_state;
    out->auto_on = s_auto;
    out->supported = CONFIG_PM_ENABLE;
    out->light_sleep = s_light_sleep;
    out->timeout_s = s_timeout_s;
    out->cpu_cap_mhz = s_cap_mhz;
    out->max_mhz = s_max_mhz;
    out->min_mhz = s_min_mhz;
    out->locks_held = s_locks;
    out->since_activity_us = (int64_t)since_activity_ms() * 1000;
    out->in_state_us = now - s_state_since_us;
    out->idle_entries = s_idle_entries;
    if (s_mutex) xSemaphoreGive(s_mutex);
    out->cpu_mhz = (int)esp_rom_get_cpu_ticks_per_us();
    portENTER_CRITICAL(&s_stats_mux);
    out->sleeps = s_sleeps;
    out->slept_us = s_slept_us;
    out->longest_sleep_us = s_longest_us;
    if (out->state == POWER_IDLE) {
        out->sleeps_this_idle = s_sleeps - s_idle_base_sleeps;
        out->slept_this_idle_us = s_slept_us - s_idle_base_slept_us;
    }
    portEXIT_CRITICAL(&s_stats_mux);
    out->uptime_us = (uint64_t)now;
}

static int pct10(int64_t part, int64_t whole)
{
    return whole > 0 ? (int)(part * 1000 / whole) : 0;
}

int power_info_json(char *buf, size_t size)
{
    power_info_t i;
    power_get_info(&i);
    char idle_res[16] = "null";   // no idle period while interactive
    if (i.state == POWER_IDLE) {
        const int r = pct10(i.slept_this_idle_us, i.in_state_us);
        snprintf(idle_res, sizeof(idle_res), "%d.%d", r / 10, r % 10);
    }
    const int boot_res = pct10(i.slept_us, (int64_t)i.uptime_us);
    return snprintf(buf, size,
        "{\"state\":\"%s\",\"auto\":%s,\"supported\":%s,\"light_sleep_enabled\":%s,"
        "\"timeout_s\":%d,\"since_interaction_ms\":%" PRId64 ",\"in_state_ms\":%" PRId64 ","
        "\"cpu_mhz\":%d,\"pm_max_mhz\":%d,\"pm_min_mhz\":%d,\"cpu_cap_mhz\":%d,"
        "\"interactive_locks_held\":%s,\"idle_entries\":%" PRIu32 ","
        "\"light_sleep\":{\"count\":%" PRIu32 ",\"total_ms\":%" PRId64 ",\"longest_ms\":%" PRId64 ","
        "\"residency_since_boot_pct\":%d.%d,\"count_this_idle\":%" PRIu32 ",\"ms_this_idle\":%" PRId64 ","
        "\"residency_this_idle_pct\":%s},\"uptime_ms\":%" PRIu64 "}",
        i.state == POWER_IDLE ? "idle" : "interactive", i.auto_on ? "true" : "false",
        i.supported ? "true" : "false", i.light_sleep ? "true" : "false",
        i.timeout_s, i.since_activity_us / 1000, i.in_state_us / 1000,
        i.cpu_mhz, i.max_mhz, i.min_mhz, i.cpu_cap_mhz,
        i.locks_held ? "true" : "false", i.idle_entries,
        i.sleeps, i.slept_us / 1000, i.longest_sleep_us / 1000,
        boot_res / 10, boot_res % 10, i.sleeps_this_idle, i.slept_this_idle_us / 1000,
        idle_res,
        i.uptime_us / 1000);
}

esp_err_t power_dump_locks(FILE *out)
{
#if CONFIG_PM_ENABLE
    return esp_pm_dump_locks(out);
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}
