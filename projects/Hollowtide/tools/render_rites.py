"""Models Hollowtide's eight rites, and the well the keeper draws from, as distance fields and renders them to sprites.

    python projects/Hollowtide/tools/render_rites.py [name ...]

Needs numpy and Pillow. Every rite is lit by the same moon, high and to the left, and by its
own ichor, so they sit in one place together. Green light in the result is what ui_rite.slang
pulses and sours, so nothing here may be green except ichor.
"""
import sys
from multiprocessing import Pool
from pathlib import Path

import numpy as np
from PIL import Image

OUT = Path(__file__).resolve().parent.parent / "assets" / "textures" / "rites"
SIZE, SUPER = 256, 2
BIG = {"ichor_well": 512}  # drawn larger, and looked at far more
F = np.float32

STONE, PALE, BONE, IRON, WOOD, FLESH, CLOTH, ICHOR, DARK, BRICK, SLATE = range(11)
ALBEDO = np.array([
    (0.30, 0.33, 0.40), (0.62, 0.65, 0.70), (0.74, 0.69, 0.58), (0.16, 0.17, 0.20), (0.27, 0.20, 0.16),
    (0.46, 0.16, 0.16), (0.22, 0.23, 0.31), (0.10, 0.60, 0.36), (0.03, 0.03, 0.045),
    (0.29, 0.32, 0.39), (0.15, 0.18, 0.25)], F)
GLOSS = np.array([0.25, 0.35, 0.30, 0.85, 0.15, 0.70, 0.08, 0.0, 0.05, 0.25, 0.60], F)


def v(*a):
    return np.array(a, F)


def length(p):
    return np.sqrt((p * p).sum(-1))


def box(p, c, b, r=0.02):
    q = np.abs(p - v(*c)) - (v(*b) - r)
    return length(np.maximum(q, 0)) + np.minimum(q.max(-1), 0) - r


def ball(p, c, r):
    return length(p - v(*c)) - r


def egg(p, c, r):
    r = v(*r)
    k0, k1 = length((p - v(*c)) / r), length((p - v(*c)) / (r * r))
    return k0 * (k0 - 1) / np.maximum(k1, 1e-4)


def rod(p, a, b, ra, rb=None):
    """A capsule, tapering from ra to rb."""
    a, b = v(*a), v(*b)
    pa, ba = p - a, b - a
    h = np.clip((pa @ ba) / (ba @ ba), 0, 1)
    return (length(pa - ba * h[..., None]) - (ra + ((rb if rb is not None else ra) - ra) * h)) * 0.9


def drum(p, c, r, h, top=None, edge=0.015):
    """An upright cylinder, or a cone when top differs."""
    q = p - v(*c)
    t = np.clip((q[..., 1] + h) / (2 * h), 0, 1)
    rad = r + ((r if top is None else top) - r) * t
    d = np.stack([np.sqrt(q[..., 0] ** 2 + q[..., 2] ** 2) - rad + edge, np.abs(q[..., 1]) - h + edge], -1)
    return (length(np.maximum(d, 0)) + np.minimum(d.max(-1), 0) - edge) * (0.75 if top is not None else 1)


def ring(p, c, big, small, axis=2):
    q = p - v(*c)
    o = [i for i in range(3) if i != axis]
    return np.sqrt((np.sqrt(q[..., o[0]] ** 2 + q[..., o[1]] ** 2) - big) ** 2 + q[..., axis] ** 2) - small


def pyramid(p, c, half, height, sides=4):
    """A steep roof: feet at c, narrowing to a point."""
    q = p - v(*c)
    t = np.clip(q[..., 1] / height, 0, 1)
    w = half * (1 - t)
    d = (np.maximum(np.abs(q[..., 0]), np.abs(q[..., 2])) if sides == 4
         else np.sqrt(q[..., 0] ** 2 + q[..., 2] ** 2)) - w
    return np.maximum(d * height / np.hypot(half, height), np.maximum(-q[..., 1], q[..., 1] - height)) * 0.95


def arch(p, c, half, height, depth):
    """A pointed gothic opening standing on c, extruded through z."""
    q = p - v(*c)
    x, y = np.abs(q[..., 0]), q[..., 1]
    straight = height - half * 1.6
    lancet = np.sqrt((x + half) ** 2 + np.maximum(y - straight, 0) ** 2) - half * 2
    return np.maximum(np.maximum(lancet, -y), np.abs(q[..., 2]) - depth)


def melt(a, b, k):
    h = np.clip(0.5 + 0.5 * (b - a) / k, 0, 1)
    return b + (a - b) * h - k * h * (1 - h)


def turn(p, c, yaw=0.0, roll=0.0):
    """p in the frame of something standing at c, turned about y and leaning about z."""
    q = p - v(*c)
    cy, sy, cr, sr = np.cos(yaw), np.sin(yaw), np.cos(roll), np.sin(roll)
    x, z = q[..., 0] * cy - q[..., 2] * sy, q[..., 0] * sy + q[..., 2] * cy
    return np.stack([x * cr + q[..., 1] * sr, -x * sr + q[..., 1] * cr, z], -1).astype(F)


def skull(p, s=1.0, gape=0.0):
    """Front-facing skull about the origin. Returns bone and the dark of its sockets."""
    p = p / s
    d = melt(egg(p, (0, 0.05, 0), (0.20, 0.20, 0.23)), box(p, (0, -0.10, 0.09), (0.10, 0.08, 0.09), 0.05), 0.07)
    jaw = box(p, (0, -0.24 - gape, 0.09), (0.085, 0.035, 0.08), 0.03)
    q = np.concatenate([np.abs(p[..., :1]), p[..., 1:]], -1)
    holes = np.minimum(ball(q, (0.085, 0.02, 0.21), 0.062), box(p, (0, -0.075, 0.22), (0.018, 0.03, 0.05), 0.01))
    return np.minimum(np.maximum(d, -holes), jaw) * s, (holes + 0.012) * s


def steps(p, w, n=2, h=0.09):
    d = box(p, (0, h / 2, 0), (w, h / 2, w * 0.7))
    for i in range(1, n):
        d = np.minimum(d, box(p, (0, h * (i + 0.5), 0), (w - i * 0.10, h / 2, w * 0.7 - i * 0.10)))
    return d


# ── The eight. Each returns [(distance, material)], and lists where its ichor burns. ──

def grave_lantern(p):
    q = np.concatenate([np.abs(p[..., :1]), p[..., 1:2], np.abs(p[..., 2:])], -1)
    stone = np.minimum(steps(p, 0.52, 3), box(p, (0, 0.55, 0), (0.15, 0.32, 0.15), 0.01))
    stone = np.minimum(stone, box(p, (0, 0.88, 0), (0.27, 0.05, 0.27)))
    iron = np.minimum(rod(q, (0.21, 0.92, 0.21), (0.21, 1.42, 0.21), 0.028), box(p, (0, 0.94, 0), (0.25, 0.03, 0.25)))
    iron = np.minimum(iron, np.minimum(box(p, (0, 1.42, 0), (0.29, 0.035, 0.29)), pyramid(p, (0, 1.44, 0), 0.29, 0.34)))
    iron = np.minimum(iron, np.minimum(ring(p, (0, 1.84, 0), 0.07, 0.018), rod(p, (0, 1.42, 0), (0, 1.78, 0), 0.02)))
    iron = np.minimum(iron, rod(q, (0, 1.18, 0.22), (0.22, 1.18, 0.22), 0.014))
    g = turn(p, (0.72, 0, 0.12), 0.25, -0.16)
    grave = np.minimum(box(g, (0, 0.24, 0), (0.17, 0.26, 0.05)), np.maximum(ball(g, (0, 0.48, 0), 0.17), np.abs(g[..., 2]) - 0.05))
    h = turn(p, (-0.66, 0, 0.18), -0.2, 0.10)
    cross = np.minimum(box(h, (0, 0.26, 0), (0.05, 0.30, 0.04)), box(h, (0, 0.38, 0), (0.17, 0.05, 0.04)))
    flame = melt(ball(p, (0, 1.08, 0), 0.11), rod(p, (0, 1.10, 0), (0.02, 1.32, 0), 0.07, 0.01), 0.06)
    return [(stone, BRICK), (grave, STONE), (cross, STONE), (iron, IRON), (flame, ICHOR)]


def bone_choir(p):
    out = [(steps(p, 0.88, 2), STONE), (box(p, (0, 0.40, 0.34), (0.80, 0.24, 0.05)), WOOD)]
    back = np.maximum(arch(p, (0, 0.1, -0.36), 0.80, 1.86, 0.06), -arch(p, (0, 0.1, -0.36), 0.66, 1.66, 0.2))
    tracery = np.minimum(rod(p, (0, 0.2, -0.36), (0, 1.62, -0.36), 0.03), ring(p, (0, 1.36, -0.36), 0.20, 0.03))
    out.append((np.minimum(back, tracery), BRICK))
    for i, (x, y, z, tilt) in enumerate(((-0.52, 1.02, 0.0, 0.14), (0, 1.22, -0.08, 0.0), (0.52, 1.02, 0.0, -0.14))):
        robe = melt(drum(p, (x, y - 0.68, z), 0.30, 0.36, 0.17), egg(p, (x, y - 0.36, z), (0.25, 0.13, 0.17)), 0.10)
        s = turn(p, (x, y + 0.02, z + 0.04), 0, tilt)
        bone, holes = skull(s, 1.08, 0.055)
        hood = np.maximum(egg(s, (0, 0.05, -0.06), (0.30, 0.33, 0.27)), -egg(s, (0, -0.02, 0.16), (0.225, 0.29, 0.30)))
        out += [(np.minimum(robe, hood), CLOTH), (bone, BONE), (holes, DARK), (egg(s, (0, -0.215, 0.12), (0.075, 0.05, 0.07)), ICHOR)]
    return out


def weeping_statue(p):
    fold = np.sin(np.arctan2(p[..., 2], p[..., 0]) * 9) * 0.018 * np.clip(1.25 - p[..., 1], 0, 1)
    robe = drum(p, (0, 0.72, 0), 0.40, 0.46, 0.17) + fold
    body = melt(robe, egg(p, (0, 1.20, 0), (0.27, 0.20, 0.18)), 0.12)
    h = turn(p, (0.0, 1.50, 0.07), 0, -0.06)
    head = egg(h, (0, 0, 0.02), (0.13, 0.16, 0.14))
    hood = np.maximum(egg(h, (0, 0.03, -0.03), (0.21, 0.24, 0.21)), -egg(h, (0, -0.05, 0.17), (0.145, 0.20, 0.19)))
    q = np.concatenate([np.abs(p[..., :1]), p[..., 1:]], -1)
    arms = np.minimum(rod(q, (0.24, 1.24, 0.02), (0.33, 1.06, 0.26), 0.085, 0.07), rod(q, (0.33, 1.06, 0.26), (0.075, 1.42, 0.27), 0.075, 0.05))
    hands = rod(q, (0.075, 1.40, 0.27), (0.045, 1.56, 0.25), 0.045, 0.025)
    wing = np.minimum.reduce([rod(q, (0.16 + i * 0.075, 1.30 + 0.34 * np.sin(i * 0.36), -0.18), (0.26 + i * 0.085, 0.62 + i * 0.085, -0.24), 0.062, 0.022) for i in range(8)])
    wing = np.minimum(wing, rod(q, (0.10, 1.24, -0.16), (0.48, 1.62, -0.18), 0.05, 0.075))
    plinth = np.minimum(steps(p, 0.56, 2), box(p, (0, 0.24, 0), (0.36, 0.08, 0.30)))
    tears = np.minimum.reduce([ball(p, (0.05, y, z), r) for y, z, r in ((1.33, 0.33, 0.034), (1.08, 0.34, 0.030), (0.80, 0.37, 0.026))])
    pool = egg(p, (0.04, 0.325, 0.30), (0.17, 0.022, 0.09))
    return [(melt(melt(body, head, 0.03), np.minimum(arms, hood), 0.04), PALE), (np.minimum(hands, wing), PALE),
            (plinth, STONE), (np.minimum(tears, pool), ICHOR)]


def flesh_loom(p):
    q = np.concatenate([np.abs(p[..., :1]), p[..., 1:]], -1)
    frame = np.minimum(rod(q, (0.74, 0, 0.16), (0.68, 1.78, -0.05), 0.075, 0.055), rod(q, (0.74, 0, -0.34), (0.68, 1.45, -0.08), 0.05))
    for y, r in ((1.66, 0.07), (0.30, 0.08), (1.02, 0.03)):
        frame = np.minimum(frame, rod(p, (-0.84, y, 0.02), (0.84, y, 0.02), r))
    sag = 0.04 * np.sin(p[..., 1] * 5)
    u = np.clip(np.round((p[..., 0] - sag) / 0.095), -6, 6) * 0.095
    warp = np.maximum(np.sqrt((p[..., 0] - sag - u) ** 2 + (p[..., 2] - 0.03) ** 2) - 0.014, np.abs(p[..., 1] - 0.98) - 0.68)
    hem = 0.86 + 0.13 * np.sin(p[..., 0] * 7) + 0.07 * np.sin(p[..., 0] * 17)
    hide = np.abs(p[..., 2] - 0.05 - 0.05 * np.sin(p[..., 0] * 9 + p[..., 1] * 6)) - 0.028
    hide = np.maximum(np.maximum(hide, np.abs(p[..., 0]) - 0.60), np.maximum(p[..., 1] - hem, 0.34 - p[..., 1])) * 0.6
    heart = melt(melt(ball(p, (-0.075, 1.26, 0.10), 0.125), ball(p, (0.085, 1.27, 0.10), 0.115), 0.06), rod(p, (0, 1.2, 0.1), (0.02, 1.05, 0.1), 0.10, 0.03), 0.08)
    veins = np.minimum.reduce([rod(p, a, b, 0.024, 0.010) for a, b in (
        ((-0.06, 1.34, 0.1), (-0.50, 1.62, 0.04)), ((0.08, 1.34, 0.1), (0.46, 1.62, 0.04)),
        ((-0.10, 1.18, 0.1), (-0.46, 0.84, 0.06)), ((0.10, 1.18, 0.1), (0.50, 0.88, 0.06)))])
    hooks = np.minimum.reduce([ring(p, (x, 1.56, 0.06), 0.045, 0.013) for x in (-0.5, -0.25, 0.25, 0.5)])
    return [(frame, WOOD), (warp * 0.8, BONE), (hide, FLESH), (veins, FLESH), (heart, ICHOR), (hooks, IRON)]


def ossuary_engine(p):
    base = np.minimum(steps(p, 0.90, 2), np.maximum(box(p, (0.10, 0.56, -0.05), (0.62, 0.40, 0.36), 0.04), -arch(p, (0.12, 0.24, 0.30), 0.21, 0.52, 0.22)))
    stacks = np.minimum(drum(p, (0.48, 1.32, -0.14), 0.12, 0.42, 0.10), drum(p, (0.18, 1.18, -0.20), 0.10, 0.30, 0.085))
    for c, r in (((0.48, 1.72, -0.14), 0.145), ((0.48, 1.34, -0.14), 0.135), ((0.18, 1.46, -0.20), 0.12)):
        stacks = np.minimum(stacks, drum(p, c, r, 0.035))
    w = p - v(-0.50, 0.92, 0.36)
    a, r = np.arctan2(w[..., 1], w[..., 0]), np.sqrt(w[..., 0] ** 2 + w[..., 1] ** 2)
    teeth = 0.045 * np.clip(np.sin(a * 14) * 3, -1, 1)
    wheel = np.maximum(np.maximum(r - 0.46 - teeth, 0.35 - r), np.abs(w[..., 2]) - 0.06) * 0.7
    fold = (a + np.pi / 6) % (np.pi / 3) - np.pi / 6
    s = np.stack([r * np.cos(fold), r * np.sin(fold), w[..., 2]], -1).astype(F)
    spoke = np.minimum(rod(s, (0.10, 0, 0), (0.36, 0, 0), 0.026), np.minimum(ball(s, (0.33, 0.028, 0), 0.036), ball(s, (0.33, -0.028, 0), 0.036)))
    bone, holes = skull(p - v(-0.50, 0.92, 0.42), 0.62, 0.0)
    crest, crest_holes = skull(p - v(0.12, 1.00, 0.30), 0.72, 0.0)
    pipe = np.minimum(ring(p, (0.72, 0.62, 0.18), 0.17, 0.04), rod(p, (0.10, 0.92, 0.33), (-0.46, 0.92, 0.33), 0.04))
    ribs = np.minimum.reduce([ring(p, (0.12, 0.42, 0.34), 0.30 + i * 0.07, 0.022) for i in range(3)])
    ribs = np.maximum(ribs, 0.38 - p[..., 1])
    return [(base, BRICK), (np.minimum(stacks, pipe), IRON), (wheel, IRON), (np.minimum(spoke, ribs), BONE),
            (np.minimum(bone, crest), BONE), (np.minimum(holes, crest_holes), DARK),
            (np.minimum(egg(p, (0.12, 0.40, 0.17), (0.17, 0.17, 0.07)), np.minimum(drum(p, (0.48, 1.755, -0.14), 0.09, 0.02), drum(p, (0.18, 1.495, -0.20), 0.07, 0.02))), ICHOR)]


def drowned_chapel(p):
    p0 = p
    p = turn(p, (0.05, -0.06, 0), 0.0, -0.045)
    hall = box(p, (0.20, 0.46, -0.05), (0.50, 0.46, 0.34))
    roof = (np.maximum(
        (np.abs(p[..., 2] + 0.05) * 0.83 + (p[..., 1] - 1.34) * 0.56), np.maximum(np.abs(p[..., 0] - 0.20) - 0.56, 0.88 - p[..., 1])))
    tower = np.minimum(box(p, (-0.46, 0.72, 0.06), (0.25, 0.74, 0.25)), box(p, (-0.46, 1.14, 0.06), (0.285, 0.03, 0.285)))
    spire = pyramid(p, (-0.46, 1.44, 0.06), 0.30, 0.62)
    q = np.concatenate([np.abs(p[..., :1] + 0.46), p[..., 1:2], np.abs(p[..., 2:] - 0.06)], -1)
    pins = pyramid(q, (0.24, 1.42, 0.24), 0.05, 0.26)
    cross = np.minimum(rod(p, (-0.46, 2.0, 0.06), (-0.46, 2.18, 0.06), 0.016), rod(p, (-0.52, 2.11, 0.06), (-0.40, 2.11, 0.06), 0.016))
    cut, glow = 9.0, 9.0
    for x, y, half, h, z in ((-0.46, 0.94, 0.09, 0.40, 0.31), (-0.46, 0.18, 0.12, 0.52, 0.31), (0.02, 0.24, 0.075, 0.46, 0.29), (0.26, 0.24, 0.075, 0.46, 0.29), (0.50, 0.24, 0.075, 0.46, 0.29)):
        cut = np.minimum(cut, arch(p, (x, y, z), half, h, 0.07))
        glow = np.minimum(glow, np.maximum(arch(p, (x, y, z), half, h, 0.055), p[..., 2] - z + 0.035))
    butt = np.minimum.reduce([box(p, (x, 0.40, 0.33), (0.035, 0.40, 0.06)) for x in (-0.10, 0.14, 0.38, 0.62)])
    wave = 0.015 * np.sin(p0[..., 0] * 11 + p0[..., 2] * 7)
    water = egg(p0, (0, 0.05, 0.05), (0.98, 0.075, 0.62)) + wave
    return [(np.maximum(np.minimum(hall, tower), -cut), BRICK), (butt, BRICK), (np.minimum(np.minimum(spire, pins), roof), SLATE), (cross, IRON), (glow, ICHOR), (water, DARK)]


def pale_shepherd(p):
    fold = np.sin(np.arctan2(p[..., 2], p[..., 0] + 0.05) * 11) * 0.02 * np.clip(1.3 - p[..., 1], 0, 1)
    robe = drum(p, (-0.05, 0.72, 0), 0.34, 0.72, 0.13) + fold
    robe = melt(robe, egg(p, (-0.05, 1.40, 0), (0.24, 0.15, 0.16)), 0.12)
    h = turn(p, (-0.02, 1.70, 0.05), 0, -0.10)
    hood = np.maximum(melt(egg(h, (0, 0, 0), (0.19, 0.23, 0.20)), rod(h, (0, 0.14, -0.06), (-0.10, 0.30, -0.14), 0.09, 0.02), 0.06), -egg(h, (0.01, -0.03, 0.18), (0.125, 0.17, 0.15)))
    void = egg(h, (0.01, -0.03, 0.05), (0.13, 0.17, 0.12))
    eyes = np.minimum(ball(h, (-0.045, 0.0, 0.165), 0.026), ball(h, (0.065, 0.0, 0.165), 0.026))
    arm = np.minimum(rod(p, (0.14, 1.38, 0.05), (0.36, 1.10, 0.24), 0.09, 0.075), rod(p, (0.36, 1.10, 0.24), (0.50, 1.26, 0.30), 0.06, 0.035))
    sleeve = rod(p, (-0.24, 1.36, 0.05), (-0.28, 0.98, 0.20), 0.09, 0.10)
    hand = np.minimum.reduce([rod(p, (-0.28, 0.92, 0.22), (-0.34 + i * 0.05, 0.70, 0.27), 0.022, 0.010) for i in range(4)] + [ball(p, (0.52, 1.26, 0.30), 0.05)])
    crook = np.minimum(rod(p, (0.52, 0.0, 0.30), (0.52, 1.80, 0.30), 0.026), np.maximum(ring(p, (0.38, 1.80, 0.30), 0.14, 0.026), 1.80 - p[..., 1]))
    crook = np.minimum(crook, rod(p, (0.24, 1.80, 0.30), (0.27, 1.68, 0.30), 0.026, 0.016))
    lamp = ball(p, (0.27, 1.585, 0.30), 0.055)
    out = [(np.minimum(np.minimum(robe, hood), np.minimum(arm, sleeve)), PALE), (void, DARK), (hand, BONE), (crook, WOOD), (np.minimum(eyes, lamp), ICHOR)]
    for x, z, s, yaw in ((-0.66, 0.22, 1.0, 0.5), (0.74, 0.05, 0.85, -0.6)):
        g = turn(p, (x, 0, z), yaw) / s
        fleece = egg(g, (0, 0.25, 0), (0.24, 0.17, 0.16)) + 0.018 * np.sin(g[..., 0] * 34) * np.sin(g[..., 1] * 34) * np.sin(g[..., 2] * 34)
        legs = np.minimum.reduce([rod(g, (a, 0, b), (a, 0.2, b), 0.024) for a in (-0.13, 0.13) for b in (-0.07, 0.07)])
        bone, holes = skull(turn(g, (0.25, 0.33, 0.08), -0.5), 0.52)
        out += [(fleece * s * 0.8, CLOTH), (np.minimum(legs, bone) * s, BONE), (holes * s, DARK)]
    return out


def hollow_mouth(p):
    q = p - v(0, 0.92, 0)
    r = np.sqrt((q[..., 0] / 1.0) ** 2 + (q[..., 1] / 1.04) ** 2)
    a = np.arctan2(q[..., 1], q[..., 0])
    lump = 0.035 * np.sin(a * 7 + 1) + 0.02 * np.sin(a * 17)
    lip = np.sqrt((r - 0.72 - lump) ** 2 + (q[..., 2] * 0.75) ** 2) - 0.19
    gum = np.sqrt((r - 0.60) ** 2 + (q[..., 2] - 0.10) ** 2) - 0.075
    n = 15
    fold = (a % (2 * np.pi / n)) - np.pi / n
    which = np.floor(a / (2 * np.pi / n))
    long = 0.24 + 0.09 * np.sin(which * 2.4)
    s = np.stack([r * np.cos(fold), r * np.sin(fold), q[..., 2]], -1).astype(F)
    along = np.clip((0.62 - s[..., 0]) / long, 0, 1)
    tooth = np.sqrt((s[..., 0] - (0.62 - along * long)) ** 2 + s[..., 1] ** 2 + (s[..., 2] - 0.12 - along * 0.10) ** 2) - 0.062 * (1 - along) - 0.004
    throat = np.maximum(r - 0.60, np.abs(q[..., 2] + 0.16) - 0.03)
    k = np.sqrt((q[..., 0]) ** 2 + (q[..., 1]) ** 2)
    core = np.sqrt(np.maximum(k - 0.17, 0) ** 2 + (q[..., 2] + 0.06) ** 2) - 0.05
    roots = np.minimum.reduce([rod(p, x, y, 0.13, 0.03) for x, y in (
        ((-0.55, 0.32, 0.05), (-0.98, 0.0, 0.25)), ((0.55, 0.32, 0.05), (0.98, 0.0, 0.22)),
        ((-0.25, 0.14, 0.10), (-0.40, 0.0, 0.52)), ((0.28, 0.14, 0.10), (0.46, 0.0, 0.50)))])
    spikes = np.minimum.reduce([rod(p, (np.cos(t) * 0.80, 0.92 + np.sin(t) * 0.84, -0.06), (np.cos(t) * 1.02, 0.92 + np.sin(t) * 1.12, -0.12), 0.075, 0.008) for t in (0.5, 1.05, 1.57, 2.1, 2.65)])
    return [(melt(lip * 0.8, roots, 0.10), STONE), (spikes, STONE), (gum * 0.9, FLESH), (tooth * 0.6, BONE), (throat, DARK), (core, ICHOR)]



def ichor_well(p):
    """What the keeper draws from by hand: a font too full to hold what is in it."""
    p = (p - v(0, -0.02, 0)) / 0.90
    r = np.sqrt(p[..., 0] ** 2 + p[..., 2] ** 2)
    a = np.arctan2(p[..., 0], p[..., 2])
    n = 8
    rim = lambda t: 0.895 / np.cos((t + np.pi / n) % (2 * np.pi / n) - np.pi / n)
    out = lambda t, d, y: (np.sin(t) * d, y, np.cos(t) * d)
    fold = (a + np.pi / n) % (2 * np.pi / n) - np.pi / n
    face = r * np.cos(fold)
    slab = lambda y, h, w, e=0.012: np.maximum(face - w, np.abs(p[..., 1] - y) - h) - e
    foot = np.minimum(slab(0.06, 0.06, 0.92), slab(0.17, 0.05, 0.78))
    body = slab(0.46, 0.26, 0.60)
    panel = np.maximum(np.maximum(np.abs(fold * r) - 0.150, np.abs(p[..., 1] - 0.46) - 0.17), 0.570 - face)
    body = np.maximum(body, -panel)
    bowl = np.maximum(face - (0.60 + 0.20 * np.clip((p[..., 1] - 0.72) / 0.16, 0, 1)), np.abs(p[..., 1] - 0.80) - 0.08) * 0.8
    lip = slab(0.93, 0.055, 0.86, 0.02)
    hollow = np.maximum(r - 0.68, 0.90 - p[..., 1])
    stone = np.maximum(np.minimum.reduce([foot, body, bowl, lip]), -hollow)
    pool = np.maximum(r - 0.69, np.abs(p[..., 1] - 0.90) - 0.055 - 0.012 * np.sin(r * 26)) * 0.8
    spill = np.minimum.reduce([rod(p, out(t, 0.62, 0.985), out(t, rim(t), 0.995), w * 1.5, w) for t, w, _ in SPILLS] +
                              [rod(p, out(t, rim(t), 0.99), out(t, rim(t), y), w, w * 1.25) for t, w, y in SPILLS])
    # The mark cut into each panel, lit from inside.
    mark = np.minimum(np.abs(np.sqrt((fold * r) ** 2 + (p[..., 1] - 0.49) ** 2) - 0.075) - 0.013,
                      np.maximum(np.abs(fold * r) - 0.012, np.abs(p[..., 1] - 0.44) - 0.13))
    mark = np.maximum(mark, np.abs(face - 0.572) - 0.010) * 0.8
    posts, skulls, holes = [], [], []
    for s in (-1, 1):
        posts += [rod(p, (s * 0.80, 0.95, -0.30), (s * 0.80, 1.55, -0.30), 0.045), rod(p, (s * 0.80, 1.55, -0.30), (s * 0.42, 1.92, -0.30), 0.045), ball(p, (s * 0.80, 1.55, -0.30), 0.065)]
        bone, hole = skull(turn(p, (s * 0.62, 1.10, 0.38), s * 0.25) , 0.52)
        skulls.append(bone); holes.append(hole)
    iron = np.minimum.reduce(posts + [rod(p, (-0.42, 1.92, -0.30), (0.42, 1.92, -0.30), 0.045), ring(p, (0, 1.80, -0.30), 0.07, 0.018), pyramid(p, (0, 1.94, -0.30), 0.07, 0.20)])
    iron = np.minimum.reduce([iron] + [ring(p, (0, 1.70 - i * 0.085, -0.30), 0.036, 0.012, 2 if i % 2 else 0) for i in range(3)])
    cup = np.maximum(np.abs(egg(p, (0, 1.36, -0.30), (0.15, 0.13, 0.15))) - 0.014, p[..., 1] - 1.42)
    iron = np.minimum(iron, np.minimum(cup, ring(p, (0, 1.46, -0.30), 0.10, 0.012)))
    flame = melt(ball(p, (0, 1.38, -0.30), 0.085), rod(p, (0, 1.40, -0.30), (0.02, 1.60, -0.30), 0.05, 0.008), 0.05)
    parts = [(stone * 0.9, STONE), (iron, IRON), (np.minimum.reduce(skulls), BONE), (np.minimum.reduce(holes), DARK), (np.minimum(np.minimum(pool, spill), np.minimum(mark, flame)), ICHOR)]
    return [(d * 0.90, m) for d, m in parts]


# Where the well runs over: angle round it, thickness, how far down.
SPILLS = ((0.42, 0.034, 0.30), (0.10, 0.022, 0.62), (-0.55, 0.028, 0.44), (0.62, 0.018, 0.70), (-0.95, 0.020, 0.66))


RITES = {f.__name__: f for f in (ichor_well, grave_lantern, bone_choir, weeping_statue, flesh_loom, ossuary_engine, drowned_chapel, pale_shepherd, hollow_mouth)}
LIGHTS = {
    "grave_lantern": [(0, 1.12, 0.12)], "bone_choir": [(-0.52, 0.80, 0.34), (0, 0.98, 0.28), (0.52, 0.80, 0.34)],
    "weeping_statue": [(0.05, 1.20, 0.55), (0.04, 0.45, 0.42)], "flesh_loom": [(0, 1.24, 0.36)],
    "ossuary_engine": [(0.12, 0.40, 0.42), (0.48, 1.90, -0.1)], "drowned_chapel": [(-0.46, 1.1, 0.55), (0.26, 0.45, 0.60), (-0.46, 0.4, 0.55)],
    "ichor_well": [(0, 1.12, 0.10), (0.35, 0.45, 0.95), (0, 1.40, -0.12)],
    "pale_shepherd": [(0.02, 1.68, 0.30), (0.27, 1.585, 0.42)], "hollow_mouth": [(0, 0.92, 0.10)]}


def noise(p, seed):
    i = np.floor(p).astype(np.int64)
    f = p - i
    f = f * f * (3 - 2 * f)
    total = 0
    for c in np.ndindex(2, 2, 2):
        h = (i[..., 0] + c[0]) * 374761393 + (i[..., 1] + c[1]) * 668265263 + (i[..., 2] + c[2]) * 2147483647 + seed * 144665
        h = ((h ^ (h >> 13)) * 1274126177) & 0xFFFFFF
        w = np.prod([f[..., k] if c[k] else 1 - f[..., k] for k in range(3)], 0)
        total = total + w * h / 0xFFFFFF
    return total.astype(F)


def render(name):
    model = RITES[name]
    size = BIG.get(name, SIZE)
    n = size * SUPER
    field = lambda q: np.minimum.reduce([d for d, _ in model(q)])
    pitch, yaw = (0.36, 0.0) if name in BIG else (0.16, 0.30)
    fwd = v(-np.sin(yaw) * np.cos(pitch), -np.sin(pitch), -np.cos(yaw) * np.cos(pitch))
    right = np.cross(fwd, v(0, 1, 0)); right /= np.linalg.norm(right)
    up = np.cross(right, fwd)
    # 2.36 units across, with the feet close to the bottom edge.
    ys, xs = np.mgrid[0:n, 0:n].astype(F)
    sx, sy = (xs + 0.5) / n * 2.36 - 1.18, 1.18 - (ys + 0.5) / n * 2.36
    origin = v(0, 1.02, 0) + sx[..., None] * right + sy[..., None] * up - fwd * 3
    origin = origin.reshape(-1, 3).astype(F)
    t = np.full(len(origin), 1.2, F)
    live, hit = np.arange(len(origin)), np.zeros(len(origin), bool)
    for _ in range(110):
        d = field(origin[live] + fwd * t[live, None])
        t[live] += d * 0.85
        hit[live[d < 0.0015]] = True
        live = live[(d >= 0.0015) & (t[live] < 5)]
        if not len(live):
            break
    at = np.flatnonzero(hit)
    p = origin[at] + fwd * t[at, None]
    parts = model(p)
    which = np.argmin([d for d, _ in parts], 0)
    mat = np.array([m for _, m in parts])[which]
    e = 0.004
    normal = np.stack([field(p + v(*o)) - field(p - v(*o)) for o in ((e, 0, 0), (0, e, 0), (0, 0, e))], -1)
    rough = np.where(mat == ICHOR, 0, 0.30)[:, None]
    normal += rough * e * 3 * (np.stack([noise(p * 42 + k * 9, k) for k in range(3)], -1) - 0.5)
    normal /= np.maximum(length(normal)[:, None], 1e-6)
    ao = np.clip(1 - sum((s - field(p + normal * s)) * w for s, w in ((0.04, 3.2), (0.10, 1.8), (0.22, 1.0), (0.4, 0.5))), 0.08, 1)

    def shade(direction, reach, start=0.03):
        lit, s = np.ones(len(p), F), start
        while s < reach:
            d = field(p + normal * 0.012 + direction * s)
            lit = np.minimum(lit, np.clip(d * 9 / s, 0, 1))
            s += max(0.03, s * 0.28)
        return lit

    moon = v(-0.62, 0.72, 0.42); moon /= np.linalg.norm(moon)
    grain = noise(p * 5, 11) * 0.30 + noise(p * 23, 12) * 0.34 + noise(p * 70, 13) * 0.36
    grain = np.where(mat == WOOD, noise(p * v(34, 5, 34), 14), grain)
    # Courses of stone and rows of slate, cut into whichever face is being looked at.
    across = np.where(np.abs(normal[:, 0]) > np.abs(normal[:, 2]), p[:, 2], p[:, 0])
    tall, wide = np.where(mat == SLATE, 0.062, 0.115), np.where(mat == SLATE, 0.085, 0.235)
    row = np.floor(p[:, 1] / tall)
    u, w = (across / wide + row * 0.5) % 1, (p[:, 1] / tall) % 1
    course = np.isin(mat, (BRICK, SLATE)) & (np.abs(normal[:, 1]) < 0.75)
    joint = np.clip(np.minimum(np.minimum(u, 1 - u) * wide, np.where(mat == SLATE, w, np.minimum(w, 1 - w)) * tall) / 0.009, 0, 1)
    block = noise(np.stack([np.floor(across / wide + row * 0.5), row, row * 0], -1) + 0.5, 15)
    grain = np.where(course, (grain * 0.6 + block * 0.55) * (0.35 + 0.65 * joint), grain)
    albedo = ALBEDO[mat] * (0.30 + grain * 1.15)[:, None]
    damp = np.clip(1.1 - p[:, 1] * 1.3 + grain * 0.5, 0, 1)[:, None] * np.isin(mat, (STONE, PALE, WOOD, BRICK, CLOTH, FLESH))[:, None]
    albedo = albedo * (1 - damp * 0.70) + v(0.030, 0.050, 0.055) * damp * 0.70
    key = np.clip(normal @ moon, 0, 1) * shade(moon, 1.6)
    half = moon - fwd; half /= np.linalg.norm(half)
    spec = np.clip(normal @ half, 0, 1) ** 28 * GLOSS[mat] * key
    rim = np.clip(1 + normal @ fwd, 0, 1) ** 3 * np.clip(normal @ v(0.8, 0.35, -0.3), 0, 1)
    col = albedo * (key[:, None] * v(1.35, 1.60, 2.05) + (ao * (0.45 + 0.35 * normal[:, 1]))[:, None] * v(0.20, 0.26, 0.42))
    col += spec[:, None] * v(0.75, 0.9, 1.1) + (rim * ao)[:, None] * v(0.20, 0.28, 0.42)
    for c in LIGHTS[name]:
        to = v(*c) - p
        dist = length(to)
        lamp = np.clip((normal * to).sum(-1) / np.maximum(dist, 1e-3) * 0.8 + 0.2, 0, 1) / (0.05 + dist * dist * 7) * ao
        col += (albedo * 0.8 + 0.03) * lamp[:, None] * v(0.10, 1.0, 0.52) * (1.0 if len(LIGHTS[name]) == 1 else 0.7)
    glow = mat == ICHOR
    face = np.clip(-(normal @ fwd), 0, 1)[:, None]
    col[glow] = (v(0.10, 0.62, 0.36) * (1 - face) + v(0.62, 1.0, 0.80) * face)[glow]
    col[~glow] = 1 - np.exp(-col[~glow] * 1.25)
    out = np.zeros((n * n, 4), F)
    out[at, :3], out[at, 3] = np.clip(col, 0, 1) ** (1 / 1.55), 1
    # The ground swallows the feet instead of cutting them off.
    out = out.reshape(n, n, 4)
    out = np.concatenate([out[..., :3] * out[..., 3:], out[..., 3:]], -1)
    out = out.reshape(size, SUPER, size, SUPER, 4).mean((1, 3))
    alpha = np.maximum(out[..., 3:], 1e-4)
    out[..., :3] = np.where(out[..., 3:] > 0, out[..., :3] / alpha, 0)
    Image.fromarray((np.clip(out, 0, 1) * 255 + 0.5).astype(np.uint8), "RGBA").save(OUT / f"{name}.png", optimize=True)
    return name


if __name__ == "__main__":
    wanted = sys.argv[1:] or list(RITES)
    with Pool(min(4, len(wanted))) as pool:
        for done in pool.imap_unordered(render, wanted):
            print("rendered", done, flush=True)
