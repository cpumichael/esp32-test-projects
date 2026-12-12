#include "ui_stats.h"
#include <inttypes.h>
#include <stdio.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

enum { POLL = LCD_METRIC_COUNT, RESPONSE, METRICS };
static const char *const names[METRICS] = {
    "dma_wait", "frame_wait", "frame_hold", "snapshot_wait", "snapshot_copy",
    "render", NULL, "active_poll", "input_to_present"
};

typedef struct {
    uint64_t sum, max;
    uint32_t n, bins[7];
} timing_t;

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static timing_t timings[METRICS];
static const char *stage = "startup";
static uint32_t beats, errors;
static unsigned overflows, merged;

void ui_queue_stats(unsigned lost, unsigned moves)
{
    portENTER_CRITICAL(&lock);
    overflows = lost;
    merged = moves;
    portEXIT_CRITICAL(&lock);
}
static int64_t last_beat, last_sample, input;
static int transfer_error;

static void record(int index, int64_t us)
{
    static const int limits[] = { 1000, 5000, 10000, 25000, 50000, 100000 };
    int bin = 0;
    while (bin < 6 && us > limits[bin]) bin++;
    portENTER_CRITICAL(&lock);
    timing_t *t = &timings[index];
    t->n++;
    t->bins[bin]++;
    t->sum += us;
    if (us > (int64_t)t->max) t->max = us;
    portEXIT_CRITICAL(&lock);
}

void ui_observe(lcd_metric_t metric, int64_t value)
{
    if (metric == LCD_TRANSFER_ERROR) {
        portENTER_CRITICAL(&lock);
        transfer_error = value;
        portEXIT_CRITICAL(&lock);
    } else record(metric, value);
}

void ui_stage(const char *literal)
{
    portENTER_CRITICAL(&lock);
    last_beat = esp_timer_get_time();
    stage = literal;
    beats++;
    portEXIT_CRITICAL(&lock);
}

// Only the input owner records intervals. Exclude time waiting for a new contact.
void ui_sample(int64_t timestamp, bool down, bool error)
{
    if (last_sample) record(POLL, timestamp - last_sample);
    last_sample = down ? timestamp : 0;
    if (error) {
        portENTER_CRITICAL(&lock);
        errors++;
        portEXIT_CRITICAL(&lock);
    }
}

void ui_input(int64_t timestamp)
{
    input = timestamp;
}

void ui_presented(void)
{
    if (input) record(RESPONSE, esp_timer_get_time() - input);
    input = 0;
}

// Append to the existing sysstats object. Copy one metric at a time to bound
// both the critical section and the HTTP task's stack use.
int ui_json(char *dst, size_t capacity)
{
    portENTER_CRITICAL(&lock);
    uint32_t count = beats, reads = errors;
    const char *current = stage;
    int64_t last = last_beat;
    unsigned lost = overflows, moves = merged;
    int failure = transfer_error;
    portEXIT_CRITICAL(&lock);
    int n = snprintf(dst, capacity, ",\"ui\":{\"heartbeat\":%" PRIu32
                     ",\"age_ms\":%" PRId64 ",\"stage\":\"%s\",\"touch_errors\":%" PRIu32
                     ",\"overflows\":%u,\"merged\":%u,\"lcd_error\":%d,\"bin_upper_us\":[1000,5000,10000,25000,50000,100000,null]",
                     count, (esp_timer_get_time() - last) / 1000, current, reads, lost, moves, failure);
    for (int i = 0; i < METRICS; i++) {
        if (!names[i]) continue;
        if (n < 0 || n >= capacity) return -1;
        portENTER_CRITICAL(&lock);
        timing_t t = timings[i];
        portEXIT_CRITICAL(&lock);
        int written = snprintf(dst + n, capacity - n,
            ",\"%s\":{\"n\":%" PRIu32 ",\"sum_us\":%" PRIu64 ",\"avg_us\":%" PRIu64
            ",\"max_us\":%" PRIu64 ",\"bins\":[%" PRIu32 ",%" PRIu32 ",%" PRIu32
            ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%" PRIu32 "]}",
            names[i], t.n, t.sum, t.n ? t.sum / t.n : 0, t.max,
            t.bins[0], t.bins[1], t.bins[2], t.bins[3], t.bins[4], t.bins[5], t.bins[6]);
        if (written < 0) return -1;
        n += written;
    }
    if (n < 0 || n + 3 > capacity) return -1;
    dst[n++] = '}';
    dst[n++] = '}';
    dst[n] = 0;
    return n;
}
