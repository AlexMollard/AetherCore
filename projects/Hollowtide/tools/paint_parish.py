"""Paints the sky and skyline ui_parish.slang draws above the horizon.

    python projects/Hollowtide/tools/paint_parish.py

Needs numpy and Pillow. 1920x670: the whole width of the canvas, and everything above
Layout.Horizon. The moon stands exactly behind the sigil at the reference size.
"""
import math
import random
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

OUT = Path(__file__).resolve().parent.parent / "assets" / "textures" / "parish_sky.png"
W, H, S = 1920, 670, 2
MOON, MOON_R = (1110, 330), 205


def noise(shape, cell, seed):
    h, w = shape
    rng = np.random.default_rng(seed)
    grid = rng.random((int(h / cell[1]) + 3, int(w / cell[0]) + 3))
    y, x = np.mgrid[0:h, 0:w]
    y, x = y / cell[1], x / cell[0]
    i, j = y.astype(int), x.astype(int)
    f, g = y - i, x - j
    f, g = f * f * (3 - 2 * f), g * g * (3 - 2 * g)
    return (grid[i, j] * (1 - f) * (1 - g) + grid[i + 1, j] * f * (1 - g) + grid[i, j + 1] * (1 - f) * g + grid[i + 1, j + 1] * f * g)


def fbm(cell, seed, octaves=5):
    return sum(noise((H, W), (cell[0] / 2 ** o, cell[1] / 2 ** o), seed + o) * 0.5 ** (o + 1) for o in range(octaves))


def smooth(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


def col(h):
    return np.array([int(h[i:i + 2], 16) / 255 for i in (0, 2, 4)])


class Layer:
    def __init__(self):
        self.im = Image.new("L", (W * S, H * S), 0)
        self.d = ImageDraw.Draw(self.im)

    def poly(self, pts, fill=255):
        self.d.polygon([(x * S, y * S) for x, y in pts], fill=fill)

    def rect(self, x0, y0, x1, y1, fill=255):
        self.d.rectangle((x0 * S, y0 * S, x1 * S, y1 * S), fill=fill)

    def line(self, a, b, w):
        self.d.line((a[0] * S, a[1] * S, b[0] * S, b[1] * S), fill=255, width=max(1, round(w * S)))
        r = w * S / 2
        self.d.ellipse((b[0] * S - r, b[1] * S - r, b[0] * S + r, b[1] * S + r), fill=255)

    def lancet(self, cx, base, half, height, fill):
        pts = [(cx - half, base), (cx - half, base - height + half * 1.7)]
        pts += [(cx - half + half * t, base - height + half * 1.7 * (1 - math.sin(t * math.pi / 2))) for t in (0.25, 0.5, 0.75, 1)]
        self.poly(pts + [(2 * cx - x, y) for x, y in reversed(pts)], fill)

    def spire(self, cx, base, half, body, roof):
        self.rect(cx - half, base - body, cx + half, base)
        self.poly([(cx - half * 1.18, base - body), (cx, base - body - roof), (cx + half * 1.18, base - body)])
        for s in (-1, 1):
            self.poly([(cx + s * half - 3, base - body), (cx + s * half, base - body - roof * 0.28), (cx + s * half + 3, base - body)])
        self.line((cx, base - body - roof), (cx, base - body - roof - half * 0.5), max(1, half * 0.08))
        self.line((cx - half * 0.16, base - body - roof - half * 0.3), (cx + half * 0.16, base - body - roof - half * 0.3), max(1, half * 0.08))

    def mask(self):
        return np.asarray(self.im.resize((W, H), Image.LANCZOS), np.float32) / 255


def tree(layer, rng, x, y, angle, size, width):
    if width < 0.6 or size < 5:
        return
    for _ in range(3):
        nx, ny = x + math.cos(angle) * size / 3, y - math.sin(angle) * size / 3
        layer.line((x, y), (nx, ny), width)
        x, y, angle, width = nx, ny, angle + rng.uniform(-0.22, 0.22), width * 0.93
    for turn in (rng.uniform(0.28, 0.75), -rng.uniform(0.28, 0.75), rng.uniform(-0.2, 0.2)):
        if rng.random() < 0.9:
            tree(layer, rng, x, y, angle + turn, size * rng.uniform(0.62, 0.82), width * 0.64)


def ridge(layer, base, amp, seed, cell):
    line = noise((1, W), (cell, 1), seed)[0] * 0.7 + noise((1, W), (cell / 4, 1), seed + 9)[0] * 0.3
    layer.poly([(0, H)] + [(x, base - amp * line[x]) for x in range(0, W, 3)] + [(W, base - amp * line[-1]), (W, H)])


def main():
    y, x = np.mgrid[0:H, 0:W].astype(np.float32)
    away = np.hypot(x - MOON[0], y - MOON[1])

    # Night falling to a cold pallor at the skyline, brightest under the moon.
    t = (y / H)[..., None]
    im = col("04070e") * (1 - t) + col("10283a") * t
    im = im + col("2f5666") * (smooth(0.35, 1.0, y / H) ** 1.6)[..., None] * 0.55
    im = im + col("3b6f80") * np.exp(-away / 330)[..., None] * 0.75

    rng = np.random.default_rng(5)
    for _ in range(620):
        sx, sy, b = rng.integers(0, W), int(rng.random() ** 1.6 * H * 0.7), rng.random() ** 3
        im[sy, sx] += np.array([0.7, 0.85, 1.0]) * (0.12 + b * 0.75)

    disc = smooth(MOON_R + 1.2, MOON_R - 1.2, away)
    seas = fbm((190, 190), 40)
    craters = np.zeros((H, W), np.float32)
    for _ in range(34):
        a, r, k = rng.random() * 6.283, MOON_R * math.sqrt(rng.random()) * 0.92, 3 + rng.random() ** 3 * 22
        d = np.hypot(x - MOON[0] - math.cos(a) * r, y - MOON[1] - math.sin(a) * r) / k
        craters += 0.05 * np.exp(-((d - 1) * 3) ** 2) * (0.6 + 0.4 * (x < MOON[0] + 20)) - 0.045 * smooth(1.1, 0.4, d)
    limb = np.sqrt(np.clip(1 - (away / MOON_R) ** 2, 0, 1))
    face = np.clip(0.38 + 0.34 * limb - 0.34 * smooth(0.40, 0.62, seas) - 0.30 * (fbm((46, 46), 47) - 0.5) + craters, 0, 1)[..., None]
    moon = col("16303d") * (1 - face) + col("d3e9e6") * face
    im = im * (1 - disc[..., None]) + moon * disc[..., None]

    # Cloud, lit where it passes the moon and dark where it does not.
    cloud = smooth(0.40, 0.66, fbm((620, 110), 70)) * (0.35 + 0.65 * smooth(60, 330, y))
    lit = np.exp(-np.abs(away - MOON_R * 0.8) / 240)[..., None]
    im = im * (1 - 0.72 * cloud[..., None]) + (col("0a1520") * (1 - lit) + col("5d8f9b") * lit) * 0.72 * cloud[..., None]

    def lay(layer, colour, fog, top=None):
        nonlocal im
        m = layer.mask()[..., None]
        shade = col(colour) if top is None else col(colour) * smooth(top, H, y)[..., None] + col(colour) * 0.62 * (1 - smooth(top, H, y)[..., None])
        im = im * (1 - m) + shade * m
        haze = smooth(H - 190, H, y) * fog * (0.55 + 0.9 * fbm((420, 90), int(fog * 1000)))
        im = im * (1 - haze[..., None]) + (col("2d5160") * (0.8 + 0.7 * np.exp(-np.abs(x - MOON[0]) / 420)[..., None])) * haze[..., None]

    rnd = random.Random(12)
    far = Layer()
    ridge(far, 610, 150, 3, 360)
    lay(far, "1b3a4a", 0.55)

    town = Layer()
    ridge(town, 640, 60, 8, 300)
    cx = -20
    while cx < W:
        half = rnd.uniform(12, 30)
        if rnd.random() < 0.34:
            town.spire(cx + half, 650, half * 0.55, rnd.uniform(60, 120), rnd.uniform(60, 130))
        else:
            body = rnd.uniform(28, 74)
            town.rect(cx, 650 - body, cx + half * 2, 650)
            town.poly([(cx - 4, 650 - body), (cx + half, 650 - body - half * rnd.uniform(0.9, 1.7)), (cx + half * 2 + 4, 650 - body)])
        cx += half * rnd.uniform(1.7, 2.6)
    lay(town, "142c3b", 0.50)

    # The cathedral the town was built around.
    big = Layer()
    big.rect(500, 470, 860, 668)
    big.poly([(490, 470), (530, 398), (830, 398), (870, 470)])
    for px in range(520, 860, 48):
        big.rect(px, 440, px + 9, 668)
        big.poly([(px - 2, 440), (px + 4.5, 408), (px + 11, 440)])
        big.poly([(px + 9, 520), (px + 26, 600), (px + 26, 668), (px + 9, 668)])
    big.spire(470, 668, 44, 296, 190)
    big.spire(392, 668, 37, 250, 160)
    big.spire(880, 668, 30, 190, 170)
    lay(big, "0e2130", 0.34, 300)
    glass = Layer()
    for px in range(543, 850, 48):
        glass.lancet(px, 590, 8, 76, 255)
    glass.lancet(470, 480, 11, 84, 255)
    glass.lancet(392, 500, 9, 66, 255)
    im = im + col("6fb3b4") * glass.mask()[..., None] * 0.30

    near = Layer()
    ridge(near, 668, 44, 21, 240)
    for tx, size, w in ((70, 120, 17), (268, 76, 9), (962, 62, 7), (1395, 104, 14), (1640, 78, 10), (1850, 132, 19)):
        tree(near, rnd, tx, 662, math.pi / 2 + rnd.uniform(-0.15, 0.15), size, w)
    lay(near, "0a1824", 0.42)

    # Graves and railings, close enough to be black.
    yard = Layer()
    ridge(yard, 680, 26, 33, 180)
    gx = 6
    while gx < W:
        h, half, lean = rnd.uniform(24, 58), rnd.uniform(9, 17), rnd.uniform(-5, 5)
        kind = rnd.random()
        if kind < 0.42:
            yard.poly([(gx, H), (gx + lean, H - h), (gx + lean + half * 0.5, H - h - half * 0.6), (gx + lean + half * 1.5, H - h - half * 0.6), (gx + lean + half * 2, H - h), (gx + half * 2, H)])
        elif kind < 0.72:
            m = gx + half
            yard.line((m, H), (m + lean, H - h * 1.5), 5)
            yard.line((m + lean * 0.7 - half, H - h * 1.05), (m + lean * 0.7 + half, H - h * 1.05), 5)
        elif kind < 0.82:
            yard.spire(gx + half, H, half * 0.6, h * 1.1, h * 0.9)
        gx += half * rnd.uniform(2.4, 6.0)
    for fx0, fx1 in ((90, 420), (980, 1300), (1560, 1900)):
        yard.line((fx0, H - 42), (fx1, H - 42), 2)
        yard.line((fx0, H - 14), (fx1, H - 14), 2)
        for fx in range(fx0, fx1, 13):
            yard.line((fx, H), (fx, H - 50), 2)
            yard.poly([(fx - 3, H - 49), (fx, H - 58), (fx + 3, H - 49)])
    lay(yard, "050c14", 0.30)

    im = im + (np.random.default_rng(1).random((H, W, 1)) - 0.5) * 0.006
    Image.fromarray((np.clip(im, 0, 1) * 255 + 0.5).astype(np.uint8), "RGB").save(OUT, optimize=True)


if __name__ == "__main__":
    main()
