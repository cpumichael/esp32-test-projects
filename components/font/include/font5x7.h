#pragma once

#include <stdint.h>

// Classic 5x7 ASCII font shared by the display components (oled, lcd).
// A glyph is 5 bytes, one per column left to right; bit 0 is the top row.
// Characters are drawn 6 px apart (1 px spacing column) and 7 px tall.

#define FONT5X7_FIRST 0x20
#define FONT5X7_LAST  0x7E
#define FONT5X7_W     5
#define FONT5X7_H     7
#define FONT5X7_ADVANCE 6

// Glyph for a character; anything outside 0x20..0x7E renders as '?'.
const uint8_t *font5x7_glyph(char c);
