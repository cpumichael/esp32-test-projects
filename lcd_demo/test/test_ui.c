#include "ui_events.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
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
