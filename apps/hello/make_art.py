#!/usr/bin/env python3
"""Draws icon.bin and assets/hero.bin for the Hello World app (needs Pillow)."""
import math
import os
import struct

from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))


def save(img, name):
    """uint16 width, height, then MSB-first rows; a set bit is ink."""
    w, h = img.size
    px = img.load()
    out = bytearray(struct.pack("<HH", w, h))
    for y in range(h):
        row = bytearray((w + 7) // 8)
        for x in range(w):
            if px[x, y] < 128:
                row[x // 8] |= 0x80 >> (x % 8)
        out += row
    with open(os.path.join(HERE, name), "wb") as f:
        f.write(out)


def smooth(size, scale, paint):
    big = Image.new("L", (size[0] * scale, size[1] * scale), 255)
    paint(ImageDraw.Draw(big), scale)
    return big.resize(size, Image.LANCZOS).point(lambda v: 0 if v < 140 else 255)


def icon(d, s):
    def box(*v):
        return [n * s for n in v]

    d.ellipse(box(14, 14, 34, 34), fill=0)
    for i in range(8):
        a = i * math.pi / 4
        d.line(box(24 + 14 * math.cos(a), 24 + 14 * math.sin(a), 24 + 21 * math.cos(a), 24 + 21 * math.sin(a)),
               fill=0, width=4 * s)


def hero(d, s):
    w, h = 440, 190
    cx, horizon = w // 2, 140

    def box(*v):
        return [n * s for n in v]

    for i in range(13):  # rays
        a = math.pi + (i + 0.5) * math.pi / 13
        d.line(box(cx + 82 * math.cos(a), horizon + 82 * math.sin(a), cx + 128 * math.cos(a),
                   horizon + 128 * math.sin(a)), fill=0, width=5 * s)
    d.pieslice(box(cx - 62, horizon - 62, cx + 62, horizon + 62), 180, 360, fill=0)
    for x, y, r in ((52, 46, 17), (76, 40, 23), (101, 49, 15), (352, 34, 14), (373, 29, 19), (394, 37, 12)):
        d.ellipse(box(x - r, y - r, x + r, y + r), outline=0, width=3 * s)
    for x, y, r in ((52, 46, 17), (76, 40, 23), (101, 49, 15), (352, 34, 14), (373, 29, 19), (394, 37, 12)):
        d.ellipse(box(x - r + 3, y - r + 3, x + r - 3, y + r - 3), fill=255)
    d.line(box(8, horizon, w - 8, horizon), fill=0, width=4 * s)
    for row, (inset, width) in enumerate(((40, 3), (90, 3), (150, 3))):  # water
        y = horizon + 14 + row * 13
        for x in range(inset, w - inset - 30, 62):
            d.line(box(x, y, x + 34, y), fill=0, width=width * s)


save(smooth((48, 48), 4, icon), "icon.bin")
save(smooth((440, 190), 4, hero), "assets/hero.bin")
