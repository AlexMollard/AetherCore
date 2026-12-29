"""Draws INKBOUND's cave backdrop and exit arch. Run from the project folder: python tools/draw_cave.py

Distance is painted as haze: the further a layer sits, the lighter and bluer it is. Every
layer except the sky tiles horizontally, so shapes are placed modulo the layer width.
Needs Pillow and numpy.
"""
import math
import random
from pathlib import Path

import numpy as np
from PIL import Image

OUT = Path(__file__).resolve().parents[1] / "assets" / "textures" / "background"
W = 512
CYAN = (96, 220, 255)
MOSS = (92, 226, 170)


def ridge(seed, waves, amplitude, jag=2):
    """A height per column that meets itself at the seam."""
    rng = random.Random(seed)
    parts = [(rng.randint(*waves), rng.uniform(0, math.tau), rng.uniform(0.4, 1)) for _ in range(6)]
    total = sum(a for *_, a in parts)
    steps = [rng.randint(0, jag) for _ in range(W // 4)]
    return [
        int(amplitude * (0.5 + 0.5 * sum(a * math.sin(math.tau * f * x / W + p) for f, p, a in parts) / total)) + steps[x // 4]
        for x in range(W)
    ]


class Layer:
    def __init__(self, height):
        self.h = height
        self.px = np.zeros((height, W, 4), np.uint8)

    def put(self, x, y, colour, alpha=255):
        if 0 <= y < self.h:
            self.px[y, x % W] = (*colour, alpha)

    def glow(self, cx, cy, radius, colour, strength):
        """Tint what is already painted, in three hard bands so it still reads as pixel art."""
        for y in range(max(0, cy - radius), min(self.h, cy + radius + 1)):
            for x in range(cx - radius, cx + radius + 1):
                d = math.hypot(x - cx, y - cy) / radius
                if d < 1 and self.px[y, x % W, 3]:
                    k = strength * math.ceil((1 - d) * 3) / 3
                    base = self.px[y, x % W, :3].astype(float)
                    self.px[y, x % W, :3] = base + (np.array(colour) - base) * k

    def save(self, name):
        Image.fromarray(self.px, "RGBA").save(OUT / name, optimize=True)


def ground(layer, tops, top, bottom, rim):
    """Fill below a ridge with a dithered vertical gradient and a one-pixel lit edge."""
    for x in range(W):
        start = layer.h - tops[x]
        for y in range(max(0, start), layer.h):
            k = (y - start) / max(1, layer.h * 0.8)
            k = min(1, k + (((x + y) & 1) * 0.09))
            k = round(k * 6) / 6
            layer.put(x, y, rim if y == start else tuple(int(a + (b - a) * k) for a, b in zip(top, bottom)))


def pillar(layer, x, width, colour, rim):
    """A column that flares where it meets the floor and the roof."""
    for y in range(layer.h):
        t = abs(y / layer.h - 0.5) * 2
        half = int(width * (0.55 + 0.75 * t ** 3)) + ((y // 7 * 5) % 3 == 0)
        for i in range(-half, half + 1):
            layer.put(x + i, y, rim if i == -half else colour)


def mushroom(layer, x, floor, height, colour):
    dark = tuple(c // 3 for c in colour)
    cap = max(2, height // 2)
    for y in range(floor - height, floor):
        layer.put(x, y, dark)
    for row in range(cap // 2 + 1):
        half = int(cap * math.sqrt(1 - (row / (cap / 2 + 1)) ** 2))
        for i in range(-half, half + 1):
            layer.put(x + i, floor - height - row, colour if row else tuple(c * 3 // 4 for c in colour))
    layer.glow(x, floor - height, height * 3, colour, 0.32)


def sky():
    """Not tiled: it is pinned to the camera and only needs to hold the haze."""
    w, h = 320, 224
    y, x = np.mgrid[0:h, 0:w]
    haze = np.exp(-(((x - 190) / 150.0) ** 2 + ((y - 128) / 62.0) ** 2))
    for centre, width, lean, power in ((86, 9, 0.34, 0.30), (128, 15, 0.30, 0.40), (222, 12, 0.24, 0.34)):
        d = np.abs(x - centre - y * lean) / (width + y * 0.05)
        haze += power * np.clip(1 - d, 0, 1) * np.clip(1 - y / 190.0, 0, 1)
    bayer = np.array([[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]) / 16.0
    haze = np.floor(np.clip(haze, 0, 1) * 14 + bayer[y % 4, x % 4]) / 14
    low, high = np.array([7, 10, 20.0]), np.array([38, 74, 104.0])
    rgb = low + (high - low) * haze[..., None]
    Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8)).save(OUT / "bg_sky.png", optimize=True)


def exit_arch():
    """The way out: a broken stone arch with ink-light standing in it. 48x64, feet on the bottom row."""
    w, h, cx = 48, 64, 24
    im = np.zeros((h, w, 4), np.uint8)
    rng = random.Random(4)
    for y in range(h):
        for x in range(w):
            dx, dy = x + 0.5 - cx, 26 - y
            r = math.hypot(dx, dy * 1.05) if dy > 0 else abs(dx)
            if r < 13:
                k = 1 - r / 13
                ripple = 0.5 + 0.5 * math.sin(r * 1.1 + math.atan2(dy, dx) * 2 + y * 0.12)
                level = math.floor((k * 0.7 + ripple * 0.45) * 5) / 5
                im[y, x] = (int(14 + 90 * level), int(58 + 165 * level), int(92 + 163 * level), 255)
            elif r < 20:
                block = int((math.atan2(dy, dx) * 5 if dy > 0 else 40 + (y - 26) / 7.5) + 60)
                shade = 30 + (block * 7 % 5) * 4
                inner, outer = r < 14.2, r > 18.8
                joint = (math.atan2(dy, dx) * 5 + 60) % 1 < 0.1 if dy > 0 else (y - 26) % 8 == 7
                c = 12 if joint or outer else shade
                im[y, x] = (70, 150, 180, 255) if inner else (c, int(c * 1.12), int(c * 1.5), 255)
                if not inner and dy > 6 and x % 5 < 3 and rng.random() < 0.5:
                    im[y, x] = (24, 54, 48, 255)
    im[h - 4:, 2:18, :] = (30, 34, 46, 255)
    im[h - 4:, 30:46, :] = (30, 34, 46, 255)
    im[h - 4, 2:18] = im[h - 4, 30:46] = (58, 66, 88, 255)
    Image.fromarray(im, "RGBA").save(OUT.parent / "exit_arch.png", optimize=True)


def main():
    sky()
    exit_arch()

    far = Layer(176)
    for x, width in ((40, 9), (150, 6), (236, 12), (352, 7), (440, 10)):
        pillar(far, x, width, (27, 47, 70), (45, 78, 106))
    ground(far, ridge(3, (2, 7), 34), (32, 56, 80), (18, 31, 48), (52, 92, 120))
    for x, height in ((92, 7), (300, 9), (398, 6)):
        mushroom(far, x, far.h - 26, height, (70, 150, 180))
    far.save("bg_hills_far.png")

    near = Layer(128)
    tops = ridge(11, (2, 9), 46)
    ground(near, tops, (17, 30, 46), (8, 14, 24), (34, 62, 82))
    for x, height, colour in ((58, 13, CYAN), (72, 8, CYAN), (196, 10, MOSS), (318, 15, CYAN), (336, 9, MOSS), (452, 11, MOSS)):
        mushroom(near, x, near.h - tops[x] + 1, height, colour)
    near.save("bg_hills_near.png")

    roof = Layer(96)
    teeth = ridge(23, (5, 19), 46, 3)
    rng = random.Random(5)
    for _ in range(16):
        x, length, half = rng.randrange(W), rng.randint(20, 48), rng.randint(3, 6)
        for i in range(-half, half + 1):
            teeth[(x + i) % W] = max(teeth[(x + i) % W], int(28 + length * (1 - abs(i) / (half + 1))))
    for x in range(W):
        for y in range(min(roof.h, teeth[x])):
            edge = y >= teeth[x] - 2
            shade = 1 - y / roof.h
            roof.put(x, y, (30, 54, 74) if edge else (int(9 + 6 * shade), int(15 + 9 * shade), int(25 + 13 * shade)))
    roof.save("bg_clouds.png")

    front = Layer(48)
    tops = ridge(31, (3, 8), 10, 1)
    rng = random.Random(9)
    for x in range(W):
        for y in range(front.h - 16 - tops[x], front.h):
            front.put(x, y, (4, 6, 11))
        if rng.random() < 0.42:
            lean = rng.choice((-1, 1))
            blade = rng.randint(4, 15)
            for i in range(blade):
                front.put(x + lean * (i * i // 50), front.h - 16 - tops[x] - i, (6, 10, 17))
    front.save("bg_grass_fg.png")


if __name__ == "__main__":
    main()
