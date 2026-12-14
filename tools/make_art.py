#!/usr/bin/env python3
"""Draws the home screen art. Needs Pillow; the PNGs are checked in, so you only
run this to change them. The Vita wants 8-bit palette PNGs, not interlaced."""
import math
import os
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "sce_sys")
S = 4  # draw large, then shrink for smooth edges
TOP, BOTTOM = (58, 54, 128), (20, 22, 44)
WHITE, MINT, LILAC = (244, 245, 255), (94, 224, 200), (150, 140, 255)


def font(size):
    for path in ("/usr/share/fonts/opentype/inter/InterDisplay-Bold.otf",
                 "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"):
        if os.path.exists(path):
            return ImageFont.truetype(path, size * S)
    raise SystemExit("no font found")


def background(w, h):
    column = Image.new("RGB", (1, h * S))
    for y in range(h * S):
        t = y / (h * S - 1)
        column.putpixel((0, y), tuple(round(a + (b - a) * t) for a, b in zip(TOP, BOTTOM)))
    return column.resize((w * S, h * S))


def wave(draw, x0, x1, y, height, cycles, phase, width, color):
    r = width * S / 2
    steps = int((x1 - x0) * S)
    for i in range(steps + 1):      # a round brush, so there are no seams
        t = i / steps
        px = (x0 + (x1 - x0) * t) * S
        py = (y + height * math.sin(2 * math.pi * (cycles * t + phase))) * S
        draw.ellipse((px - r, py - r, px + r, py + r), fill=color)


def bubble(draw, cx, cy, size):
    """A speech bubble holding two flowing lines; "size" is its width."""
    def box(*values):
        return tuple(v * S for v in values)
    w, h = size, size * 0.74
    left, top = cx - w / 2, cy - h / 2 - size * 0.05
    draw.rounded_rectangle(box(left, top, left + w, top + h), radius=size * 0.24 * S, fill=WHITE)
    draw.polygon([box(left + w * 0.18, top + h - 2), box(left + w * 0.44, top + h - 2),
                  box(left + w * 0.14, top + h + size * 0.18)], fill=WHITE)
    for row, color, phase in ((0.37, LILAC, 0.0), (0.63, MINT, 0.12)):
        wave(draw, left + w * 0.18, left + w * 0.82, top + h * row, h * 0.075, 1.25, phase,
             size * 0.085, color)


def ripples(draw, w, h, y):
    for i, color in enumerate(((70, 66, 150), (52, 112, 132), (62, 58, 130))):
        wave(draw, -20, w + 20, y + i * 26, 22, 1.6, i * 0.17, 7, color)


def centred(draw, x, y, text, size, color):
    draw.text((x * S, y * S), text, font=font(size), fill=color, anchor="mm")


def save(image, w, h, name):
    small = image.resize((w, h), Image.LANCZOS)
    flat = small.quantize(colors=256, method=Image.MEDIANCUT, dither=Image.FLOYDSTEINBERG)
    flat.save(os.path.join(ROOT, name), bits=8, optimize=False)


def main():
    os.makedirs(os.path.join(ROOT, "livearea", "contents"), exist_ok=True)

    im = background(128, 128)                       # shown cut to a circle
    bubble(ImageDraw.Draw(im), 64, 64, 80)
    save(im, 128, 128, "icon0.png")

    im = background(960, 544)                       # while the app starts
    d = ImageDraw.Draw(im)
    ripples(d, 960, 544, 450)
    bubble(d, 480, 214, 200)
    centred(d, 480, 370, "FluxVita", 64, WHITE)
    save(im, 960, 544, "pic0.png")

    im = background(840, 500)                       # behind the gate
    d = ImageDraw.Draw(im)
    ripples(d, 840, 500, 400)
    save(im, 840, 500, "livearea/contents/bg.png")

    im = background(280, 158)                       # the gate itself
    d = ImageDraw.Draw(im)
    bubble(d, 140, 62, 82)
    centred(d, 140, 132, "FluxVita", 28, WHITE)
    save(im, 280, 158, "livearea/contents/startup.png")


if __name__ == "__main__":
    main()
