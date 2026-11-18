#!/usr/bin/env python3
"""
ttf2font.py — генерує растрові моно-шрифти (CP1251) з TTF для MerdenOS.

Використання:
    python3 kernel/tools/ttf2font.py > kernel/fonts/fonts_gen.c

Кожен шрифт — масив [256][h * bpr] байтів (bpr = (w+7)/8 байтів на рядок,
старший біт = лівий піксель). 0x00..0x7F — ASCII, 0x80..0xFF — CP1251
(така ж розкладка, як у font8x18).
Щоб додати шрифт — допиши рядок у FONTS і зареєструй його у fonts.h.
"""
import sys
from PIL import Image, ImageDraw, ImageFont

DEJAVU = "/usr/share/fonts/truetype/dejavu/"
LIBER = "/usr/share/fonts/truetype/liberation/"

# (C-ім'я, ttf, розмір px, ширина клітинки, висота клітинки, baseline-зсув, поріг яскравості)
FONTS = [
    ("font_mono_6x12",  LIBER + "LiberationMono-Regular.ttf", 10, 6, 12, 0, 110),
    ("font_mono_7x14",  DEJAVU + "DejaVuSansMono.ttf",        11, 7, 14, 0, 110),
    ("font_bold_8x18",  DEJAVU + "DejaVuSansMono-Bold.ttf",   14, 8, 18, 0, 120),
    ("font_mono_10x20", DEJAVU + "DejaVuSansMono.ttf",        17, 10, 20, 0, 110),
    ("font_big_12x24",  DEJAVU + "DejaVuSansMono-Bold.ttf",   20, 12, 24, 0, 110),
    ("font_huge_16x32", DEJAVU + "DejaVuSansMono-Bold.ttf",   27, 16, 32, 0, 110),
]


# Згладжені шрифти: байт на піксель (0..255 — покриття), [256][w*h].
# (C-ім'я, ttf, розмір px, ширина, висота, гама)
AA_FONTS = [
    ("font_ui_aa", DEJAVU + "DejaVuSansMono.ttf", 20, 12, 24, 0.80),
]


def render_aa(font, ch, w, h, gamma):
    img = Image.new("L", (w * 3, h * 3), 0)
    d = ImageDraw.Draw(img)
    ascent, descent = font.getmetrics()
    y = (h - (ascent + descent)) // 2
    d.text((0, y), ch, font=font, fill=255)
    px = img.load()
    out = []
    for row in range(h):
        for col in range(w):
            a = px[col, row] / 255.0
            out.append(int(round((a ** gamma) * 255)))
    return out


def cp1251_char(b):
    if b < 0x20:
        return None            # керуючі — порожні (їх малює gui окремо)
    if b < 0x80:
        return chr(b)
    try:
        return bytes([b]).decode("cp1251")
    except UnicodeDecodeError:
        return "?"


def render(font, ch, w, h, dy, thr):
    img = Image.new("L", (w * 4, h * 4), 0)
    d = ImageDraw.Draw(img)
    ascent, descent = font.getmetrics()
    # центруємо по висоті клітинки
    y = (h - (ascent + descent)) // 2 + dy
    d.text((0, y), ch, font=font, fill=255)
    # беремо перші w x h
    bpr = (w + 7) // 8
    out = []
    px = img.load()
    for row in range(h):
        for bx in range(bpr):
            v = 0
            for bit in range(8):
                x = bx * 8 + bit
                if x < w and px[x, row] >= thr:
                    v |= 0x80 >> bit
            out.append(v)
    return out


def main():
    out = ['#include "fonts.h"\n',
           '/* Згенеровано kernel/tools/ttf2font.py — не редагуй руками. */\n']
    for name, path, size, w, h, dy, thr in FONTS:
        font = ImageFont.truetype(path, size)
        bpr = (w + 7) // 8
        out.append("const uint8_t %s[256][%d] = {" % (name, h * bpr))
        for b in range(256):
            ch = cp1251_char(b)
            data = render(font, ch, w, h, dy, thr) if ch else [0] * (h * bpr)
            out.append("    {" + ", ".join("0x%02X" % x for x in data) + "}" + ("," if b != 255 else ""))
        out.append("};\n")
    for name, path, size, w, h, gamma in AA_FONTS:
        font = ImageFont.truetype(path, size)
        out.append("const uint8_t %s[256][%d] = {" % (name, w * h))
        for b in range(256):
            ch = cp1251_char(b)
            data = render_aa(font, ch, w, h, gamma) if ch else [0] * (w * h)
            out.append("    {" + ",".join(str(x) for x in data) + "}" + ("," if b != 255 else ""))
        out.append("};\n")
    print("\n".join(out))


if __name__ == "__main__":
    main()
