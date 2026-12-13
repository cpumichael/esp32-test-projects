#include "widgets.h"
#include "lcd.h"

#define PRESS_DARKEN 128     // pressed primary: accent mixed this much (of 255) toward black (50 %)
#define PRESS_TINT   72      // pressed secondary/neutral: fill mixed this much toward the accent

bool widget_contains(widget_box_t b, int x, int y)
{
    return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
}

void widget_label(widget_box_t b, const char *s, const font_t *f, uint16_t fg, uint16_t bg)
{
    lcd_text_font(b.x + (b.w - lcd_text_font_width(s, f)) / 2,
                  b.y + (b.h - lcd_font_height(f)) / 2, s, f, fg, bg);
}

// Button styles. Pressed (shown while the finger is down): primary darkens its accent,
// secondary and neutral get an accent tint. Neither depends on the text color, which
// equals or nearly equals the accent in some themes (Amber, Terminal).
static void button_colors(const widget_palette_t *palette, widget_button_style_t style, bool pressed, uint16_t *fill, uint16_t *border, uint16_t *text)
{
    switch (style) {
    case BTN_PRIMARY:
        *fill = pressed ? lcd_mix(palette->accent, LCD_BLACK, PRESS_DARKEN) : palette->accent;
        *border = *fill;
        // A black label is unreadable on the darkened accent, so it turns white while pressed.
        *text = pressed && palette->on_accent == LCD_BLACK ? LCD_WHITE : palette->on_accent;
        break;
    case BTN_SECONDARY:
        *fill = pressed ? lcd_mix(palette->bg, palette->accent, PRESS_TINT) : palette->bg;
        *border = palette->accent;
        *text = palette->accent;
        break;
    default:
        *fill = pressed ? lcd_mix(palette->surface, palette->accent, PRESS_TINT) : palette->surface;
        *border = palette->track;
        *text = palette->text;
        break;
    }
}

void widget_button(widget_box_t b, const char *label, const font_t *font,
                   widget_button_style_t style, bool pressed, const widget_palette_t *palette)
{
    uint16_t fill, border, text;
    button_colors(palette, style, pressed, &fill, &border, &text);
    lcd_round_box(b.x, b.y, b.w, b.h, 8, border == fill ? 0 : 2, border, fill, palette->bg);
    widget_label(b, label, font, text, fill);
}

void widget_toggle(widget_box_t b, bool on, const widget_palette_t *palette)
{
    const int d = b.h - 6;
    const lcd_shape_t layers[] = {
        { b.x, b.y, b.w, b.h, b.h / 2, on ? palette->accent : palette->track },
        { on ? b.x + b.w - d - 3 : b.x + 3, b.y + 3, d, d, d / 2, on ? LCD_WHITE : palette->dim },
    };
    lcd_round_layers(b.x, b.y, b.w, b.h, palette->surface, layers, 2);
}

void widget_slider_update(slider_track_t track, int y, int radius, int value, int old_value,
                          const widget_palette_t *palette)
{
    const int knob_x = slider_center(track, value);
    const lcd_shape_t layers[] = {
        { track.x - 4, y - 4, track.width + 8, 8, 4, palette->track },
        { track.x - 4, y - 4, knob_x - track.x + 8, 8, 4, palette->accent },
        { knob_x - radius, y - radius, 2 * radius, 2 * radius, radius, palette->text },
    };
    int left = track.x - radius - 1;
    int right = track.x + track.width + radius + 1;
    if (old_value >= track.min && old_value <= track.max) {
        const int old_x = slider_center(track, old_value);
        if (old_x == knob_x) return;
        left = (old_x < knob_x ? old_x : knob_x) - radius - 1;
        right = (old_x > knob_x ? old_x : knob_x) + radius + 1;
    }
    lcd_round_layers(left, y - radius - 1, right - left, 2 * radius + 2, palette->bg, layers, 3);
}

void widget_slider(slider_track_t track, int y, int radius, int value, const widget_palette_t *palette)
{
    widget_slider_update(track, y, radius, value, track.min - 1, palette);
}
