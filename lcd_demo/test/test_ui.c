#include "ui_events.h"
#include "ui_slider.h"
#include <assert.h>
#include <stdio.h>

static void test_slider(void)
{
    slider_track_t t = {28, 264, 1, 100};
    int center = slider_center(t, 15);
    for (int offset = -11; offset <= 11; ++offset) {
        int x = center + offset;
        slider_drag_t d = slider_begin(t, 15, x, 11);
        assert(slider_update(&d, x, 15) == 15);
        assert(slider_update(&d, x + 2, 15) == 15 && !d.moved);
        assert(slider_update(&d, x - 3, 15) == 14 && d.moved);
        assert(slider_update(&d, x - 5, 14) == 13);
        assert(slider_update(&d, x - 8, 13) == 12);
        assert(slider_update(&d, x - 7, 12) == 12);
        assert(slider_update(&d, x, 12) == 15);
        assert(slider_update(&d, 0, 15) == 1);
        assert(slider_update(&d, 319, 1) == 100);
    }
    // A single coalesced move, then a reversal across a rounding boundary.
    slider_drag_t d = slider_begin(t, 15, center, 11);
    assert(slider_update(&d, center - 8, 15) == 12);
    assert(slider_update(&d, center - 5, 12) == 13);
    assert(slider_update(&d, center - 4, 13) == 13);
    for (int v = 1; v <= 100; ++v) {
        int x = slider_center(t, v);
        d = slider_begin(t, v < 50 ? 100 : 1, x, 11);
        assert(!d.grabbed && slider_update(&d, x, d.start_value) == v);
    }
    // Preserve intermediate values on dense HA tracks.
    t = (slider_track_t){24, 272, 2000, 6500};
    int x = slider_center(t, 2700) + 6;
    d = slider_begin(t, 2700, x, 11);
    assert(slider_update(&d, x, 2700) == 2700);
    assert(slider_update(&d, x + 4, 2700) == 2766);
    assert(slider_update(&d, x, 2766) == 2700);
    t.max = t.min;
    d = slider_begin(t, t.min, 24, 11);
    assert(slider_update(&d, 100, t.min) == t.min);
}

static void test_speed_slider(void)
{
    const slider_track_t t = {28, 264, 1, 100};
    const int x = slider_center(t, 15) + 8;
    slider_speed_drag_t d = slider_speed_begin(t, 15, x, 11, 0);
    assert(slider_speed_value(&d) == 15);
    for (int i = 1; i <= 21; ++i) {
        int v = slider_speed_move(&d, x - i, 30000LL * i);
        assert(v == (i < 6 ? 15 : i < 17 ? 14 : 13));
    }
    for (int i = 1; i <= 21; ++i)
        slider_speed_move(&d, x - 21 + i, 30000LL * (21 + i));
    assert(slider_speed_value(&d) == 15);

    d = slider_speed_begin(t, 15, x, 11, 0);
    assert(slider_speed_move(&d, x + 11, 10000) == 19);
    d = slider_speed_begin(t, 15, x, 11, 0);
    assert(slider_speed_move(&d, x + 11, 100000) == 17);
    d = slider_speed_begin(t, 15, x, 11, 0);
    assert(slider_speed_move(&d, x + 11, 330000) == 16);

    d = slider_speed_begin(t, 99, slider_center(t, 99), 11, 0);
    assert(slider_speed_move(&d, 319, 10000) == 100);
    assert(slider_speed_move(&d, 316, 20000) == 99);
    assert(slider_speed_move(&d, 0, 30000) == 1);
    assert(slider_speed_move(&d, 3, 40000) == 2);
    d = slider_speed_begin(t, 15, slider_center(t, 80), 11, 0);
    assert(slider_speed_value(&d) == 80);
}

int main(void)
{
    test_slider();
    test_speed_slider();
    input_queue_t q = {0};
    input_t e;
    contact_t c = {0};
    assert(!input_pop(&q, &e));
    assert(!contact_update(&c, (input_t){ .kind = UP }));
    input_push(&q, (input_t){ .kind = DOWN, .x = 10, .us = 1 });
    input_push(&q, (input_t){ .kind = MOVE, .x = 52, .max_motion = 42 });
    input_push(&q, (input_t){ .kind = MOVE, .x = 11, .max_motion = 42 });
    input_push(&q, (input_t){ .kind = UP, .us = 3 });
    assert(q.merged == 1 && q.count == 3);
    while (input_pop(&q, &e)) assert(contact_update(&c, e));
    assert(!c.active && c.first.us == 1 && c.last.x == 11 && c.max_motion == 42);

    for (int i = 0; i < 100; i++) {
        input_push(&q, (input_t){ .kind = DOWN });
        input_push(&q, (input_t){ .kind = CANCEL });
        assert(input_pop(&q, &e) && contact_update(&c, e) && c.active);
        assert(input_pop(&q, &e) && contact_update(&c, e) && !c.active);
        assert(!contact_update(&c, (input_t){ .kind = MOVE }));
    }
    for (unsigned i = 0; i < INPUT_CAPACITY; i++) input_push(&q, (input_t){ .kind = CLEAR });
    input_push(&q, (input_t){ .kind = UP });
    assert(q.overflows == 1 && input_pop(&q, &e) && e.kind == CANCEL && !q.count);
    for (unsigned i = 0; i < INPUT_CAPACITY; i++) input_push(&q, (input_t){ .kind = CLEAR });
    input_push(&q, (input_t){ .kind = DOWN });
    assert(q.overflows == 2 && input_pop(&q, &e) && e.kind == CANCEL);
    assert(input_pop(&q, &e) && e.kind == DOWN && !q.count);
    puts("UI input tests passed");
}
