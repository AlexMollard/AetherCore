"""Procedural textures for the street corner. Everything here is drawn from noise, shapes and
system fonts; nothing is downloaded. Each function returns PIL images."""
import numpy as np
from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

RNG = np.random.default_rng(7)
FONT = "C:/Windows/Fonts/YuGothB.ttc"
FONT_LATIN = "C:/Windows/Fonts/bahnschrift.ttf"


def noise(size, low, high, seed):
    """Tileable band-limited noise in [0, 1]; low/high are cycles per tile."""
    rng = np.random.default_rng(seed)
    f = np.fft.fft2(rng.standard_normal((size, size)))
    k = np.hypot(*np.meshgrid(np.fft.fftfreq(size) * size, np.fft.fftfreq(size) * size))
    f *= np.where((k >= low) & (k <= high), 1 / np.maximum(k, 1), 0)
    n = np.fft.ifft2(f).real
    lo, hi = np.percentile(n, [1, 99])
    return np.clip((n - lo) / (hi - lo), 0, 1)


def image(a):
    return Image.fromarray((np.clip(a, 0, 1) * 255 + 0.5).astype(np.uint8))


def tint(value, dark, light):
    return np.asarray(dark) / 255 + value[..., None] * (np.asarray(light) - np.asarray(dark)) / 255


def normal_map(height, strength):
    dx = (np.roll(height, -1, 1) - np.roll(height, 1, 1)) * strength
    dy = (np.roll(height, -1, 0) - np.roll(height, 1, 0)) * strength
    n = np.stack([-dx, dy, np.ones_like(height)], -1)
    return image(n / np.linalg.norm(n, axis=-1, keepdims=True) * 0.5 + 0.5)


def orm(rough, metal=0.0, occlusion=1.0):
    return image(np.stack([np.broadcast_to(occlusion, rough.shape), rough, np.broadcast_to(metal, rough.shape)], -1))


def asphalt(size=2048):
    grain, mottle, patch = noise(size, 180, 700, 1), noise(size, 8, 60, 2), noise(size, 1, 6, 3)
    stones = np.clip((grain - 0.62) * 4, 0, 1)
    value = 0.4 + 0.12 * mottle + 0.2 * patch + 0.4 * stones * grain
    wear = np.clip(patch * 1.4 - 0.4, 0, 1)
    return image(tint(value, (58, 58, 66), (158, 154, 154))), normal_map(grain * 0.7 + mottle * 0.15, 1.2), orm(0.86 - 0.26 * wear - 0.12 * stones)


def pavers(size=2048, across=8):
    """Interlocking 25 cm slabs over a 2 m tile."""
    cell = size // across
    y, x = np.mgrid[0:size, 0:size]
    row = y // cell
    shifted = (x + (row % 2) * cell // 2) % size
    col = shifted // cell
    ex = np.minimum(shifted % cell, cell - 1 - shifted % cell)
    ey = np.minimum(y % cell, cell - 1 - y % cell)
    edge = np.clip(np.minimum(ex, ey) / 7, 0, 1)
    tone = RNG.random((across, across))[row % across, col % across]
    grain, dirt = noise(size, 90, 500, 11), noise(size, 2, 18, 12)
    colour = tint(0.45 + 0.3 * tone + 0.18 * grain, (112, 108, 112), (216, 206, 194))
    warm = (RNG.random((across, across)) > 0.82)[row % across, col % across]
    colour = np.where(warm[..., None], colour * [1.0, 0.86, 0.76], colour) * (0.55 + 0.45 * edge[..., None]) * (0.82 + 0.18 * dirt[..., None])
    return image(colour), normal_map(edge * 2.4 + grain * 0.25 + tone * 0.3, 1.6), orm(0.7 + 0.18 * dirt - 0.08 * tone, occlusion=0.6 + 0.4 * edge)


def tactile(size=512):
    """The yellow guide paving, two 30 cm slabs: 5 x 5 studs for "stop", four bars for "this way"."""
    y, x = np.mgrid[0:size, 0:size] / size
    d = np.hypot((x * 5) % 1 - 0.5, (y * 5) % 1 - 0.5)
    bar = np.maximum(np.abs((x * 4) % 1 - 0.5) / 0.26, np.abs(y - 0.5) / 0.44)
    stud = np.concatenate([np.clip((0.34 - d) * 12, 0, 1), np.clip((1 - bar) * 5, 0, 1)], 1)
    edge = np.clip(np.minimum(np.minimum(x, 1 - x), np.minimum(y, 1 - y)) * 60, 0, 1)
    edge, grime = np.tile(edge, (1, 2)), np.tile(noise(size, 2, 30, 21), (1, 2))
    return image(tint(0.62 + 0.2 * grime + 0.16 * stud, (150, 92, 10), (255, 206, 60)) * (0.6 + 0.4 * edge[..., None])), normal_map(stud * 3 + edge, 3.0), orm(0.72 - 0.15 * stud)


def concrete(size=1024):
    stain, grain, streak = noise(size, 1, 10, 31), noise(size, 60, 400, 32), noise(size, 3, 120, 33)
    streak = np.asarray(image(streak).resize((size, 24)).resize((size, size), Image.BICUBIC), float) / 255
    value = 0.74 + 0.09 * stain + 0.07 * grain - 0.1 * np.clip(streak - 0.55, 0, 1) * 2
    return image(tint(value, (120, 118, 122), (240, 236, 230))), normal_map(grain * 0.5, 0.6), orm(0.82 + 0.1 * grain)


def tiles(size=1024, across=16, down=32):
    """Glazed facade tiles, 1.2 m per texture."""
    y, x = np.mgrid[0:size, 0:size]
    cw, ch = size // across, size // down
    ex = np.minimum(x % cw, cw - 1 - x % cw)
    ey = np.minimum(y % ch, ch - 1 - y % ch)
    face = np.clip(np.minimum(ex, ey) / 2.5 - 0.4, 0, 1)
    tone = RNG.random((down, across))[y // ch, x // cw]
    dirt = noise(size, 2, 14, 41)
    value = (0.7 + 0.22 * tone) * (0.86 + 0.14 * dirt)
    colour = np.where(face[..., None] > 0.5, value[..., None] * np.ones(3), 0.55 * np.ones(3))
    return image(colour), normal_map(face * 2 + tone * 0.35, 2.0), orm(np.where(face > 0.5, 0.3 + 0.2 * tone, 0.9))


def wood(size=1024, planks=8):
    y, x = np.mgrid[0:size, 0:size]
    w = size // planks
    plank = x // w
    tone = RNG.random(planks)[plank]
    grain = np.asarray(image(noise(size, 20, 300, 51)).resize((size, 48)).resize((size, size), Image.BICUBIC), float) / 255
    edge = np.clip(np.minimum(x % w, w - 1 - x % w) / 4, 0, 1)
    return image(tint(0.3 + 0.35 * tone + 0.35 * grain, (86, 46, 26), (206, 142, 88)) * (0.35 + 0.65 * edge[..., None])), normal_map(edge * 2 + grain * 0.5, 1.5), orm(0.55 + 0.25 * grain)


def paint(size=1024):
    """Road paint: white with worn gaps in alpha."""
    wear, scuff = noise(size, 2, 40, 61), noise(size, 60, 420, 62)
    alpha = np.clip((wear * 0.7 + scuff * 0.55 - 0.22) * 9, 0, 1)
    return image(np.concatenate([tint(0.7 + 0.3 * scuff, (196, 196, 200), (252, 250, 244)), alpha[..., None]], -1))


def foliage(size=1024):
    """Left half: leafy spray. Right half: cherry blossom spray."""
    out = Image.new("RGBA", (size, size // 2), (0, 0, 0, 0))
    draw = ImageDraw.Draw(out)
    half = size // 2
    rng = np.random.default_rng(71)
    for k in range(2):
        for _ in range(95 if k == 0 else 70):
            r, a = half * 0.44 * np.sqrt(rng.random()), rng.random() * 2 * np.pi
            cx, cy = half * (k + 0.5) + r * np.cos(a), half * 0.5 + r * np.sin(a)
            shade = 0.62 + 0.38 * rng.random()
            if k == 0:
                length, spin = half * (0.06 + 0.035 * rng.random()), rng.random() * 2 * np.pi
                t = np.linspace(0, np.pi, 9)
                pts = [(np.cos(s) * length, np.sin(s) * length * 0.36 * w) for w in (1, -1) for s in (t if w == 1 else t[::-1])]
                c, s = np.cos(spin), np.sin(spin)
                base = np.array([rng.integers(186, 236), 255, rng.integers(120, 170)]) * shade
                draw.polygon([(cx + px * c - py * s, cy + px * s + py * c) for px, py in pts], fill=(*base.astype(int), 255))
                draw.line([(cx - length * c, cy - length * s), (cx + length * c, cy + length * s)], fill=(*(base * 0.8).astype(int), 255), width=2)
            else:
                rad, spin = half * (0.028 + 0.014 * rng.random()), rng.random() * 6
                for p in range(5):
                    a = spin + p * 2 * np.pi / 5
                    px, py = cx + np.cos(a) * rad, cy + np.sin(a) * rad
                    petal = np.array([255, 226 + rng.integers(-10, 18), 238]) * (0.84 + 0.16 * shade)
                    draw.ellipse([px - rad * 0.86, py - rad * 0.86, px + rad * 0.86, py + rad * 0.86], fill=(*np.minimum(petal, 255).astype(int), 255))
                draw.ellipse([cx - rad * 0.3, cy - rad * 0.3, cx + rad * 0.3, cy + rad * 0.3], fill=(250, 184, 204, 255))
    # Spread the colour under the transparent texels so mips do not pick up black fringes.
    rgb = out.convert("RGB")
    alpha = out.getchannel("A")
    fill = Image.new("RGB", out.size)
    fill.paste((150, 190, 100), (0, 0, half, half))
    fill.paste((250, 216, 228), (half, 0, size, half))
    fill.paste(rgb, mask=alpha)
    return Image.merge("RGBA", (*fill.split(), alpha))


def petal(size=64):
    """One cherry petal for the particle emitters: a teardrop with the notch at its wide end."""
    y, x = np.mgrid[0:size * 4, 0:size * 4] / (size * 4) * 2 - 1
    t = np.clip((y + 0.9) / 1.75, 0, 1)
    width = 0.62 * np.sin(np.pi * t ** 0.62) ** 0.8
    inside = (np.abs(x) < width) & (y < 0.85 - 0.3 * np.clip(1 - np.abs(x) / 0.16, 0, 1))
    rgb = np.array([255.0, 206, 222]) + (np.array([255.0, 240, 246]) - np.array([255.0, 206, 222])) * t[..., None]
    out = Image.fromarray(np.dstack([rgb, inside * 255.0]).astype(np.uint8), "RGBA").resize((size, size), Image.LANCZOS)
    colour = Image.fromarray(rgb.astype(np.uint8), "RGB").resize((size, size), Image.LANCZOS)
    return Image.merge("RGBA", (*colour.split(), out.getchannel("A")))


def windows(size=2048, cells=4):
    """Atlas of what is behind the glass: curtains, blinds, dark rooms and lit ones.
    Returns (colour, emission); the bottom row is lit."""
    cell = size // cells
    colour, glow = Image.new("RGB", (size, size)), Image.new("RGB", (size, size))
    rng = np.random.default_rng(81)
    for r in range(cells):
        for c in range(cells):
            lit = r == cells - 1
            tile = Image.new("RGB", (cell, cell))
            d = ImageDraw.Draw(tile)
            top, bottom = ((255, 214, 150), (214, 140, 78)) if lit else ((52, 68, 96), (24, 30, 46))
            for y in range(cell):
                t = y / cell
                d.line([(0, y), (cell, y)], fill=tuple(int(a + (b - a) * t) for a, b in zip(top, bottom)))
            kind = (r * cells + c) % 4
            if kind == 0:
                for side in (0, 1):
                    width = int(cell * (0.2 + 0.16 * rng.random()))
                    hue = [(226, 214, 200), (176, 200, 214), (232, 190, 170), (206, 214, 186)][rng.integers(4)]
                    for x in range(width):
                        fold = 0.72 + 0.28 * np.sin(x / cell * 60 + side)
                        dim = (0.95 if lit else 0.62) * fold
                        px = x if side == 0 else cell - 1 - x
                        d.line([(px, 0), (px, cell)], fill=tuple(int(h * dim) for h in hue))
            elif kind == 1:
                for y in range(0, int(cell * (0.5 + 0.4 * rng.random())), cell // 40):
                    d.rectangle([0, y, cell, y + cell // 64], fill=(222, 214, 200) if lit else (138, 146, 158))
            elif kind == 2:
                d.rectangle([cell * 0.12, cell * 0.62, cell * 0.5, cell], fill=(120, 70, 44) if lit else (22, 26, 38))
                d.ellipse([cell * 0.62, cell * 0.12, cell * 0.8, cell * 0.24], fill=(255, 244, 214) if lit else (70, 84, 108))
                d.rectangle([cell * 0.7, cell * 0.4, cell * 0.9, cell], fill=(148, 92, 60) if lit else (30, 36, 52))
            else:
                for s in range(3):
                    y = cell * (0.3 + 0.22 * s)
                    d.rectangle([cell * 0.1, y, cell * 0.9, y + 6], fill=(120, 80, 54) if lit else (40, 48, 64))
                    for b in range(14):
                        x = cell * (0.12 + 0.055 * b)
                        h = cell * (0.08 + 0.08 * rng.random())
                        hue = np.array([rng.integers(90, 240) for _ in range(3)]) * (0.9 if lit else 0.4)
                        d.rectangle([x, y - h, x + cell * 0.04, y], fill=tuple(hue.astype(int)))
            tile = tile.filter(ImageFilter.GaussianBlur(1.5))
            colour.paste(tile, (c * cell, r * cell))
            if lit:
                glow.paste(tile, (c * cell, r * cell))
    return colour, glow


def shelves(half=1024):
    """Shop back walls, 3 x 2: grocery, books, flowers / cafe, ramen, photo studio. The right 36% of the
    lower three carries on along a wide wall."""
    out = Image.new("RGB", (half * 3, half * 2))
    rng = np.random.default_rng(91)
    palettes = [[(232, 72, 60), (250, 190, 60), (70, 160, 220), (90, 190, 120), (250, 250, 244), (236, 120, 170)],
                [(150, 58, 52), (56, 92, 130), (222, 196, 140), (66, 110, 86), (236, 230, 214), (190, 120, 60)],
                [(248, 120, 160), (255, 206, 90), (250, 250, 250), (190, 110, 220), (240, 80, 80), (110, 180, 90)]]
    for k in range(6):
        tile = Image.new("RGB", (half, half), [(250, 246, 236), (206, 160, 112), (236, 240, 226), (150, 96, 64), (196, 150, 104), (206, 204, 210)][k])
        d = ImageDraw.Draw(tile)
        if k < 3:
            rows = 6
            for r in range(rows):
                y = int(half * (r + 1) / rows) - 8
                d.rectangle([0, y - half // rows + 8, half, y], fill=[(226, 224, 220), (120, 76, 48), (198, 214, 184)][k])
                x = 6
                while x < half - 20:
                    w = int(rng.integers(*[(26, 48), (12, 26), (50, 90)][k]))
                    h = int(half / rows * rng.uniform(0.55, 0.82))
                    hue = np.array(palettes[k][rng.integers(6)])
                    if k == 2:
                        for _ in range(16):
                            px, py, s = x + rng.integers(0, w), y - h * rng.random() * 0.75 - 30, rng.integers(8, 18)
                            d.ellipse([px - s, py - s, px + s, py + s], fill=tuple((hue * rng.uniform(0.8, 1)).astype(int)))
                        d.rectangle([x + w * 0.2, y - 34, x + w * 0.8, y], fill=(130, 150, 150))
                    else:
                        d.rectangle([x, y - h, x + w - 3, y], fill=tuple(hue))
                        d.rectangle([x, y - h, x + 4, y], fill=tuple((hue * 0.72).astype(int)))
                        d.rectangle([x + 5, y - h * 0.62, x + w - 7, y - h * 0.38], fill=(250, 246, 236))
                    x += w
                d.rectangle([0, y, half, y + 8], fill=[(250, 250, 250), (84, 50, 30), (240, 240, 236)][k])
        elif k == 3:
            for p in range(12):
                d.rectangle([p * half // 12, 0, p * half // 12 + 5, half], fill=(116, 70, 44))
            d.rectangle([half * 0.08, half * 0.12, half * 0.62, half * 0.5], fill=(44, 52, 48))
            font = ImageFont.truetype(FONT_LATIN, half // 18)
            for i, line in enumerate(("BLEND  480", "LATTE  560", "MATCHA  600", "TOAST  420")):
                d.text((half * 0.12, half * (0.15 + 0.08 * i)), line, font=font, fill=(240, 236, 220))
            d.rectangle([0, half * 0.7, half, half], fill=(196, 134, 86))
        elif k == 4:
            for p in range(12):
                d.rectangle([p * half // 12, 0, p * half // 12 + 4, half], fill=(160, 112, 74))
            # Paper slips with what is on today, over a red dado.
            font = ImageFont.truetype(FONT, half // 20)
            for i, dish in enumerate(("醤油", "味噌", "塩", "豚骨", "餃子", "炒飯", "麦酒")):
                x = half * (0.05 + 0.08 * i)
                d.rectangle([x, half * 0.14, x + half * 0.064, half * 0.42], fill=(250, 244, 226))
                for n, ch in enumerate(dish):
                    d.text((x + half * 0.032, half * (0.2 + 0.065 * n)), ch, font=font, fill=(150, 30, 26) if i % 3 == 0 else (40, 34, 30), anchor="mm")
            d.rectangle([0, half * 0.68, half, half], fill=(166, 40, 34))
            d.rectangle([0, half * 0.67, half, half * 0.69], fill=(92, 52, 34))
        elif k == 5:
            # Framed portraits and views, and a grey backdrop roll.
            for i, (x, y, w, h) in enumerate(((0.05, 0.14, 0.16, 0.22), (0.24, 0.14, 0.24, 0.16), (0.24, 0.34, 0.11, 0.15), (0.38, 0.34, 0.1, 0.15), (0.05, 0.4, 0.16, 0.11), (0.5, 0.14, 0.11, 0.35), (0.7, 0.14, 0.24, 0.16), (0.7, 0.34, 0.11, 0.15), (0.83, 0.34, 0.11, 0.15))):
                box = [half * x, half * y, half * (x + w), half * (y + h)]
                d.rectangle(box, fill=(44, 42, 50))
                inner = [box[0] + 8, box[1] + 8, box[2] - 8, box[3] - 8]
                d.rectangle(inner, fill=(250, 248, 242))
                l, t, rr, b = inner[0] + 12, inner[1] + 12, inner[2] - 12, inner[3] - 12
                d.rectangle([l, t, rr, b], fill=[(238, 168, 130), (120, 176, 214), (206, 160, 196), (246, 208, 130), (110, 150, 130), (90, 96, 150)][i % 6])
                if i % 2:
                    d.polygon([(l, b), (l + (rr - l) * 0.4, t + (b - t) * 0.45), (l + (rr - l) * 0.65, t + (b - t) * 0.7), (rr, t + (b - t) * 0.5), (rr, b)], fill=(70, 84, 112))
                else:
                    m = (l + rr) / 2
                    d.ellipse([m - (rr - l) * 0.17, t + (b - t) * 0.2, m + (rr - l) * 0.17, t + (b - t) * 0.55], fill=(92, 62, 58))
                    d.pieslice([m - (rr - l) * 0.38, t + (b - t) * 0.58, m + (rr - l) * 0.38, b + (b - t) * 0.42], 180, 360, fill=(92, 62, 58))
            d.rectangle([0, half * 0.72, half, half], fill=(150, 146, 156))
            d.rectangle([0, half * 0.71, half, half * 0.72], fill=(250, 250, 250))
        out.paste(tile, ((k % 3) * half, (k // 3) * half))
    return out


SIGNS = [  # text, latin, background, ink, vertical?
    ("青空書房", "AOZORA BOOKS", (32, 84, 150), (255, 255, 250), False),
    ("喫茶ひだまり", "CAFE HIDAMARI", (120, 62, 40), (255, 236, 204), False),
    ("花のアトリエ", "FLOWER ATELIER", (246, 240, 226), (208, 76, 116), False),
    ("ソラマート", "SORA MART 24H", (28, 158, 140), (255, 255, 255), False),
    ("麺処一番星", "RAMEN ICHIBANBOSHI", (196, 40, 36), (255, 224, 120), False),
    ("月光写真館", "GEKKO PHOTO STUDIO", (40, 40, 56), (244, 220, 160), False),
    ("喫茶", "2F", (250, 246, 236), (120, 62, 40), True),
    ("歯科", "3F", (238, 250, 250), (20, 130, 160), True),
    ("麺処", "RAMEN", (196, 40, 36), (255, 236, 180), True),
    ("書房", "BOOKS", (32, 84, 150), (255, 255, 250), True),
    ("カラオケ", "KARAOKE", (232, 60, 130), (255, 250, 180), True),
    ("薬", "PHARMACY", (40, 150, 80), (255, 255, 255), True),
    ("英会話", "ENGLISH", (250, 206, 50), (40, 44, 80), True),
    ("占い", "FORTUNE", (92, 56, 150), (250, 226, 150), True),
]


def signs(size=2048):
    """Wide signs stack on the left (1024 x 256 each), blade signs on the right (256 x 1024)."""
    out = Image.new("RGB", (size, size), (240, 240, 240))
    rects = []
    wide = tall = 0
    for text, latin, back, ink, vertical in SIGNS:
        w, h = (256, 1024) if vertical else (1024, 256)
        x, y = (1024 + (tall % 4) * 256, (tall // 4) * 1024) if vertical else (0, wide * 256)
        tile = Image.new("RGB", (w, h), back)
        d = ImageDraw.Draw(tile)
        edge = tuple(int(c * 0.78) for c in back)
        d.rectangle([0, 0, w - 1, h - 1], outline=edge, width=10)
        if vertical:
            tall += 1
            side = min(190, 780 // len(text))
            font = ImageFont.truetype(FONT, side)
            top = (h - 130 - side * 1.08 * len(text)) / 2
            for i, ch in enumerate(text):
                if ch == "ー":
                    ch = "｜"
                d.text((w / 2, top + side * (1.08 * i + 0.54)), ch, font=font, fill=ink, anchor="mm")
            d.rectangle([24, h - 122, w - 24, h - 30], fill=ink)
            d.text((w / 2, h - 76), latin, font=ImageFont.truetype(FONT_LATIN, 46 if len(latin) < 7 else 38), fill=back, anchor="mm")
        else:
            wide += 1
            d.text((w / 2, h * 0.42), text, font=ImageFont.truetype(FONT, 128), fill=ink, anchor="mm")
            d.text((w / 2, h * 0.82), latin, font=ImageFont.truetype(FONT_LATIN, 40), fill=ink, anchor="mm")
        out.paste(tile, (x, y))
        rects.append((x / size, y / size, w / size, h / size))
    # Below the wide signs: a vending machine front and two posters.
    # As tall and narrow as the machine, so the cans keep their shape.
    vend = Image.new("RGB", (312, 512), (236, 240, 244))
    d = ImageDraw.Draw(vend)
    rng = np.random.default_rng(101)
    d.rectangle([14, 24, 298, 330], fill=(252, 252, 250))
    for r in range(3):
        for c in range(6):
            x, y = 24 + c * 46, 36 + r * 100
            hue = [(226, 60, 56), (50, 120, 210), (250, 190, 50), (70, 170, 100), (130, 80, 50), (240, 240, 240)][rng.integers(6)]
            d.rounded_rectangle([x, y, x + 32, y + 72], 8, fill=hue)
            d.rectangle([x, y + 26, x + 32, y + 44], fill=(252, 252, 250))
            d.rectangle([x + 4, y + 78, x + 28, y + 88], fill=(60, 130, 230))
    d.rectangle([24, 420, 200, 484], fill=(36, 40, 50))
    d.rectangle([224, 350, 288, 484], fill=(190, 196, 204))
    out.paste(vend, (0, 1536))
    rects.append((0, 0.75, 312 / 2048, 0.25))
    for k, (a, b, c, words) in enumerate((((255, 120, 90), (255, 214, 120), (60, 50, 110), ("夏", "SUMMER FES 8.12")), ((90, 190, 235), (230, 250, 255), (250, 90, 120), ("海へ", "RIDE TO THE SEA")))):
        t = np.linspace(0, 1, 512)[:, None, None]
        poster = image(np.broadcast_to((np.array(a) * (1 - t) + np.array(b) * t) / 255, (512, 256, 3)))
        d = ImageDraw.Draw(poster)
        d.ellipse([48, 190, 208, 350], fill=(255, 250, 236))
        d.polygon([(0, 512), (0, 400), (90, 330), (170, 410), (256, 350), (256, 512)], fill=c)
        d.text((128, 110), words[0], font=ImageFont.truetype(FONT, 110), fill=(255, 255, 255), anchor="mm")
        d.text((128, 470), words[1], font=ImageFont.truetype(FONT_LATIN, 26), fill=(255, 255, 255), anchor="mm")
        out.paste(poster, (512 + 256 * k, 1536))
        rects.append((0.25 + 0.125 * k, 0.75, 0.125, 0.25))
    return out, rects


SUN_U, SUN_ELEVATION = 0.517, 15.0


def sky(width=4096):
    """Sunset panorama: burning around the sun, violet to indigo away from it, cumulus lit from low
    down. The sun sits at u = SUN_U, SUN_ELEVATION degrees up; the scene's sun_direction matches."""
    height = width // 2
    v = np.linspace(0, 1, height)[:, None]          # 0 = zenith, 0.5 = horizon
    u = np.linspace(0, 1, width, endpoint=False)[None]
    e = np.clip(1 - v * 2, 0, 1)                     # elevation, 1 = zenith
    stops = [0, 0.1, 0.24, 0.45, 1]
    near = np.array([(255, 128, 58), (250, 112, 74), (206, 84, 116), (96, 62, 144), (24, 28, 80)]) / 255
    away = np.array([(214, 118, 132), (160, 94, 148), (92, 72, 150), (46, 50, 122), (18, 24, 72)]) / 255
    ramps = [np.stack([np.interp(e[:, 0], stops, ramp[:, k]) for k in range(3)], -1)[:, None] for ramp in (near, away)]
    toward = np.exp(-((u - SUN_U) * 4.2) ** 2)[..., None]
    base = ramps[0] * toward + ramps[1] * (1 - toward)
    distance = np.hypot((u - SUN_U) * 360, e * 90 - SUN_ELEVATION)
    base += np.exp(-(distance / 16) ** 1.2)[..., None] * np.array([0.5, 0.34, 0.12])
    base += np.clip((2.4 - distance) * 1.5, 0, 1)[..., None] * np.array([1.0, 0.9, 0.6])
    base = np.clip(base, 0, 1)

    # Cumulus painted the way a background artist does it: overlapping lit puffs, back to front.
    out = base
    ragged = noise(width, 24, 400, 111)[:height] - 0.5
    rng = np.random.default_rng(113)
    shade, light = np.array([86, 66, 128]) / 255, np.array([255, 160, 112]) / 255
    warm = np.array([232, 122, 96]) / 255
    clouds = [(rng.random(), rng.uniform(0.02, 0.1), rng.uniform(0.02, 0.05), rng.uniform(0.04, 0.12)) for _ in range(16)]
    clouds += [(0.12, 0.05, 0.07, 0.34), (0.33, 0.04, 0.055, 0.26), (0.7, 0.05, 0.075, 0.38), (0.9, 0.04, 0.05, 0.24)]
    for cx, floor, w, h in clouds:
        puffs = []
        towers = [(rng.uniform(-0.7, 0.7), rng.uniform(0.45, 1.0), rng.uniform(0.2, 0.4)) for _ in range(4)]
        for _ in range(int(60 + 1500 * w)):
            x = rng.uniform(-1.1, 1.1)
            y = rng.random() ** 0.7 * max(0.12 * (1.2 - abs(x)), max(t * max(0, 1 - abs((x - c) / s) ** 2.4) for c, t, s in towers))
            puffs.append((cx + x * w, floor + y * h, h * rng.uniform(0.07, 0.2) * (1.15 - 0.5 * y)))
        for px, pe, r in sorted(puffs, key=lambda p: -p[1]):
            ry = r * height / 2
            x0, y0 = px * width, (1 - pe) * height / 2
            ys = np.arange(max(0, int(y0 - ry * 1.3)), min(height // 2, int(y0 + ry * 1.3)))
            xs = np.arange(int(x0 - ry * 1.3), int(x0 + ry * 1.3))
            if len(ys) < 2 or len(xs) < 2:
                continue
            wrapped = xs % width
            dx, dy = (xs[None] - x0) / ry, (ys[:, None] - y0) / ry
            region = np.ix_(ys, wrapped)
            d = np.hypot(dx, dy) + ragged[region] * 0.35
            alpha = np.clip((1 - d) * 7, 0, 1) * np.clip((floor * 0.92 * height / 2 + ys[:, None] * -1 + height / 2 - floor * height / 2) / (ry * 0.5) + 0.6, 0, 1)
            side = np.sign(((0.5 - px + 0.5) % 1) - 0.5)
            lit = np.clip(0.3 - 0.16 * dy + 0.7 * dx * side + 0.24 * (pe - floor) / h + 0.5 * ragged[region], 0, 1)
            lit = 0.45 * lit + 0.55 * np.clip((lit - 0.36) * 4, 0, 1)
            colour = shade + lit[..., None] * (light - shade)
            haze = 0.6 * np.exp(-pe * 11)
            colour = colour * (1 - haze) + warm * haze
            out[region] =out[region] * (1 - alpha[..., None]) + colour * alpha[..., None]
    # The haze swallows the horizon gradually; below it there is nothing else.
    fog = np.clip((v - 0.455) / 0.037, 0, 1)[..., None] ** 2 * (3 - 2 * np.clip((v - 0.455) / 0.037, 0, 1)[..., None])
    out = out * (1 - fog) + warm * fog
    return image(out)
