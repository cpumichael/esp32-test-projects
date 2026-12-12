#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

typedef enum { DOWN, MOVE, UP, CANCEL, CLEAR } input_kind_t;
typedef struct {
    input_kind_t kind;
    int x, y, raw_x, raw_y, max_motion;
    int64_t us;
} input_t;

#define INPUT_CAPACITY 16
typedef struct {
    input_t items[INPUT_CAPACITY];
    unsigned head, count, overflows, merged;
} input_queue_t;

// Caller serializes push/pop. Preserve ordering across contacts. On overload
// invalidate the entire gesture rather than applying a release to the wrong press.
static inline void input_push(input_queue_t *q, input_t e)
{
    unsigned tail = (q->head + q->count) % INPUT_CAPACITY;
    unsigned last = (tail + INPUT_CAPACITY - 1) % INPUT_CAPACITY;
    if (q->count && e.kind == MOVE && q->items[last].kind == MOVE) {
        q->items[last] = e;
        q->merged++;
        return;
    }
    if (q->count == INPUT_CAPACITY) {
        q->overflows++;
        q->head = 0;
        q->count = 1;
        q->items[0] = (input_t){ .kind = CANCEL, .us = e.us };
        if (e.kind != DOWN && e.kind != CLEAR) return;
        tail = 1;
    }
    q->items[tail] = e;
    q->count++;
}

static inline bool input_pop(input_queue_t *q, input_t *e)
{
    if (!q->count) return false;
    *e = q->items[q->head];
    q->head = (q->head + 1) % INPUT_CAPACITY;
    q->count--;
    return true;
}

typedef struct {
    input_t first, last;
    int max_motion;
    bool active;
} contact_t;

static inline bool contact_update(contact_t *c, input_t e)
{
    if (e.kind == DOWN) {
        *c = (contact_t){ .first = e, .last = e, .active = true };
    } else if (!c->active) {
        return false;
    } else if (e.kind == MOVE) {
        c->last = e;
        int motion = abs(e.x - c->first.x) + abs(e.y - c->first.y);
        if (motion < e.max_motion) motion = e.max_motion;
        if (motion > c->max_motion) c->max_motion = motion;
    } else {
        c->active = false;
    }
    return true;
}
