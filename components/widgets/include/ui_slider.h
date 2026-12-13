#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

typedef struct {
    int x, width, min, max;
} slider_track_t;

typedef struct {
    slider_track_t track;
    int start_x, start_value;
    bool grabbed, moved;
} slider_drag_t;

static inline int slider_center(slider_track_t t, int value)
{
    int range = t.max - t.min;
    if (range <= 0) return t.x;
    return t.x + ((int64_t)(value - t.min) * t.width + range / 2) / range;
}

static inline slider_drag_t slider_begin(slider_track_t t, int value, int x, int radius)
{
    return (slider_drag_t){
        .track = t, .start_x = x, .start_value = value,
        .grabbed = abs(x - slider_center(t, value)) <= radius,
    };
}

// Keep the exact initial value under the finger, even for tracks with more
// values than pixels. Touching outside the knob selects an absolute position.
static inline int slider_update(slider_drag_t *d, int x, int shown)
{
    slider_track_t t = d->track;
    int range = t.max - t.min;
    if (range <= 0) return t.min;
    int dx = x - d->start_x;
    if (abs(dx) >= 3) d->moved = true;
    if (!d->moved && d->grabbed) return d->start_value;

    // Work in units of 1/width of a step until the final rounding.
    int64_t target = d->grabbed
        ? (int64_t)(d->start_value - t.min) * t.width + (int64_t)dx * range
        : (int64_t)((d->moved ? x : d->start_x) - t.x) * range;
    if (target <= 0) return t.min;
    if (target >= (int64_t)range * t.width) return t.max;
    // Retain the current step through small reversals at a rounding boundary.
    if (d->moved && 4 * llabs(target - (int64_t)(shown - t.min) * t.width) < 3 * t.width)
        return shown;
    return t.min + (target + t.width / 2) / t.width;
}

// Velocity-sensitive dragging uses incremental positions with sample timestamps
// in microseconds. Keeping fractional steps allows slow movements to add up.
typedef struct {
    slider_track_t track;
    float value;
    int last_x;
    int64_t last_us;
} slider_speed_drag_t;

static inline int slider_speed_value(const slider_speed_drag_t *drag)
{
    return drag->track.min + (int)(drag->value - drag->track.min + 0.5f);
}

static inline slider_speed_drag_t slider_speed_begin(slider_track_t track, int value,
                                                     int x, int radius, int64_t us)
{
    float start = value;
    if (abs(x - slider_center(track, value)) > radius && track.width > 0) {
        int offset = x - track.x;
        if (offset < 0) offset = 0;
        if (offset > track.width) offset = track.width;
        start = track.min + (float)offset * (track.max - track.min) / track.width;
    }
    return (slider_speed_drag_t){ .track = track, .value = start, .last_x = x, .last_us = us };
}

static inline int slider_speed_move(slider_speed_drag_t *drag, int x, int64_t us)
{
    const slider_track_t track = drag->track;
    const int dx = x - drag->last_x;
    if (!dx || track.width <= 0) return slider_speed_value(drag);

    const int64_t elapsed = us - drag->last_us;
    const float speed = elapsed > 0 ? 1000000.0f * abs(dx) / elapsed : 240.0f;
    float blend = (speed - 40.0f) / (240.0f - 40.0f);
    if (blend < 0.0f) blend = 0.0f;
    if (blend > 1.0f) blend = 1.0f;
    const float gain = 0.25f + 0.75f * blend * blend * (3.0f - 2.0f * blend);
    drag->value += gain * dx * (track.max - track.min) / track.width;
    if (drag->value < track.min) drag->value = track.min;
    if (drag->value > track.max) drag->value = track.max;
    drag->last_us = us;
    drag->last_x = x;
    return slider_speed_value(drag);
}
