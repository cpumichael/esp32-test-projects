#pragma once

#include "font.h"
#include "ui_slider.h"

typedef struct { int x, y, w, h; } widget_box_t;

typedef struct {
    uint16_t bg;         // page background
    uint16_t surface;    // status bar, cards, neutral buttons
    uint16_t text;
    uint16_t dim;        // secondary text
    uint16_t accent;     // primary buttons, slider fill, toggles
    uint16_t on_accent;  // text on accent
    uint16_t track;      // slider track, separators, borders
} widget_palette_t;

typedef enum { BTN_PRIMARY, BTN_SECONDARY, BTN_NEUTRAL } widget_button_style_t;

bool widget_contains(widget_box_t box, int x, int y);

// Draw from the same task and frame as the surrounding LCD content.
void widget_label(widget_box_t box, const char *text, const font_t *font, uint16_t fg, uint16_t bg);
void widget_button(widget_box_t box, const char *label, const font_t *font,
                   widget_button_style_t style, bool pressed, const widget_palette_t *palette);
void widget_toggle(widget_box_t box, bool on, const widget_palette_t *palette);
// Track width is knob travel in pixels. Pass a knob radius of at least 4 px.
void widget_slider(slider_track_t track, int y, int radius, int value, const widget_palette_t *palette);
// Redraw after a value change. Pass old_value below the minimum for a full draw.
void widget_slider_update(slider_track_t track, int y, int radius, int value, int old_value,
                          const widget_palette_t *palette);
