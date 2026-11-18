
import math
from PIL import Image, ImageDraw

S = 8           
N = 32          
W = N * S


def new():
    im = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    return im, ImageDraw.Draw(im)


def p(v):
    return int(v * S)


def rr(d, box, r, fill, outline=None, width=1):
    x0, y0, x1, y1 = box
    d.rounded_rectangle([p(x0), p(y0), p(x1), p(y1)], radius=p(r),
                        fill=fill, outline=outline, width=p(width) if outline else 0)


def shadow(im, box, r):
    """М'яка тінь під іконкою."""
    sh = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    sd = ImageDraw.Draw(sh)
    x0, y0, x1, y1 = box
    sd.rounded_rectangle([p(x0 + 0.5), p(y0 + 1), p(x1 + 0.5), p(y1 + 1)], radius=p(r),
                         fill=(0, 0, 0, 70))
    im.alpha_composite(sh)


# ---- палітра (сіра тема) ----
BG0 = (58, 62, 70, 255)
BG1 = (36, 39, 46, 255)
LIGHT = (232, 234, 238, 255)
MID = (160, 166, 176, 255)
YEL = (247, 196, 66, 255)
YEL_D = (214, 158, 30, 255)
BLUE = (66, 133, 244, 255)
BLUE_D = (38, 92, 180, 255)
GREEN = (80, 200, 120, 255)
RED = (234, 84, 74, 255)
ORANGE = (240, 140, 50, 255)


def icon_folder():
    im, d = new()
    shadow(im, (3, 7, 29, 27), 2)
    im_d = ImageDraw.Draw(im)
    rr(im_d, (3, 6, 14, 12), 1.5, YEL_D)                 # вушко
    rr(im_d, (3, 9, 29, 26), 2, YEL_D)                   # задня стінка
    rr(im_d, (3, 12, 29, 26), 2, YEL)                    # передня
    im_d.rectangle([p(4), p(12), p(28), p(13)], fill=(255, 224, 130, 255))
    return im


def icon_file():
    im, d = new()
    shadow(im, (7, 3, 25, 29), 1.5)
    d = ImageDraw.Draw(im)
    d.polygon([(p(7), p(3)), (p(19), p(3)), (p(25), p(9)), (p(25), p(29)), (p(7), p(29))],
              fill=LIGHT)
    d.polygon([(p(19), p(3)), (p(25), p(9)), (p(19), p(9))], fill=MID)
    for i, y in enumerate((14, 17.5, 21, 24.5)):
        x1 = 21 if i < 3 else 16
        d.rectangle([p(10), p(y), p(x1), p(y + 1.2)], fill=(120, 126, 138, 255))
    return im


def icon_terminal():
    im, d = new()
    shadow(im, (3, 4, 29, 28), 5)
    d = ImageDraw.Draw(im)
    rr(d, (3, 4, 29, 28), 5, (24, 26, 31, 255), outline=(96, 102, 114, 255), width=1)
    # верхній блік
    ov = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    ImageDraw.Draw(ov).rounded_rectangle([p(4), p(5), p(28), p(11)], radius=p(4), fill=(255, 255, 255, 14))
    im.alpha_composite(ov)
    d = ImageDraw.Draw(im)
    # великий промпт ">"
    d.line([p(8), p(11), p(15), p(16), p(8), p(21)], fill=GREEN, width=p(2.6), joint="curve")
    # курсор "_"
    rr(d, (17, 20, 25, 22.6), 0.6, LIGHT)
    return im


def icon_settings():
    im, d = new()
    shadow(im, (4, 4, 28, 28), 12)
    d = ImageDraw.Draw(im)
    cx = cy = 16
    teeth = 8
    pts = []
    for i in range(teeth * 4):
        a = i * 2 * math.pi / (teeth * 4)
        phase = i % 4
        r = 12.5 if phase in (0, 1) else 9.5
        pts.append((p(cx + r * math.cos(a)), p(cy + r * math.sin(a))))
    d.polygon(pts, fill=MID)
    d.ellipse([p(cx - 8.5), p(cy - 8.5), p(cx + 8.5), p(cy + 8.5)], fill=(190, 196, 206, 255))
    d.ellipse([p(cx - 4), p(cy - 4), p(cx + 4), p(cy + 4)], fill=BG1)
    return im


def icon_browser():
    im, d = new()
    shadow(im, (3, 3, 29, 29), 13)
    d = ImageDraw.Draw(im)
    cx = cy = 16
    d.ellipse([p(3), p(3), p(29), p(29)], fill=BLUE)
    d.ellipse([p(3), p(3), p(29), p(29)], outline=BLUE_D, width=p(1))
    # материки
    d.polygon([(p(8), p(9)), (p(14), p(7)), (p(17), p(11)), (p(13), p(15)), (p(9), p(14))],
              fill=GREEN)
    d.polygon([(p(17), p(17)), (p(24), p(15)), (p(26), p(20)), (p(21), p(26)), (p(17), p(23))],
              fill=GREEN)
    # сітка і блік — на окремому шарі, щоб напівпрозорість змішувалась
    ov = Image.new("RGBA", (W, W), (0, 0, 0, 0))
    od = ImageDraw.Draw(ov)
    for e in (6, 11):
        od.ellipse([p(cx - e), p(3), p(cx + e), p(29)], outline=(255, 255, 255, 90), width=p(0.6))
    od.line([p(3), p(cy), p(29), p(cy)], fill=(255, 255, 255, 90), width=p(0.6))
    od.pieslice([p(5), p(4), p(19), p(14)], 180, 270, fill=(255, 255, 255, 40))
    im.alpha_composite(ov)
    return im


def icon_editor():
    im, d = new()
    shadow(im, (6, 4, 26, 28), 2)
    d = ImageDraw.Draw(im)
    rr(d, (6, 4, 26, 28), 2, (250, 244, 214, 255))
    d.rectangle([p(6), p(4), p(26), p(8)], fill=ORANGE)
    for y in (12, 15.5, 19, 22.5):
        d.rectangle([p(9), p(y), p(23), p(y + 1)], fill=(190, 180, 150, 255))
    # олівець
    d.polygon([(p(17), p(25)), (p(26), p(14)), (p(29), p(17)), (p(20), p(28))], fill=YEL)
    d.polygon([(p(17), p(25)), (p(20), p(28)), (p(16), p(29))], fill=(240, 210, 170, 255))
    d.polygon([(p(26), p(14)), (p(28), p(12)), (p(31), p(15)), (p(29), p(17))], fill=RED)
    return im


def icon_computer():
    im, d = new()
    shadow(im, (3, 4, 29, 26), 2)
    d = ImageDraw.Draw(im)
    rr(d, (3, 4, 29, 22), 2, (200, 205, 214, 255))
    rr(d, (5, 6, 27, 20), 1, (50, 110, 200, 255))
    d.polygon([(p(5), p(20)), (p(5), p(13)), (p(16), p(20))], fill=(70, 140, 225, 255))
    d.rectangle([p(13), p(22), p(19), p(25)], fill=MID)
    rr(d, (9, 25, 23, 27.5), 1, (190, 196, 206, 255))
    return im


def icon_trash():
    im, d = new()
    shadow(im, (8, 8, 24, 28), 2)
    d = ImageDraw.Draw(im)
    rr(d, (5, 6, 27, 9), 1, MID)
    rr(d, (12, 3.5, 20, 7), 1, MID)
    d.polygon([(p(8), p(10)), (p(24), p(10)), (p(22.5), p(28)), (p(9.5), p(28))], fill=(190, 196, 206, 255))
    for x in (12.5, 16, 19.5):
        d.rectangle([p(x - 0.6), p(13), p(x + 0.6), p(25)], fill=(120, 126, 138, 255))
    return im


def icon_start():
    """Логотип меню «Пуск» — стилізована літера M у квадраті."""
    im, d = new()
    shadow(im, (4, 4, 28, 28), 5)
    d = ImageDraw.Draw(im)
    rr(d, (4, 4, 28, 28), 5, BLUE)
    rr(d, (4, 4, 28, 16), 5, (90, 155, 250, 255))
    d.rectangle([p(4), p(12), p(28), p(16)], fill=BLUE)
    d.line([p(9), p(23), p(9), p(10), p(16), p(18), p(23), p(10), p(23), p(23)],
           fill=(255, 255, 255, 255), width=p(2.4), joint="curve")
    return im


def icon_image():
    im, d = new()
    shadow(im, (3, 5, 29, 27), 2)
    d = ImageDraw.Draw(im)
    rr(d, (3, 5, 29, 27), 2, LIGHT)
    rr(d, (5, 7, 27, 25), 1, (120, 190, 240, 255))
    d.ellipse([p(19), p(9), p(24), p(14)], fill=YEL)
    d.polygon([(p(5), p(25)), (p(12), p(14)), (p(17), p(21)), (p(20), p(17)), (p(27), p(25))],
              fill=(70, 150, 90, 255))
    return im


def icon_app():
    """Загальний застосунок — 4 кольорові плитки."""
    im, d = new()
    shadow(im, (5, 5, 27, 27), 3)
    d = ImageDraw.Draw(im)
    rr(d, (5, 5, 15.2, 15.2), 2.5, BLUE)
    rr(d, (16.8, 5, 27, 15.2), 2.5, GREEN)
    rr(d, (5, 16.8, 15.2, 27), 2.5, YEL)
    rr(d, (16.8, 16.8, 27, 27), 2.5, ORANGE)
    return im


def icon_calc():
    im, d = new()
    shadow(im, (6, 3, 26, 29), 3)
    d = ImageDraw.Draw(im)
    rr(d, (6, 3, 26, 29), 3, (70, 76, 88, 255), outline=(110, 118, 132, 255), width=0.8)
    rr(d, (8.5, 5.5, 23.5, 11.5), 1.2, (150, 215, 170, 255))
    d.rectangle([p(17), p(7.3), p(22), p(8.1)], fill=(70, 120, 85, 255))
    for r in range(4):
        for c in range(3):
            x0 = 8.5 + c * 5.3
            y0 = 14 + r * 3.7
            col = ORANGE if (c == 2 and r == 3) else LIGHT
            rr(d, (x0, y0, x0 + 4, y0 + 2.8), 0.9, col)
    return im


def icon_power():
    im, d = new()
    d = ImageDraw.Draw(im)
    cx = cy = 16
    d.arc([p(6), p(7), p(26), p(27)], start=-52, end=232, fill=LIGHT, width=p(2.8))
    d.line([p(cx), p(4.5), p(cx), p(15.5)], fill=LIGHT, width=p(2.8))
    # круглі кінці
    for (ex, ey) in ((cx, 4.5), (cx, 15.5)):
        d.ellipse([p(ex - 1.4), p(ey - 1.4), p(ex + 1.4), p(ey + 1.4)], fill=LIGHT)
    for ang in (-52, 232):
        ex = cx + 10 * math.cos(math.radians(ang))
        ey = 17 + 10 * math.sin(math.radians(ang))
        d.ellipse([p(ex - 1.4), p(ey - 1.4), p(ex + 1.4), p(ey + 1.4)], fill=LIGHT)
    return im


BIG = [
    ("app", icon_app), ("terminal", icon_terminal), ("editor", icon_editor),
    ("calc", icon_calc), ("power", icon_power), ("browser", icon_browser),
    ("folder", icon_folder),
    # запасні, у меню зараз не використовуються
    ("file", icon_file), ("settings", icon_settings), ("computer", icon_computer),
    ("trash", icon_trash), ("start", icon_start), ("image", icon_image),
]


def to_argb(im):
    px = im.load()
    out = []
    for y in range(im.height):
        for x in range(im.width):
            r, g, b, a = px[x, y]
            out.append((a << 24) | (r << 16) | (g << 8) | b)
    return out


def c_array(name, size, data):
    lines = [f"static const uint32_t icon_{name}[{size}*{size}] = {{"]
    for y in range(size):
        row = data[y * size:(y + 1) * size]
        lines.append("    " + ", ".join(f"0x{v:08X}" for v in row) + ",")
    lines.append("};\n")
    return "\n".join(lines)


def main():
    out = [
        "/* icons.h — іконки GUI MerdenOS. Згенеровано gen_icons.py, руками не правити.",
        " * Формат пікселя: 0xAARRGGBB (A=0 — прозорий).",
        " * icon_<name> — 32x32, icon_<name>_16 — 16x16 (окремий рендер, не нарізка). */",
        "#ifndef MERDEN_ICONS_H",
        "#define MERDEN_ICONS_H",
        "",
        "#include <stdint.h>",
        "",
    ]
    sheet = Image.new("RGBA", (16 + len(BIG) * 48 + 16, 130), (54, 58, 66, 255))
    x = 16
    for name, fn in BIG:
        big = fn()
        i32 = big.resize((N, N), Image.LANCZOS)
        i16 = big.resize((16, 16), Image.LANCZOS)
        out.append(c_array(name, N, to_argb(i32)))
        out.append(c_array(name + "_16", 16, to_argb(i16)))
        sheet.alpha_composite(i32, (x, 12))
        sheet.alpha_composite(i16, (x + 8, 62))
        x += 48
    out.append("#endif /* MERDEN_ICONS_H */\n")
    with open("icons.h", "w") as f:
        f.write("\n".join(out))
    sheet.resize((sheet.width * 2, sheet.height * 2), Image.NEAREST).save("icons_preview.png")
    print("ok: icons.h, icons_preview.png")


if __name__ == "__main__":
    main()
