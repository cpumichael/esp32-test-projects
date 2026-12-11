#!/usr/bin/env python3
"""Convert a TrueType font into an anti-aliased bitmap font for components/font.

    python tools/fontgen.py <font.ttf> <size_px> <c_name> <out.c> [--hinting {normal,original}] [--render MODE] [--axis name=value ...] [--license TEXT]
    e.g. python tools/fontgen.py AtkinsonHyperlegible-Regular.ttf 16 font_atkinson16 components/font/font_atkinson16.c
         python tools/fontgen.py "Inter[opsz,wght].ttf" 16 font_inter_bold16 out.c --axis wght=700

Variable fonts: --axis sets an axis (wght, wdth, ...). An opsz axis defaults to the pixel
size, so small sizes use the font's text cut. Unset axes keep their default.

By default, FreeType's Normal auto-hinter supplies the grayscale bitmaps and glyph
advances. For the previous Pillow rasterization and spacing, use --hinting original.
Install Pillow and freetype-py in a throwaway venv, not the ESP-IDF one.
The output is committed, so normal builds don't need this script.

Each glyph is stored as 4-bit alpha (16 levels), two pixels per byte, high nibble first,
rows packed with no padding, each glyph starting on a byte boundary. Covers ASCII 0x20-0x7E.

Subpixel rendering (--render lcd-rgb, lcd-bgr, lcdv-rgb, lcdv-bgr; needs --hinting normal):
glyphs are hinted exactly as in the grayscale mode (same outlines, bearings and advances),
then rasterized with FreeType's FT_RENDER_MODE_LCD (horizontal stripes) or
FT_RENDER_MODE_LCD_V (vertical stripes). Each pixel stores three 4-bit coverages in R, G, B
order (.format = FONT_FORMAT_RGB4), as a nibble stream with the same packing as above.
Subpixel 0 of FreeType's output is the left (or top) third of a pixel, so the panel order
decides which channel it drives: RGB puts it in R, BGR in B.
FreeType builds without FT_CONFIG_OPTION_SUBPIXEL_RENDERING (freetype-py's wheel, Homebrew)
use "Harmony" LCD rendering: each channel is the coverage of a full-pixel-wide window shifted
by -1/3, 0 or +1/3 pixel, which is a 3-tap box filter over the subpixels (about FreeType's
FT_LCD_FILTER_LIGHT). Builds with ClearType-style rendering get FT_LCD_FILTER_DEFAULT here.
Blank border columns and rows that FreeType adds for the filter are trimmed.

1-bit rendering (--render mono; needs --hinting normal): the same hinted outlines rasterized
with FT_RENDER_MODE_MONO (no antialiasing), stored in the normal 4-bit format with levels 0
and 15 only, so it draws through the grayscale path and only the rasterization differs.
"""
import argparse
import os
import sys

from PIL import Image, ImageDraw, ImageFont

FIRST, LAST = 0x20, 0x7E
# --render: FreeType render mode, stripe direction, and the channel (0 R, 1 G, 2 B) each
# subpixel (left to right, or top to bottom) drives.
RENDERS = {
    "gray":     (None, None, None),
    "mono":     ("FT_RENDER_MODE_MONO", None, None),
    "lcd-rgb":  ("FT_RENDER_MODE_LCD", "h", (0, 1, 2)),
    "lcd-bgr":  ("FT_RENDER_MODE_LCD", "h", (2, 1, 0)),
    "lcdv-rgb": ("FT_RENDER_MODE_LCD_V", "v", (0, 1, 2)),
    "lcdv-bgr": ("FT_RENDER_MODE_LCD_V", "v", (2, 1, 0)),
}


def original_glyph(font, ch):
    left, top, right, bottom = font.getbbox(ch, anchor="ls")
    w, h = max(0, right - left), max(0, bottom - top)
    img = Image.new("L", (w, h), 0)
    if w and h:
        ImageDraw.Draw(img).text((-left, -top), ch, font=font, fill=255, anchor="ls")
    return left, top, w, h, round(font.getlength(ch)), img.tobytes()


def hinted_glyph(face, ch, freetype):
    face.load_char(ch, freetype.FT_LOAD_RENDER | freetype.FT_LOAD_NO_BITMAP
                   | freetype.FT_LOAD_FORCE_AUTOHINT | freetype.FT_LOAD_TARGET_NORMAL)
    slot = face.glyph
    bitmap = slot.bitmap
    w, h = bitmap.width, bitmap.rows
    pixels = b""
    if w and h:
        if bitmap.pixel_mode != freetype.FT_PIXEL_MODE_GRAY or bitmap.num_grays != 256 or bitmap.pitch < w:
            sys.exit(f"{ch!r}: expected an 8-bit grayscale bitmap with positive pitch")
        data = bytes(bitmap.buffer)
        pixels = b"".join(data[y * bitmap.pitch:y * bitmap.pitch + w] for y in range(h))
    return slot.bitmap_left, -slot.bitmap_top, w, h, round(slot.advance.x / 64), pixels


def mono_glyph(face, ch, freetype):
    """Hint like hinted_glyph, rasterize without antialiasing. Pixels are 0 or 255."""
    face.load_char(ch, freetype.FT_LOAD_NO_BITMAP | freetype.FT_LOAD_FORCE_AUTOHINT
                   | freetype.FT_LOAD_TARGET_NORMAL)
    slot = face.glyph
    advance = round(slot.advance.x / 64)
    slot.render(freetype.FT_RENDER_MODE_MONO)
    bitmap = slot.bitmap
    w, h = bitmap.width, bitmap.rows
    pixels = b""
    if w and h:
        if bitmap.pixel_mode != freetype.FT_PIXEL_MODE_MONO or bitmap.pitch < (w + 7) // 8:
            sys.exit(f"{ch!r}: expected a 1-bit bitmap with positive pitch")
        data = bytes(bitmap.buffer)
        pixels = bytes(255 if data[y * bitmap.pitch + x // 8] & (0x80 >> (x % 8)) else 0
                       for y in range(h) for x in range(w))
    return slot.bitmap_left, -slot.bitmap_top, w, h, advance, pixels


def subpixel_glyph(face, ch, freetype, render):
    """Hint like hinted_glyph, rasterize per subpixel. Pixels are (r, g, b) coverages 0..255."""
    mode_name, direction, channels = RENDERS[render]
    face.load_char(ch, freetype.FT_LOAD_NO_BITMAP | freetype.FT_LOAD_FORCE_AUTOHINT
                   | freetype.FT_LOAD_TARGET_NORMAL)
    slot = face.glyph
    advance = round(slot.advance.x / 64)
    slot.render(getattr(freetype, mode_name))
    bitmap = slot.bitmap
    expected = freetype.FT_PIXEL_MODE_LCD if direction == "h" else freetype.FT_PIXEL_MODE_LCD_V
    if bitmap.width and bitmap.rows and (bitmap.pixel_mode != expected or bitmap.pitch < bitmap.width):
        sys.exit(f"{ch!r}: unexpected bitmap mode {bitmap.pixel_mode} or pitch {bitmap.pitch}")
    w = bitmap.width // 3 if direction == "h" else bitmap.width
    h = bitmap.rows if direction == "h" else bitmap.rows // 3
    data = bytes(bitmap.buffer)
    pixels = []
    for y in range(h):
        row = []
        for x in range(w):
            if direction == "h":
                samples = data[y * bitmap.pitch + 3 * x:y * bitmap.pitch + 3 * x + 3]
            else:
                samples = [data[(3 * y + i) * bitmap.pitch + x] for i in range(3)]
            rgb = [0, 0, 0]
            for i, channel in enumerate(channels):
                rgb[channel] = samples[i]
            row.append(tuple(rgb))
        pixels.append(row)
    left, top = slot.bitmap_left, -slot.bitmap_top
    # Trim blank borders (FreeType pads the box for the filter).
    lit = lambda px: any(v * 15 + 127 >= 255 for v in px)   # nonzero after 4-bit quantization
    while pixels and not any(lit(p) for p in pixels[0]):
        pixels.pop(0)
        top += 1
    while pixels and not any(lit(p) for p in pixels[-1]):
        pixels.pop()
    while pixels and pixels[0] and not any(lit(r[0]) for r in pixels):
        pixels = [r[1:] for r in pixels]
        left += 1
    while pixels and pixels[0] and not any(lit(r[-1]) for r in pixels):
        pixels = [r[:-1] for r in pixels]
    h = len(pixels)
    w = len(pixels[0]) if h else 0
    return left, top, w, h, advance, [v for r in pixels for px in r for v in px]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("ttf")
    ap.add_argument("size", type=int)
    ap.add_argument("name")
    ap.add_argument("out")
    ap.add_argument("--hinting", choices=("normal", "original"), default="normal")
    ap.add_argument("--render", choices=tuple(RENDERS), default="gray",
                    help="gray (4-bit alpha), mono (1-bit, stored as 4-bit 0/15) or subpixel coverage for a panel stripe layout")
    ap.add_argument("--axis", action="append", default=[], metavar="NAME=VALUE")
    ap.add_argument("--license", default="See components/font/licenses/ for the font license.")
    args = ap.parse_args()
    ttf, size, name, out = args.ttf, args.size, args.name, args.out
    font = ImageFont.truetype(ttf, size)

    axes_desc = ""
    try:
        axes = font.get_variation_axes()
    except Exception:
        axes = []
    values = []
    if axes:
        wanted = dict(a.split("=", 1) for a in args.axis)
        for axis in axes:
            tag = axis["name"].decode() if isinstance(axis["name"], bytes) else str(axis["name"])
            key = {"Weight": "wght", "Width": "wdth", "Optical size": "opsz", "Optical Size": "opsz"}.get(tag, tag)
            if key in wanted:
                value = float(wanted.pop(key))
            elif key == "opsz":
                value = float(size)
            else:
                value = axis["default"]
            value = max(axis["minimum"], min(axis["maximum"], value))
            values.append(value)
            axes_desc += f" {key}={value:g}"
        if wanted:
            sys.exit(f"unknown axes {sorted(wanted)}; font has {[a['name'] for a in axes]}")
        font.set_variation_by_axes(values)
    elif args.axis:
        sys.exit("--axis given, but this font has no variation axes")
    ascent, descent = font.getmetrics()
    height = ascent + descent
    if args.render != "gray" and args.hinting != "normal":
        ap.error("mono and subpixel rendering need --hinting normal")
    face = None
    if args.hinting == "normal":
        try:
            import freetype
        except ImportError:
            ap.error("Normal auto-hinting requires freetype-py")
        face = freetype.Face(ttf)
        if values:
            face.set_var_design_coords(values)
        face.set_pixel_sizes(0, size)
        if args.render not in ("gray", "mono"):
            # Only ClearType-style builds have the FIR filter; Harmony builds return
            # Unimplemented_Feature (7) and filter with their own subpixel geometry.
            err = freetype.raw.FT_Library_SetLcdFilter(freetype.get_handle(), freetype.FT_LCD_FILTER_DEFAULT)
            lcd_filter = "FT_LCD_FILTER_DEFAULT" if err == 0 else "Harmony (3-tap box)"

    bitmap = bytearray()
    glyphs = []
    for code in range(FIRST, LAST + 1):
        ch = chr(code)
        if face is None:
            left, top, w, h, advance, pixels = original_glyph(font, ch)
        elif args.render == "mono":
            left, top, w, h, advance, pixels = mono_glyph(face, ch, freetype)
        elif args.render != "gray":
            left, top, w, h, advance, pixels = subpixel_glyph(face, ch, freetype, args.render)
        else:
            left, top, w, h, advance, pixels = hinted_glyph(face, ch, freetype)
        if not (w and h):
            w = h = left = top = 0
        offset = len(bitmap)
        if pixels:
            levels = [(v * 15 + 127) // 255 for v in pixels]
            if len(levels) % 2:
                levels.append(0)
            for i in range(0, len(levels), 2):
                bitmap.append(levels[i] << 4 | levels[i + 1])
        y_ofs = ascent + top
        for value, lo, hi, what in ((w, 0, 255, "w"), (h, 0, 255, "h"), (left, -128, 127, "x_ofs"),
                                    (y_ofs, -128, 127, "y_ofs"), (advance, 0, 255, "advance")):
            if not lo <= value <= hi:
                sys.exit(f"{ch!r}: {what}={value} out of range")
        glyphs.append((offset, w, h, left, y_ofs, advance, ch))

    mode_desc = " (Normal auto-hinting with hinted advances)" if face is not None else ""
    if args.render == "mono":
        mode_desc += ", 1-bit mono rendering (no antialiasing)"
    elif args.render != "gray":
        mode_desc += f", {args.render} subpixel rendering, {lcd_filter} LCD filter"
    with open(out, "w") as f:
        f.write(f"// Generated by tools/fontgen.py from {os.path.basename(ttf)} at {size} px{axes_desc}{mode_desc}. Do not edit.\n")
        f.write(f"// {args.license}\n")
        f.write('#include "font.h"\n\n')
        f.write(f"static const uint8_t bitmap[{len(bitmap)}] = {{\n")
        for i in range(0, len(bitmap), 16):
            f.write("    " + ", ".join(f"0x{b:02x}" for b in bitmap[i:i + 16]) + ",\n")
        f.write("};\n\n")
        f.write(f"static const font_glyph_t glyphs[{len(glyphs)}] = {{\n")
        for offset, w, h, x_ofs, y_ofs, advance, ch in glyphs:
            label = "'\\\\'" if ch == "\\" else f"'{ch}'"
            f.write(f"    {{ {offset}, {w}, {h}, {x_ofs}, {y_ofs}, {advance} }},  // {label}\n")
        f.write("};\n\n")
        f.write(f"const font_t {name} = {{\n")
        f.write(f"    .bitmap = bitmap,\n    .glyphs = glyphs,\n")
        f.write(f"    .first = 0x{FIRST:02X},\n    .last = 0x{LAST:02X},\n")
        f.write(f"    .height = {height},\n    .baseline = {ascent},\n")
        if args.render not in ("gray", "mono"):
            f.write("    .format = FONT_FORMAT_RGB4,\n")
        f.write("};\n")
    print(f"{name}: {size} px, line height {height}, {len(bitmap)} bytes of glyph data")


if __name__ == "__main__":
    main()
