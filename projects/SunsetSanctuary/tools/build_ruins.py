"""Builds the sanctuary ruins stone by stone, with their stone texture and collision.

    python projects/SunsetSanctuary/tools/build_ruins.py

Coordinates are metres around the middle of the courtyard, +Z towards the visitor. Primitive 0 is
the ivy and 1 the stone, as in the tree models. The middle lane (|x| < 1.4) and the relic's corner
stay clear, because the game script plays there.
"""
import base64
import json

import numpy as np
from PIL import Image

from build_trees import ASSETS, UP, Part, ground, unit, write_glb

COURT = np.array([-5.0, 0.0, -18.0])
FRONT = -5.5                                    # the gable's centre plane
FLOOR = 0.07                                    # just over the trail that crosses the court
CORNERS = np.array([(a, b, c) for a in (0, 1) for b in (0, 1) for c in (0, 1)])
MOSS = np.array([0.42, 0.52, 0.22])


def oriented(p, n, tris):
    """Winds each triangle to agree with its vertices' normals."""
    t = np.asarray(tris).reshape(-1, 3)
    flip = np.sum(np.cross(p[t[:, 1]] - p[t[:, 0]], p[t[:, 2]] - p[t[:, 0]]) * n[t].sum(1), 1) < 0
    t[flip] = t[flip][:, ::-1]
    return t.ravel()


def block_faces():
    """A bevelled box as 24 vertices, one per face at each corner: 6 faces, 12 edges, 8 corners."""
    at = {(tuple(c), k): i * 3 + k for i, c in enumerate(CORNERS) for k in range(3)}
    tris = [[at[tuple(c), k] for k in range(3)] for c in CORNERS]
    for k in range(3):
        i, j = (k + 1) % 3, (k + 2) % 3
        for side in (0, 1):
            def corner(a, b, axis=k):
                c = [0, 0, 0]
                c[k], c[i], c[j] = side, a, b
                return at[tuple(c), axis]
            tris += [[corner(0, 0), corner(1, 0), corner(1, 1)], [corner(0, 0), corner(1, 1), corner(0, 1)]]
            for b in (0, 1):                    # the edge shared by faces k and i
                def edge(a, axis):
                    c = [0, 0, 0]
                    c[k], c[i], c[j] = side, b, a
                    return at[tuple(c), axis]
                tris += [[edge(0, k), edge(1, k), edge(1, i)], [edge(0, k), edge(1, i), edge(0, i)]]
    return tris


BLOCK = block_faces()


class Masonry(Part):
    def __init__(self, seed):
        super().__init__()
        self.rng, self.damp = np.random.default_rng(seed), 1.0

    def weather(self, p, n, tint=None):
        """Each stone's own colour, darker towards the ground, with moss where it faces up."""
        rng = self.rng
        tint = rng.uniform(0.66, 0.96) * np.array([1.0, rng.uniform(0.94, 0.99), rng.uniform(0.84, 0.95)]) if tint is None else tint
        ground_shade = 0.72 + 0.28 * np.clip(p[:, 1:2] / 1.2, 0, 1)
        moss = np.clip(n[:, 1:2], 0, 1) * rng.uniform(0.1, 0.9) + np.clip(0.55 - p[:, 1:2], 0, 1) * rng.uniform(0, 0.8)
        moss = np.clip(moss, 0, 0.85) * self.damp
        return tint * ground_shade * (1 - moss) + MOSS * moss

    def hexa(self, corners, bevel=0.035, rough=0.02):
        """A bevelled stone between eight corners, ordered as CORNERS."""
        q = np.asarray(corners, float) + self.rng.uniform(-rough, rough, (8, 3))
        middle = q.mean(0)
        edge = [np.linalg.norm(np.mean([q[i] - q[i - s] for i, c in enumerate(CORNERS) if c[k]], 0)) for k, s in enumerate((4, 2, 1))]
        face = [[None, None] for _ in range(3)]
        for k in range(3):
            for side in (0, 1):
                f = q[CORNERS[:, k] == side]
                normal = unit(np.cross(f[1] - f[0], f[2] - f[0]) + np.cross(f[2] - f[3], f[1] - f[3]))
                face[k][side] = normal if normal @ (f.mean(0) - middle) > 0 else -normal
        p, n, local = [], [], []
        for c in CORNERS:
            for k in range(3):
                w = np.where(np.arange(3) == k, c, np.where(c == 1, 1 - np.minimum(bevel / np.array(edge), 0.3), np.minimum(bevel / np.array(edge), 0.3)))
                weights = np.prod(np.where(CORNERS == 1, w, 1 - w), 1)
                p.append(weights @ q)
                n.append(face[k][c[k]])
                local.append(w * edge)
        p, n, local = np.array(p), np.array(n), np.array(local)
        # One sheared projection for the whole stone, so the texture runs over the bevels unbroken.
        uv = np.stack([local[:, 0] + local[:, 2] * 0.8, local[:, 1] + local[:, 2] * 0.6], 1) / 1.6 + self.rng.random(2)
        self.add(p, n, uv, self.weather(p, n), oriented(p, n, BLOCK))

    def box(self, centre, size, spin=(0, 0, 0), bevel=0.035, rough=0.02):
        a, b, c = spin
        x = np.array([[1, 0, 0], [0, np.cos(a), -np.sin(a)], [0, np.sin(a), np.cos(a)]])
        y = np.array([[np.cos(b), 0, np.sin(b)], [0, 1, 0], [-np.sin(b), 0, np.cos(b)]])
        z = np.array([[np.cos(c), -np.sin(c), 0], [np.sin(c), np.cos(c), 0], [0, 0, 1]])
        self.hexa((CORNERS - 0.5) * size @ (y @ x @ z).T + centre, bevel, rough)

    def lathe(self, profile, origin, sides=20, flute=0.0, turn=np.eye(3), lift=None):
        """Turns (radius, height) pairs round Y; `lift` shapes the top edge."""
        profile, w = np.asarray(profile, float), sides + 1
        a = np.linspace(0, 2 * np.pi, w)
        r = profile[:, :1] * (1 - flute * (np.arange(w) % 2))
        y = np.broadcast_to(profile[:, 1:], r.shape).copy()
        if lift is not None:
            y[-1] += lift
        p = np.stack([np.cos(a) * r, y, np.sin(a) * r], -1).reshape(-1, 3)
        rows = len(profile)
        tris = np.array([(k * w + s, k * w + s + 1, (k + 1) * w + s, k * w + s + 1, (k + 1) * w + s + 1, (k + 1) * w + s) for k in range(rows - 1) for s in range(sides)]).reshape(-1, 3)
        cross = np.cross(p[tris[:, 1]] - p[tris[:, 0]], p[tris[:, 2]] - p[tris[:, 0]])
        n = np.zeros_like(p)
        for k in range(3):
            np.add.at(n, tris[:, k], cross)
        n = n.reshape(rows, w, 3)
        n[:, 0] = n[:, -1] = n[:, 0] + n[:, -1]
        n = unit(n.reshape(-1, 3))
        outward = unit(p * [1, 0, 1])
        if np.sum(n * outward) < 0:
            n = -n
        uv = np.stack([np.tile(a, rows) * profile[:, 0].max() / 1.6, p[:, 1] / 1.6], 1) + self.rng.random(2)
        p, n = p @ turn.T + origin, n @ turn.T
        self.add(p, n, uv, self.weather(p, n), oriented(p, n, tris))


    def cap(self, r, y, origin, up, turn=np.eye(3), ragged=0.0, sides=24, flute=0.09):
        """The flat or broken end of a drum."""
        a = np.linspace(0, 2 * np.pi, sides, endpoint=False)
        ring = r * (1 - flute * (np.arange(sides) % 2))
        rough = np.cos(a - 1) * ragged + self.rng.uniform(-0.3, 0.3, sides) * ragged
        p = np.concatenate([[[0, y - ragged * 0.4, 0]], np.stack([np.cos(a) * ring, y + rough, np.sin(a) * ring], 1)]) @ turn.T + origin
        n = np.broadcast_to(turn @ (UP * up), p.shape)
        flat = np.concatenate([[[0, 0]], np.stack([np.cos(a), np.sin(a)], 1) * r / 1.6]) + self.rng.random(2)
        self.add(p, n, flat, self.weather(p, n), oriented(p, n, [(0, k + 1, (k + 1) % sides + 1) for k in range(sides)]))
        return np.append(rough, rough[0])


def ragged_top(points):
    points = np.array(points)
    return lambda u: np.interp(u, points[:, 0], points[:, 1])


def wall(m, place, start, end, thick, top, openings=(), foot=-0.35):
    """Coursed stone from `start` to `end`. `openings` give the half-width to leave clear at a height."""
    rng, y = m.rng, foot
    while y < 10:
        high = rng.uniform(0.30, 0.44)
        cuts, u = [start], start + rng.uniform(0.3, 0.8)
        while u < end - 0.25:
            cuts.append(u)
            u += rng.uniform(0.45, 0.95)
        spans = list(zip(cuts, cuts[1:] + [end]))
        for middle, half in openings:
            clear = max(half(y + 0.02), half(y + high - 0.02), half(y + high / 2))
            if clear > 0:
                spans = [s for a, b in spans for s in ((a, min(b, middle - clear)), (max(a, middle + clear), b))]
        for a, b in spans:
            if b - a < 0.1 or top((a + b) / 2) + rng.uniform(-0.12, 0.12) < y + high:
                continue
            depth = thick / 2 + rng.uniform(-0.03, 0.04)
            m.hexa([place(a if not c[0] else b, y + c[1] * high, -depth if not c[2] else depth) for c in CORNERS])
        y += high


def arch(m, place, centre, spring, radius, offset, ring, depth, count, keep=lambda k, side: True):
    """Voussoirs of a pointed arch; an offset of zero makes it round."""
    last = np.arccos(offset / radius)
    for side in (1, -1):
        for k in range(count):
            if not keep(k, side):
                continue
            t0, t1 = last * k / count, last * (k + 1) / count
            q = []
            for c in CORNERS:
                t, r = (t1 if c[0] else t0), radius + ring * c[1]
                q.append(place(centre + side * (np.cos(t) * r - offset), spring + np.sin(t) * r, depth * (2 * c[2] - 1)))
            m.hexa(q)


def column(m, x, z, height, capital=False, r=0.36):
    m.box((x, 0.10, z), (1.08, 0.36, 1.08))
    m.lathe([(0.50, 0.26), (0.53, 0.33), (0.50, 0.40), (0.42, 0.43), (0.45, 0.48), (0.43, 0.53), (0.37, 0.55)], (x, 0, z))
    y = 0.55
    while y < height - 0.05:
        top = min(y + m.rng.uniform(0.6, 0.85), height)
        broken = top == height and not capital
        shift = m.rng.uniform(-0.02, 0.02, 2)
        rows = [(r * 0.955, y), (r, y + 0.025), (r * 0.99, top - 0.025), (r * 0.945, top)]
        foot = (x + shift[0], 0, z + shift[1])
        m.lathe(rows, foot, 24, 0.09, lift=m.cap(rows[-1][0], top, foot, 1, ragged=0.09) if broken else None)
        y = top
    if capital:
        m.lathe([(0.37, y), (0.42, y + 0.05), (0.38, y + 0.09), (0.40, y + 0.18), (0.50, y + 0.34), (0.56, y + 0.38)], (x, 0, z))
        m.box((x, y + 0.47, z), (1.10, 0.20, 1.10))
    return y + 0.57


def drum(m, x, z, length, yaw, r=0.35):
    c, s = np.cos(yaw), np.sin(yaw)
    lying = np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]]) @ np.array([[0, 1, 0], [-1, 0, 0], [0, 0, 1]])
    at = (x, r * 0.93, z)
    m.lathe([(r * 0.95, 0), (r, 0.03), (r, length - 0.03), (r * 0.95, length)], at, 24, 0.09, lying)
    m.cap(r * 0.95, 0, at, -1, lying)
    m.cap(r * 0.95, length, at, 1, lying)


def climb(leaf, rng, place, start, reach, allowed, count, out):
    """Ivy: stems wander up from a foot, and a spray of leaves covers each step."""
    for _ in range(count):
        u, y, heading = start + rng.normal() * 0.45, 0.0, np.pi / 2 + rng.normal() * 0.35
        for step in range(int(reach * rng.uniform(0.4, 1.0) / 0.13)):
            heading += rng.normal() * 0.28 + (np.pi / 2 - heading) * 0.08
            u, y = u + np.cos(heading) * 0.13, y + np.sin(heading) * 0.13
            if not allowed(u, y):
                break
            half = rng.uniform(0.13, 0.22) * (1 - 0.35 * step * 0.13 / reach)
            spin, lift = rng.random() * 6.28, rng.uniform(0.05, 0.17)
            at = np.array([u + rng.normal() * 0.09, y + rng.normal() * 0.06])
            corner = np.array([(np.cos(spin + k * np.pi / 2), np.sin(spin + k * np.pi / 2)) for k in range(4)]) * half * 1.41 + at
            tilt = rng.normal(size=2) * 0.35
            p = np.array([place(a, b, out + lift + (a - at[0]) * tilt[0] + (b - at[1]) * tilt[1]) for a, b in corner])
            normal = unit(place(0, 0, 1) - place(0, 0, 0) + UP * 0.45 + rng.normal(size=3) * 0.25)
            top = rng.integers(2) * 0.5
            leaf.add(p, normal, [(0, top + 0.5), (0.5, top + 0.5), (0.5, top), (0, top)], rng.uniform(0.45, 0.85) * np.ones(4), [0, 1, 2, 0, 2, 3])


def sanctuary():
    m, leaf, solid = Masonry(11), Part(), []
    rng = m.rng
    front = lambda u, y, d: np.array([u, y, FRONT + d])  # noqa: E731

    # The gable: a pointed doorway under a round window, its right shoulder fallen away.
    gable = ragged_top([(-5, 5.4), (-4.2, 6.0), (-2.5, 7.7), (-0.7, 9.3), (0.1, 9.0), (0.8, 7.7), (1.45, 7.2), (1.8, 5.8), (2.7, 5.1), (3.3, 3.9), (4.2, 3.1), (5, 2.0)])
    door, radius, spring, eye, eye_y = 1.35, 2.0, 2.3, 0.95, 6.25
    offset = radius - door

    def doorway(y):
        r = radius + 0.08
        return door + 0.08 if y < spring else (np.sqrt(r * r - (y - spring) ** 2) - offset if y - spring < np.sqrt(r * r - offset * offset) else 0)

    def window(y):
        return np.sqrt(max((eye + 0.07) ** 2 - (y - eye_y) ** 2, 0))
    wall(m, front, -5, 5, 0.9, gable, [(0, doorway), (0, window)])
    arch(m, front, 0, spring, radius, offset, 0.46, 0.56, 7)
    arch(m, front, 0, spring, radius - 0.2, offset, 0.24, 0.26, 9)
    for side in (1, -1):
        y = -0.1
        while y < spring - 0.02:
            high = min(rng.uniform(0.34, 0.5), spring - y)
            wide = rng.uniform(0.40, 0.56)
            m.box((side * (door + wide / 2), y + high / 2, FRONT), (wide, high, 1.12))
            m.box((side * (door - 0.08), y + high / 2, FRONT), (0.24, high, 0.52))
            y += high
        m.lathe([(0.20, 0), (0.20, 0.12), (0.13, 0.2), (0.12, 1.0), (0.13, 1.06), (0.12, 1.12), (0.12, 1.98), (0.21, 2.2), (0.21, 2.3)], (side * (door + 0.22), 0, FRONT + 0.68), 12)
    for k in range(16):
        t0, t1 = k * np.pi / 8, (k + 1) * np.pi / 8
        middle = np.array([np.cos((t0 + t1) / 2), np.sin((t0 + t1) / 2)]) * 1.3
        if gable(middle[0]) + 0.25 > eye_y + middle[1]:
            m.hexa([front(np.cos(t1 if c[0] else t0) * (eye + 0.4 * c[1]), eye_y + np.sin(t1 if c[0] else t0) * (eye + 0.4 * c[1]), 0.56 * (2 * c[2] - 1)) for c in CORNERS])
    for k in range(8):                          # what is left of the window's tracery
        t0, t1, a = k * np.pi / 4, (k + 1) * np.pi / 4, k * np.pi / 4 + np.pi / 8
        if k in (0, 1):
            continue
        m.hexa([front(np.cos(t1 if c[0] else t0) * (0.27 + 0.1 * c[1]), eye_y + np.sin(t1 if c[0] else t0) * (0.27 + 0.1 * c[1]), 0.1 * (2 * c[2] - 1)) for c in CORNERS], 0.015, 0.004)
        if k != 6:
            along, across = np.array([np.cos(a), np.sin(a)]), np.array([-np.sin(a), np.cos(a)])
            m.hexa([front(*(along * (0.35 + 0.64 * c[0]) + across * 0.055 * (2 * c[1] - 1) + [0, eye_y]), 0.09 * (2 * c[2] - 1)) for c in CORNERS], 0.015, 0.004)
    for u in np.arange(-4.5, 4.6, 1.0):         # the string course between door and window
        if gable(u) > 5.1:
            m.box((u, 4.80, FRONT + 0.02), (0.99, 0.17, 1.16), bevel=0.05)
    for side, tall in ((-1, 4.7), (1, 2.1)):    # buttresses
        y = -0.3
        while y < tall:
            high, deep = rng.uniform(0.34, 0.46), 1.15 if y < 2.3 else 0.65
            m.box((side * 4.45, y + high / 2, FRONT + 0.4 + deep / 2), (0.92, high, deep))
            y += high
        solid.append(((side * 4.45, tall / 2, FRONT + 0.9), (0.92, tall, 1.1)))

    # Side walls, tallest where they meet the gable.
    sides = {-1: [(0, 4.5), (2.7, 4.1), (3.5, 2.7), (5, 1.9), (7, 1.2), (8.5, 0.95), (10, 0.35)], 1: [(0, 2.3), (1.4, 1.9), (2.6, 0.9), (4.6, 1.2), (6, 0.55), (8, 0.55), (9.4, 0.2)]}
    for side, points in sides.items():
        place = lambda u, y, d, s=side: np.array([s * 5.68, y, FRONT + 0.4 + u]) + [-s * d, 0, 0]  # noqa: E731
        lancet = lambda y: 0.36 if 1.3 < y < 2.7 else (np.sqrt(max(0.36 ** 2 - (y - 2.7) ** 2, 0)) if y >= 2.7 else 0)  # noqa: E731
        wall(m, place, 0, points[-1][0], 0.58, ragged_top(points), [(1.7, lancet)] if side < 0 else [])
        if side < 0:
            arch(m, place, 1.7, 2.7, 0.34, 0.0, 0.24, 0.34, 4)
        for (a, high), (b, low) in zip(points, points[1:]):
            tall = max((high + low) / 2, 0.3)
            solid.append(((side * 5.68, tall / 2, FRONT + 0.4 + (a + b) / 2), (0.58, tall, b - a)))

    # The colonnade: two west columns still carry their arch.
    head = column(m, -4, -2.6, 3.3, True)
    column(m, -4, 0.4, 3.3, True)
    column(m, -4, 3.4, 1.5)
    column(m, 4, -2.6, 3.3, True)
    column(m, 4, 0.4, 2.2)
    column(m, 4, 3.4, 0.95)
    solid += [((x, h / 2, z), (0.8, h, 0.8)) for x, z, h in ((-4, -2.6, 4), (-4, 0.4, 4), (-4, 3.4, 1.5), (4, -2.6, 4), (4, 0.4, 2.2), (4, 3.4, 0.95))]
    aisle = lambda u, y, d: np.array([-4 + d, y, u])  # noqa: E731
    arch(m, aisle, -1.1, head, 1.12, 0.0, 0.42, 0.36, 6)
    arch(m, aisle, 1.9, head, 1.12, 0.0, 0.42, 0.36, 6, lambda k, side: side < 0 and k < 2)
    round_arch = lambda y: np.sqrt(max(1.2 ** 2 - (y - head) ** 2, 0))  # noqa: E731
    wall(m, aisle, -3.0, 0.75, 0.6, ragged_top([(-3, 6.3), (-2.2, 6.2), (-1.4, 5.9), (-0.6, 5.9), (0.1, 5.3), (0.75, 4.6)]), [(-1.1, round_arch)], head)

    # The relic's frame, over the box colliders the scene gives it.
    for x in (1.3, 3.1):
        m.hexa([(x + (0.19 - 0.04 * c[1]) * (2 * c[0] - 1), 2.14 * c[1], 2 + (0.23 - 0.04 * c[1]) * (2 * c[2] - 1)) for c in CORNERS], 0.05)
    m.box((2.2, 2.28, 2), (2.45, 0.3, 0.42), bevel=0.06)

    # Flagstones, worn through to earth in places.
    z, m.damp = -4.9, 0.35
    while z < 5.9:
        deep, x = rng.uniform(0.6, 0.95), -5.35
        while x < 5.3:
            wide = min(rng.uniform(0.6, 1.25), 5.4 - x)
            edge = max(abs(x + wide / 2) / 5.4, (z + 5) / 11)
            if wide > 0.3 and rng.random() > 0.05 + 0.45 * edge ** 5:
                m.box((x + wide / 2, FLOOR - 0.07 + rng.uniform(-0.006, 0.006), z + deep / 2), (wide - 0.045, 0.14, deep - 0.045), rng.normal(size=3) * [0.006, 0.012, 0.006], 0.025, 0.02)
            x += wide
        z += deep
    m.damp = 1.0
    solid.append(((0, FLOOR - 0.1, 0.5), (10.8, 0.2, 10.8)))

    # What fell: drums beside the west columns, and the gable's shoulder behind and to the right.
    for x, z, length, yaw in ((-3.1, 2.0, 0.8, 0.5), (-2.9, 4.4, 0.7, -0.9), (4.6, 5.0, 0.75, 0.2)):
        drum(m, x, z, length, yaw)
        solid.append(((x + np.cos(yaw) * length / 2, 0.33, z - np.sin(yaw) * length / 2), (0.65, 0.66, 0.65)))
    lowest = ground()
    for k in range(64):
        x, z = [(rng.normal(3.4, 1.3), rng.normal(-4.1, 0.5)), (rng.normal(3.6, 1.7), rng.normal(-7.2, 0.8)), (rng.choice([-1, 1]) * rng.uniform(6.2, 7.6), rng.uniform(-5, 4)), (rng.choice([-1, 1]) * rng.uniform(4.6, 5.2), rng.uniform(-4, 5))][k % 4]
        size = rng.uniform(0.16, 0.5) * np.array([1.3, 0.8, 1.0])
        floor = max(lowest(x + COURT[0], z + COURT[2], 0.1), 0.03)
        m.box((x, floor + size[1] * 0.32, z), size, rng.normal(size=3) * [0.25, 3, 0.25], 0.04, 0.035)

    shut = lambda u, y: y > gable(u) + 0.1 or abs(u) < doorway(y) + 0.3 or (u * u + (y - eye_y) ** 2) < 1.2  # noqa: E731
    climb(leaf, rng, front, -3.6, 7.2, lambda u, y: not shut(u, y) and u > -5.0, 13, 0.46)
    climb(leaf, rng, front, 2.6, 4.2, lambda u, y: not shut(u, y) and u < 5.0, 7, 0.46)
    west = lambda u, y, d: np.array([-5.68 + d, y, FRONT + 0.4 + u])  # noqa: E731
    climb(leaf, rng, west, 3.6, 3.4, lambda u, y: y < np.interp(u, *np.array(sides[-1]).T) + 0.05 and (abs(u - 1.7) > 0.6 or y < 1.2), 9, 0.30)
    climb(leaf, rng, lambda u, y, d: np.array([-4 + d, y, u]), -2.75, 5.6, lambda u, y: abs(u + 2.75) < 0.38 or y > head + 1.2 and -3 < u < 0.4 and y < 6.1, 8, 0.36)
    solid += [((-3.2, 2.7, FRONT), (3.7, 5.6, 0.9)), ((3.2, 1.8, FRONT), (3.7, 3.8, 0.9)), ((0, 5.7, FRONT), (2.8, 2.6, 0.9))]
    return (leaf, m), solid


def marker():
    """A lone broken column with ivy, for the trailhead and the coastal lookout."""
    m, leaf = Masonry(4), Part()
    column(m, 0, 0, 2.1)
    for k, (x, z, s) in enumerate(((0.75, 0.3, 0.3), (-0.6, 0.55, 0.22), (0.3, -0.8, 0.26))):
        m.box((x, s * 0.25, z), (s * 1.3, s * 0.8, s), (0.2, k * 1.3, 0.15), 0.04, 0.03)
    for a in (0.4, 1.3, 2.4):
        side, out = np.array([-np.sin(a), 0, np.cos(a)]), np.array([np.cos(a), 0, np.sin(a)])
        climb(leaf, m.rng, lambda u, y, d, s=side, o=out: s * u + UP * y + o * d, 0, 1.9, lambda u, y: abs(u) < 0.24 and y < 2.0, 3, 0.33)
    return leaf, m


def stone_texture(size=512):
    """Weathered limestone: mottling, pits, lichen and hairline cracks. Tiles both ways."""
    rng = np.random.default_rng(2)
    f = np.hypot(np.fft.fftfreq(size)[:, None], np.fft.fftfreq(size)[None]) * size

    def noise(low, high, slope):
        """Random detail between two frequencies; made in the frequency domain, so it wraps."""
        gain = np.where((f >= low) & (f <= high), np.maximum(f, 1) ** -slope, 0)
        x = np.fft.ifft2(np.fft.fft2(rng.normal(size=(size, size))) * gain).real
        return x / x.std()
    large, fine = noise(1, 12, 1.0), noise(12, 180, 0.9)
    pits = np.clip(noise(20, 70, 0.4) - 1.7, 0, 1)
    crack = np.clip(1 - np.abs(noise(2, 9, 1.4)) * 38, 0, 1) * (noise(1, 4, 0.5) > 0.3)
    height = large * 0.10 + fine * 0.11 - pits * 0.8 - crack * 0.7
    colour = np.array([0.74, 0.68, 0.59]) * (1 + 0.075 * large + 0.05 * fine - 0.35 * pits - 0.45 * crack)[..., None]
    lichen = np.clip((noise(4, 30, 0.8) - 1.5) * 1.6, 0, 0.55)[..., None]
    colour = colour * (1 - lichen) + np.array([0.72, 0.70, 0.50]) * lichen
    dx, dy = np.roll(height, -1, 1) - np.roll(height, 1, 1), np.roll(height, -1, 0) - np.roll(height, 1, 0)
    n = unit(np.stack([-dx * 1.6, dy * 1.6, np.ones_like(height)], -1))
    return Image.fromarray((np.clip(colour, 0, 1) * 255).astype(np.uint8)), Image.fromarray(((n * 0.5 + 0.5) * 255).astype(np.uint8))


def write_collision(path, boxes):
    p, tris = [], []
    faces = [(0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3)]
    for centre, size in boxes:
        # Without a size, `centre` holds the eight corners of a sloping block.
        q = np.asarray(centre) if size is None else (CORNERS - 0.5) * size + centre
        centre = q.mean(0)
        for a, b, c, d in faces:
            assert np.cross(q[b] - q[a], q[c] - q[a]) @ (q[a] + q[c] - 2 * centre) > 0, "collision face points inwards"
            tris += [len(p) * 8 + k for k in (a, b, c, a, c, d)]
        p.append(q)
    p, tris = np.concatenate(p).astype("<f4"), np.array(tris, "<u4")
    data = base64.b64encode(p.tobytes() + tris.tobytes()).decode()
    path.write_text(json.dumps({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
                                "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "indices": 1}]}],
                                "accessors": [{"bufferView": 0, "componentType": 5126, "count": len(p), "type": "VEC3", "min": p.min(0).tolist(), "max": p.max(0).tolist()},
                                              {"bufferView": 1, "componentType": 5125, "count": len(tris), "type": "SCALAR"}],
                                "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": p.nbytes}, {"buffer": 0, "byteOffset": p.nbytes, "byteLength": tris.nbytes}],
                                "buffers": [{"byteLength": p.nbytes + tris.nbytes, "uri": "data:application/octet-stream;base64," + data}]}) + "\n", encoding="utf-8", newline="\n")


def main():
    models = ASSETS / "models"
    parts, solid = sanctuary()
    for name, pair in {"ruins": parts, "ruin-column": marker()}.items():
        p, n = np.concatenate(pair[1].p), np.concatenate(pair[1].n)
        assert np.isfinite(p).all() and np.isfinite(n).all(), name
        write_glb(models / "sanctuary" / f"{name}.glb", pair)
    for (x, _, z), (w, h, d) in solid:
        assert h == 0.2 or abs(x) - w / 2 > 1.3 or z < FRONT + 0.5, "collision in the walking lane"
    write_collision(models / "sanctuary-ruin-collision.gltf", solid)
    colour, normal = stone_texture()
    colour.save(ASSETS / "textures" / "ruin-stone.png", optimize=True)
    normal.save(ASSETS / "textures" / "ruin-stone-normal.png", optimize=True)


if __name__ == "__main__":
    main()
