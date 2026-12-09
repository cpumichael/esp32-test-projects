#!/usr/bin/env python3
"""Convert a TrueType font into an anti-aliased bitmap font for components/font.

    python tools/fontgen.py <font.ttf> <size_px> <c_name> <out.c> [--hinting {normal,original}] [--axis name=value ...] [--license TEXT]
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
"""
import argparse
import os
import sys

from PIL import Image, ImageDraw, ImageFont

FIRST, LAST = 0x20, 0x7E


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


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("ttf")
    ap.add_argument("size", type=int)
    ap.add_argument("name")
    ap.add_argument("out")
    ap.add_argument("--hinting", choices=("normal", "original"), default="normal")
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

    bitmap = bytearray()
    glyphs = []
    for code in range(FIRST, LAST + 1):
        ch = chr(code)
        if face is None:
            left, top, w, h, advance, pixels = original_glyph(font, ch)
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
        f.write("};\n")
    print(f"{name}: {size} px, line height {height}, {len(bitmap)} bytes of glyph data")


if __name__ == "__main__":
    main()
