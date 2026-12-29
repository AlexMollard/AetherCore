"""Builds the street corner: every mesh and texture of the demo's city, from code.

    python projects/AnimeNPR/tools/city/build_corner.py

Writes projects/AnimeNPR/assets/models/City/Corner.glb. Metres, +Y up. The main street runs along
Z (carriageway 9 m), a side street crosses it at z = 0 (6 m), pavements are 3 m wide.
"""
import io
import json
import struct
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).parent))
import textures as tex  # noqa: E402

OUT = Path(__file__).resolve().parents[2] / "assets/models/City/Corner.glb"
ROAD, SIDE, WALK, CURB = 4.5, 3.0, 3.0, 0.14
rng = np.random.default_rng(2024)
X, Y, Z = np.eye(3)


def srgb(*c):
    c = np.array(c, float) / 255
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


WHITE = srgb(255, 255, 255)
# Glow ignores vertex colour, so each lamp samples one swatch of this strip.
LAMPS = [(255, 255, 255), (255, 214, 150), (255, 34, 16), (20, 255, 150), (255, 130, 10)]


class Batch:
    """Triangles for one material inside one chunk."""

    def __init__(self):
        self.p, self.n, self.t, self.uv, self.c, self.i, self.count = [], [], [], [], [], [], 0

    def add(self, p, n, uv, colour, idx, tangent):
        p = np.asarray(p, float)
        k = len(p)
        self.p.append(p)
        self.n.append(np.broadcast_to(n, (k, 3)))
        self.t.append(np.broadcast_to(np.append(tangent, 1.0), (k, 4)) if np.ndim(tangent) == 1 else tangent)
        self.uv.append(np.asarray(uv, float))
        self.c.append(np.broadcast_to(colour, (k, 3)))
        self.i.append(np.asarray(idx) + self.count)
        self.count += k


class City:
    def __init__(self):
        self.chunks = {}
        self.chunk = "Street"
        self.m = np.eye(4)
        self.stack = []

    # Local frames, so a prop is written once and placed anywhere.
    def push(self, at=(0, 0, 0), yaw=0.0, scale=1.0):
        a = np.radians(yaw)
        r = np.array([[np.cos(a), 0, np.sin(a)], [0, 1, 0], [-np.sin(a), 0, np.cos(a)]]) * scale
        t = np.eye(4)
        t[:3, :3], t[:3, 3] = r, at
        self.stack.append(self.m)
        self.m = self.m @ t
        return self

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.m = self.stack.pop()

    def emit(self, mat, p, n, uv, idx, colour=WHITE, tangent=X):
        b = self.chunks.setdefault((self.chunk, mat), Batch())
        r = self.m[:3, :3]
        unit = r / np.linalg.norm(r[:, 0])
        n = np.asarray(n) @ unit.T
        if mat == "lamp":
            hue = np.asarray(colour) / np.max(colour)
            swatch = np.argmin([np.linalg.norm(srgb(*c) - hue) for c in LAMPS])
            uv = np.full((len(p), 2), ((swatch + 0.5) / len(LAMPS), 0.5))
        tangent = np.asarray(tangent, float)
        if tangent.ndim == 2:
            tangent = np.concatenate([tangent[:, :3] @ unit.T, tangent[:, 3:]], 1)
        else:
            tangent = unit @ tangent
        # The engine reads a near-black vertex colour as "none given" and draws white.
        b.add(np.asarray(p) @ r.T + self.m[:3, 3], n, uv, np.clip(colour, 0.032, 1.0), idx, tangent)

    def quad(self, mat, o, u, v, colour=WHITE, uv=None, tile=None):
        """A quad from corner o along u and v, facing u x v. uv is (u0, v0, u1, v1), top-left origin."""
        o, u, v = (np.asarray(a, float) for a in (o, u, v))
        lu, lv = np.linalg.norm(u), np.linalg.norm(v)
        n = np.cross(u, v)
        n /= np.linalg.norm(n)
        if uv is None:
            s = tile or TILE.get(mat, 1.0)
            wo = self.m[:3, :3] @ o + self.m[:3, 3]
            a, b = wo @ (self.m[:3, :3] @ u / lu) / s, wo @ (self.m[:3, :3] @ v / lv) / s
            uvs = [(a, -b), (a + lu / s, -b), (a + lu / s, -b - lv / s), (a, -b - lv / s)]
        else:
            uvs = [(uv[0], uv[3]), (uv[2], uv[3]), (uv[2], uv[1]), (uv[0], uv[1])]
        self.emit(mat, [o, o + u, o + u + v, o + v], n, uvs, [0, 1, 2, 0, 2, 3], colour, u / lu)

    def box(self, mat, lo, hi, colour=WHITE, bevel=0.0, skip=""):
        """Axis-aligned box; `skip` names faces to leave out (x X y Y z Z = min/max sides)."""
        lo, hi = np.asarray(lo, float), np.asarray(hi, float)
        b = min(bevel, (hi - lo).min() * 0.45)
        for axis in range(3):
            u, v = (axis + 1) % 3, (axis + 2) % 3
            for s in (0, 1):
                if "xyzXYZ"[axis + 3 * s] in skip:
                    continue
                o, du, dv = lo.copy(), np.zeros(3), np.zeros(3)
                o[axis] = (lo, hi)[s][axis]
                o[u] += b
                o[v] += b
                du[u], dv[v] = hi[u] - lo[u] - 2 * b, hi[v] - lo[v] - 2 * b
                self.quad(mat, o, du, dv, colour) if s else self.quad(mat, o, dv, du, colour)
        if b > 0:
            for axis in range(3):
                u, v = (axis + 1) % 3, (axis + 2) % 3
                for su in (0, 1):
                    for sv in (0, 1):
                        a, c, d = np.zeros(3), np.zeros(3), np.zeros(3)
                        a[axis], c[axis] = lo[axis] + b, lo[axis] + b
                        a[u], a[v] = ((hi[u], lo[u])[1 - su], (hi[v] - b, lo[v] + b)[1 - sv])
                        c[u], c[v] = ((hi[u] - b, lo[u] + b)[1 - su], (hi[v], lo[v])[1 - sv])
                        d[axis] = hi[axis] - lo[axis] - 2 * b
                        if su == sv:
                            self.quad(mat, a, c - a, d, colour)
                        else:
                            self.quad(mat, a, d, c - a, colour)
            # The eight corners the bevels leave open.
            for sign in np.stack(np.meshgrid(*[(-1, 1)] * 3), -1).reshape(-1, 3):
                corner = np.where(sign > 0, hi, lo)
                tri = corner - sign * b * (1 - np.eye(3))
                self.emit(mat, tri, sign / 3 ** 0.5, np.zeros((3, 2)), [0, 1, 2] if sign.prod() > 0 else [0, 2, 1], colour, X)

    def tube(self, mat, path, radius, colour=WHITE, sides=10, caps=True):
        """A round tube along a polyline; radius may vary per point."""
        path = np.asarray(path, float)
        radius = np.broadcast_to(radius, len(path)).astype(float)
        d = np.gradient(path, axis=0)
        d /= np.linalg.norm(d, axis=1, keepdims=True)
        side = np.cross(d, [0, 1, 0] if abs(d[0][1]) < 0.9 else [1, 0, 0])
        side /= np.maximum(np.linalg.norm(side, axis=1, keepdims=True), 1e-9)
        up = np.cross(side, d)
        a = np.linspace(0, 2 * np.pi, sides + 1)
        ring = np.cos(a)[None, :, None] * side[:, None] + np.sin(a)[None, :, None] * up[:, None]
        p = path[:, None] + ring * radius[:, None, None]
        along = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(path, axis=0), axis=1))])
        uv = np.stack(np.broadcast_arrays(a[None] / (2 * np.pi), along[:, None]), -1)
        idx = []
        w = sides + 1
        for r in range(len(path) - 1):
            for s in range(sides):
                q = r * w + s
                idx += [q, q + w, q + 1, q + 1, q + w, q + w + 1]
        tangent = np.concatenate([np.broadcast_to(d[:, None], p.shape), np.ones((*p.shape[:2], 1))], -1)
        self.emit(mat, p.reshape(-1, 3), ring.reshape(-1, 3), uv.reshape(-1, 2), idx, colour, tangent.reshape(-1, 4))
        if caps:
            for end, sign in ((0, -1), (len(path) - 1, 1)):
                c = np.concatenate([[path[end]], p[end, :-1]])
                tri = [(0, 1 + s, 1 + (s + 1) % sides) for s in range(sides)]
                tri = np.array(tri if sign < 0 else [t[::-1] for t in tri]).ravel()
                self.emit(mat, c, d[end] * sign, np.zeros((len(c), 2)), tri, colour, side[end])

    def ball(self, mat, centre, radius, colour=WHITE, rings=10, segments=16, squash=(1, 1, 1)):
        th, ph = np.meshgrid(np.linspace(0, np.pi, rings + 1), np.linspace(0, 2 * np.pi, segments + 1), indexing="ij")
        n = np.stack([np.sin(th) * np.cos(ph), np.cos(th), np.sin(th) * np.sin(ph)], -1).reshape(-1, 3)
        w = segments + 1
        idx = []
        for r in range(rings):
            for s in range(segments):
                q = r * w + s
                idx += [q, q + 1, q + w, q + 1, q + w + 1, q + w]
        m = n / np.asarray(squash)
        self.emit(mat, np.asarray(centre) + n * radius * np.asarray(squash), m / np.linalg.norm(m, axis=1, keepdims=True), np.stack([ph, th], -1).reshape(-1, 2) / np.pi, idx, colour)


TILE = {"asphalt": 4.0, "pavers": 2.0, "tactile": 0.3, "concrete": 3.0, "tiles": 1.2, "wood": 1.2, "roadpaint": 3.0}
city = City()
SOLID_POSTS, SOLID_VANS, SOLID_MACHINES = [], [], []
_, SIGN = tex.signs()
SIGN = [(x, y, x + w, y + h) for x, y, w, h in SIGN]
VENDING, POSTERS = SIGN[14], SIGN[15:17]


def window_uv(lit):
    c, r = rng.integers(4), 3 if lit else rng.integers(3)
    e = 0.004
    return (c / 4 + e, r / 4 + e, (c + 1) / 4 - e, (r + 1) / 4 - e)


def shelf_uv(kind):
    return ((kind % 2) / 2 + 0.002, (kind // 2) / 2 + 0.002, (kind % 2) / 2 + 0.498, (kind // 2) / 2 + 0.498)


# ---------------------------------------------------------------- buildings (facades face local +Z)

def window(x, y, w, h, wall, tint, frame, lit=False, depth=0.16, mullions=1, sill=True, z=0.0):
    """Fills the hole [x, x+w] x [y, y+h] in a wall at z with a recessed framed window."""
    c = city
    c.quad(wall, (x, y, z), (0, 0, -depth), (0, h, 0), tint)
    c.quad(wall, (x + w, y, z - depth), (0, 0, depth), (0, h, 0), tint)
    c.quad(wall, (x, y + h, z), (0, 0, -depth), (w, 0, 0), tint)
    c.quad(wall, (x, y, z - depth), (0, 0, depth), (w, 0, 0), tint)
    f, g = 0.055, z - depth
    c.box("paint", (x, y, g), (x + w, y + f, g + 0.06), frame, 0.008)
    c.box("paint", (x, y + h - f, g), (x + w, y + h, g + 0.06), frame, 0.008)
    for k in range(mullions + 2):
        mx = x + (w - f) * k / (mullions + 1)
        c.box("paint", (mx, y + f, g), (mx + f, y + h - f, g + 0.06), frame, 0.008)
    c.quad("glass", (x + f, y + f, g + 0.02), (w - 2 * f, 0, 0), (0, h - 2 * f, 0), WHITE, window_uv(lit))
    if sill:
        c.box("concrete", (x - 0.06, y - 0.07, z - 0.02), (x + w + 0.06, y - 0.004, z + 0.09), srgb(214, 210, 204), 0.012)


def wall_bay(x, y, w, h, hole, wall, tint, z=0.0):
    """Wall panel with a rectangular hole (hx, hy, hw, hh) in it."""
    hx, hy, hw, hh = hole
    c = city
    c.quad(wall, (x, y, z), (w, 0, 0), (0, hy - y, 0), tint)
    c.quad(wall, (x, hy + hh, z), (w, 0, 0), (0, y + h - hy - hh, 0), tint)
    c.quad(wall, (x, hy, z), (hx - x, 0, 0), (0, hh, 0), tint)
    c.quad(wall, (hx + hw, hy, z), (x + w - hx - hw, 0, 0), (0, hh, 0), tint)


def ac_unit(x, y, z, drain=0.5):
    c = city
    grey = srgb(226, 226, 220)
    c.box("paint", (x, y, z), (x + 0.78, y + 0.56, z + 0.3), grey, 0.025)
    c.tube("paint", [(x + 0.3, y + 0.28, z + 0.29), (x + 0.3, y + 0.28, z + 0.312)], 0.23, srgb(60, 62, 66), 20)
    for k in range(3):
        c.tube("metal", [(x + 0.3, y + 0.28, z + 0.314), (x + 0.3, y + 0.28, z + 0.318 + 0.003 * k)], 0.21 - 0.06 * k, srgb(*[(150,) * 3, (90,) * 3][k % 2]), 20)
    c.tube("paint", [(x + 0.74, y + 0.1, z + 0.12), (x + 0.86, y + 0.1, z + 0.1), (x + 0.86, y - drain, z + 0.06)], 0.02, grey, 6)


def balcony(x, y, w, style, trim):
    c = city
    c.box("concrete", (x, y - 0.14, 0), (x + w, y, 1.05), srgb(224, 220, 212), 0.015)
    if style == "solid":
        c.box("concrete", (x + 0.02, y, 0.95), (x + w - 0.02, y + 0.95, 1.03), trim, 0.012)
        c.box("metal", (x, y + 0.98, 0.94), (x + w, y + 1.04, 1.04), srgb(190, 192, 196), 0.015)
    else:
        for k in range(int(w / 0.11)):
            c.box("paint", (x + 0.05 + k * 0.11, y, 0.98), (x + 0.075 + k * 0.11, y + 1.0, 1.005), trim)
        c.box("paint", (x, y + 1.0, 0.96), (x + w, y + 1.05, 1.03), trim, 0.012)
        c.box("paint", (x, y + 0.06, 0.97), (x + w, y + 0.1, 1.015), trim, 0.008)
    if rng.random() < 0.55:
        ac_unit(x + 0.15, y, 0.12, drain=0)
    if rng.random() < 0.3:
        hues = [(240, 240, 236), (120, 170, 210), (240, 170, 150), (250, 214, 120)]
        c.tube("metal", [(x + 0.2, y + 1.75, 0.75), (x + w - 0.2, y + 1.75, 0.75)], 0.012, srgb(190, 190, 190), 6)
        for k in range(rng.integers(2, 5)):
            px = x + 0.4 + k * 0.52
            if px + 0.42 < x + w:
                hue = srgb(*hues[rng.integers(4)])
                drop = rng.uniform(0.5, 0.75)
                c.quad("fabric", (px, y + 1.75 - drop, 0.76), (0.42, 0, 0), (0, drop, 0), hue)
                c.quad("fabric", (px + 0.42, y + 1.75 - drop, 0.74), (-0.42, 0, 0), (0, drop, 0), hue)


def shopfront(x, w, h, kind, sign, frame, base):
    """A glazed shop with a real room behind it, lit from inside."""
    c = city
    depth, sill, y1 = 2.6, 0.45 if kind != 3 else 0.7, h - 0.75
    room = srgb(*[(250, 248, 240), (214, 176, 130), (236, 244, 230), (190, 130, 88), (236, 206, 170), (200, 196, 210)][kind])
    c.quad("shopglow", (x + 0.15, 0.1, -depth), (w - 0.3, 0, 0), (0, y1, 0), WHITE, shelf_uv(min(kind, 3)))
    c.quad("wood", (x + 0.15, 0.1, -0.15), (w - 0.3, 0, 0), (0, 0, -depth + 0.15), srgb(214, 190, 160))
    c.quad("shoplight", (x + 0.15, y1 + 0.1, -depth), (w - 0.3, 0, 0), (0, 0, depth - 0.1), room * 0.45)
    c.quad("shoplight", (x + 0.15, 0.1, -0.1), (0, 0, -depth + 0.1), (0, y1, 0), room * 0.4)
    c.quad("shoplight", (x + w - 0.15, 0.1, -depth), (0, 0, depth - 0.1), (0, y1, 0), room * 0.4)
    for jx in (x, x + w - 0.15):     # beside the room, or the street shows through
        c.quad("shoplight", (jx, 0.1, -0.12), (0.15, 0, 0), (0, y1, 0), room * 0.4)
    for k in range(int(w / 1.1)):
        lx = x + 0.55 + k * 1.1
        c.box("lamp", (lx, y1 + 0.02, -1.6), (lx + 0.5, y1 + 0.08, -0.7), srgb(255, 236, 206))
        if kind == 3:
            c.tube("paint", [(lx + 0.25, y1, -0.6), (lx + 0.25, y1 - 0.55, -0.6)], 0.01, srgb(40, 36, 34), 6)
            c.ball("lamp", (lx + 0.25, y1 - 0.65, -0.6), 0.11, srgb(255, 214, 150))
    # Goods on low islands, so there is parallax behind the glass.
    for k in range(int((w - 1) / 1.5)):
        gx = x + 0.6 + k * 1.5
        c.box("wood", (gx, 0.1, -1.5), (gx + 1.0, 0.8, -0.9), srgb(230, 200, 160), 0.02)
        for j in range(5):
            hue = srgb(*[(232, 72, 60), (250, 190, 60), (70, 160, 220), (90, 190, 120), (250, 250, 244), (236, 120, 170)][rng.integers(6)])
            gh = rng.uniform(0.1, 0.32)
            c.box("paint", (gx + 0.06 + j * 0.19, 0.8, -1.35), (gx + 0.2 + j * 0.19, 0.8 + gh, -1.1), hue, 0.015)
    # Base, frame, glass and door.
    door = x + w - 1.35
    c.box(base, (x, 0.1, -0.2), (door, sill, 0.02), WHITE, 0.015)
    c.box("concrete", (x, 0, -0.2), (x + w, 0.1, 0.12), srgb(196, 192, 190), 0.012)
    n = max(1, round((w - 1.35) / 1.5))
    for k in range(n + 1):
        px = x + (door - x) * k / n
        c.box("paint", (px - 0.035, sill, -0.1), (px + 0.035, y1 + 0.1, 0.006), frame, 0.01)
    for px in (door + 0.04, x + w - 0.06):
        c.box("paint", (px - 0.04, 0.1, -0.1), (px + 0.04, y1 + 0.1, 0.006), frame, 0.01)
    c.box("paint", (x, y1 + 0.05, -0.12), (x + w, y1 + 0.17, 0.02), frame, 0.012)
    c.box("paint", (x, sill, -0.1), (door, sill + 0.07, 0.006), frame, 0.01)
    c.quad("pane", (x + 0.03, sill + 0.05, -0.05), (door - x - 0.05, 0, 0), (0, y1 - sill + 0.02, 0))
    c.quad("pane", (door + 0.08, 0.15, -0.05), (1.2, 0, 0), (0, y1 - 0.1, 0))
    c.tube("metal", [(door + 0.18, 0.9, 0.0), (door + 0.18, 0.9, 0.05), (door + 0.18, 1.4, 0.05), (door + 0.18, 1.4, 0.0)], 0.014, srgb(220, 210, 190), 8)
    c.quad("sign", (x + 0.25, 1.3, -0.045), (0.42, 0, 0), (0, 0.84, 0), WHITE, POSTERS[rng.integers(2)])
    # Fascia and sign.
    c.box("paint", (x, y1 + 0.17, -0.1), (x + w, h - 0.06, 0.1), frame, 0.02)
    sw = min(w - 0.5, 4 * (h - y1 - 0.29))
    c.quad("signglow", (x + (w - sw) / 2, y1 + 0.24, 0.112), (sw, 0, 0), (0, sw / 4, 0), WHITE, SIGN[sign])


def awning(x, w, y, reach, a, b):
    c = city
    stripes = max(2, int(w / 0.24))
    sw = w / stripes
    drop = 0.42
    slope = np.array([0, -drop, reach])
    for k in range(stripes):
        hue = a if k % 2 else b
        px = x + k * sw
        c.quad("fabric", (px, y - drop, 0.1 + reach), (sw, 0, 0), -slope, hue)
        c.quad("fabric", (px, y, 0.1), (sw, 0, 0), slope, hue * 0.75)
        c.quad("fabric", (px, y - drop - 0.17, 0.1 + reach), (sw, 0, 0), (0, 0.17, 0), hue)
        c.quad("fabric", (px + sw, y - drop - 0.17, 0.095 + reach), (-sw, 0, 0), (0, 0.17, 0), hue * 0.75)
    for px in (x + 0.02, x + w - 0.02):
        c.tube("metal", [(px, y - drop, 0.1), (px, y - drop, 0.08 + reach)], 0.012, srgb(210, 210, 210), 6)


def blade_sign(x, y, sign, size=0.62, balcony=False):
    """A lit vertical sign on brackets, readable from both directions of the street."""
    c = city
    h, z = size * 4, 1.14 if balcony else 0.18
    c.box("paint", (x - 0.09, y, z), (x + 0.09, y + h, z + size), srgb(236, 236, 236), 0.02, skip="xX")
    c.quad("signglow", (x + 0.092, y, z + size), (0, 0, -size), (0, h, 0), WHITE, SIGN[sign])
    c.quad("signglow", (x - 0.092, y, z), (0, 0, size), (0, h, 0), WHITE, SIGN[sign])
    for by in (y + 0.15, y + 0.36) if balcony else (y + 0.3, y + h - 0.3):
        c.box("metal", (x - 0.02, by, z - 0.18), (x + 0.02, by + 0.05, z + 0.02), srgb(120, 124, 130))


def rooftop(w, d, h, tint):
    c = city
    c.quad("concrete", (0, h, 0), (w, 0, 0), (0, 0, -d), srgb(170, 170, 172))
    for lo, hi in (((0, h, -0.2), (w, h + 0.7, 0)), ((0, h, -d), (w, h + 0.7, -d + 0.2)), ((0, h, -d), (0.2, h + 0.7, 0)), ((w - 0.2, h, -d), (w, h + 0.7, 0))):
        c.box("concrete", lo, hi, tint, 0.02)
    c.box("metal", (-0.03, h + 0.7, -0.24), (w + 0.03, h + 0.76, 0.04), srgb(180, 184, 190), 0.01)
    if w > 5:
        c.box("concrete", (w * 0.55, h, -d * 0.7), (w * 0.55 + 2.6, h + 2.4, -d * 0.7 + 2.6), tint, 0.03)
        c.tube("paint", [(w * 0.25, h + 0.5, -d * 0.5), (w * 0.25, h + 2.1, -d * 0.5)], 0.75, srgb(206, 214, 214), 20)
        for a in (-0.5, 0.5):
            c.box("metal", (w * 0.25 + a - 0.04, h, -d * 0.5 - 0.04), (w * 0.25 + a + 0.04, h + 0.55, -d * 0.5 + 0.04), srgb(120, 124, 130))
    c.tube("metal", [(w * 0.8, h, -1), (w * 0.8, h + 3.4, -1)], 0.025, srgb(170, 172, 176), 6)
    for k in range(5):
        c.tube("metal", [(w * 0.8 - 0.5 + 0.04 * k, h + 2.5 + 0.18 * k, -1), (w * 0.8 + 0.5 - 0.04 * k, h + 2.5 + 0.18 * k, -1)], 0.01, srgb(170, 172, 176), 6)


def building(w, d, floors, style, wall, tint, frame, shops, trim, corner=None, ground=3.4, storey=3.1):
    """Front on local z = 0 facing +Z, body behind it. `shops` is a list of (width, kind, sign, awning);
    `corner` is the flank ("left" or "right") that faces the side street."""
    c = city
    h = ground + floors * storey
    x = 0.0
    for sw, kind, sign, shade in shops:
        shopfront(x, sw, ground, kind, sign, frame, "tiles" if kind in (0, 4) else "wood")
        if shade is not None:
            awning(x + 0.05, sw - 0.1, ground - 0.72, 1.15, srgb(*shade), srgb(250, 246, 236))
        x += sw
    if x < w - 0.01:
        c.quad(wall, (x, 0, 0), (w - x, 0, 0), (0, ground, 0), tint)
        c.box("paint", (x + 0.3, 0, -0.02), (min(w - 0.1, x + 1.2), 2.2, 0.04), frame * 0.8, 0.01)

    def face(width, seed_lit):
        bays = max(1, round(width / 3.0))
        bw = width / bays
        for f in range(floors):
            y = ground + f * storey
            for k in range(bays):
                bx = k * bw
                lit = rng.random() < seed_lit
                if style == "flats":
                    hole = (bx + 0.45, y + 0.04, bw - 0.9, 2.2)
                    wall_bay(bx, y, bw, storey, hole, wall, tint)
                    window(*hole, wall, tint, frame, lit, mullions=1, sill=False)
                    balcony(bx + 0.08, y, bw - 0.16, "solid" if (k + f) % 5 else "bars", trim)
                elif style == "office":
                    hole = (bx + 0.1, y + 0.85, bw - 0.2, storey - 1.25)
                    wall_bay(bx, y, bw, storey, hole, wall, tint)
                    window(*hole, wall, tint, frame, lit, depth=0.22, mullions=2, sill=False)
                    c.box("metal", (bx, y + storey - 0.12, 0), (bx + bw, y + storey, 0.12), trim, 0.015)
                else:
                    ww = min(1.7, bw - 0.8)
                    hole = (bx + (bw - ww) / 2, y + 0.8, ww, 1.55)
                    wall_bay(bx, y, bw, storey, hole, wall, tint)
                    window(*hole, wall, tint, frame, lit, mullions=1)
                    if rng.random() < 0.35:
                        for r in range(6):
                            c.box("metal", (hole[0] - 0.05, hole[1] + 0.06 + r * 0.1, 0.12), (hole[0] + ww + 0.05, hole[1] + 0.085 + r * 0.1, 0.145), trim)
                        c.box("metal", (hole[0] - 0.05, hole[1], 0.0), (hole[0] - 0.02, hole[1] + 0.6, 0.145), trim)
                        c.box("metal", (hole[0] + ww + 0.02, hole[1], 0.0), (hole[0] + ww + 0.05, hole[1] + 0.6, 0.145), trim)
                    if rng.random() < 0.3:
                        ac_unit(hole[0] + ww * 0.2, y + 0.05, 0.05)
        c.box("concrete", (0, ground - 0.06, -0.02), (width, ground + 0.1, 0.14), srgb(222, 218, 210), 0.015)

    face(w, 0.45)
    # The flanks stand proud of the shopfronts' ends, which would flicker through them.
    proud = 0.004
    for sx in (-proud, w):
        c.quad(wall, (sx, 0, 0), (proud, 0, 0), (0, h, 0), tint)
    for flank, at, yaw in (("left", (-proud, 0, -d), -90), ("right", (w + proud, 0, 0), 90)):
        with c.push(at, yaw):
            if corner != flank:
                c.quad(wall, (0, 0, 0), (d, 0, 0), (0, h, 0), tint)
                continue
            # A second shop round the corner, clear of the front one's room.
            sw, lead = d - 3.6, 0.6 if flank == "left" else 3.0
            _, kind, sign, shade = shops[-1]
            with c.push((lead, 0, 0)):
                shopfront(0, sw, ground, kind, sign, frame, "tiles" if kind in (0, 4) else "wood")
                awning(0.05, sw - 0.1, ground - 0.72, 1.15, srgb(*(shade or (60, 110, 120))), srgb(250, 246, 236))
            for a, b in ((0, lead), (lead + sw, d)):
                c.quad(wall, (a, 0, 0), (b - a, 0, 0), (0, ground, 0), tint)
            pillar = lead + sw if flank == "left" else 0
            for k in range(2):
                c.quad("sign", (pillar + 0.4 + 1.15 * k, 0.8, 0.012), (0.85, 0, 0), (0, 1.7, 0), WHITE, POSTERS[k])
            face(d, 0.45)
    c.quad(wall, (w, 0, -d), (-w, 0, 0), (0, h, 0), tint)
    c.tube("paint", [(w - 0.14, 0.1, 0.08), (w - 0.14, h - 0.02, 0.08)], 0.05, tint * 0.8, 8)
    rooftop(w, d, h, tint)
    return h


# ---------------------------------------------------------------- street furniture

def vending(at, yaw, hue):
    SOLID_MACHINES.append((at[0] + np.sign(at[0]) * 0.36, at[2]))
    with city.push(at, yaw) as c:
        c.box("gloss", (-0.5, 0.06, -0.72), (0.5, 1.86, 0), srgb(*hue), 0.035)
        c.box("paint", (-0.46, 0, -0.68), (0.46, 0.07, -0.04), srgb(50, 52, 58))
        c.quad("signglow", (-0.44, 0.34, 0.004), (0.88, 0, 0), (0, 1.44, 0), WHITE, VENDING)


def bollard(at):
    with city.push(at) as c:
        c.tube("metal", [(0, 0, 0), (0, 0.78, 0)], 0.055, srgb(196, 198, 204), 14)
        c.ball("metal", (0, 0.78, 0), 0.055, srgb(196, 198, 204), 6, 14)
        c.tube("lamp", [(0, 0.62, 0), (0, 0.68, 0)], 0.058, srgb(255, 170, 60) * 0.4, 14, caps=False)


def guard_rail(at, yaw, length):
    white = srgb(240, 240, 238)
    with city.push(at, yaw) as c:
        n = max(1, round(length / 2))
        for k in range(n):
            x0, x1 = length * k / n + 0.06, length * (k + 1) / n - 0.06
            bend = 0.1
            path = [(x0, 0, 0), (x0, 0.8 - bend, 0)] + [(x0 + bend * (1 - np.cos(a)), 0.8 - bend + bend * np.sin(a), 0) for a in np.linspace(0.3, np.pi / 2, 4)]
            path += [(x1 - bend * (1 - np.cos(a)), 0.8 - bend + bend * np.sin(a), 0) for a in np.linspace(np.pi / 2, 0.3, 4)] + [(x1, 0.8 - bend, 0), (x1, 0, 0)]
            c.tube("gloss", path, 0.03, white, 10)
            c.tube("gloss", [(x0, 0.42, 0), (x1, 0.42, 0)], 0.022, white, 8)


def utility_pole(at, yaw, lamp=True):
    SOLID_POSTS.append((at[0], at[2]))
    with city.push(at, yaw) as c:
        grey = srgb(168, 164, 160)
        c.tube("fabric", [(0, 0, 0), (0, 10.4, 0)], [0.17, 0.11], grey, 14)
        for y in (8.4, 9.5):
            c.box("metal", (-0.95, y, -0.05), (0.95, y + 0.1, 0.05), srgb(130, 134, 140), 0.01)
            for x in (-0.85, -0.45, 0.45, 0.85):
                c.tube("gloss", [(x, y + 0.1, 0), (x, y + 0.26, 0)], [0.05, 0.03], srgb(236, 236, 230), 10)
        c.tube("paint", [(0.42, 6.7, 0), (0.42, 7.7, 0)], 0.28, srgb(176, 180, 182), 18)
        c.tube("metal", [(0.42, 7.7, 0), (0.42, 7.78, 0)], [0.3, 0.2], srgb(150, 154, 160), 18)
        c.box("paint", (-0.36, 1.6, -0.14), (-0.14, 2.5, 0.14), srgb(196, 196, 190), 0.02)
        for k in range(8):
            c.tube("metal", [(0.12, 2.4 + 0.45 * k, 0), (0.34, 2.4 + 0.45 * k, 0)] if k % 2 else [(-0.12, 2.4 + 0.45 * k, 0), (-0.34, 2.4 + 0.45 * k, 0)], 0.012, srgb(120, 124, 130), 6)
        c.quad("sign", (-0.16, 1.2, 0.178), (0.32, 0, 0), (0, 1.28, 0), WHITE, SIGN[11])
        for k in range(6):
            c.tube("paint", [(0, 0.08 + 0.14 * k, 0), (0, 0.22 + 0.14 * k, 0)], 0.178, srgb(250, 200, 40) if k % 2 else srgb(36, 36, 40), 14, caps=False)
        if lamp:
            c.tube("metal", [(0, 5.6, 0), (0, 5.9, 0.5), (0, 6.0, 1.3)], 0.035, srgb(150, 154, 160), 8)
            c.box("paint", (-0.12, 5.93, 1.2), (0.12, 6.05, 1.8), srgb(220, 222, 224), 0.03)
            c.box("lamp", (-0.09, 5.915, 1.26), (0.09, 5.93, 1.74), srgb(255, 240, 214) * 0.6)


def cable(a, b, sag, radius=0.014):
    a, b = np.asarray(a, float), np.asarray(b, float)
    t = np.linspace(0, 1, 13)[:, None]
    path = a + (b - a) * t
    path[:, 1] -= (sag * 4 * t * (1 - t))[:, 0]
    city.tube("rubber", path, radius, srgb(34, 34, 40), 5, caps=False)


def traffic_light(at, yaw, reach):
    SOLID_POSTS.append((at[0], at[2]))
    dark, pole = srgb(52, 60, 66), srgb(150, 154, 158)
    with city.push(at, yaw) as c:
        c.tube("metal", [(0, 0, 0), (0, 6.0, 0)], [0.1, 0.075], pole, 14)
        c.tube("metal", [(0, 5.5, 0), (reach * 0.5, 5.75, 0), (reach, 5.8, 0)], [0.06, 0.05, 0.045], pole, 10)
        c.box("paint", (reach - 1.2, 5.62, -0.1), (reach + 0.1, 6.04, 0.12), dark, 0.05)
        for k, hue in enumerate(((40, 220, 170), (250, 190, 40), (240, 60, 50))):
            x = reach - 0.97 + k * 0.42
            on = k == 0
            c.tube("lamp" if on else "gloss", [(x, 5.83, 0.12), (x, 5.83, 0.135)], 0.15, srgb(*hue) * (1.6 if on else 0.14), 20)
            a = np.linspace(-0.2, np.pi + 0.2, 13)
            for s in range(12):
                p0, p1 = (np.array([x + np.cos(t) * 0.165, 5.83 + np.sin(t) * 0.165, 0.12]) for t in (a[s], a[s + 1]))
                c.quad("paint", p0, p1 - p0, (0, 0, 0.17), dark)
                c.quad("paint", p1, p0 - p1, (0, 0, 0.17), dark)
        # Pedestrian signal, facing across the crossing.
        c.box("paint", (-0.17, 2.6, 0.1), (0.17, 3.3, 0.3), dark, 0.03)
        c.box("lamp", (-0.12, 2.65, 0.3), (0.12, 2.92, 0.31), srgb(50, 230, 180) * 1.2)
        c.box("gloss", (-0.12, 2.98, 0.3), (0.12, 3.25, 0.31), srgb(90, 20, 20))


def planter(at, yaw, length):
    with city.push(at, yaw) as c:
        c.box("wood", (0, 0, -0.2), (length, 0.42, 0.2), WHITE, 0.02)
        c.box("paint", (0.03, 0.4, -0.17), (length - 0.03, 0.43, 0.17), srgb(70, 50, 38))
        for k in range(int(length * 9)):
            leaves((rng.uniform(0.08, length - 0.08), rng.uniform(0.46, 0.66), rng.uniform(-0.13, 0.13)), 0.32, 2, k % 4 == 0, srgb(255, 200, 220) if k % 4 == 0 else srgb(210, 235, 170))


def leaves(at, size, cards, blossom, tint, centre=None):
    """Crossed cards; normals point away from the crown's centre so it shades as one soft mass."""
    at = np.asarray(at, float)
    uv = (0.5, 0, 1, 1) if blossom else (0, 0, 0.5, 1)
    for _ in range(cards):
        a, tilt = rng.random() * 2 * np.pi, rng.uniform(-0.6, 0.6)
        u = np.array([np.cos(a), 0, np.sin(a)])
        v = np.array([-np.sin(a) * np.sin(tilt), np.cos(tilt), np.cos(a) * np.sin(tilt)])
        spin = rng.random() * 6
        u, v = (u * np.cos(spin) + v * np.sin(spin)) * size, (v * np.cos(spin) - u * np.sin(spin)) * size
        p = np.array([at - u / 2 - v / 2, at + u / 2 - v / 2, at + u / 2 + v / 2, at - u / 2 + v / 2])
        away = p - (at - [0, size, 0] if centre is None else centre)
        n = away / np.linalg.norm(away, axis=1, keepdims=True)
        city.emit("leaf", p, n, [(uv[0], uv[3]), (uv[2], uv[3]), (uv[2], uv[1]), (uv[0], uv[1])], [0, 1, 2, 0, 2, 3], tint, u / size)


def tree(at, height, blossom, spread=2.1):
    SOLID_POSTS.append((at[0], at[2]))
    with city.push(at, rng.random() * 360) as c:
        bark = srgb(116, 88, 78)
        c.tube("bark", [(0, 0, 0), (0.04, height * 0.25, 0.02), (-0.03, height * 0.5, 0.05)], [0.16, 0.12, 0.09], bark, 12, caps=False)
        top = np.array([-0.03, height * 0.5, 0.05])
        crown = np.array([0, height * 0.72, 0])
        for k in range(9):
            a = k * 2.4
            end = crown + np.array([np.cos(a) * spread * 0.62, rng.uniform(-0.1, 0.32) * height, np.sin(a) * spread * 0.62])
            mid = (top + end) / 2 + [0, 0.25, 0]
            c.tube("bark", [top - [0, 0.3, 0], mid, end], [0.07, 0.04, 0.012], bark, 7, caps=False)
        clumps = []
        for _ in range(34):
            d = rng.normal(size=3)
            d /= np.linalg.norm(d)
            clumps.append(crown + d * rng.random() ** 0.4 * [spread, height * 0.27, spread])
        for q in clumps:
            for _ in range(26):
                p = q + rng.normal(size=3) * [0.38, 0.28, 0.38]
                shade = rng.uniform(0.82, 1.0)
                tint = (srgb(255, 236, 244) if blossom else srgb(222, 238, 170)) * shade
                leaves(p, rng.uniform(0.34, 0.52), 1, blossom, tint, crown - [0, height * 0.16, 0])


def kei_van(at, yaw, hue):
    """A small boxy van, lofted from a side profile and rounded in plan."""
    SOLID_VANS.append((at[0], at[2]))
    with city.push(at, yaw) as c:
        body = srgb(*hue)
        # (z along the car, y) from the nose over the roof to the tail; `tuck` narrows the cabin.
        profile = np.array([(1.66, 0.34), (1.7, 0.6), (1.68, 0.86), (1.56, 1.02), (1.2, 1.72), (1.02, 1.84), (0.7, 1.88), (-1.2, 1.88), (-1.52, 1.82), (-1.62, 1.66), (-1.68, 0.95), (-1.68, 0.34)])
        tuck = np.interp(profile[:, 1], [0.3, 0.9, 1.9], [0.0, 0.0, 0.11])
        half = 0.74
        across = np.array([-1, -0.93, 0.93, 1])
        rings = []
        for (z, y), t in zip(profile, tuck):
            inset = np.array([0.05, 0.0, 0.0, 0.05])
            rings.append([(a * (half - t), y - (0.03 if i in (0, 3) else 0), z - np.sign(z) * inset[i]) for i, a in enumerate(across)])
        rings = np.array(rings)
        for k in range(len(profile) - 1):
            for s in range(3):
                a, b, d, e = rings[k, s], rings[k, s + 1], rings[k + 1, s + 1], rings[k + 1, s]
                n = np.cross(b - a, e - a)
                n /= np.linalg.norm(n)
                c.emit("gloss", [a, b, d, e], n, np.zeros((4, 2)), [0, 1, 2, 0, 2, 3], body)
        for side in (0, 3):
            ring = rings[:, side]
            centre = ring.mean(0)
            pts = np.concatenate([[centre], ring])
            sign = -1 if side == 0 else 1
            tri = [(0, k + 2, k + 1) if sign > 0 else (0, k + 1, k + 2) for k in range(len(ring) - 1)] + [(0, 1, len(ring)) if sign > 0 else (0, len(ring), 1)]
            c.emit("gloss", pts, (sign, 0, 0), np.zeros((len(pts), 2)), np.array(tri).ravel(), body)
        glass = srgb(34, 44, 58)
        up = lambda y: np.interp(y, [0.3, 0.9, 1.9], [0.0, 0.0, 0.11])  # noqa: E731
        c.quad("gloss", (-0.6, 1.1, 1.545), (1.2, 0, 0), (0, 0.56, -0.32), glass)
        c.quad("gloss", (0.56, 1.12, -1.685), (-1.12, 0, 0), (0, 0.5, 0.045), glass)
        for z0, z1 in ((0.52, 1.18), (-0.5, 0.42), (-1.45, -0.6)):
            lo, hi = 1.06, 1.62
            for s in (-1, 1):
                a = np.array([s * (half - up(lo) + 0.004), lo, z1 if s > 0 else z0])
                along = np.array([0, 0, (z0 - z1) if s > 0 else (z1 - z0)])
                c.quad("gloss", a, along, (-s * (up(hi) - up(lo)), hi - lo, 0), glass)
        for z in (0.47, -0.55):
            for s in (-1, 1):
                c.box("paint", (min(s * 0.742, s * 0.746), 0.42, z - 0.006), (max(s * 0.742, s * 0.746), 1.02, z + 0.006), srgb(40, 40, 44))
        for z in (1.05, -1.08):
            for s in (-1, 1):
                x0, x1 = s * 0.6, s * 0.765
                c.tube("rubber", [(x0, 0.28, z), (x1, 0.28, z)], 0.28, srgb(38, 38, 42), 24)
                c.tube("metal", [(x1 - s * 0.01, 0.28, z), (x1 + s * 0.012, 0.28, z)], 0.17, srgb(206, 208, 212), 18)
                c.tube("rubber", [(s * 0.5, 0.33, z), (s * 0.752, 0.33, z)], 0.35, srgb(26, 26, 30), 24)
        c.box("paint", (-0.79, 0.24, 1.55), (0.79, 0.52, 1.79), srgb(60, 62, 68), 0.05)
        c.box("paint", (-0.79, 0.24, -1.78), (0.79, 0.52, -1.56), srgb(60, 62, 68), 0.05)
        for s in (-1, 1):
            c.ball("lamp", (s * 0.54, 0.74, 1.68), 0.13, srgb(255, 250, 236) * 0.5, squash=(1, 1, 0.35))
            c.box("lamp", (s * 0.66 - 0.05, 0.7, -1.7), (s * 0.66 + 0.05, 1.0, -1.67), srgb(230, 40, 30) * 0.7, 0.01)
            c.ball("gloss", (s * 0.8, 1.12, 1.12), 0.1, body, squash=(0.6, 1, 0.5))
        c.box("paint", (-0.17, 0.34, 1.79), (0.17, 0.44, 1.805), srgb(250, 220, 60))


def cafe_table(at, yaw):
    with city.push(at, yaw) as c:
        c.tube("wood", [(0, 0.7, 0), (0, 0.735, 0)], 0.34, WHITE, 28)
        c.tube("metal", [(0, 0.02, 0), (0, 0.7, 0)], 0.025, srgb(50, 50, 54), 10)
        c.tube("metal", [(0, 0, 0), (0, 0.025, 0)], 0.2, srgb(50, 50, 54), 20)
        c.tube("gloss", [(0.1, 0.735, 0.05), (0.1, 0.81, 0.05)], [0.035, 0.045], srgb(250, 248, 240), 14)
        for a in (0.6, 3.6):
            with c.push((np.cos(a) * 0.72, 0, np.sin(a) * 0.72), -np.degrees(a) + 90):
                c.box("wood", (-0.2, 0.43, -0.2), (0.2, 0.46, 0.2), WHITE, 0.01)
                c.box("wood", (-0.2, 0.62, -0.21), (0.2, 0.84, -0.185), WHITE, 0.01)
                for sx in (-0.17, 0.17):
                    c.tube("metal", [(sx, 0, -0.19), (sx, 0.84, -0.2)], 0.011, srgb(50, 50, 54), 6)
                    c.tube("metal", [(sx, 0, 0.18), (sx, 0.44, 0.17)], 0.011, srgb(50, 50, 54), 6)


def a_board(at, yaw, sign):
    with city.push(at, yaw) as c:
        c.box("wood", (-0.27, 0, -0.02), (0.27, 1.0, 0.02), WHITE, 0.01)
        c.quad("sign", (-0.21, 0.1, 0.022), (0.42, 0, 0), (0, 0.84, 0), WHITE, sign)


def bicycle(at, yaw, hue):
    with city.push(at, yaw) as c:
        frame = srgb(*hue)
        a = np.linspace(0, 2 * np.pi, 33)
        for z in (-0.52, 0.52):
            c.tube("rubber", np.stack([np.zeros(33), 0.33 + np.sin(a) * 0.31, z + np.cos(a) * 0.31], 1), 0.018, srgb(34, 34, 38), 8, caps=False)
            c.tube("metal", np.stack([np.zeros(33), 0.33 + np.sin(a) * 0.285, z + np.cos(a) * 0.285], 1), 0.01, srgb(200, 202, 206), 6, caps=False)
            for k in range(12):
                t = k * np.pi / 6
                c.tube("metal", [(0, 0.33, z), (0, 0.33 + np.sin(t) * 0.28, z + np.cos(t) * 0.28)], 0.0022, srgb(200, 202, 206), 4, caps=False)
        for path in ([(0, 0.33, -0.52), (0, 0.3, -0.05), (0, 0.72, 0.36)], [(0, 0.3, -0.05), (0, 0.8, -0.2)], [(0, 0.33, -0.52), (0, 0.66, -0.17)], [(0, 0.33, 0.52), (0, 0.72, 0.36), (0, 0.98, 0.29)]):
            c.tube("gloss", path, 0.017, frame, 8)
        c.box("rubber", (-0.07, 0.8, -0.34), (0.07, 0.86, -0.1), srgb(60, 40, 32), 0.025)
        c.tube("metal", [(-0.27, 0.98, 0.14), (-0.2, 1.02, 0.27), (0.2, 1.02, 0.27), (0.27, 0.98, 0.14)], 0.011, srgb(200, 202, 206), 8)
        for k in range(6):
            y = 0.76 + 0.036 * k
            c.tube("metal", [(-0.16, y, 0.42), (0.16, y, 0.42), (0.16, y, 0.66), (-0.16, y, 0.66), (-0.16, y, 0.42)], 0.004, srgb(180, 182, 186), 4, caps=False)


# ---------------------------------------------------------------- the block

def ground():
    c = city
    far = 90.0
    near = SIDE
    asphalt = srgb(236, 238, 246)
    # Finely split so the carriageway can carry a camber.
    for z0, z1 in ((-far, far),):
        xs = np.linspace(-ROAD, ROAD, 9)
        for a, b in zip(xs[:-1], xs[1:]):
            ya, yb = (0.05 * (1 - (v / ROAD) ** 2) for v in (a, b))
            c.quad("asphalt", (a, ya - 0.05, z1), (b - a, yb - ya, 0), (0, 0, z0 - z1), asphalt)
    for s in (-1, 1):
        lo, hi = (ROAD, far) if s > 0 else (-far, -ROAD)
        c.quad("asphalt", (lo, -0.05, near), (hi - lo, 0, 0), (0, 0, -2 * near), asphalt)
    # Under the rounded kerbs, where the two carriageways leave a gap.
    c.quad("asphalt", (-ROAD - 3, -0.056, SIDE + 3), (2 * ROAD + 6, 0, 0), (0, 0, -2 * SIDE - 6), asphalt)
    # Pavements: four L-shaped corners with rounded kerbs.
    for sx in (-1, 1):
        for sz in (-1, 1):
            r = 1.6
            cx, cz = sx * (ROAD + r), sz * (SIDE + r)
            arc = [(cx - sx * r * np.cos(t), cz - sz * r * np.sin(t)) for t in np.linspace(0, np.pi / 2, 9)]
            edge = [(sx * ROAD, sz * far)] + arc + [(sx * far, sz * SIDE)]
            if sx * sz > 0:
                edge = edge[::-1]
            grey = srgb(206, 204, 202)
            for (ax, az), (bx, bz) in zip(edge[:-1], edge[1:]):
                a, d = np.array([ax, 0, az]), np.array([bx - ax, 0, bz - az])
                inward = np.cross(d / np.linalg.norm(d), Y) * -1
                if inward @ (np.array([sx * far, 0, sz * far]) - a) < 0:
                    inward = -inward
                c.quad("concrete", a - [0, 0.06, 0], *((d, (0, CURB + 0.04, 0)) if np.cross(d, Y) @ inward < 0 else (d, (0, CURB + 0.04, 0))), grey)
                c.quad("concrete", a + [0, CURB - 0.02, 0], d, inward * 0.03 + [0, 0.02, 0], grey)
                top = a + [0, CURB, 0] + inward * 0.03
                c.quad("concrete", top, d, inward * 0.15, grey) if np.cross(d, inward)[1] > 0 else c.quad("concrete", top + d, -d, inward * 0.15, grey)
            # The slab under everything, as a fan from the corner building's plot.
            pts = np.array([(x, CURB - 0.004, z) for x, z in edge])
            inner = np.array([sx * far, CURB - 0.004, sz * far])
            for p, q in zip(pts[:-1], pts[1:]):
                tri = [inner, p, q] if np.cross(p - inner, q - inner)[1] > 0 else [inner, q, p]
                c.emit("pavers", tri, Y, [(v[0] / 2, v[2] / 2) for v in tri], [0, 1, 2], WHITE, X)
            # Yellow guide paving toward each crossing.
            x0 = sx * (ROAD + 1.35)
            for lo, hi in (((min(x0, x0 + sx * 0.3), SIDE + 1.9), (max(x0, x0 + sx * 0.3), 88)),):
                za, zb = sorted((sz * lo[1], sz * hi[1]))
                c.quad("tactile", (lo[0], CURB + 0.004, zb), (hi[0] - lo[0], 0, 0), (0, 0, za - zb))
            za, zb = sorted((sz * (SIDE + 1.75), sz * (SIDE + 2.95)))
            xa, xb = sorted((sx * (ROAD + 0.32), sx * (ROAD + 0.92)))
            c.quad("tactile", (xa, CURB + 0.004, zb), (xb - xa, 0, 0), (0, 0, za - zb))

    lift = 0.012

    def road(x):
        return 0.05 * (1 - min(1, abs(x) / ROAD) ** 2) - 0.05

    def stripe(x0, x1, z0, z1, hue=WHITE):
        xs = np.linspace(x0, x1, max(2, int(abs(x1 - x0) / 0.75) + 2))
        for a, b in zip(xs[:-1], xs[1:]):
            ya, yb = (road(v) + lift for v in (a, b))
            c.quad("roadpaint", (a, ya, z1), (b - a, yb - ya, 0), (0, 0, z0 - z1), hue)

    for s in (-1, 1):
        for k in range(10):       # crossings over the main street
            x = -ROAD + 0.3 + k * 0.88
            stripe(x, x + 0.45, *sorted((s * (SIDE + 1.0), s * (SIDE + 4.0))))
        stripe(-ROAD + 0.2 if s > 0 else 0.1, -0.1 if s > 0 else ROAD - 0.2, *sorted((s * (SIDE + 5.2), s * (SIDE + 5.6))))
        for k in range(7):        # and over the side street
            z = -SIDE + 0.25 + k * 0.85
            stripe(*sorted((s * (ROAD + 0.9), s * (ROAD + 3.4))), z, z + 0.42)
        for k in range(20):
            z = SIDE + 8 + k * 4
            stripe(-0.07, 0.07, *sorted((s * z, s * (z + 2))), srgb(255, 214, 90))
        for e in (-1, 1):
            stripe(*sorted((e * (ROAD - 0.35), e * (ROAD - 0.22))), *sorted((s * (SIDE + 6), s * 88)))
    for x, z in ((1.6, 12.5), (-2.2, -9.4), (-1.3, 1.2), (8.5, 0.5)):
        # Cast iron, not the polished "metal": flat on the road that mirrors the low sun as a white disc.
        y = road(x)
        c.tube("rubber", [(x, y - 0.02, z), (x, y + 0.012, z)], 0.33, srgb(84, 82, 86), 28)
        # Each ring a step above the last: level tops flicker through each other.
        for r, top in ((0.27, 0.015), (0.18, 0.018), (0.09, 0.021)):
            c.tube("rubber", [(x, y - 0.02, z), (x, y + top, z)], r, srgb(*(92, 90, 96) if r != 0.18 else (140, 138, 142)), 24)


def buildings():
    front = ROAD + WALK
    cream, white, terracotta = srgb(246, 226, 196), srgb(250, 248, 242), srgb(214, 122, 92)
    teal, blue, sand, rose = srgb(116, 176, 170), srgb(150, 184, 214), srgb(228, 204, 168), srgb(236, 188, 176)
    dark, brown, cool = srgb(48, 50, 58), srgb(92, 58, 42), srgb(196, 204, 212)
    # (chunk, side, z of the edge nearest the crossing, z direction, width, depth, floors, style, wall, tint, frame, shops, trim)
    plan = [
        ("SW", -1, SIDE + WALK, 1, 11, 10, 3, "windows", "tiles", cream, brown, [(5.5, 3, 1, (150, 74, 48)), (5.5, 1, 0, (40, 92, 156))], srgb(120, 90, 70)),
        ("SW2", -1, SIDE + WALK + 11.2, 1, 9, 11, 5, "flats", "concrete", white, dark, [(5, 0, 3, None), (4, 5, 5, (60, 60, 76))], srgb(236, 232, 224)),
        ("SW3", -1, SIDE + WALK + 20.6, 1, 12, 11, 4, "office", "tiles", teal, dark, [(6, 4, 4, None), (6, 0, 3, (40, 160, 140))], cool),
        ("SW4", -1, SIDE + WALK + 33, 1, 14, 11, 6, "flats", "concrete", sand, dark, [(7, 1, 0, None), (7, 2, 2, None)], white),
        ("NW", -1, -SIDE - WALK, -1, 10, 10, 4, "office", "concrete", white, dark, [(5, 0, 3, (28, 158, 140)), (5, 5, 5, None)], cool),
        ("NW2", -1, -SIDE - WALK - 10.2, -1, 8, 10, 3, "windows", "tiles", terracotta, white, [(4, 4, 4, (196, 40, 36)), (4, 2, 2, (240, 150, 180))], srgb(90, 60, 50)),
        ("NW3", -1, -SIDE - WALK - 18.5, -1, 12, 11, 6, "flats", "concrete", cream, dark, [(6, 1, 0, None), (6, 3, 1, (150, 74, 48))], srgb(222, 160, 128)),
        ("NW4", -1, -SIDE - WALK - 31, -1, 14, 11, 5, "office", "tiles", blue, dark, [(7, 0, 3, None), (7, 5, 5, None)], cool),
        ("SE", 1, SIDE + WALK, 1, 10, 10, 4, "flats", "concrete", rose, dark, [(5, 2, 2, (240, 150, 180)), (5, 4, 4, None)], white),
        ("SE2", 1, SIDE + WALK + 10.2, 1, 9, 10, 3, "windows", "tiles", white, brown, [(4.5, 3, 1, None), (4.5, 1, 0, (40, 92, 156))], srgb(110, 80, 60)),
        ("SE3", 1, SIDE + WALK + 19.5, 1, 13, 11, 5, "office", "concrete", sand, dark, [(6.5, 0, 3, None), (6.5, 5, 5, None)], cool),
        ("SE4", 1, SIDE + WALK + 33, 1, 14, 11, 6, "flats", "concrete", white, dark, [(7, 4, 4, None), (7, 2, 2, None)], teal),
        ("NE", 1, -SIDE - WALK, -1, 9, 10, 3, "windows", "tiles", blue, white, [(4.5, 2, 2, (250, 170, 80)), (4.5, 3, 1, (120, 62, 40))], dark),
        ("NE2", 1, -SIDE - WALK - 9.2, -1, 9, 10, 5, "flats", "concrete", cream, brown, [(4.5, 4, 4, None), (4.5, 0, 3, None)], terracotta),
        ("NE3", 1, -SIDE - WALK - 18.6, -1, 13, 11, 4, "office", "tiles", white, dark, [(6.5, 1, 0, None), (6.5, 5, 5, None)], cool),
        ("NE4", 1, -SIDE - WALK - 32, -1, 14, 11, 6, "flats", "concrete", rose, dark, [(7, 0, 3, None), (7, 3, 1, None)], white),
    ]
    for name, side, z, dz, w, d, floors, style, wall, tint, frame, shops, trim in plan:
        city.chunk = name
        corner = abs(z) < SIDE + WALK + 0.1
        # Seen from the street a west facade runs +Z to its right end... the local x axis follows the facade.
        near_is_left = (side < 0) == (dz < 0)
        start = z if near_is_left else z + dz * w
        yaw = 90 if side < 0 else -90
        with city.push((side * front, CURB, start), yaw):
            building(w, d, floors, style, wall, tint, frame, shops, trim, corner=("left" if near_is_left else "right") if corner else None)
            for k in range(rng.integers(1, 4)):
                sign = 6 + rng.integers(8)
                blade_sign(0.35 if k % 2 else w - 0.35, 3.9 + k * 2.75, sign, 0.6, style == "flats")
    # Side street backdrops and the skyline beyond the far end.
    city.chunk = "Skyline"
    for sx in (-1, 1):
        for sz in (-1, 1):
            x = ROAD + WALK + 10.5
            for k in range(4):
                w, h = rng.uniform(8, 12), rng.uniform(8, 17)
                lo = np.array([min(sx * x, sx * (x + w)), 0, min(sz * (SIDE + 2), sz * (SIDE + 11))])
                hi = np.array([max(sx * x, sx * (x + w)), h, max(sz * (SIDE + 2), sz * (SIDE + 11))])
                skyline_block(lo, hi, [cream, white, sand, rose, blue][rng.integers(5)])
                x += w + 0.3
    for sz in (-1, 1):
        for _ in range(46):
            w, d, h = rng.uniform(10, 24), rng.uniform(10, 20), rng.uniform(14, 60) ** 1.02
            z = sz * rng.uniform(62, 240)
            x = rng.uniform(-120, 120)
            if abs(x) < 20 + w / 2 and abs(z) < 95:
                continue
            # Kept low enough to leave sky at both ends; the sun stands over the -Z one.
            h = min(h, (abs(z) - d) * (0.2 if sz < 0 else 0.3) + 4)
            skyline_block((x - w / 2, 0, z - d / 2), (x + w / 2, h, z + d / 2), [white, cool, sand, blue, cream][rng.integers(5)])


def skyline_block(lo, hi, tint):
    lo, hi = np.asarray(lo, float), np.asarray(hi, float)
    size = hi - lo
    tint = tint * 0.55
    c = city
    for o, u in (((lo[0], 0, hi[2]), (size[0], 0, 0)), ((hi[0], 0, hi[2]), (0, 0, -size[2])), ((hi[0], 0, lo[2]), (-size[0], 0, 0)), ((lo[0], 0, lo[2]), (0, 0, size[2]))):
        length = np.linalg.norm(u)
        c.quad("skyline", o, u, (0, size[1], 0), tint, (0, 0, round(length / 3.2) / 4, round(size[1] / 3.2) / 4))
    c.quad("concrete", (lo[0], hi[1], hi[2]), (size[0], 0, 0), (0, 0, -size[2]), tint)
    c.box("concrete", (lo[0] + size[0] * 0.3, hi[1], lo[2] + size[2] * 0.3), (lo[0] + size[0] * 0.6, hi[1] + 2.5, lo[2] + size[2] * 0.6), tint)


def furniture():
    c = city
    c.chunk = "Props"
    kerb = ROAD + 0.45
    wall = ROAD + WALK - 0.05
    for z, side in ((7.6, -1), (22, -1), (36, -1), (-14, -1), (-30, -1), (14.6, 1), (29, 1), (-8.6, 1), (-23, 1), (-38, 1)):
        utility_pole((side * kerb, CURB, z), 90 if side > 0 else -90)
    west, east = [-30, -14, 7.6, 22, 36], [-38, -23, -8.6, 14.6, 29]
    for side, zs in ((-1, west), (1, east)):
        for a, b in zip(zs[:-1], zs[1:]):
            for y in (8.66, 9.76):
                for off in (-0.85, -0.45, 0.45, 0.85):
                    cable((side * kerb, CURB + y, a) + np.array([0, 0, off]), (side * kerb, CURB + y, b) + np.array([0, 0, off]), rng.uniform(0.35, 0.6))
            for y in (7.2, 6.6):
                cable((side * kerb, CURB + y, a), (side * kerb, CURB + y, b), rng.uniform(0.5, 0.9), 0.03)
    for a, b in ((7.6, 14.6), (-14, -8.6), (22, 29), (-30, -23)):
        for y in (8.7, 7.3, 6.9):
            cable((-kerb, CURB + y, a), (kerb, CURB + y, b), rng.uniform(0.5, 0.9), 0.018)
    for k in range(9):     # service drops to the buildings
        z = [7.6, 22, 36, -14, -30][k % 5]
        cable((-kerb, CURB + 6.9, z), (-ROAD - WALK, CURB + rng.uniform(4.5, 7), z + rng.uniform(-3, 3)), 0.3, 0.012)

    traffic_light((-kerb, CURB, SIDE + 3.6), 0, 3.6)
    traffic_light((kerb, CURB, -SIDE - 4.5), 180, 3.6)
    traffic_light((kerb + 0.1, CURB, SIDE + 0.75), 90, 2.4)
    for side in (-1, 1):
        for sz in (-1, 1):
            guard_rail((side * (ROAD + 0.22), CURB, sz * (SIDE + (5.4 if sz > 0 else 15.4))), -90, 10)
            for k in range(3):
                bollard((side * (ROAD + 0.55 + 0.6 * k), CURB, sz * (SIDE + 1.05 - 0.55 * k + (0.5 if k == 0 else 0))))
    for at, yaw, hue in (((-wall + 0.8, CURB, 17.6), 90, (232, 52, 48)), ((-wall + 0.8, CURB, 18.7), 90, (246, 246, 246)), ((wall - 0.8, CURB, -7.4), -90, (40, 110, 210)), ((wall - 0.8, CURB, 16.4), -90, (246, 246, 246))):
        vending(at, yaw, hue)
    c.chunk = "Trees"
    for x, z, h, pink in ((-kerb - 0.2, 12.2, 5.6, True), (kerb + 0.2, 9.4, 5.4, True), (-kerb - 0.2, 28, 5.4, False), (kerb + 0.2, 23.5, 5.6, False), (-kerb - 0.2, -9.6, 5.2, False), (kerb + 0.2, -15.6, 5.6, True), (-kerb - 0.2, -21.6, 5.6, True), (kerb + 0.2, -30, 5.4, False)):
        c.box("concrete", (x - 0.5, CURB, z - 0.5), (x + 0.5, CURB + 0.03, z + 0.5), srgb(96, 74, 60))
        tree((x, CURB, z), h, pink)
    c.chunk = "Props"
    for at, yaw, length in (((-wall + 0.35, CURB, 6.7), -90, 1.0), ((-wall + 0.35, CURB, 10.9), -90, 1.2), ((wall - 0.35, CURB, 8.4), -90, 1.3), ((wall - 0.35, CURB, -11), -90, 1.2), ((-wall + 0.35, CURB, -8.5), -90, 1.2)):
        planter(at, yaw, length)
    cafe_table((-wall + 0.7, CURB, 8.65), -30)
    cafe_table((-wall + 0.7, CURB, 10.15), -30)
    a_board((-wall + 0.9, CURB, 12.2), 60, POSTERS[0])
    a_board((wall - 0.8, CURB, 11.7), -70, POSTERS[1])
    bicycle((-wall + 0.45, CURB, 13.5), 8, (90, 180, 170))
    bicycle((-wall + 0.5, CURB, 15.5), 14, (236, 120, 90))
    bicycle((wall - 0.45, CURB, -13.2), 176, (250, 200, 80))
    kei_van((-ROAD + 1.05, -0.03, 20.5), 180, (246, 240, 226))
    kei_van((ROAD - 1.05, -0.03, -17.5), 0, (120, 190, 196))
    kei_van((ROAD - 1.05, -0.03, 31), 0, (236, 150, 110))


def sky_dome():
    c = city
    c.chunk = "Sky"
    th, ph = np.meshgrid(np.linspace(0, np.pi * 0.56, 40), np.linspace(0, 2 * np.pi, 97), indexing="ij")
    # u = 0.5 looks down -Z, where the sun is.
    d = np.stack([np.sin(th) * np.sin(ph), np.cos(th), np.sin(th) * np.cos(ph)], -1).reshape(-1, 3)
    uv = np.stack([1 - ph / (2 * np.pi), th / np.pi], -1).reshape(-1, 2)
    idx = []
    for r in range(39):
        for s in range(96):
            q = r * 97 + s
            idx += [q, q + 97, q + 1, q + 1, q + 97, q + 98]
    # Drawn at the far plane whatever its size; kept close so distance fog only veils it.
    c.emit("sky", d * 150, -d, uv, idx)


# ---------------------------------------------------------------- glTF

def materials():
    """name -> (factors, texture names, extras). Textures: colour, normal, orm, emissive."""
    def m(colour=(1, 1, 1), metal=0.0, rough=0.8, alpha=1.0, emissive=None, mode=None, double=False, extras=None, **maps):
        return {"colour": (*colour, alpha), "metal": metal, "rough": rough, "emissive": emissive, "mode": mode, "double": double, "extras": extras, "maps": maps}
    surface = lambda n, **k: m(metal=1.0, rough=1.0, base=n, normal=n + "_n", orm=n + "_orm", **k)  # noqa: E731
    return {
        "asphalt": surface("asphalt"), "pavers": surface("pavers"), "tactile": surface("tactile"), "concrete": surface("concrete"),
        "tiles": surface("tiles"), "wood": surface("wood"), "bark": m(rough=0.95), "paint": m(rough=0.55), "gloss": m(rough=0.18),
        "metal": m(metal=0.9, rough=0.36), "rubber": m(rough=0.85), "fabric": m(rough=0.9),
        "roadpaint": m(rough=0.7, base="roadpaint", mode="MASK"),
        "glass": m(metal=0.55, rough=0.06, base="windows", emissive=(1.6, 1.6, 1.6), emission="windows_glow"),
        "pane": m((0.72, 0.84, 0.88), rough=0.03, alpha=0.16, mode="BLEND"),
        "shopglow": m(rough=0.7, base="shelves", emissive=(0.85, 0.85, 0.85), emission="shelves"),
        "shoplight": m(rough=0.8), "lamp": m(rough=0.4, emissive=(4, 4, 4), emission="lamps"),
        "sign": m(rough=0.45, base="signs"), "signglow": m(rough=0.35, base="signs", emissive=(0.55, 0.55, 0.55), emission="signs"),
        "leaf": m(rough=0.75, base="leaf", mode="MASK", double=True, extras={"foliage": True}),
        "skyline": m(rough=0.5, base="skyline"),
        "sky": m((0, 0, 0), rough=1.0, double=True, emissive=(0.85, 0.85, 0.85), emission="sky", extras={"sky": True}),
    }


def skyline_texture():
    """4 x 4 bays of a plain facade for distant blocks."""
    from PIL import Image, ImageDraw
    out = Image.new("RGB", (1024, 1024), (236, 236, 236))
    d = ImageDraw.Draw(out)
    r = np.random.default_rng(5)
    for y in range(4):
        d.rectangle([0, y * 256, 1024, y * 256 + 10], fill=(206, 206, 210))
        for x in range(4):
            shade = int(r.integers(120, 165))
            pane = (255, 196, 120) if r.random() < 0.3 else (shade - 60, shade - 40, shade)
            d.rectangle([x * 256 + 36, y * 256 + 62, x * 256 + 220, y * 256 + 206], fill=pane)
            d.rectangle([x * 256 + 124, y * 256 + 62, x * 256 + 132, y * 256 + 206], fill=(220, 220, 224))
    return out


def texture_set():
    from PIL import Image
    jobs = {"asphalt": tex.asphalt, "pavers": tex.pavers, "tactile": tex.tactile, "concrete": tex.concrete, "tiles": tex.tiles, "wood": tex.wood,
            "roadpaint": tex.paint, "leaf": tex.foliage, "windows": tex.windows, "shelves": tex.shelves, "signs": tex.signs, "sky": tex.sky, "skyline": skyline_texture}
    with ThreadPoolExecutor() as pool:
        made = dict(zip(jobs, pool.map(lambda f: f(), jobs.values())))
    out = {"lamps": Image.fromarray(np.array([LAMPS], np.uint8)).resize((16 * len(LAMPS), 16), Image.NEAREST)}
    for name, value in made.items():
        if name == "windows":
            out["windows"], out["windows_glow"] = value
        elif name == "signs":
            out["signs"] = value[0]
        elif isinstance(value, tuple):
            out[name], out[name + "_n"], out[name + "_orm"] = value
        else:
            out[name] = value
    return out


def write_glb(out, city, textured=True):
    blob, views, accessors = bytearray(), [], []

    def view(data, target=None):
        while len(blob) % 4:
            blob.append(0)
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(data)} | ({"target": target} if target else {}))
        blob.extend(data)
        return len(views) - 1

    def accessor(a, kind, component, target, bounds=False):
        entry = {"bufferView": view(a.tobytes(), target), "componentType": component, "count": len(a), "type": kind}
        if component in (5120, 5121):
            entry["normalized"] = True
        if bounds:
            entry |= {"min": a.min(0).tolist(), "max": a.max(0).tolist()}
        accessors.append(entry)
        return len(accessors) - 1

    images = texture_set() if textured else {}
    names = list(images)

    # The file is checked in, so noisy opaque textures go in as JPEG. The sky keeps its smooth gradient.
    kind = {n: "PNG" if images[n].mode == "RGBA" or n == "sky" else "JPEG" for n in names}

    def encode(name):
        data = io.BytesIO()
        images[name].save(data, kind[name], **({"compress_level": 9} if kind[name] == "PNG" else {"quality": 90, "subsampling": 0}))
        return data.getvalue()
    with ThreadPoolExecutor() as pool:
        encoded = list(pool.map(encode, names))
    gltf_images = [{"name": n, "mimeType": "image/" + kind[n].lower(), "bufferView": view(d)} for n, d in zip(names, encoded)]

    mats, order = [], {}
    for name, m in (materials() if textured else {"solid": materials()["paint"]}).items():
        order[name] = len(mats)
        ref = lambda key: {"index": names.index(m["maps"][key])}  # noqa: E731
        pbr = {"baseColorFactor": list(m["colour"]), "metallicFactor": m["metal"], "roughnessFactor": m["rough"]}
        if "base" in m["maps"]:
            pbr["baseColorTexture"] = ref("base")
        entry = {"name": "City_" + name, "pbrMetallicRoughness": pbr}
        if "orm" in m["maps"]:
            pbr["metallicRoughnessTexture"] = ref("orm")
            entry["occlusionTexture"] = ref("orm")
        if "normal" in m["maps"]:
            entry["normalTexture"] = ref("normal")
        if m["emissive"]:
            entry["emissiveFactor"] = [v / max(1.0, *m["emissive"]) for v in m["emissive"]]
            entry["extensions"] = {"KHR_materials_emissive_strength": {"emissiveStrength": max(1.0, max(m["emissive"]))}}
            entry["emissiveTexture"] = ref("emission")
        if m["mode"]:
            entry["alphaMode"] = m["mode"]
        if m["double"]:
            entry["doubleSided"] = True
        if m["extras"]:
            entry["extras"] = m["extras"]
        mats.append(entry)

    nodes, meshes, triangles = [], [], 0
    for chunk in dict.fromkeys(k[0] for k in city.chunks):
        prims = []
        for (owner, mat), b in city.chunks.items():
            if owner != chunk:
                continue
            idx = np.concatenate(b.i).astype("<u4")
            triangles += len(idx) // 3
            colour = np.concatenate([np.concatenate(b.c), np.ones((b.count, 1))], 1)
            prims.append({"material": order[mat], "indices": accessor(idx, "SCALAR", 5125, 34963), "attributes": {
                "POSITION": accessor(np.concatenate(b.p).astype("<f4"), "VEC3", 5126, 34962, True),
                "NORMAL": accessor(np.concatenate(b.n).astype("<f4"), "VEC3", 5126, 34962),
                "TANGENT": accessor(np.rint(np.concatenate(b.t) * 127).astype("i1"), "VEC4", 5120, 34962),
                "TEXCOORD_0": accessor(np.concatenate(b.uv).astype("<f4"), "VEC2", 5126, 34962),
                "COLOR_0": accessor(np.ceil(np.clip(colour, 0, 1) * 255).astype("u1"), "VEC4", 5121, 34962)}})
        meshes.append({"name": chunk, "primitives": prims})
        nodes.append({"name": chunk, "mesh": len(meshes) - 1})
    while len(blob) % 4:
        blob.append(0)
    doc = json.dumps({"asset": {"version": "2.0", "generator": "AnimeNPR build_corner.py"}, "extensionsUsed": ["KHR_materials_emissive_strength", "KHR_mesh_quantization"], "extensionsRequired": ["KHR_mesh_quantization"], "scene": 0,
                      "scenes": [{"nodes": list(range(len(nodes)))}], "nodes": nodes, "meshes": meshes, "materials": mats, "accessors": accessors, "bufferViews": views,
                      "buffers": [{"byteLength": len(blob)}], "images": gltf_images, "samplers": [{"magFilter": 9729, "minFilter": 9987}],
                      "textures": [{"source": i, "sampler": 0} for i in range(len(names))]}).encode()
    doc += b" " * (-len(doc) % 4)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(struct.pack("<III", 0x46546C67, 2, 28 + len(doc) + len(blob)) + struct.pack("<II", len(doc), 0x4E4F534A) + doc + struct.pack("<II", len(blob), 0x004E4942) + blob)
    print(f"{out.name}: {triangles:,} triangles, {sum(len(m['primitives']) for m in meshes)} primitives, {out.stat().st_size / 1e6:.1f} MB")


def collision():
    """What the player bumps into, as plain boxes: ground, pavements, buildings and big props."""
    c = City()
    c.box("solid", (-60, -1, -60), (60, -0.03, 60))
    front = ROAD + WALK
    for sx in (-1, 1):
        for sz in (-1, 1):
            def block(x0, x1, y1, z0, z1):
                xs, zs = sorted((sx * x0, sx * x1)), sorted((sz * z0, sz * z1))
                c.box("solid", (xs[0], -0.5, zs[0]), (xs[1], y1, zs[1]))
            block(ROAD, 60, CURB, SIDE, 60)
            block(front, 60, 20, SIDE + WALK, 60)
            block(0, 60, 20, 46, 60)            # the walkable block ends here
            block(30, 60, 20, 0, SIDE + WALK)
    for x, z in SOLID_POSTS:
        c.box("solid", (x - 0.17, 0, z - 0.17), (x + 0.17, 4, z + 0.17))
    for x, z in SOLID_VANS:
        c.box("solid", (x - 0.78, -0.1, z - 1.75), (x + 0.78, 1.9, z + 1.75))
    for x, z in SOLID_MACHINES:
        c.box("solid", (x - 0.36, 0, z - 0.5), (x + 0.36, 2, z + 0.5))
    return c


if __name__ == "__main__":
    city.chunk = "Street"
    ground()
    buildings()
    furniture()
    sky_dome()
    write_glb(OUT, city)
    write_glb(OUT.with_name("CornerCollision.glb"), collision(), textured=False)
    petal = OUT.parents[2] / "textures/petal.png"
    petal.parent.mkdir(exist_ok=True)
    tex.petal().save(petal)
