"""Draws the HOLLOWTIDE wordmark: tall cut letters, lit from above, with the tide at their feet.

    python projects/Hollowtide/tools/draw_logo.py
"""
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

OUT = Path(__file__).resolve().parent.parent / "assets" / "textures" / "logo.png"
S, H, TOP, FOOT = 4, 280, 44, 206
STEM = 15


def main():
    im = Image.new("L", (1120 * S, H * S), 0)
    d = ImageDraw.Draw(im)

    def poly(pts, fill=255):
        d.polygon([(x * S, y * S) for x, y in pts], fill=fill)

    def stem(x, top=TOP, foot=FOOT, w=STEM):
        """An upright that flares into a blade at each end."""
        poly([(x - 9, top - 7), (x + w / 2, top + 4), (x + w + 9, top - 7), (x + w, top + 16), (x + w * 0.88, (top + foot) / 2),
              (x + w, foot - 16), (x + w + 9, foot + 7), (x + w / 2, foot - 3), (x - 9, foot + 7), (x, foot - 16), (x + w * 0.12, (top + foot) / 2), (x, top + 16)])

    def bar(x0, x1, y, h=9, drop=0):
        poly([(x0, y - h / 2), (x1 - 6, y - h / 2), (x1 + 4, y - h - drop), (x1, y + h), (x1 - 8, y + h / 2), (x0, y + h / 2)])

    def bowl(x, w):
        """A pointed oval, like a lancet window and its reflection."""
        t = np.linspace(0, 1, 40)
        def shape(half, y0, y1, k):
            side = [(half * np.sin(np.pi * a) ** 0.62, y0 + (y1 - y0) * a) for a in t]
            return [(x + w / 2 - sx, y) for sx, y in side] + [(x + w / 2 + sx, y) for sx, y in reversed(side)]
        poly(shape(w / 2, TOP - 10, FOOT + 10, 1))
        poly(shape(w / 2 - 14, TOP + 14, FOOT - 14, 1), 0)

    x, gap = 26, 24
    for letter in "HOLLOWTIDE":
        if letter == "H":
            stem(x); stem(x + 58); bar(x + 10, x + 62, 122); w = 73
        elif letter == "O":
            bowl(x - 4, 82); w = 74
        elif letter == "L":
            stem(x); bar(x + 8, x + 56, FOOT - 5, 10, 12); w = 56
        elif letter == "W":
            for a, b in ((0, 28), (56, 28), (56, 84), (112, 84)):
                poly([(x + a - 7, TOP - 6), (x + a + 9, TOP - 6 + 8), (x + b + 6, FOOT + 8), (x + b - 6, FOOT + 8)])
            w = 112
        elif letter == "T":
            stem(x + 30); poly([(x - 2, TOP - 14), (x + 6, TOP - 4), (x + 69, TOP - 4), (x + 77, TOP - 14), (x + 74, TOP + 20), (x + 64, TOP + 8), (x + 11, TOP + 8), (x + 1, TOP + 20)]); w = 75
        elif letter == "I":
            stem(x); w = STEM + 12
        elif letter == "D":
            t = np.linspace(-np.pi / 2, np.pi / 2, 30)
            mid, half = (TOP + FOOT) / 2, (FOOT - TOP) / 2
            poly([(x + 6, TOP - 4)] + [(x + 14 + 62 * np.cos(a) ** 0.8, mid + (half + 4) * np.sin(a)) for a in t] + [(x + 6, FOOT + 4)])
            poly([(x + 14, TOP + 9)] + [(x + 14 + 46 * np.cos(a) ** 0.8, mid + (half - 10) * np.sin(a)) for a in t] + [(x + 14, FOOT - 9)], 0)
            stem(x); w = 76
        else:
            stem(x); bar(x + 8, x + 56, TOP + 5, 10, 0); bar(x + 8, x + 44, 122); bar(x + 8, x + 58, FOOT - 5, 10, 12); w = 58
        x += w + gap
    width = x - gap + 26
    im = im.crop((0, 0, width * S, H * S)).resize((1120, H), Image.LANCZOS)
    m = np.asarray(im, np.float32) / 255
    y, xs = np.mgrid[0:H, 0:1120].astype(np.float32)

    rng = np.random.default_rng(3)
    speck = np.asarray(Image.fromarray((rng.random((H // 3, 1120 // 3)) * 255).astype(np.uint8)).resize((1120, H), Image.BICUBIC), np.float32) / 255
    fall = np.clip((y - TOP) / (FOOT - TOP), 0, 1)[..., None]
    stone = np.array([0.93, 0.98, 0.97]) * (1 - fall) + np.array([0.33, 0.50, 0.58]) * fall
    stone = stone * (0.86 + 0.20 * speck[..., None])
    # The tide has reached the letters: ichor along the waterline, and their reflection under it.
    line = FOOT - 26 + 5 * np.sin(xs / 34) + 3 * np.sin(xs / 13)
    wet = np.clip((y - line) / 10, 0, 1)[..., None]
    stone = stone * (1 - wet) + np.array([0.10, 0.52, 0.37]) * wet
    stone += np.exp(-((y - line) / 2.4) ** 2)[..., None] * np.array([0.25, 0.75, 0.50])
    base = FOOT + 9
    rows = np.clip(2 * base - y, 0, H - 1).astype(int)
    cols = np.clip(xs + 3 * np.sin(y / 3.2), 0, 1119).astype(int)
    mirror = np.where(y > base, m[rows, cols], 0) * np.clip(1 - (y - base) / 52, 0, 1) ** 1.4 * 0.55
    alpha = np.maximum(m, mirror)
    rgb = stone * (y <= base)[..., None] + np.array([0.12, 0.50, 0.38]) * (y > base)[..., None]
    glow = np.asarray(Image.fromarray((m * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(16)), np.float32) / 255
    halo = glow * 0.55 * (1 - alpha)
    total = np.maximum(alpha + halo, 1e-4)
    rgb = (rgb * alpha[..., None] + np.array([0.06, 0.20, 0.22]) * halo[..., None]) / total[..., None]
    out = np.concatenate([rgb, np.clip(total, 0, 1)[..., None]], -1)
    Image.fromarray((np.clip(out, 0, 1) * 255 + 0.5).astype(np.uint8), "RGBA").save(OUT, optimize=True)


if __name__ == "__main__":
    main()
