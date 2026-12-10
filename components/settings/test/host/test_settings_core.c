// Host tests for settings_core.c: run with tools/test_settings.sh.
#include <stdio.h>
#include "settings_core.h"

static int s_failures;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); \
            s_failures++;                                                            \
        }                                                                            \
    } while (0)
#define CHECK_EQ(a, b)                                                                             \
    do {                                                                                           \
        long long _a = (long long)(a), _b = (long long)(b);                                        \
        if (_a != _b) {                                                                            \
            fprintf(stderr, "%s:%d: %s == %lld, expected %lld\n", __FILE__, __LINE__, #a, _a, _b); \
            s_failures++;                                                                          \
        }                                                                                          \
    } while (0)

#define MS 1000LL
#define DELAY (2000 * MS)

static const settings_def_t BRIGHTNESS = { "brightness", 1, 100, 100 };

static void test_defaults_and_validation(void)
{
    // Missing: the default.
    CHECK_EQ(settings_restore(&BRIGHTNESS, false, 0), 100);
    CHECK_EQ(settings_restore(&BRIGHTNESS, false, 42), 100);   // stored ignored when not found
    // In range, including both ends.
    CHECK_EQ(settings_restore(&BRIGHTNESS, true, 42), 42);
    CHECK_EQ(settings_restore(&BRIGHTNESS, true, 1), 1);
    CHECK_EQ(settings_restore(&BRIGHTNESS, true, 100), 100);
    // Out of range: the default, not a clamped value. 0 would be a black screen.
    CHECK_EQ(settings_restore(&BRIGHTNESS, true, 0), 100);
    CHECK_EQ(settings_restore(&BRIGHTNESS, true, 101), 100);
    CHECK_EQ(settings_restore(&BRIGHTNESS, true, -5), 100);
    CHECK_EQ(settings_restore(&BRIGHTNESS, true, INT32_MAX), 100);
    CHECK_EQ(settings_restore(&BRIGHTNESS, true, INT32_MIN), 100);
    CHECK(settings_in_range(&BRIGHTNESS, 1));
    CHECK(settings_in_range(&BRIGHTNESS, 100));
    CHECK(!settings_in_range(&BRIGHTNESS, 0));
    CHECK(!settings_in_range(&BRIGHTNESS, 101));
    // A different default.
    const settings_def_t other = { "x", -10, 10, -3 };
    CHECK_EQ(settings_restore(&other, true, 11), -3);
    CHECK_EQ(settings_restore(&other, true, -10), -10);
}

static void test_debounce_drag(void)
{
    settings_debounce_t d;
    settings_debounce_init(&d, 100, true);
    int32_t v = -1;
    CHECK_EQ(settings_debounce_wait_us(&d, 0), -1);
    CHECK(!settings_debounce_take(&d, 0, &v));

    // Dragging: a change every 30 ms for 1.5 s. Each change pushes the write back.
    int64_t t = 10 * MS;
    for (int i = 0; i < 50; i++, t += 30 * MS) {
        settings_debounce_note(&d, 90 - i, t, DELAY);
        CHECK(!settings_debounce_take(&d, t, &v));
    }
    const int64_t last = t - 30 * MS;   // time of the last change, value 41
    CHECK_EQ(settings_debounce_wait_us(&d, last), DELAY);
    CHECK_EQ(settings_debounce_wait_us(&d, last + 500 * MS), 1500 * MS);
    CHECK(!settings_debounce_take(&d, last + DELAY - 1, &v));
    CHECK(settings_debounce_take(&d, last + DELAY, &v));   // exactly one write, the final value
    CHECK_EQ(v, 41);
    CHECK_EQ(settings_debounce_wait_us(&d, last + DELAY), -1);
    CHECK(!settings_debounce_take(&d, last + 10 * DELAY, &v));   // nothing more
    settings_debounce_done(&d, v, true);
    CHECK_EQ(d.persisted, 41);
}

static void test_debounce_unchanged(void)
{
    settings_debounce_t d;
    int32_t v = -1;
    // Drag away and back to the persisted value: no write.
    settings_debounce_init(&d, 60, true);
    settings_debounce_note(&d, 30, 0, DELAY);
    settings_debounce_note(&d, 60, 100 * MS, DELAY);
    CHECK(!settings_debounce_take(&d, 100 * MS + DELAY, &v));
    CHECK_EQ(settings_debounce_wait_us(&d, 100 * MS + DELAY), -1);   // and nothing left pending

    // After a write, setting the same value again doesn't write again.
    settings_debounce_note(&d, 70, 0, DELAY);
    CHECK(settings_debounce_take(&d, DELAY, &v));
    settings_debounce_done(&d, v, true);
    settings_debounce_note(&d, 70, 5 * DELAY, DELAY);
    CHECK(!settings_debounce_take(&d, 6 * DELAY, &v));

    // Nothing saved yet (persisted = default, known): choosing the default doesn't write.
    settings_debounce_init(&d, 100, true);
    settings_debounce_note(&d, 100, 0, DELAY);
    CHECK(!settings_debounce_take(&d, DELAY, &v));
}

static void test_debounce_unknown_and_failure(void)
{
    settings_debounce_t d;
    int32_t v = -1;
    // Flash content unknown (invalid stored value, read error): even the same value is written.
    settings_debounce_init(&d, 100, false);
    settings_debounce_note(&d, 100, 0, DELAY);
    CHECK(settings_debounce_take(&d, DELAY, &v));
    CHECK_EQ(v, 100);
    settings_debounce_done(&d, v, true);
    CHECK(d.persisted_known);

    // A failed write: no retry on its own, and the next change is written even if it equals it.
    settings_debounce_note(&d, 50, 0, DELAY);
    CHECK(settings_debounce_take(&d, DELAY, &v));
    settings_debounce_done(&d, v, false);
    CHECK(!d.persisted_known);
    CHECK_EQ(settings_debounce_wait_us(&d, DELAY), -1);
    CHECK(!settings_debounce_take(&d, 10 * DELAY, &v));
    settings_debounce_note(&d, 50, 10 * DELAY, DELAY);
    CHECK(settings_debounce_take(&d, 11 * DELAY, &v));
    CHECK_EQ(v, 50);
}

static void test_debounce_overdue(void)
{
    // A worker that wakes late still writes, and wait reports 0, not a negative time.
    settings_debounce_t d;
    int32_t v = -1;
    settings_debounce_init(&d, 10, true);
    settings_debounce_note(&d, 20, 1000 * MS, DELAY);
    CHECK_EQ(settings_debounce_wait_us(&d, 1000 * MS + DELAY + 700 * MS), 0);
    CHECK(settings_debounce_take(&d, 1000 * MS + DELAY + 700 * MS, &v));
    CHECK_EQ(v, 20);
}

int main(void)
{
    test_defaults_and_validation();
    test_debounce_drag();
    test_debounce_unchanged();
    test_debounce_unknown_and_failure();
    test_debounce_overdue();
    if (s_failures) {
        fprintf(stderr, "%d check(s) failed\n", s_failures);
        return 1;
    }
    printf("settings_core: all tests passed\n");
    return 0;
}
