#!/usr/bin/env python3
"""Draws the call lists written by tests/ui_record.h. Fonts and theme are stand-ins: this shows
what a page says and where, not how it looks on the handheld.

    python tools/ui_record_png.py <dir with *.draw> <out dir>
"""
import pathlib
import sys

from PIL import Image, ImageDraw, ImageFont

FONTS = ["C:/Windows/Fonts/msyh.ttc", "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc"]


def font(px, cache={}):
    if px not in cache:
        path = next(p for p in FONTS if pathlib.Path(p).exists())
        cache[px] = ImageFont.truetype(path, px)
    return cache[px]


def render(src: pathlib.Path, dst: pathlib.Path):
    im = Image.new("RGB", (1024, 768), (14, 18, 26))
    g = ImageDraw.Draw(im)
    for line in src.read_text(encoding="utf-8").splitlines():
        kind, *f = line.split("\t")
        if kind == "R":
            x, y, w, h, r, *rgb = map(int, f)
            if w > 0 and h > 0:
                g.rounded_rectangle([x, y, x + w - 1, y + h - 1], min(r, w // 2, h // 2), fill=tuple(rgb))
        elif kind == "O":
            x, y, w, h, r, t, *rgb = map(int, f)
            if w > 0 and h > 0:
                g.rounded_rectangle([x, y, x + w - 1, y + h - 1], min(r, w // 2, h // 2), outline=tuple(rgb), width=t)
        elif kind == "Q":
            v = list(map(int, f))
            g.polygon(list(zip(v[0:8:2], v[1:8:2])), fill=tuple(v[8:]))
        elif kind == "B":
            im = Image.blend(im, Image.new("RGB", im.size, (0, 0, 0)), 0.6)
            g = ImageDraw.Draw(im)
        elif kind == "T":
            x, y, maxw, box_h, px, align, r, gr, b = map(int, f[:9])
            text, fn = f[9], font(px)
            width = g.textlength(text, font=fn)
            if width > maxw > 0:
                while text and g.textlength(text + "…", font=fn) > maxw:
                    text = text[:-1]
                text += "…"
                width = g.textlength(text, font=fn)
            x += 0 if align == 0 else int((maxw - width) / (2 if align == 1 else 1))
            g.text((x, y + (box_h - px * 4 // 3) // 2 if box_h else y), text, font=fn, fill=(r, gr, b))
    im.save(dst)


if __name__ == "__main__":
    src, out = map(pathlib.Path, sys.argv[1:3])
    out.mkdir(parents=True, exist_ok=True)
    for p in sorted(src.glob("*.draw")):
        render(p, out / (p.stem + ".png"))
        print(out / (p.stem + ".png"))
