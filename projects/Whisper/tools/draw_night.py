"""Draws the arena's night sky, ruins and lantern. Run from the project folder: python tools/draw_night.py

Distance is haze: the further a layer sits, the closer it is to the sky behind it.
Needs Pillow and numpy.
"""
import math
import random
from pathlib import Path

import numpy as np
from PIL import Image

OUT = Path(__file__).resolve().parents[1] / "assets" / "textures" / "background"
W, H = 512, 240
MOON = (356, 74, 30)
BAYER = np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]) / 16.0


def sky():
    y, x = np.mgrid[0:H, 0:W]
    d = np.hypot(x - MOON[0], y - MOON[1])
    level = 0.12 + 0.62 * (y / H) ** 1.3 + 0.55 * np.exp(-d / 62)
    level = np.floor(np.clip(level, 0, 1) * 13 + BAYER[y % 4, x % 4]) / 13
    stops = np.array([[9, 11, 26], [23, 31, 62], [52, 74, 118], [122, 150, 190]], float)
    at = np.clip(level, 0, 1) * 3
    i = np.minimum(at.astype(int), 2)
    rgb = stops[i] + (stops[i + 1] - stops[i]) * (at - i)[..., None]
    rng = random.Random(3)
    for _ in range(190):
        sx, sy = rng.randrange(W), int(rng.random() ** 1.6 * 150)
        if d[sy, sx] > 46:
            rgb[sy, sx] = rng.choice(((190, 208, 240), (120, 140, 186), (236, 226, 206)))
    disc = d <= MOON[2]
    rgb[disc] = (226, 232, 240)
    for cx, cy, r in ((-10, -8, 7), (7, 3, 10), (-6, 13, 5), (14, -13, 4)):
        rgb[disc & (np.hypot(x - MOON[0] - cx, y - MOON[1] - cy) <= r)] = (196, 206, 224)
    rgb[disc & (np.hypot(x - MOON[0] + 7, y - MOON[1] + 6) > MOON[2] + 2)] = (176, 190, 214)
    return rgb


def mist(im, y0, height, strength, seed):
    """A bank of dithered haze that sits in front of what is already painted."""
    y, x = np.mgrid[0:H, 0:W]
    top = y0 + 7 * np.sin(x / 41 + seed) + 4 * np.sin(x / 17 + seed * 2)
    k = np.clip(1 - np.abs(y - top - height / 2) / (height / 2), 0, 1) * strength
    k = np.floor(k * 5 + BAYER[y % 4, x % 4]) / 5
    im += (np.array([86, 114, 158.0]) - im) * k[..., None]


def aqueduct(im, base, pier, span, height, colour, rim, broken):
    """Arches marching across the valley, a few of them fallen."""
    step = pier + span
    for x in range(W):
        n, u = divmod(x + 9, step)
        fallen = n in broken
        for y in range(base - height, H):
            up = base - y
            inside = u >= pier
            if inside:
                t = (u - pier + 0.5) / span * 2 - 1
                spring = height - 13 - span * 0.42
                if up < spring + math.sqrt(max(0, 1 - t * t)) * span * 0.42:
                    continue
            if fallen and up > height * (0.42 + 0.2 * abs(math.sin(x * 0.5))) - (0 if not inside else 40):
                continue
            lit = u == 0 or up >= height - 1 or (not inside and (y % 9 == 0) and u % 5 < 3)
            im[y, x] = rim if lit else colour


def pines(im, seed, count, base, size, colour, rim):
    rng = random.Random(seed)
    for _ in range(count):
        cx, h = rng.randrange(-10, W + 10), rng.randint(*size)
        foot = base + rng.randint(-4, 8)
        for i in range(h):
            half = int((i / h) * h * 0.24 + (i % 7) * 0.55)
            for x in range(cx - half, cx + half + 1):
                if 0 <= x < W and 0 <= foot - h + i < H:
                    im[foot - h + i, x] = rim if x == cx + half and i % 7 > 3 else colour
    im[base:, :] = colour


def lantern():
    """Post and lamp, 48x64 with its halo, feet on the bottom row."""
    w, h, cx, cy = 48, 64, 24, 40
    y, x = np.mgrid[0:h, 0:w]
    k = np.clip(1 - np.hypot(x - cx + 0.5, y - cy + 0.5) / 23, 0, 1) ** 1.6 * 0.62
    k = np.floor(k * 9 + BAYER[y % 4, x % 4]) / 9
    im = np.zeros((h, w, 4), np.uint8)
    im[..., :3] = (255, 176, 84)
    im[..., 3] = np.clip(k, 0, 1) * 255
    im[46:, 23:25] = (38, 34, 44, 255)
    im[62:, 21:27] = (54, 50, 62, 255)
    im[34:47, 20:28] = (38, 34, 44, 255)
    im[36:45, 21:27] = (255, 206, 120, 255)
    im[38:44, 23:25] = (255, 246, 214, 255)
    im[32:34, 22:26] = (54, 50, 62, 255)
    Image.fromarray(im, "RGBA").save(OUT / "lantern.png", optimize=True)


def main():
    im = sky()
    aqueduct(im, 196, 9, 30, 92, (44, 60, 98), (68, 90, 134), {3, 4, 9})
    mist(im, 134, 62, 0.75, 1.0)
    pines(im, 5, 58, 196, (26, 58), (24, 34, 60), (40, 56, 88))
    mist(im, 168, 46, 0.5, 4.0)
    pines(im, 8, 34, 222, (40, 78), (12, 17, 32), (24, 34, 56))
    Image.fromarray(np.clip(im, 0, 255).astype(np.uint8)).save(OUT / "night.png", optimize=True)
    lantern()


if __name__ == "__main__":
    main()
