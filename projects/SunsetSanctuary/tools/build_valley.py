"""Shapes the whole valley: meadow, cliffs, shore, trails, pond and what stands on them.

    python projects/SunsetSanctuary/tools/build_valley.py

Everything is cut from one height function, `surface`: the ground meshes, their collision, where
grass may grow and the height of every rock, tree and plant. Run build_ruins.py first.
"""
import base64
import json
import re

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

from build_ruins import CORNERS, Masonry, arch, climb, column, ragged_top, wall, write_collision
from build_trees import ASSETS, UP, Part, plant, unit, write_glb

MODELS = ASSETS / "models"
WEST, EAST, NORTH, SOUTH = -90.0, 80.0, -80.25, 80.0
# The mountain (north of EDGE) needs a finer grid than the meadow.
EDGE, STEP, FINE = -36.0, 1.0, 0.75
SHRINE, FLOOR, RADIUS = np.array([26.5, -56.0]), 10.0, 4.3
PATH = np.array([(26.1, -40.4), (30.0, -42.3), (34.4, -44.6), (35.4, -46.9), (32.5, -48.7), (26.5, -49.2), (21.0, -49.4), (18.6, -51.2), (19.4, -54.2), (22.6, -55.7)])
POND, BRIDGE = np.array([-30.0, 42.0]), np.array([-30.0, 38.0])
LOOKOUT, GLADE, GEM = np.array([-47.0, 25.0]), np.array([46.0, -25.0]), np.array([44.0, -35.0])
# Level ground: centre, radius, where it has blended out, height.
PADS = [((-5.0, -17.0), 11.5, 21.0, 0.0), ((3.0, 34.0), 2.5, 9.0, 0.9), (LOOKOUT, 4.8, 9.0, 1.15), (GLADE, 5.0, 9.5, 0.35)]
ROUTES = [
    [(3.0, 36.0), (2.4, 30.0), (-1.0, 22.0), (-0.5, 13.0), (-4.5, 2.0), (-5.0, -10.3)],
    [(-1.0, 22.0), (-9.0, 27.0), (-17.0, 30.5), (-22.5, 38.0), (-37.5, 38.0), (-42.0, 31.5), (-44.4, 25.1)],
    [(-0.5, 13.0), (9.0, 9.0), (21.0, 10.5), (33.0, 6.0), (41.0, -4.0), (44.5, -13.0), (46.1, -22.3)],
    [(44.5, -13.0), (50.5, -18.0), (52.3, -26.0), (50.0, -34.0), (44.0, -39.6), (35.0, -40.6), (26.1, -40.4)],
]
WATER = -0.1


def smooth(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


LATTICE = np.random.default_rng(21).random((256, 256))


def noise(x, z, size, shift=0):
    """Smooth value noise from 0 to 1, with features about `size` metres across."""
    x, z = np.asarray(x) / size + 37.2 + shift, np.asarray(z) / size + 91.7 + shift * 3
    i, k = np.floor(x).astype(int), np.floor(z).astype(int)
    u, w = smooth(0, 1, x - i), smooth(0, 1, z - k)
    at = lambda a, b: LATTICE[(i + a) % 256, (k + b) % 256]  # noqa: E731
    return (at(0, 0) * (1 - u) + at(1, 0) * u) * (1 - w) + (at(0, 1) * (1 - u) + at(1, 1) * u) * w


def ridge(x, z, size, shift):
    return (1 - np.abs(2 * noise(x, z, size, shift) - 1)) ** 2


def rounded(points, rounds=3):
    """Cuts the corners off a polyline (Chaikin), keeping its ends."""
    for _ in range(rounds):
        a, b = points[:-1], points[1:]
        points = np.concatenate([points[:1], np.stack([a * 0.75 + b * 0.25, a * 0.25 + b * 0.75], 1).reshape(-1, 2), points[-1:]])
    return points


TRAIL = rounded(PATH)
ALONG = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(TRAIL, axis=0), axis=1))])
TRACKS = [rounded(np.array(r)) for r in ROUTES]


def nearest(x, z, line=TRAIL):
    """Distance to a line, and how far along it."""
    p = np.stack([np.asarray(x, float), np.asarray(z, float)], -1)[..., None, :]
    a, d = line[:-1], np.diff(line, axis=0)
    t = np.clip(((p - a) * d).sum(-1) / (d * d).sum(-1), 0, 1)
    far = np.linalg.norm(a + t[..., None] * d - p, axis=-1)
    k = far.argmin(-1)
    pick = lambda q: np.take_along_axis(q, k[..., None], -1)[..., 0]  # noqa: E731
    long = np.linalg.norm(d, axis=1)
    return pick(far), np.concatenate([[0], np.cumsum(long)])[k] + pick(t) * long[k]


def track(x, z):
    """Distance to the closest trail."""
    return np.min([nearest(x, z, line)[0] for line in TRACKS], axis=0)


def shore(x, z):
    """Like x, but bent so that the coast wanders: the waterline is near -57."""
    return x + 2.6 * np.sin(z * 0.065 + 0.8) + 1.4 * np.sin(z * 0.17 + 2) + 2.4 * (noise(x * 0.3, z, 9, 14) - 0.5)


def pond(x, z):
    """Distance from the middle of the pond, bent so that its bank wanders: the waterline is near 6."""
    return np.hypot((x - POND[0]) / 1.15, z - POND[1]) + 2.2 * (noise(x, z, 5, 15) - 0.5)


def base(x, z):
    """The ground before any cliffs are cut, and how much of its height is mountain."""
    u = shore(x, z)
    rise = smooth(-35, -60, z)
    peaks = sum(a * np.exp(-((x - px) / wx) ** 2 - ((z - pz) / wz) ** 2) for px, pz, wx, wz, a in
                ((-34.0, -75.0, 18.0, 22.0, 28.0), (0.0, -76.0, 21.0, 24.0, 31.0), (38.0, -73.0, 19.0, 22.0, 29.0)))
    wild = rise * (peaks + 1.5 + 1.4 * np.abs(np.sin(x * 0.14 + z * 0.09)))
    # Lower cliffs close the valley to the east and south, so it never ends in mid air.
    out = np.maximum(x - 64, z - 65) + 7 * (noise(x, z, 17, 16) - 0.5)
    wild = np.maximum(wild, smooth(0, 9, out) * (7.5 + 6 * noise(x, z, 22, 17))) * smooth(-70, -48, u)
    knolls = 0.35 + 2.4 * noise(x, z, 27, 18) + 0.6 * (noise(x, z, 9, 19) - 0.5)
    sand = np.interp(u, [-90, -76, -64, -57, -51, -47, -43], [-5, -3.4, -1.0, WATER, 0.5, 1.0, 0.8]) + 0.35 * (noise(x, z, 6, 20) - 0.5) * smooth(-58, -50, u)
    land = sand + (knolls - sand) * smooth(-49, -39, u)
    r = pond(x, z)
    bowl = np.interp(r, [0, 3, 6, 7.5, 12], [-1.3, -1.1, -0.05, 0.28, 0.4])
    land = bowl + (land - bowl) * smooth(7.5, 14, r)
    for (px, pz), inner, outer, high in PADS:
        land = high + (land - high) * smooth(inner, outer, np.hypot(x - px, z - pz))
    return land + wild, wild


START = float(base(*PATH[0])[0]) + 0.05


def climbed(s):
    """The mountain path's height after `s` metres: a steady climb, level at both ends."""
    return START + (FLOOR - START) * np.interp(s / ALONG[-1], [0, 0.04, 0.95, 1], [0, 0.01, 1, 1])


def surface(x, z):
    """Height, then how much of the ground is stone, trodden and sand (0 to 1)."""
    x, z = np.asarray(x, float), np.asarray(z, float)
    old, wild = base(x, z)
    rock = smooth(1.0, 3.6, wild + (noise(x, z, 6, 5) - 0.5) * 3.2) * smooth(0.3, 1.2, wild)
    bent_x, bent_z = x + 5 * noise(x, z, 14, 1), z + 5 * noise(x, z, 14, 2)
    crag = 7.5 * ridge(bent_x, bent_z, 19, 3) + 3.4 * ridge(bent_x, bent_z, 8, 4) + 1.2 * noise(x, z, 3.2, 6) - 3.4
    h = old + rock * smooth(0, 13, wild) * crag
    bend = h / 3.6 + 0.9 * noise(x, z, 24, 7) + 0.25 * noise(x, z, 5, 8)
    level = np.floor(bend)
    cliffs = h + (level + smooth(0.56, 0.84, bend - level) - bend) * 3.6
    h = h + (cliffs - h) * 0.9 * rock * smooth(2, 6, h)
    far, s = nearest(x, z)
    on_path = 1 - smooth(1.05, 2.3, far)
    h = h + (climbed(s) - h) * on_path
    court = 1 - smooth(RADIUS, RADIUS + 1.3, np.hypot(x - SHRINE[0], z - SHRINE[1]))
    trod = np.maximum(on_path, court)
    rock = np.maximum(rock, trod * smooth(1, 2, wild))
    sand = smooth(-43, -48, shore(x, z) + 3.4 * (noise(x, z, 5, 21) - 0.5)) * (1 - rock)
    mud = 1 - smooth(6.3, 7.4, pond(x, z) + 1.2 * (noise(x, z, 2.5, 22) - 0.5))
    return h + (FLOOR - h) * court, rock, trod, np.maximum(sand, mud)


def height(x, z):
    """The height of the ground's triangles, which is what things have to stand on."""
    x, z = np.asarray(x, float), np.asarray(z, float)
    step = np.where(z < EDGE, FINE, STEP)
    i, k = (x - EAST) / step, (z - EDGE) / step
    a, b = np.floor(i), np.floor(k)
    u, w = i - a, k - b
    at = lambda m, n: level((a + m) * step + EAST, (b + n) * step + EDGE)  # noqa: E731
    near, far = u + w <= 1, at(1, 0) + at(0, 1)
    return np.where(near, at(0, 0) * (1 - u - w) + at(1, 0) * u + at(0, 1) * w, at(1, 1) * (u + w - 1) + at(1, 0) * (1 - w) + at(0, 1) * (1 - u)) + far * 0


def level(x, z):
    """`surface`, with the two grids' shared edge made of the same straight lines."""
    h, seam = surface(x, z)[0], np.abs(z - EDGE) < 1e-6
    a = np.floor(x)
    return np.where(seam, surface(a, z)[0] * (1 - x + a) + surface(a + 1, z)[0] * (x - a), h)


def slope(x, z, d=0.4):
    gx = (surface(x + d, z)[0] - surface(x - d, z)[0]) / (2 * d)
    gz = (surface(x, z + d)[0] - surface(x, z - d)[0]) / (2 * d)
    return unit(np.stack([-gx, np.ones_like(gx), -gz], -1))


def grids():
    """Points and triangles of the mountain's grid, then the meadow's."""
    for step, z0, z1 in ((FINE, NORTH, EDGE), (STEP, EDGE, SOUTH)):
        x, z = EAST - np.arange(int((EAST - WEST) / step) + 1)[::-1] * step, np.arange(z0, z1 + step / 2, step)
        gx, gz = (a.ravel() for a in np.meshgrid(x, z))
        w = len(x)
        q = (np.arange(len(z) - 1)[:, None] * w + np.arange(w - 1)).ravel()
        yield gx, gz, np.concatenate([np.stack([q, q + w, q + 1], 1), np.stack([q + 1, q + w, q + w + 1], 1)])


def compact(columns, tris):
    used, tris = np.unique(tris, return_inverse=True)
    return [c[used] for c in columns], tris.reshape(-1, 3)


KINDS = {"POSITION": "VEC3", "NORMAL": "VEC3", "TEXCOORD_0": "VEC2", "COLOR_0": "VEC3"}


def load(name):
    doc = json.loads((MODELS / name).read_text(encoding="utf-8"))
    mesh, raw = doc["meshes"][0]["primitives"][0], base64.b64decode(doc["buffers"][0]["uri"].split(",")[1])

    def read(index):
        a = doc["accessors"][index]
        view = doc["bufferViews"][a["bufferView"]]
        width = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[a["type"]]
        kind = {5123: "<u2", 5125: "<u4", 5126: "<f4"}[a["componentType"]]
        return np.frombuffer(raw, kind, a["count"] * width, view.get("byteOffset", 0) + a.get("byteOffset", 0)).reshape(-1, width)
    return {k: read(i) for k, i in mesh["attributes"].items()}, read(mesh["indices"]).reshape(-1, 3)


def save(name, columns, tris):
    blob, views, accessors = b"", [], []
    for key, a in [*columns.items(), ("", tris.reshape(-1, 1))]:
        a = np.asarray(a, "<f4" if key else "<u4")
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": a.nbytes, "target": 34962 if key else 34963})
        accessors.append({"bufferView": len(views) - 1, "componentType": 5126 if key else 5125, "count": len(a), "type": KINDS.get(key, "SCALAR")}
                         | ({"min": a.min(0).tolist(), "max": a.max(0).tolist()} if key == "POSITION" else {}))
        blob += a.tobytes()
    doc = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
           "meshes": [{"primitives": [{"attributes": {k: i for i, k in enumerate(columns)}, "indices": len(columns)}]}],
           "accessors": accessors, "bufferViews": views, "buffers": [{"byteLength": len(blob), "uri": "data:application/octet-stream;base64," + base64.b64encode(blob).decode()}]}
    (MODELS / name).write_text(json.dumps(doc) + "\n", encoding="utf-8", newline="\n")
    print(f"{name}: {len(tris):,} triangles")


def join(name, pieces):
    """Saves several (columns, triangles) pieces as one mesh."""
    start = np.cumsum([0] + [len(c[0]) for c, _ in pieces])
    save(name, {k: np.concatenate([c[i] for c, _ in pieces]) for i, k in zip(range(len(pieces[0][0])), KINDS)}, np.concatenate([t + s for (_, t), s in zip(pieces, start)]))


def sunk(share):
    """Two kinds of ground overlap; the lesser one dips under the other along a ragged line."""
    return 0.3 * (1 - smooth(0.2, 0.5, share))


def ground():
    """The meadow, sand and stone meshes, their collision and the grass mask."""
    meadow, sand, bare, solid, stone = [], [], [], [], Part()
    for x, z, cells in grids():
        h, n = level(x, z), slope(x, z, 0.25)
        _, rock, trod, beach = surface(x, z)
        p = np.stack([x, h, z], 1)
        solid.append(compact([p], cells[(h[cells] > -2).any(1)]))
        green = (1 - rock) * (1 - beach)
        worn = np.minimum(track(x, z) / 2.6, np.hypot(x + 5, z + 18) / 11)
        # The grass reads its density, height and dryness from these colours.
        grass = np.stack([0.94 * smooth(0.15, 0.7, worn), 0.42 + 0.55 * noise(x, z, 12, 23) * smooth(0.2, 1, worn),
                          0.12 + 0.5 * noise(x, z, 17, 24) ** 1.5 + 0.35 * smooth(-36, -46, shore(x, z))], 1)
        down = lambda share: p - np.outer(sunk(share), UP)  # noqa: E731
        meadow.append(compact([down(green), n, np.stack([x, z], 1) / 4, np.clip(grass, 0, 1)], cells[(green[cells] > 0.05).any(1)]))
        wet = smooth(0.55, 0.05, h - WATER)[:, None]
        tone = (0.80 + 0.24 * noise(x, z, 7, 25) + 0.10 * noise(x, z, 1.7, 26))[:, None] * (1 - 0.45 * wet)
        sand.append(compact([down(beach), n, np.stack([x + z * 0.3, z - x * 0.3], 1) / 5.5, tone * [1, 0.97, 0.92]], cells[(beach[cells] > 0.05).any(1)]))
        rocky = cells[(rock[cells] > 0.05).any(1)]
        cliff(stone, down(rock), n, h, trod, rocky)
        bare.append(compact([p], cells[(np.maximum(np.maximum(rock, beach) * 1.25, trod)[cells] > 0.6).any(1) & (green[cells] > 0.05).any(1)]))
    join("sanctuary-terrain.gltf", meadow)
    join("sanctuary-beach.gltf", sand)
    join("sanctuary-ground-collision.gltf", solid)
    # Grass also keeps off the trails, the paving and the ruins' floor.
    court, floor = load("sanctuary-courtyard.gltf")
    bare.append(([court["POSITION"]], floor))
    for line in TRACKS:
        bare.append(ribbon(line, (-0.85, 0.85), lambda p, *_: p))
    for middle, r in ((LOOKOUT, 3.7), (GLADE, 3.7), (GEM, 0.9)):
        a = np.linspace(0, 2 * np.pi, 25)
        q = np.concatenate([[middle], middle + r * np.stack([np.sin(a), np.cos(a)], 1)])
        bare.append(([np.stack([q[:, 0], height(q[:, 0], q[:, 1]), q[:, 1]], 1)], np.array([(0, k, k + 1) for k in range(1, 25)])))
    join("sanctuary-grass-exclusions.gltf", bare)
    return stone


def cliff(part, p, n, h, trod, tris):
    x, z = p[:, 0], p[:, 2]
    wide = sum(surface(x + a, z + b)[0] for a, b in ((2, 0), (-2, 0), (0, 2), (0, -2))) / 4
    light = np.clip(0.78 + (h - wide) * 0.24, 0.32, 1.0)
    band = noise(h * 1.1 + noise(x, z, 15, 7) * 2, x * 0.05, 1.0, 11)
    stone = np.array([0.52, 0.52, 0.55]) + np.array([0.48, 0.42, 0.34]) * band[:, None]
    green = (smooth(0.70, 0.92, n[:, 1]) * (0.35 + 0.65 * noise(x, z, 4, 12)) * (1 - 0.6 * smooth(16, 30, h)) * (1 - trod))[:, None]
    earth = (trod * 0.75)[:, None]
    colour = stone * (1 - green) + np.array([0.46, 0.56, 0.18]) * green
    colour = (colour * (1 - earth) + np.array([0.62, 0.48, 0.32]) * earth) * light[:, None]
    # Each face takes its texture from the side it looks towards, so cliffs do not smear it.
    a, b, c = np.moveaxis(p[tris], 1, 0)
    side = (np.abs(unit(np.cross(b - a, c - a))) * [1, 0.8, 1]).argmax(1)
    for axis, across in enumerate(((2, 1), (0, 2), (0, 1))):
        (q, m, shade), cells = compact([p, n, colour], tris[side == axis])
        part.add(q, m, q[:, across] / 3.4, shade, cells.ravel())


def ribbon(line, across, shift):
    """A strip laid over the ground along a line; `shift` moves its points."""
    s = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))])
    t = np.linspace(0, s[-1], int(s[-1] / 0.45))
    at = np.stack([np.interp(t, s, line[:, k]) for k in (0, 1)], 1)
    ahead = unit(np.gradient(at, axis=0))
    side = np.stack([-ahead[:, 1], ahead[:, 0]], 1)
    across, w = np.asarray(across), len(across)
    off = across * (1 + 0.32 * (noise(t[:, None] + across, across * 3 + line[0, 0], 1.6, 27) - 0.5)) if w > 2 else np.broadcast_to(across, (len(t), w))
    xz = (at[:, None] + side[:, None] * off[..., None]).reshape(-1, 2)
    p = np.stack([xz[:, 0], height(*xz.T), xz[:, 1]], 1)
    q = (np.arange(len(t) - 1)[:, None] * w + np.arange(w - 1)).ravel()
    p = shift(p, np.tile(across, len(t)), np.repeat(t, w))
    return [p], np.concatenate([np.stack([q, q + 1, q + w], 1), np.stack([q + 1, q + w + 1, q + w], 1)])


def trails():
    pieces, start = [], 0
    for k, line in enumerate(TRACKS):
        # Hollowed by feet; the outer edge dips under the grass, so it has no hard border.
        lift = lambda p, a, t: p + np.outer(np.interp(np.abs(a), [0, 0.55, 0.95, 1.35], [0.035, 0.05, 0.03, -0.16]) + 0.006 * k - 0.6 * (np.hypot(p[:, 0] - BRIDGE[0], p[:, 2] - BRIDGE[1]) < 6.3), UP)  # noqa: E731, B023
        (p,), tris = ribbon(line, (-1.35, -0.95, -0.55, 0, 0.55, 0.95, 1.35), lift)
        x, z = p[:, 0], p[:, 2]
        a = np.tile([1.35, 0.95, 0.55, 0, 0.55, 0.95, 1.35], len(p) // 7)
        tone = (0.72 + 0.4 * noise(x, z, 1.4, 28) + 0.2 * noise(x, z, 6, 29)) * np.interp(a, [0, 0.95, 1.35], [1.0, 0.82, 0.6])
        pieces.append((p, slope(x, z), np.stack([x, z], 1) / 2.6, tone[:, None] * [1, 0.95, 0.88], tris + start))
        start += len(p)
    columns = [np.concatenate(c) for c in zip(*pieces)]
    up = np.cross(columns[0][columns[4][:, 1]] - columns[0][columns[4][:, 0]], columns[0][columns[4][:, 2]] - columns[0][columns[4][:, 0]])[:, 1]
    assert (up > 0).all(), "a trail faces down"
    save("sanctuary-trails.gltf", dict(zip(KINDS, columns)), columns[4])


def water():
    """The pond's surface; the bank hides its edge."""
    a = np.linspace(0, 2 * np.pi, 49)[:-1]
    p = np.concatenate([[[0, 0, 0]], np.stack([np.sin(a) * 9.5, a * 0, np.cos(a) * 8.6], 1)])
    tris = np.array([(0, k + 1, (k + 1) % 48 + 1) for k in range(48)])
    save("sanctuary-pond.gltf", {"POSITION": p, "NORMAL": np.broadcast_to(UP, p.shape), "TEXCOORD_0": p[:, [0, 2]] / 11 + 0.5}, tris)


def shrubs(rng):
    """Low growth on the ledges, so the flat parts of the slope are not bare."""
    leaf, count = Part(), 0
    while count < 430:
        x, z = rng.uniform(-50, 77), rng.uniform(-72, 77)
        h, rock, trod, _ = surface(x, z)
        if rock < 0.5 or trod > 0.02 or slope(x, z)[1] < 0.80 or h > 24:
            continue
        count += 1
        size, middle = rng.uniform(0.35, 0.8), np.array([x, h + 0.05, z])
        for _ in range(11):
            d = unit(rng.normal(size=3) * [1, 0.5, 1] + UP * 0.5)
            at, facing = middle + d * size * [1, 0.7, 1], unit(d + rng.normal(size=3) * 0.4)
            u = unit(np.cross(facing, unit(rng.normal(size=3))))
            v, half = np.cross(facing, u), size * rng.uniform(0.38, 0.55)
            top = rng.integers(2) * 0.5
            leaf.add([at - u * half - v * half, at + u * half - v * half, at + u * half + v * half, at - u * half + v * half], unit(d + UP * 0.4),
                     [(0, top + 0.5), (0.5, top + 0.5), (0.5, top), (0, top)], np.full(4, rng.uniform(0.5, 0.95)), [0, 1, 2, 0, 2, 3])
    return leaf


def pave(m, middle, floor, rings, missing=0.3):
    """Paving in rings, as a round court; stones are missing from the last ring."""
    place = lambda r, a, y: np.array([middle[0] + np.sin(a) * r, y, middle[1] + np.cos(a) * r])  # noqa: E731
    for ring, count in enumerate((5, 10, 16, 21, 26)[:rings]):
        inner, outer = ring * 0.82 + (0.0 if ring else 0.02), ring * 0.82 + 0.79
        for k in range(count):
            if ring == rings - 1 and m.rng.random() < missing:
                continue
            a0, a1 = ((k + e) / count * 2 * np.pi + ring for e in (0.02, 0.98))
            m.hexa([place(outer if c[2] else inner, a1 if c[0] else a0, floor - 0.08 + 0.15 * c[1]) for c in CORNERS], 0.025, 0.012)
    return place


def plinth(m, x, floor, z, solid):
    """A stepped stand for a crystal; its top is PLINTH above the floor."""
    for size, y, high in ((1.5, 0.15, 0.3), (1.15, 0.45, 0.3), (0.85, 0.85, 0.5), (1.05, 1.18, 0.16)):
        m.box((x, floor + y, z), (size, high, size), bevel=0.05)
    solid.append(((x, floor + 0.6, z), (1.2, 1.3, 1.2)))


PLINTH = 1.26


def stood(m, x, z, *args):
    """A column that stands wherever the ground is."""
    kept = Masonry(int(abs(x * 7 + z)))
    column(kept, 0, 0, *args)
    for p, n, uv, c, i in zip(kept.p, kept.n, kept.uv, kept.c, kept.i):
        m.add(p + [x, float(height(x, z)), z], n, uv, c, i - i.min())


def waysides():
    """The bridge, the lookout's terrace, the glade's standing stones and the trails' old paving."""
    m, leaf, solid = Masonry(51), Part(), []
    rng = m.rng
    m.damp = 0.7
    # Bridge: a low arch with a parapet, part of it lost.
    deck = lambda d: 0.36 + 1.0 * (1 - (d / 6.6) ** 2)  # noqa: E731
    vault = lambda d: -0.95 + 1.85 * np.sqrt(np.clip(1 - (d / 4.2) ** 2, 0, 1))  # noqa: E731
    at = lambda d, y, w: np.array([BRIDGE[0] + d, y, BRIDGE[1] + w])  # noqa: E731
    edges = np.linspace(-6.6, 6.6, 27)
    for a, b in zip(edges[:-1], edges[1:]):
        for w0, w1 in ((-1.25, -0.42), (-0.41, 0.41), (0.42, 1.25)):
            m.hexa([at(b - 0.012 if c[0] else a, deck(b if c[0] else a) - (0 if c[1] else 0.2), w1 if c[2] else w0) for c in CORNERS], 0.02, 0.012)
        for c0, c1 in ((-1.18, 0.0), (0.0, 1.18)):
            low = [vault(d) + 0.2 if abs(d) < 4.2 else -1.3 for d in (a, b)]
            m.hexa([at(b if c[0] else a, deck(b if c[0] else a) - 0.19 if c[1] else min(low[c[0]], deck(b if c[0] else a) - 0.24), c1 if c[2] else c0) for c in CORNERS], 0.02, 0.01)
        q = np.array([at(b if c[0] else a, deck(b if c[0] else a) - (0 if c[1] else 0.4), 1.25 if c[2] else -1.25) for c in CORNERS])
        solid.append((q, None))
    for a, b in zip(np.linspace(0, np.pi, 18)[:-1], np.linspace(0, np.pi, 18)[1:]):
        ring = lambda t, r: (-np.cos(t) * (4.2 + r), -0.95 + np.sin(t) * (1.85 + r))  # noqa: E731
        for side in (-1, 1):
            m.hexa([at(*ring(b if c[0] else a, 0.36 if c[1] else -0.02), side * 1.16 + (0.17 if c[2] else -0.17)) for c in CORNERS], 0.03, 0.012)
    for side in (-1, 1):
        for k, d in enumerate(np.arange(-5.7, 5.8, 0.76)):
            if side > 0 and 1.5 < d < 4.2:
                continue
            m.box(at(d, deck(d) + 0.21, side * 1.13), (0.74, 0.44 + rng.uniform(-0.03, 0.05), 0.24), (0, 0, np.arctan(-2 * d / 43.6)), 0.03)
        for d in (-6.3, 6.3):
            m.box(at(d, 0.55, side * 1.16), (0.5, 1.5, 0.46), bevel=0.05)
            m.box(at(d, 1.36, side * 1.16), (0.62, 0.14, 0.58), bevel=0.04)
            solid.append((at(d, 0.6, side * 1.16), (0.5, 1.6, 0.46)))
        for a, b in ((-6.0, -3.0), (-3.0, 0.0), (0.0, 1.5 if side > 0 else 3.0), (4.2 if side > 0 else 3.0, 6.0)):
            solid.append((np.array([at(b if c[0] else a, deck(b if c[0] else a) + (0.42 if c[1] else -0.1), side * 1.13 + (0.12 if c[2] else -0.12)) for c in CORNERS]), None))
    # Lookout: a round terrace with a low wall towards the sea.
    floor = float(surface(*LOOKOUT)[0])
    place = pave(m, LOOKOUT, floor, 4)
    m.damp = 1.0
    for course in range(3):
        for k in range(13):
            a = -np.pi / 2 + (k - 6 + 0.5 * (course % 2)) * 0.165
            if course == 2 and rng.random() < 0.45:
                continue
            m.box(place(3.55, a, floor + 0.13 + course * 0.27), (0.57, 0.27, 0.4), (0, a, 0), 0.03)
    for a in np.linspace(-np.pi / 2 - 0.85, -np.pi / 2 + 0.85, 7):
        solid.append((place(3.55, a, floor + 0.35), (0.6, 0.9, 0.6)))
    plinth(m, LOOKOUT[0] - 2.0, floor, LOOKOUT[1], solid)
    # Glade: a ring of standing stones, open where the trail comes in, with a gate for the banner.
    floor = float(surface(*GLADE)[0])
    place = pave(m, GLADE, floor, 4, 0.45)
    for a in (0.75, 1.45, 2.15, -2.15, -1.45, -0.75):
        tall = rng.uniform(1.5, 2.6)
        m.box(place(4.5, a, floor + tall / 2 - 0.15), (0.85, tall, 0.45), (rng.normal() * 0.05, a, rng.normal() * 0.07), 0.09, 0.07)
        solid.append((place(4.5, a, floor + 1), (0.75, 2.6, 0.75)))
    for x in (-1.35, 1.35):
        m.box((GLADE[0] + x, floor + 1.4, GLADE[1] - 3.6), (0.62, 3.1, 0.6), (0, rng.normal() * 0.05, 0), 0.07, 0.04)
        solid.append(((GLADE[0] + x, floor + 1.4, GLADE[1] - 3.6), (0.62, 3.1, 0.6)))
        plinth(m, GLADE[0] + x * 1.45, floor, GLADE[1] - 1.2, solid)
    m.box((GLADE[0], floor + 3.15, GLADE[1] - 3.6), (3.9, 0.48, 0.72), (0, 0, 0.012), 0.08, 0.04)
    plinth(m, GEM[0], float(height(*GEM)), GEM[1], solid)
    # Worn slabs left along the trails, and a fallen column where two of them part.
    for line in TRACKS:
        s = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))])
        for t in np.arange(1.5, s[-1] - 1, 0.95):
            spot = np.array([np.interp(t, s, line[:, k]) for k in (0, 1)]) + rng.normal(size=2) * 0.28
            if noise(*spot, 7, 30) < 0.5 or np.hypot(*(spot - BRIDGE)) < 8:
                continue
            m.box((spot[0], float(height(*spot)) + 0.015, spot[1]), (rng.uniform(0.5, 0.95), 0.12, rng.uniform(0.45, 0.75)), (0, rng.uniform(0, 3), 0), 0.03, 0.05)
    for x, z, high in ((-3.6, 23.6, 1.5), (-20.4, 32.2, 1.0), (47.4, -12.0, 2.1), (23.4, -41.6, 1.7), (28.3, -39.0, 1.1)):
        stood(m, x, z, high)
        solid.append(((x, float(height(x, z)) + high / 2, z), (0.8, high, 0.8)))
    # Pebbles by the water, on the beach and here and there in the grass.
    count, small = 0, [boulder(k, 1)[1] for k in (3, 4, 5)]
    while count < 105:
        x, z = rng.uniform(-68, 62), rng.uniform(-34, 62)
        r, u = float(pond(x, z)), float(shore(x, z))
        size = rng.uniform(0.25, 0.8)
        if u < -60:
            size *= 4.5
        if not (5.6 < r < 7.3 or u < -50 or rng.random() < 0.012) or u < -67 or track(x, z) < 1.4 or abs(z - BRIDGE[1]) < 2 and r < 9:
            continue
        count += 1
        turn = rng.uniform(0, 6.28)
        spin = np.array([[np.cos(turn), 0, np.sin(turn)], [0, 1, 0], [-np.sin(turn), 0, np.cos(turn)]]) * size
        for p, n, uv, c, i in zip(*(getattr(small[count % 3], k) for k in "pn"), small[count % 3].uv, small[count % 3].c, small[count % 3].i):
            m.add(p @ spin.T + [x, float(height(x, z)) - 0.1 * size, z], unit(n @ spin.T), uv * size, np.asarray(c)[:, :3] * (0.62 if u < -55 or r < 6.2 else 1), i - i.min())
        if size > 1:
            solid.append(((x, float(height(x, z)) + 0.25 * size, z), (0.9 * size, 0.6 * size, 0.8 * size)))
    leaf.add(np.zeros((3, 3)), np.tile(UP, (3, 1)), np.zeros((3, 2)), np.ones(3), [0, 1, 2])
    return (leaf, m), solid


def plants_texture(size=512):
    """Four plants on one sheet: fern and daisies above, lupins and reeds below."""
    rng, big = np.random.default_rng(12), size * 2
    sheet = Image.new("RGBA", (size * 2, size * 2))
    for cell in range(4):
        art = Image.new("RGBA", (big, big), ((52, 74, 26, 0), (58, 84, 30, 0), (52, 70, 40, 0), (84, 92, 40, 0))[cell])
        d = ImageDraw.Draw(art)

        def stem(x0, x1, top, colour, thick, curl=1.6):
            t = np.linspace(0, 1, 26)
            line = np.stack([x0 + (x1 - x0) * t ** curl, big - 2 - (big - 2 - top) * t], 1)
            for a, b, w in zip(line[:-1], line[1:], np.linspace(thick, thick * 0.45, 25)):
                d.line([*a, *b], colour, max(int(w), 2))
            return line
        shade = lambda c, k: tuple(int(np.clip(v * k, 0, 255)) for v in c) + (255,)  # noqa: E731
        if cell == 0:
            for lean in rng.permutation(np.linspace(-0.46, 0.46, 9)):
                k = rng.uniform(0.7, 1.15)
                t = np.linspace(0.02, 1, 30)
                line = np.stack([big / 2 + lean * big * t, big - big * (0.94 - 0.55 * abs(lean)) * np.sin(t * (1.45 + abs(lean) * 1.3)) / np.sin(min(1.45 + abs(lean) * 1.3, np.pi / 2))], 1)
                d.line([tuple(v) for v in line], shade((96, 92, 40), k), 7)
                for j in range(3, 30):
                    ahead = unit(line[j] - line[j - 1])
                    for s in (-1, 1):
                        out = np.array([-ahead[1], ahead[0]]) * s + ahead * 0.55
                        long = big * 0.105 * np.sin(np.pi * min(t[j] * 0.9 + 0.1, 1)) + 5
                        tip, wide = line[j] + out * long, ahead * big * 0.011
                        d.polygon([tuple(line[j] - wide), tuple(line[j] + out * long * 0.5 - wide * 1.1), tuple(tip), tuple(line[j] + out * long * 0.5 + wide * 1.1), tuple(line[j] + wide)], shade((88, 128, 44), k * (0.85 + 0.3 * t[j])))
        else:
            for _ in range(16 if cell == 3 else 26):
                x = big / 2 + rng.normal() * big * 0.10
                stem(x, x + rng.normal() * big * 0.2, big * rng.uniform(0.05 if cell == 3 else 0.45, 0.6), shade((92, 118, 46) if cell < 3 else (120, 128, 58), rng.uniform(0.7, 1.15)), 16 if cell == 3 else 11)
            for k in range((0, 9, 6, 3)[cell]):
                x = big / 2 + (k - (8, 8, 5, 2)[cell] / 2) * big * (0, 0.09, 0.13, 0.19)[cell] + rng.normal() * 14
                top = big * (rng.uniform(0.09, 0.42) if cell < 3 else rng.uniform(0.04, 0.22))
                line = stem(big / 2 + (x - big / 2) * 0.4, x, top, shade((90, 112, 44), rng.uniform(0.8, 1.1)), 10)
                if cell == 1:
                    colour, r = ((246, 240, 222), (250, 214, 110), (244, 236, 224))[k % 3], big * rng.uniform(0.030, 0.043)
                    for a in np.arange(11) / 11 * 2 * np.pi:
                        c = np.array([x + np.cos(a) * r, top + np.sin(a) * r * 0.62])
                        d.ellipse([*(c - r * 0.42), *(c + r * 0.42)], shade(colour, 0.86 + 0.14 * np.cos(a * 3)))
                    d.ellipse([x - r * 0.45, top - r * 0.35, x + r * 0.45, top + r * 0.35], (226, 150, 34, 255))
                elif cell == 2:
                    for j in range(26):
                        t = j / 25
                        at, wide = line[-1] * (1 - t) + line[13] * t, big * (0.012 + 0.040 * t)
                        for s in np.linspace(-1, 1, 4):
                            c, r = at + [s * wide, rng.normal() * 4], big * (0.008 + 0.010 * t)
                            d.ellipse([*(c - r), *(c + r)], shade((132, 92, 168) if k % 3 else (190, 112, 142), 0.7 + 0.45 * rng.random()))
                else:
                    a, b = line[-3], line[-9]
                    d.line([*a, *b], (96, 62, 36, 255), 24)
                    for c in (a, b):
                        d.ellipse([*(c - 12), *(c + 12)], (104, 62, 32, 255))
        small = art.resize((size, size), Image.LANCZOS)
        # Spread the colours past their outlines, so the edges of the cut-out stay clean.
        spread, alpha = np.asarray(small).astype(float), np.asarray(small)[..., 3:] / 255
        soft = [np.asarray(Image.fromarray((v * 255 if v.max() <= 1 else v).astype(np.uint8)).filter(ImageFilter.GaussianBlur(9))).astype(float) for v in (np.repeat(alpha, 3, 2), spread[..., :3] * alpha)]
        fill = soft[1] / np.maximum(soft[0] / 255, 0.02)
        base_colour = np.array(art.getpixel((0, 0))[:3], float)
        fill = np.where(soft[0] > 6, fill, base_colour)
        out = np.concatenate([spread[..., :3] * alpha + fill * (1 - alpha), alpha * 255], 2)
        sheet.paste(Image.fromarray(np.clip(out, 0, 255).astype(np.uint8), "RGBA"), (cell % 2 * size, cell // 2 * size))
    return sheet


def undergrowth(rng):
    """Flowers in drifts, ferns in the shade of cliffs and trees, reeds round the pond."""
    part, trees = Part(), np.array(standing())
    n = 26000
    x, z, luck = rng.uniform(-54, 72, n), rng.uniform(-52, 72, n), rng.random(n)
    _, rock, trod, sand = surface(x, z)
    r, far = pond(x, z), track(x, z)
    shade = np.min(np.hypot(x[:, None] - trees[:, 0], z[:, None] - trees[:, 1]), 1)
    open_ground = (rock < 0.25) & (sand < 0.3) & (far > 1.15) & (np.hypot(x + 5, z + 18) > 9) & (nearest(x, z)[0] > 1.6)
    for middle, keep in ((LOOKOUT, 4.2), (GLADE, 5.0), (GEM, 1.6), ((3, 34), 1.5)):
        open_ground &= np.hypot(x - middle[0], z - middle[1]) > keep
    kind = np.full(n, -1)
    kind[open_ground & (noise(x, z, 11, 31) > 0.60) & (luck < 0.62)] = 1
    kind[open_ground & (noise(x, z, 13, 32) > 0.64) & (luck < 0.50)] = 2
    kind[open_ground & ((shade < 2.4) & (luck < 0.55) | (rock > 0.04) & (luck < 0.6))] = 0
    kind[(np.abs(r - 6.0) < 0.75) & (noise(x, z, 4, 33) > 0.42) & ((np.abs(z - BRIDGE[1]) > 2.4) | (np.abs(x - BRIDGE[0]) > 8))] = 3
    y = height(x, z)
    for k, wide, tall, count in ((0, 1.15, 0.80, 700), (1, 0.75, 0.85, 1500), (2, 0.72, 1.05, 800), (3, 0.95, 1.6, 190)):
        for i in np.flatnonzero(kind == k)[:count]:
            size, turn = rng.uniform(0.75, 1.15), rng.uniform(0, np.pi)
            u0, v0, tone = k % 2 * 0.5, k // 2 * 0.5, rng.uniform(0.8, 1.05)
            for t in (turn, turn + np.pi / 2):
                side = np.array([np.cos(t), 0, np.sin(t)]) * wide * size / 2
                foot, top = np.array([x[i], y[i] - 0.05, z[i]]), UP * tall * size
                part.add([foot - side, foot + side, foot + side + top, foot - side + top], np.tile(unit(UP + side * 0.2), (4, 1)),
                         [(u0 + 0.01, v0 + 0.495), (u0 + 0.49, v0 + 0.495), (u0 + 0.49, v0 + 0.01), (u0 + 0.01, v0 + 0.01)], np.array([0.5, 0.5, 1, 1]) * tone, [0, 1, 2, 0, 2, 3])
    return part


def standing():
    """Where the scenes have trees."""
    spots = set()
    for path in (ASSETS.parent / "scenes").glob("*.scene.toml"):
        for block in re.split(r"(?=^\[\[entities\]\])", path.read_text(encoding="utf-8"), flags=re.M):
            if "/models/trees/" in block:
                a = re.search(r"^position = \[([^,]+), [^,]+, ([^\]]+)\]", block, re.M)
                spots.add((float(a[1]), float(a[2])))
    return sorted(spots)


def shrine():
    """The path's steps, and a terrace where two crystals stand before a broken arch."""
    m, leaf, solid = Masonry(33), Part(), []
    rng = m.rng
    m.damp = 0.4
    steps = int(np.ceil((FLOOR - START) / 0.17))
    middle = lambda s: np.array([np.interp(s, ALONG, TRAIL[:, k]) for k in (0, 1)])  # noqa: E731
    for k in range(steps):
        s = ALONG[-1] * (0.02 + 0.95 * k / (steps - 1))
        at, ahead = middle(s), unit(middle(s + 0.3) - middle(s - 0.3))
        yaw, wide = np.arctan2(ahead[0], ahead[1]), rng.uniform(1.55, 1.95)
        deep = ALONG[-1] * 0.95 / steps + 0.10
        m.box((at[0], climbed(s) - 0.05, at[1]), (wide, 0.26, deep), (rng.normal() * 0.01, yaw + rng.normal() * 0.04, rng.normal() * 0.015), 0.03, 0.025)
        if k % 5 == 2:                          # kerb stones on the open side
            for side in (1, -1):
                if rng.random() < 0.7:
                    edge = at + np.array([ahead[1], -ahead[0]]) * side * 1.18
                    m.box((edge[0], surface(*edge)[0] + 0.08, edge[1]), (0.36, rng.uniform(0.3, 0.6), 0.5), (0, yaw + rng.normal() * 0.2, rng.normal() * 0.1), 0.04, 0.03)
    place = pave(m, SHRINE, FLOOR, 5)
    m.damp = 1.0
    # The arch faces the valley; its right side has fallen.
    back = SHRINE[1] - 2.7
    front = lambda u, y, d: np.array([SHRINE[0] + u, FLOOR + y, back + d])  # noqa: E731
    top = ragged_top([(-2.9, 2.6), (-2.3, 4.0), (-1.2, 5.5), (0.2, 5.7), (0.9, 5.0), (1.6, 4.3), (2.2, 2.8), (2.9, 1.3)])
    radius, offset, spring = 1.75, 0.55, 2.0

    def opening(y):
        r = radius + 0.08
        return radius - offset + 0.08 if y < spring else (max(np.sqrt(r * r - (y - spring) ** 2) - offset, 0) if y - spring < r else 0)
    wall(m, front, -2.9, 2.9, 0.7, top, [(0, opening)])
    arch(m, front, 0, spring, radius, offset, 0.42, 0.44, 6)
    for side in (1, -1):
        for k in range(5):
            m.box(front(side * (radius - offset + 0.21), 0.2 + k * 0.4, 0), (0.42 + 0.1 * (k % 2), 0.4, 0.88))
        solid.append((front(side * 2.05, 1.6, 0), (1.7, 3.2, 0.8)))
    # Plinths for the crystals, then what is left of the columns round the rim.
    for x in (-1.9, 1.9):
        plinth(m, SHRINE[0] + x, FLOOR, SHRINE[1] - 0.6, solid)
    for a, high, whole in ((1.75, 2.6, True), (1.0, 1.3, False), (-0.55, 0.9, False), (-2.0, 2.0, False)):
        x, _, z = place(3.6, a, 0)
        kept = Masonry(int(high * 10))
        column(kept, 0, 0, high, whole, 0.3)
        for p, n, uv, c, i in zip(kept.p, kept.n, kept.uv, kept.c, kept.i):
            m.add(p + [x, FLOOR, z], n, uv, c, i - i.min())
        solid.append(((x, FLOOR + high / 2, z), (0.7, high, 0.7)))
    for k in range(34):
        a, r = rng.uniform(-3.1, 3.1), rng.uniform(3.7, 5.4)
        x, _, z = place(r, a, 0)
        if nearest(x, z)[0] < 1.5:
            continue
        size = rng.uniform(0.2, 0.6) * np.array([1.3, 0.8, 1.0])
        m.box((x, surface(x, z)[0] + size[1] * 0.3, z), size, rng.normal(size=3) * [0.3, 3, 0.3], 0.04, 0.035)
    climb(leaf, rng, front, -2.2, 4.4, lambda u, y: y < top(u) and abs(u) > opening(y) + 0.3 and u > -2.9, 10, 0.38)
    climb(leaf, rng, front, 2.3, 2.0, lambda u, y: y < top(u) and abs(u) > opening(y) + 0.3 and u < 2.9, 5, 0.38)
    return (leaf, m), solid


def boulder(seed, rounds=3):
    """A block of stone about a metre wide: a ball cut by random planes, with growth at its foot."""
    m, leaf = Masonry(seed), Part()
    rng = m.rng
    t = (1 + 5 ** 0.5) / 2
    p = unit(np.array([(-1, t, 0), (1, t, 0), (-1, -t, 0), (1, -t, 0), (0, -1, t), (0, 1, t), (0, -1, -t), (0, 1, -t), (t, 0, -1), (t, 0, 1), (-t, 0, -1), (-t, 0, 1)], float))
    tris = np.array([(0, 11, 5), (0, 5, 1), (0, 1, 7), (0, 7, 10), (0, 10, 11), (1, 5, 9), (5, 11, 4), (11, 10, 2), (10, 7, 6), (7, 1, 8), (3, 9, 4), (3, 4, 2), (3, 2, 6), (3, 6, 8), (3, 8, 9), (4, 9, 5), (2, 4, 11), (6, 2, 10), (8, 6, 7), (9, 8, 1)])
    for _ in range(rounds):
        mid = lambda a, b: unit(p[tris[:, a]] + p[tris[:, b]])  # noqa: E731
        q = np.concatenate([p[tris].reshape(-1, 3), np.stack([mid(0, 1), mid(1, 2), mid(2, 0)], 1).reshape(-1, 3)])
        k = np.arange(len(tris))[:, None] * 3
        a, b, c, ab, bc, ca = k, k + 1, k + 2, k + 3 * len(tris), k + 3 * len(tris) + 1, k + 3 * len(tris) + 2
        tris = np.concatenate([np.hstack(f) for f in ((a, ab, ca), (ab, b, bc), (ca, bc, c), (ab, bc, ca))])
        _, first, back = np.unique(np.round(q, 6), axis=0, return_index=True, return_inverse=True)
        p, tris = q[first], back.ravel()[tris]
    for _ in range(16):
        n = unit(rng.normal(size=3) * [1, 0.8, 1])
        over = p @ n - rng.uniform(0.62, 0.86)
        p = p - np.clip(over, 0, None)[:, None] * n * 0.94
    p = p * [0.56, 0.42, 0.5] + [0, 0.22, 0] + (noise(p[:, 0] * 3 + p[:, 1], p[:, 2] * 3, 0.4, seed)[:, None] - 0.5) * 0.035
    n = np.zeros_like(p)
    face = np.cross(p[tris[:, 1]] - p[tris[:, 0]], p[tris[:, 2]] - p[tris[:, 0]])
    for k in range(3):
        np.add.at(n, tris[:, k], face)
    n = unit(n)
    n = n if np.sum(n * (p - p.mean(0))) > 0 else -n
    tris = np.where((np.sum(face * n[tris].sum(1), 1) < 0)[:, None], tris[:, ::-1], tris)
    moss = np.clip(n[:, 1:2] * 1.3 - 0.55, 0, 0.8) * noise(p[:, 0], p[:, 2], 0.3, 3)[:, None] * 1.3
    grey = np.array([0.78, 0.73, 0.69]) * np.clip(0.55 + p[:, 1:2] * 1.1, 0.5, 1)
    m.add(p, n, np.stack([p[:, 0] + p[:, 1] * 0.7, p[:, 2] + p[:, 1] * 0.7], 1) * 1.6, grey * (1 - moss) + np.array([0.42, 0.52, 0.2]) * moss, tris.ravel())
    for k in range(26):
        a, half = rng.random() * 6.28, rng.uniform(0.045, 0.08)
        at, out = np.array([np.cos(a) * 0.52, rng.uniform(-0.02, 0.07), np.sin(a) * 0.47]), np.array([np.cos(a), 0.5, np.sin(a)])
        side = unit(np.cross(out, UP))
        up, top = unit(np.cross(side, out)), rng.integers(2) * 0.5
        leaf.add([at - side * half - up * half, at + side * half - up * half, at + side * half + up * half, at - side * half + up * half], unit(out + UP),
                 [(0, top + 0.5), (0.5, top + 0.5), (0.5, top), (0, top)], np.full(4, rng.uniform(0.5, 0.9)), [0, 1, 2, 0, 2, 3])
    return leaf, m


def journal_map():
    """Redraws the journal's map from the valley itself, inside the sheet's own frame; four pixels to a metre."""
    path, rng = ASSETS / "textures" / "ui" / "journal-map.png", np.random.default_rng(3)
    old = Image.open(path).convert("RGBA")
    big, scale = 1920, 12
    at = lambda x, z: (big / 2 + x * scale, big / 2 + z * scale)  # noqa: E731
    v = (np.arange(640) - 319.5) / 4
    x, z = (a.ravel() for a in np.meshgrid(v, v))
    h, rock, _, sand = surface(x, z)
    wet = smooth(WATER + 0.05, WATER - 0.05, h)
    ink = np.array([92, 70, 44.0])
    colour = np.array([190, 196, 152.0]) * np.ones((len(x), 1))
    for share, tint in ((sand, (222, 201, 154)), (rock, (188, 176, 154)), (wet, (138, 164, 158))):
        colour = colour * (1 - share[:, None]) + np.array(tint) * share[:, None]
    # Contours and the water's edge, drawn as an engraver would.
    grid = lambda a: a.reshape(640, 640)  # noqa: E731
    step = np.floor(np.where(h > 2.4, h / 2.4, 0))
    line = lambda a: ((a != np.roll(a, 1, 0)) | (a != np.roll(a, 1, 1))).ravel()  # noqa: E731
    for edge, strength in ((line(grid(step)), 0.32), (line(grid(wet > 0.5)), 0.75)):
        colour[edge] = colour[edge] * (1 - strength) + ink * strength
    colour *= (0.95 + 0.08 * noise(x, z, 9, 40) + 0.04 * noise(x, z, 1.5, 41))[:, None]
    art = Image.fromarray(np.clip(colour.reshape(640, 640, 3), 0, 255).astype(np.uint8)).resize((big, big), Image.LANCZOS)
    d = ImageDraw.Draw(art)
    for line_ in [*TRACKS, TRAIL]:
        way = [at(*p) for p in line_]
        for wide, tint in ((22, (84, 58, 34)), (13, (218, 160, 78))):
            d.line(way, tint, wide, joint="curve")
            for px, pz in (way[0], way[-1]):
                d.ellipse([px - wide / 2, pz - wide / 2, px + wide / 2, pz + wide / 2], tint)
    px, pz = at(*BRIDGE)
    d.line([(px - 80, pz), (px + 80, pz)], (84, 58, 34), 40)
    d.line([(px - 80, pz), (px + 80, pz)], (196, 184, 160), 26)
    for tx, tz in sorted(standing(), key=lambda p: p[1]):
        px, pz = at(tx, tz)
        s, k = rng.uniform(20, 27), rng.uniform(0.85, 1.1)
        d.line([(px, pz), (px, pz + s * 0.9)], (92, 66, 40), 6)
        for lift, wide in ((0, 1.0), (0.55, 0.75)):
            d.polygon([(px - s * wide * 0.72, pz + s * (0.45 - lift)), (px, pz - s * (0.75 + lift)), (px + s * wide * 0.72, pz + s * (0.45 - lift))], tuple(int(c * k) for c in (104, 124, 74)), (70, 78, 46))
    for sx, sz in ((1.0, 30.0), (-30.0, 37.0), (-5.0, -16.0), (46.0, -25.0), (-47.0, 25.0)):
        px, pz = at(sx, sz)
        d.ellipse([px - 33, pz - 33, px + 33, pz + 33], (74, 50, 30), (232, 196, 128), 5)
        d.polygon([(px, pz - 19), (px + 15, pz), (px, pz + 19), (px - 15, pz)], (250, 214, 140))
    art = art.resize((640, 640), Image.LANCZOS).convert("RGBA")
    # A plain margin and a ruled frame; the torn edge and the compass are the sheet's own.
    d = ImageDraw.Draw(art)
    d.rectangle([-1, -1, 640, 640], None, (216, 198, 152), 24)
    d.rectangle([17, 17, 622, 622], None, (110, 84, 52), 2)
    d.rectangle([23, 23, 616, 616], None, (110, 84, 52), 1)
    keep = Image.new("L", (640, 640), 0)
    ImageDraw.Draw(keep).ellipse([528, 524, 597, 593], 255)
    art.paste(old, (0, 0), keep)
    art.putalpha(old.getchannel("A"))
    art.save(path, optimize=True)


def scene_edit(name, change, tail=""):
    path = ASSETS.parent / "scenes" / f"{name}.scene.toml"
    text = path.read_bytes().decode("utf-8")
    line = "\r\n" if "\r\n" in text else "\n"
    text = text.replace("\r\n", "\n").split("\n# Pines on the mountain")[0] if tail else text.replace("\r\n", "\n")
    blocks = re.split(r"(?=^\[\[entities\]\]\n)", text, flags=re.M)
    for i, block in enumerate(blocks):
        title = re.search(r"^name = [\"'](.*)[\"']", block, re.M)
        if title:
            blocks[i] = change(title[1], block)
    path.write_bytes((("".join(blocks)).rstrip("\n") + "\n" + tail).replace("\n", line).encode("utf-8"))


def value(block, key, new):
    out, count = re.subn(rf"^{key} = .*$", f"{key} = {new}", block, count=1, flags=re.M)
    assert count == 1, (key, block)
    return out


def vec(*v):
    return "[" + ", ".join(f"{a:.4g}" if abs(a) < 1 else f"{a:.3f}" for a in v) + "]"


# Rocks with a place of their own: x, z and how big they are across.
ROCKS = {"Landscape rock 05": (11.5, -44.5, 3.2), "Landscape rock 06": (37.5, -52.5, 4.6), "Landscape rock 07": (45, -62, 5.5), "Landscape rock 08": (58, -60, 5.0),
         "Landscape rock 09": (12.0, -57, 4.6), "Landscape rock 10": (-10, -58, 5.5), "Landscape rock 11": (-30, -57, 5.0), "Landscape rock 12": (40.2, -36.6, 2.0),
         "Landscape rock 13": (54.5, -36.0, 2.6), "Landscape rock 14": (39.0, -44.5, 2.8), "West mossy": (-35.6, 47.6, 2.4), "East mossy": (-21.6, 41.6, 1.9),
         "West shore": (-38.6, 42.6, 1.7), "East shore": (-23.4, 46.6, 2.3), "Coastal weathered marker": (-52.5, 33.5, 1.6)}


def dress(rng):
    def rocks(name, block):
        hit = re.match(r"(Landscape rock \d+|(?:West|East) (?:mossy|shore)|Coastal weathered marker)(?: rock)?( part 2| moss)?(?: part 1)?( collision)?$", name)
        if not hit:
            return block
        at = [float(v) for v in re.search(r"^position = \[(.*)\]", block, re.M)[1].split(",")]
        x, z, size = ROCKS.get(hit[1], (at[0], at[2], 1.6 + 1.3 * float(noise(at[0], at[2], 3, 34))))
        low = min(float(height(x + a, z + b)) for a in (-size / 3, size / 3) for b in (-size / 3, size / 3))
        block = value(block, "position", vec(x, low, z))
        if hit[3]:
            return value(value(block, "half_extents", vec(0.45 * size, 0.26 * size, 0.42 * size)), "center", vec(0, 0.22 * size, 0))
        block = value(value(block, "scale", vec(size, size, size)), "index", 0 if hit[2] else 1)
        block = re.sub(r"sanctuary/(rock|boulder-[ab])\.glb", f"sanctuary/boulder-{'ab'[int(abs(x)) % 2]}.glb", block)
        look = "asset = 'project://assets/materials/tree-leaves.material.toml'\nbase_color = [0.62, 0.78, 0.5, 1.0]\n" if hit[2] else "asset = 'project://assets/materials/ruin-stone.material.toml'\n"
        return re.sub(r"(\[entities\.material\]\n)(?:[^\[\n].*\n)*", lambda k: k[1] + look, block)

    planted, pines = [], "\n# Pines on the mountain's ledges, placed by tools/build_valley.py.\n"
    while len(planted) < 26:
        x, z = rng.uniform(-38, 62), rng.uniform(-70, -40)
        h, rock, _, _ = surface(x, z)
        # Nothing tall between the meadow and the shrine.
        clear = (z < SHRINE[1] or abs(x - SHRINE[0] - 1) > 11) and nearest(x, z)[0] > 3 and np.hypot(*(np.array([x, z]) - SHRINE)) > 7 and all(np.hypot(x - a, z - b) > 4.5 for a, b, *_ in planted + list(ROCKS.values()))
        if not clear or h < 1.5 or h > 23 or slope(x, z)[1] < 0.78:
            continue
        planted.append((x, z))
        tall = rng.uniform(4.2, 6.6)
        foot = min(float(height(x + a, z + b)) for a in (-0.35, 0.35) for b in (-0.35, 0.35)) - 0.1
        for part, look in enumerate(("tree-leaves.material.toml'\nbase_color = " + vec(*np.array([0.76, 0.68, 0.67]) * rng.uniform(0.85, 1.05), 1), "tree-bark.material.toml'")):
            pines += (f"\n[[entities]]\nname = 'Mountain pine {len(planted):02} part {part + 1}'\nmesh_renderer = true\nposition = {vec(x, foot, z)}\n"
                      f"euler = [0.0, {rng.uniform(0, 360) if not part else turn:.1f}, 0.0]\nscale = {vec(tall * 0.86, tall, tall * 0.86)}\n[entities.mesh]\nkind = 'model'\n"
                      f"path = 'project://assets/models/trees/pine.glb'\nindex = {part}\n[entities.material]\nasset = 'project://assets/materials/{look}\n")
            turn = float(re.findall(r"euler = \[0\.0, ([\d.]+)", pines)[-1])
    scene_edit("SanctuaryLandscape", rocks, pines)
    scene_edit("TerrainCollision", rocks)
    scene_edit("SunsetSanctuary", rocks)


def main():
    rng = np.random.default_rng(5)
    s = np.linspace(0, ALONG[-1], 200)
    way = np.stack([np.interp(s, ALONG, TRAIL[:, k]) for k in (0, 1)], 1)
    rise = np.abs(np.diff(surface(way[:, 0], way[:, 1])[0]) / np.diff(s))
    assert np.degrees(np.arctan(rise.max())) < 35, "the mountain path is too steep to walk"
    for line in TRACKS:
        h = height(line[:, 0], line[:, 1])
        dry = np.hypot(*(line - BRIDGE).T) > 6.7
        assert (h[dry] > WATER + 0.08).all(), "a trail runs under water"
        for x, z in standing():
            assert nearest(x, z, line)[0] > 1.3, f"the tree at {x}, {z} stands on a trail"
    stone = ground()
    trails()
    water()
    write_glb(MODELS / "sanctuary" / "mountain.glb", (shrubs(rng), stone))
    for name, (parts, solid) in (("shrine", shrine()), ("waysides", waysides())):
        write_glb(MODELS / "sanctuary" / f"{name}.glb", parts)
        write_collision(MODELS / f"sanctuary-{name}-collision.gltf", solid)
    for name, seed in (("boulder-a", 2), ("boulder-b", 9)):
        write_glb(MODELS / "sanctuary" / f"{name}.glb", boulder(seed))
    dress(rng)
    journal_map()
    plants_texture().save(ASSETS / "textures" / "meadow-plants.png", optimize=True)
    write_glb(MODELS / "meadow" / "undergrowth.glb", (undergrowth(np.random.default_rng(8)),))
    plant()


if __name__ == "__main__":
    main()
