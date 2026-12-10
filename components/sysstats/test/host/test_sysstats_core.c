// Host tests for sysstats_core.c: run with tools/test_sysstats.sh.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sysstats_core.h"

static int s_failures;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
            s_failures++;                                                        \
        }                                                                        \
    } while (0)
#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        long long _a = (long long)(a), _b = (long long)(b);                                \
        if (_a != _b) {                                                                    \
            fprintf(stderr, "%s:%d: %s == %lld, expected %lld\n", __FILE__, __LINE__, #a, _a, _b); \
            s_failures++;                                                                  \
        }                                                                                  \
    } while (0)

// Tasks named IDLE<n> are core n's idle task; core is the affinity (-1 = none).
static void add_task(sysstats_snapshot_t *s, const char *name, uint32_t number, uint32_t runtime, int core)
{
    sysstats_task_t *t = &s->tasks[s->task_count++];
    memset(t, 0, sizeof(*t));
    snprintf(t->name, sizeof(t->name), "%s", name);
    t->number = number;
    t->runtime = runtime;
    t->core = core >= 0 ? (int8_t)core : SYSSTATS_NO_AFFINITY;
    t->idle_core = strncmp(name, "IDLE", 4) == 0 ? (int8_t)core : -1;
}

static void init(sysstats_snapshot_t *s, uint32_t time, uint8_t ncores)
{
    memset(s, 0, sizeof(*s));
    s->time = time;
    s->ncores = ncores;
    s->complete = true;
}

static void test_permille(void)
{
    CHECK_EQ(sysstats_permille(0, 1000000), 0);
    CHECK_EQ(sysstats_permille(500000, 1000000), 500);
    CHECK_EQ(sysstats_permille(1000000, 1000000), 1000);
    CHECK_EQ(sysstats_permille(1234, 10000), 123);     // 12.34 % -> 12.3
    CHECK_EQ(sysstats_permille(1235, 10000), 124);     // rounds half up
    CHECK_EQ(sysstats_permille(1100000, 1000000), 1000); // late credit clamps to 100 %
    CHECK_EQ(sysstats_permille(UINT32_MAX, UINT32_MAX), 1000); // no 32-bit overflow in part * 1000
    CHECK_EQ(sysstats_permille(UINT32_MAX / 4, UINT32_MAX), 250);
    CHECK_EQ(sysstats_permille(5, 0), SYSSTATS_UNKNOWN);
}

static void test_delta_rollover(void)
{
    CHECK_EQ(sysstats_delta(100, 50), 50);
    CHECK_EQ(sysstats_delta(0x00000010u, 0xFFFFFFF0u), 0x20);
    CHECK_EQ(sysstats_delta(0, UINT32_MAX), 1);
}

static void test_initial_sample(void)
{
    sysstats_snapshot_t cur;
    init(&cur, 5000000, 2);
    add_task(&cur, "IDLE0", 1, 4000000, 0);
    add_task(&cur, "main", 3, 900000, -1);

    // No previous sample at all.
    sysstats_compute(NULL, &cur);
    CHECK(!cur.valid);
    CHECK_EQ(cur.interval_us, 0);
    CHECK_EQ(cur.total_cpu_x10, SYSSTATS_UNKNOWN);
    CHECK_EQ(cur.core_cpu_x10[0], SYSSTATS_UNKNOWN);
    CHECK_EQ(cur.core_cpu_x10[1], SYSSTATS_UNKNOWN);
    CHECK_EQ(cur.tasks[0].cpu_x10, SYSSTATS_UNKNOWN);
    CHECK_EQ(cur.tasks[1].cpu_x10, SYSSTATS_UNKNOWN);

    // The zeroed snapshot the sampler starts from: incomplete, so still the initial sample,
    // and counters since boot are not reported as an interval.
    sysstats_snapshot_t zero;
    memset(&zero, 0, sizeof(zero));
    sysstats_compute(&zero, &cur);
    CHECK(!cur.valid);
    CHECK_EQ(cur.tasks[1].cpu_x10, SYSSTATS_UNKNOWN);

    // An incomplete (overflowed) previous sample restarts the baseline.
    sysstats_snapshot_t prev;
    init(&prev, 4000000, 2);
    prev.complete = false;
    sysstats_compute(&prev, &cur);
    CHECK(!cur.valid);

    // So does an incomplete current sample.
    init(&prev, 4000000, 2);
    add_task(&prev, "IDLE0", 1, 3000000, 0);
    cur.complete = false;
    sysstats_compute(&prev, &cur);
    CHECK(!cur.valid);

    // Zero elapsed time: no interval.
    cur.complete = true;
    prev.time = cur.time;
    sysstats_compute(&prev, &cur);
    CHECK(!cur.valid);
}

static void test_utilization_dual_core(void)
{
    sysstats_snapshot_t prev, cur;
    init(&prev, 10000000, 2);
    add_task(&prev, "IDLE0", 1, 8000000, 0);
    add_task(&prev, "IDLE1", 2, 9000000, 1);
    add_task(&prev, "main", 3, 1500000, -1);
    add_task(&prev, "wifi", 4, 500000, 0);
    add_task(&prev, "gone", 5, 100000, -1);   // deleted before the next sample

    init(&cur, 11000000, 2);                   // 1 s later
    // Different order than prev: matched by task number, not index.
    add_task(&cur, "main", 3, 1500000 + 250000, -1);
    add_task(&cur, "IDLE1", 2, 9000000 + 900000, 1);
    add_task(&cur, "IDLE0", 1, 8000000 + 700000, 0);
    add_task(&cur, "wifi", 4, 500000 + 50000, 0);
    add_task(&cur, "new", 6, 30000, -1);       // created during the interval

    sysstats_compute(&prev, &cur);
    CHECK(cur.valid);
    CHECK_EQ(cur.interval_us, 1000000);
    CHECK_EQ(cur.tasks[0].cpu_x10, 250);       // main 25 %
    CHECK_EQ(cur.tasks[1].cpu_x10, 900);       // IDLE1 90 %
    CHECK_EQ(cur.tasks[2].cpu_x10, 700);       // IDLE0 70 %
    CHECK_EQ(cur.tasks[3].cpu_x10, 50);        // wifi 5 %
    CHECK_EQ(cur.tasks[4].cpu_x10, 30);        // new: its whole counter, 3 %
    CHECK_EQ(cur.core_cpu_x10[0], 300);        // 100 - 70
    CHECK_EQ(cur.core_cpu_x10[1], 100);        // 100 - 90
    CHECK_EQ(cur.total_cpu_x10, 200);          // average of the cores
}

static void test_utilization_single_core(void)
{
    sysstats_snapshot_t prev, cur;
    init(&prev, 0, 1);
    add_task(&prev, "IDLE", 1, 0, 0);
    init(&cur, 2000000, 1);                    // a 2 s interval (late timer)
    add_task(&cur, "IDLE", 1, 1500000, 0);
    sysstats_compute(&prev, &cur);
    CHECK(cur.valid);
    CHECK_EQ(cur.tasks[0].cpu_x10, 750);
    CHECK_EQ(cur.core_cpu_x10[0], 250);
    CHECK_EQ(cur.core_cpu_x10[1], SYSSTATS_UNKNOWN);
    CHECK_EQ(cur.total_cpu_x10, 250);
}

static void test_rollover(void)
{
    // The timestamp and the task counters wrap past 2^32 between samples.
    sysstats_snapshot_t prev, cur;
    init(&prev, 0xFFF0BDC0u, 2);               // 1,000,000 us before the wrap
    add_task(&prev, "IDLE0", 1, 0xFFFFFFFFu - 99999, 0);
    add_task(&prev, "IDLE1", 2, 0x7FFFFFFFu, 1);
    add_task(&prev, "busy", 3, 0xFFFF0000u, -1);

    init(&cur, 0x00000000u + 500000, 2);       // 1.5 s later, after the wrap
    add_task(&cur, "IDLE0", 1, 1100000 - 100000, 0);      // +1.1 s, clamps to 100 %
    add_task(&cur, "IDLE1", 2, 0x7FFFFFFFu + 1500000u, 1); // +1.5 s, no wrap
    add_task(&cur, "busy", 3, 0xFFFF0000u + 300000u, -1);  // wraps, +0.3 s

    sysstats_compute(&prev, &cur);
    CHECK(cur.valid);
    CHECK_EQ(cur.interval_us, 1500000);
    CHECK_EQ(cur.tasks[0].cpu_x10, 733);       // 1.1 / 1.5
    CHECK_EQ(cur.tasks[1].cpu_x10, 1000);
    CHECK_EQ(cur.tasks[2].cpu_x10, 200);
    CHECK_EQ(cur.core_cpu_x10[0], 267);
    CHECK_EQ(cur.core_cpu_x10[1], 0);
    CHECK_EQ(cur.total_cpu_x10, 134);          // (267 + 0) / 2 rounded
}

static void test_missing_idle(void)
{
    sysstats_snapshot_t prev, cur;
    init(&prev, 0, 2);
    add_task(&prev, "IDLE0", 1, 0, 0);
    init(&cur, 1000000, 2);
    add_task(&cur, "IDLE0", 1, 400000, 0);
    sysstats_compute(&prev, &cur);
    CHECK(cur.valid);
    CHECK_EQ(cur.core_cpu_x10[0], 600);
    CHECK_EQ(cur.core_cpu_x10[1], SYSSTATS_UNKNOWN);
    CHECK_EQ(cur.total_cpu_x10, SYSSTATS_UNKNOWN);  // not an average of one core
}

static void test_json(void)
{
    sysstats_snapshot_t prev, cur;
    init(&prev, 0, 2);
    add_task(&prev, "IDLE0", 1, 0, 0);
    add_task(&prev, "IDLE1", 2, 0, 1);
    init(&cur, 1000000, 2);
    add_task(&cur, "IDLE0", 1, 875000, 0);
    add_task(&cur, "IDLE1", 2, 990000, 1);
    add_task(&cur, "q\"\\\x01", 7, 5, -1);
    cur.tasks[0].priority = 0;
    cur.tasks[0].stack_hwm = 1024;
    cur.tasks[2].priority = 5;
    cur.tasks[2].stack_hwm = 300;
    cur.sample = 42;
    cur.cpu_mhz = 240;
    cur.heap_free = 123456;
    cur.heap_min_free = 100000;
    cur.uptime_us = 3600500000ull;
    sysstats_compute(&prev, &cur);

    const char *want =
        "{\"sample\":42,\"valid\":true,\"interval_ms\":1000,\"uptime_s\":3600,\"cpu_mhz\":240,"
        "\"cpu\":{\"total\":6.8,\"cores\":[12.5,1.0]},\"heap\":{\"free\":123456,\"min_free\":100000},"
        "\"tasks_complete\":true,\"tasks\":["
        "{\"name\":\"IDLE0\",\"cpu\":87.5,\"core\":0,\"priority\":0,\"stack_hwm\":1024},"
        "{\"name\":\"IDLE1\",\"cpu\":99.0,\"core\":1,\"priority\":0,\"stack_hwm\":0},"
        "{\"name\":\"q\\\"\\\\\\u0001\",\"cpu\":0.0,\"core\":null,\"priority\":5,\"stack_hwm\":300}]}";
    const size_t len = sysstats_format_json(&cur, NULL, 0);
    CHECK_EQ(len, strlen(want));
    char *buf = malloc(len + 1);
    CHECK_EQ(sysstats_format_json(&cur, buf, len + 1), len);
    if (strcmp(buf, want) != 0) {
        fprintf(stderr, "JSON mismatch:\n got  %s\n want %s\n", buf, want);
        s_failures++;
    }
    // Too small a buffer: truncated and terminated, same length reported.
    char small[16];
    CHECK_EQ(sysstats_format_json(&cur, small, sizeof(small)), len);
    CHECK_EQ(strlen(small), sizeof(small) - 1);
    free(buf);

    // Initial sample: utilization is null.
    sysstats_compute(NULL, &cur);
    char out[1024];
    sysstats_format_json(&cur, out, sizeof(out));
    CHECK(strstr(out, "\"valid\":false,\"interval_ms\":0") != NULL);
    CHECK(strstr(out, "\"cpu\":{\"total\":null,\"cores\":[null,null]}") != NULL);
    CHECK(strstr(out, "\"name\":\"IDLE0\",\"cpu\":null") != NULL);
}

int main(void)
{
    test_permille();
    test_delta_rollover();
    test_initial_sample();
    test_utilization_dual_core();
    test_utilization_single_core();
    test_rollover();
    test_missing_idle();
    test_json();
    if (s_failures) {
        fprintf(stderr, "%d check(s) failed\n", s_failures);
        return 1;
    }
    printf("sysstats_core: all tests passed\n");
    return 0;
}
