"""Grows the valley's trees: two broadleaves and a pine, with their leaf and bark textures.

    python projects/SunsetSanctuary/tools/build_trees.py

Trees are a little over one unit tall with the trunk's foot at the origin; the scene scales each
to size. Primitive 0 is the foliage and 1 the wood, so a scene can tint every crown on its own.
Every tree already in the scenes is then stood back on the ground.
"""
import base64
import json
import re
import struct
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

ASSETS = Path(__file__).resolve().parent.parent / "assets"
UP = np.array([0.0, 1.0, 0.0])


def unit(v):
    return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-9)


class Part:
    def __init__(self):
        self.p, self.n, self.uv, self.c, self.i, self.count = [], [], [], [], [], 0

    def add(self, p, n, uv, shade, tris):
        p = np.asarray(p, float)
        self.p.append(p)
        self.n.append(np.broadcast_to(np.asarray(n, float), p.shape))
        self.uv.append(np.asarray(uv, float))
        shade = np.asarray(shade, float)
        self.c.append(np.broadcast_to(shade if shade.ndim == 2 else shade.reshape(-1, 1), (len(p), 3)))
        self.i.append(np.asarray(tris) + self.count)
        self.count += len(p)

    def limb(self, path, radii, sides, flare=0.0):
        """A tapering tube along `path`; `flare` spreads the first ring into roots."""
        path, rings = np.asarray(path, float), []
        length = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(path, axis=0), axis=1))])
        for k, (at, r) in enumerate(zip(path, radii)):
            along = unit(path[min(k + 1, len(path) - 1)] - path[max(k - 1, 0)])
            side = unit(np.cross(along, [0.31, 0.2, 0.93]))
            a = np.linspace(0, 2 * np.pi, sides + 1)[:, None]
            out = np.cos(a) * side + np.sin(a) * np.cross(along, side)
            swell = 1 + flare * (0.55 + 0.45 * np.cos(a * 5)) if k == 0 else 1
            uv = np.concatenate([a / (2 * np.pi) * max(1, round(radii[0] * 40)), np.full_like(a, length[k] * 3.2)], 1)
            rings.append((at + out * r * swell, out, uv))
        p, n, uv = (np.concatenate(x) for x in zip(*rings))
        w = sides + 1
        quads = [(k * w + s, k * w + s + 1, (k + 1) * w + s, (k + 1) * w + s + 1) for k in range(len(path) - 1) for s in range(sides)]
        self.add(p, n, uv, np.ones(len(p)), [t for a, b, c, d in quads for t in (a, b, c, b, d, c)])


def bezier(a, b, c, steps):
    t = np.linspace(0, 1, steps)[:, None]
    return (1 - t) ** 2 * a + 2 * t * (1 - t) * b + t ** 2 * c


def broadleaf(seed, spread, clumps, lean):
    """A trunk that forks into limbs, each limb ending in a dome of leaf sprays."""
    rng = np.random.default_rng(seed)
    wood, leaf = Part(), Part()
    fork = np.array([lean, 0.40, lean * 0.4])
    wood.limb(bezier(np.zeros(3), np.array([-lean * 0.8, 0.2, 0.0]), fork, 6), [0.066, 0.049, 0.043, 0.039, 0.036, 0.034], 10, 0.5)
    crown = fork + [0, 0.40, 0]
    ends = []
    for k in range(clumps):
        a = k * 2.399 + rng.uniform(-0.25, 0.25)
        # The golden angle round, the outer limbs low and wide and the last ones up the middle.
        t = (k + 0.5) / clumps
        reach = spread * np.sqrt(1 - t * 0.93) * rng.uniform(0.85, 1.08)
        end = np.array([fork[0] + np.cos(a) * reach, 0.56 + 0.52 * t ** 0.8 + rng.uniform(-0.03, 0.03), fork[2] + np.sin(a) * reach])
        start = bezier(np.zeros(3), np.array([-lean * 0.8, 0.2, 0.0]), fork, 9)[rng.integers(6, 9)]
        knee = (start + end) / 2 + [0, -0.03 + 0.05 * t, 0]
        wood.limb(bezier(start, knee, end, 5), [0.024, 0.018, 0.013, 0.008, 0.003], 6)
        ends.append((end, rng.uniform(0.150, 0.205)))
    for centre, size in ends:
        for _ in range(26):
            d = unit(rng.normal(size=3) * [1, 0.8, 1] + [0, 0.32, 0])
            at = centre + d * size * [1, 0.74, 1] * rng.uniform(0.62, 1.0)
            # Each spray faces outward with some disorder, so the crown reads as masses of leaves.
            facing = unit(d + rng.normal(size=3) * 0.42)
            u = unit(np.cross(facing, unit(rng.normal(size=3))))
            v = np.cross(facing, u)
            half = rng.uniform(0.062, 0.092)
            corners = np.array([at - u * half - v * half, at + u * half - v * half, at + u * half + v * half, at - u * half + v * half])
            corners[:2] -= d * half * 0.35    # curled, not flat
            normal = unit(unit(corners - centre) * 0.75 + unit(corners - crown) * 0.6 + UP * 0.22)
            # Darker underneath and inside, where the rest of the crown stands in the light's way.
            depth = np.clip((corners[:, 1] - 0.48) / 0.66, 0, 1) * 0.55 + np.clip(np.linalg.norm(corners - crown, axis=1) / (spread + 0.1), 0, 1) * 0.45
            top = rng.integers(2) * 0.5
            leaf.add(corners, normal, [(0, top + 0.5), (0.5, top + 0.5), (0.5, top), (0, top)], (0.42 + 0.58 * depth) * rng.uniform(0.9, 1.0), [0, 1, 2, 0, 2, 3])
    return leaf, wood


def pine(seed):
    """A straight stem with whorls of drooping boughs, shortening to a spire."""
    rng = np.random.default_rng(seed)
    wood, leaf = Part(), Part()
    height = 1.42
    wood.limb([(0, 0, 0), (0.004, 0.25, 0), (-0.004, 0.8, 0.003), (0, height, 0)], [0.050, 0.036, 0.022, 0.003], 9, 0.4)
    tiers = 17
    for k in range(tiers):
        t = k / (tiers - 1)
        y = 0.20 + (height - 0.17) * t ** 0.92 - 0.02
        reach = 0.035 + 0.34 * (1 - t) ** 0.85
        count = round(5 + 5 * (1 - t))
        for b in range(count):
            a = (b + rng.uniform(-0.2, 0.2)) / count * 2 * np.pi + k * 1.1
            out = np.array([np.cos(a), 0, np.sin(a)])
            side = np.array([-out[2], 0, out[0]])
            long = reach * rng.uniform(0.86, 1.1)
            droop = 0.30 + 0.28 * (1 - t)
            # Three stations: out from the stem, down with its own weight, the tip lifting again.
            spine = np.array([[0, y, 0] + out * 0.004, [0, y - long * droop * 0.55, 0] + out * long * 0.55, [0, y - long * droop * 0.82, 0] + out * long])
            half = long * 0.40 + 0.022
            for roll in (0.30, -0.30):       # a shallow ridge, so a bough has body from every side
                across = unit(side * np.cos(roll) + UP * np.sin(roll))
                p = np.concatenate([[s - across * half * w, s + across * half * w] for s, w in zip(spine, (0.75, 1.0, 0.9))])
                n = unit(np.repeat(unit(out * 0.75 + UP * 0.65)[None], 6, 0) + side * np.array([-0.3, 0.3] * 3)[:, None])
                shade = np.repeat([0.40, 0.74, 1.0], 2) * (0.72 + 0.28 * t)
                leaf.add(p, n, [(x, v) for v in (1, 0.45, 0) for x in (0.5, 1)], shade, [0, 1, 2, 1, 3, 2, 2, 3, 4, 3, 5, 4])
    return leaf, wood


def bleed(rgba, passes=7):
    """Carries leaf colour out under the transparent texels, so mips pick up no dark fringe."""
    a = np.asarray(rgba, np.float32) / 255
    alpha = a[..., 3:]
    total, weight = a[..., :3] * alpha, alpha.copy()
    for k in range(passes):
        def blur(x):
            return np.stack([np.asarray(Image.fromarray((np.clip(x[..., c], 0, 1) * 255).astype(np.uint8)).filter(ImageFilter.BoxBlur(2 ** k)), np.float32) / 255 for c in range(x.shape[-1])], -1)
        hole = weight < 0.02
        total, weight = np.where(hole, blur(total), total), np.where(hole, blur(weight), weight)
    rgb = np.where(alpha > 0.5, a[..., :3], total / np.maximum(weight, 1e-4))
    return Image.fromarray((np.concatenate([np.clip(rgb, 0, 1), alpha], -1) * 255 + 0.5).astype(np.uint8), "RGBA")


def leaf_texture(size=1024):
    """Left: a spray of broad leaves. Right: a fir bough, stem at the bottom."""
    big = size * 2
    out = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    d = ImageDraw.Draw(out)
    rng = np.random.default_rng(9)
    half = big // 2

    def leaf(x, y, spin, length, width, colour):
        t = np.linspace(0, 1, 12)
        edge = np.sin(np.pi * t ** 0.8) ** 1.15 * width      # broad near the stalk, drawn to a point
        rim = [((2 * a - 1) * length, e) for a, e in zip(t, edge)] + [((2 * a - 1) * length, -e) for a, e in zip(t[::-1], edge[::-1])]
        c, s = np.cos(spin), np.sin(spin)
        turn = lambda q: (x + q[0] * c - q[1] * s, y + q[0] * s + q[1] * c)  # noqa: E731
        d.polygon([turn(q) for q in rim], fill=(*colour.astype(int), 255))
        d.polygon([turn(q) for q in rim[:12]] + [turn((-length, 0))], fill=(*np.minimum(colour * 1.13, 255).astype(int), 255))

    # Two different sprays, one above the other; a card takes either.
    for k in range(680):
        r, a = 0.44 * np.sqrt(rng.random()), rng.random() * 2 * np.pi
        x, y = half * (0.5 + r * np.cos(a)), half * (0.5 + k % 2 + r * np.sin(a))
        shade = 0.50 + 0.50 * k / 680
        colour = np.array([rng.integers(150, 190), rng.integers(200, 230), rng.integers(88, 122)]) * shade
        leaf(x, y, a + rng.normal() * 0.6, half * rng.uniform(0.048, 0.066), half * rng.uniform(0.020, 0.027), colour)

    x0 = half * 1.5
    def needles(ax, ay, bx, by, long, count, shade):
        run, along = np.hypot(bx - ax, by - ay), np.arctan2(by - ay, bx - ax)
        d.line([(ax, ay), (bx, by)], fill=(96, 74, 50, 255), width=10)
        for k in range(count):
            t = k / count
            for s in (1, -1):
                a = along + s * rng.uniform(0.65, 0.95)
                ln = long * (1 - 0.55 * t) * rng.uniform(0.85, 1.1)
                px, py = ax + np.cos(along) * run * t, ay + np.sin(along) * run * t
                g = shade * rng.uniform(0.8, 1.0)
                d.line([(px, py), (px + np.cos(a) * ln, py + np.sin(a) * ln)], fill=(int(116 * g), int(176 * g), int(112 * g), 255), width=9)
    for k in range(15):
        t = k / 15
        y = big * (0.96 - 0.82 * t)
        reach = half * 0.40 * (1 - t * 0.72) * (0.6 + 0.4 * min(1, t * 5))
        for s in (1, -1):
            needles(x0, y, x0 + s * reach, y - reach * 0.62, half * 0.075, 26, 0.72 + 0.28 * t)
    needles(x0, big * 0.98, x0, big * 0.03, half * 0.08, 70, 1.0)
    return bleed(out.resize((size, size), Image.LANCZOS))


def bark_texture(size=512):
    """Long vertical ridges with cracks between them; tiles both ways."""
    rng = np.random.default_rng(4)
    y, x = np.mgrid[0:size, 0:size] / size

    def waves(fx, fy, count):
        total = 0
        for _ in range(count):
            a, b = rng.integers(1, fx + 1) * rng.choice([-1, 1]), rng.integers(0, fy + 1)
            total = total + np.sin(2 * np.pi * (a * x + b * y + rng.random())) / count ** 0.5
        return total
    warp = waves(3, 5, 8) * 0.018
    ridge = np.abs(np.sin(np.pi * 9 * (x + warp) + waves(2, 3, 6) * 0.5)) ** 0.55
    plates = np.abs(np.sin(np.pi * 5 * (y + waves(4, 2, 8) * 0.05))) ** 0.25
    h = np.clip(ridge * (0.72 + 0.28 * plates) + waves(60, 30, 40) * 0.05, 0, 1)
    colour = np.array([0.24, 0.17, 0.13]) * (1 - h[..., None]) + np.array([0.66, 0.53, 0.42]) * h[..., None]
    dx, dy = np.roll(h, -1, 1) - np.roll(h, 1, 1), np.roll(h, -1, 0) - np.roll(h, 1, 0)
    n = unit(np.stack([-dx * 5, dy * 5, np.ones_like(h)], -1))
    return Image.fromarray((colour * 255).astype(np.uint8)), Image.fromarray(((n * 0.5 + 0.5) * 255).astype(np.uint8))


def write_glb(path, parts):
    blob, views, accessors, prims = bytearray(), [], [], []

    def accessor(a, kind, component, target, bounds=False):
        while len(blob) % 4:
            blob.append(0)
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": a.nbytes, "target": target})
        blob.extend(a.tobytes())
        accessors.append({"bufferView": len(views) - 1, "componentType": component, "count": len(a), "type": kind}
                         | ({"normalized": True} if component == 5121 else {})
                         | ({"min": a.min(0).tolist(), "max": a.max(0).tolist()} if bounds else {}))
        return len(accessors) - 1
    triangles = 0
    for m, b in enumerate(parts):
        i = np.concatenate(b.i).astype("<u4").ravel()
        triangles += len(i) // 3
        colour = np.rint(np.clip(np.concatenate(b.c), 0, 1) * 255).astype("u1")
        prims.append({"material": m, "indices": accessor(i, "SCALAR", 5125, 34963), "attributes": {
            "POSITION": accessor(np.concatenate(b.p).astype("<f4"), "VEC3", 5126, 34962, True),
            "NORMAL": accessor(np.concatenate(b.n).astype("<f4"), "VEC3", 5126, 34962),
            "TEXCOORD_0": accessor(np.concatenate(b.uv).astype("<f4"), "VEC2", 5126, 34962),
            "COLOR_0": accessor(np.concatenate([colour, np.full((len(colour), 1), 255, "u1")], 1), "VEC4", 5121, 34962)}})
    # The scene links real materials; these only tell the baker which part is foliage.
    pbr = {"metallicFactor": 0.0, "roughnessFactor": 0.85}
    materials = [{"name": "tree_leaves", "pbrMetallicRoughness": pbr, "alphaMode": "MASK", "doubleSided": True, "extras": {"foliage": True}},
                 {"name": "tree_bark", "pbrMetallicRoughness": pbr}]
    while len(blob) % 4:
        blob.append(0)
    doc = json.dumps({"asset": {"version": "2.0", "generator": "SunsetSanctuary tools"}, "scene": 0, "scenes": [{"nodes": [0]}],
                      "nodes": [{"name": path.stem, "mesh": 0}], "meshes": [{"name": path.stem, "primitives": prims}], "materials": materials,
                      "accessors": accessors, "bufferViews": views, "buffers": [{"byteLength": len(blob)}]}).encode()
    doc += b" " * (-len(doc) % 4)
    path.write_bytes(struct.pack("<III", 0x46546C67, 2, 28 + len(doc) + len(blob)) + struct.pack("<II", len(doc), 0x4E4F534A) + doc
                     + struct.pack("<II", len(blob), 0x004E4942) + blob)
    print(f"{path.name}: {triangles:,} triangles, {path.stat().st_size // 1024} KB")


def triangles(path):
    doc = json.loads(path.read_text(encoding="utf-8"))
    uri = doc["buffers"][0]["uri"]
    data = base64.b64decode(uri.split(",", 1)[1]) if uri.startswith("data:") else (path.parent / uri).read_bytes()

    def read(index, width):
        a = doc["accessors"][index]
        view = doc["bufferViews"][a["bufferView"]]
        kind = np.dtype({5123: "<u2", 5125: "<u4", 5126: "<f4"}[a["componentType"]])
        start, step = view.get("byteOffset", 0) + a.get("byteOffset", 0), view.get("byteStride", kind.itemsize * width)
        return np.ndarray((a["count"], width), kind, data, start, (step, kind.itemsize))

    mesh = doc["meshes"][0]["primitives"][0]
    return read(mesh["attributes"]["POSITION"], 3).astype(float)[read(mesh["indices"], 1).reshape(-1, 3)]


def ground():
    """The lowest height of the ground under a trunk of the given radius."""
    a, b, c = np.moveaxis(triangles(ASSETS / "models" / "sanctuary-ground-collision.gltf"), 1, 0)
    e, f = b - a, c - a
    area = e[:, 0] * f[:, 2] - e[:, 2] * f[:, 0]
    area = np.where(np.abs(area) < 1e-9, np.inf, area)

    def height(x, z):
        px, pz = x - a[:, 0], z - a[:, 2]
        u, w = (px * f[:, 2] - pz * f[:, 0]) / area, (e[:, 0] * pz - e[:, 2] * px) / area
        return (a[:, 1] + u * e[:, 1] + w * f[:, 1])[(u >= -1e-6) & (w >= -1e-6) & (u + w <= 1.000001) & np.isfinite(area)].max()

    return lambda x, z, radius: min(height(x + radius * np.cos(t), z + radius * np.sin(t)) for t in np.arange(8) * np.pi / 4)


def plant():
    """Sinks every tree's foot just into the ground, wherever a scene has put it."""
    lowest = ground()
    for path in sorted((ASSETS.parent / "scenes").glob("*.scene.toml")):
        text = path.read_bytes().decode("utf-8")
        blocks = re.split(r"(?=^\[\[entities\]\])", text, flags=re.M)
        for i, block in enumerate(blocks):
            if "/models/trees/" not in block:
                continue
            at = re.search(r"^position = \[([^,]+), ([^,]+), ([^\]]+)\]", block, re.M)
            width = float(re.search(r"^scale = \[([^,]+),", block, re.M)[1])
            foot = lowest(float(at[1]), float(at[3]), 0.07 * width) - 0.03
            blocks[i] = block[:at.start(2)] + f"{foot:.4f}" + block[at.end(2):]
        planted = "".join(blocks)
        if planted != text:
            path.write_bytes(planted.encode("utf-8"))


def main():
    models, textures = ASSETS / "models" / "trees", ASSETS / "textures" / "trees"
    models.mkdir(parents=True, exist_ok=True)
    textures.mkdir(parents=True, exist_ok=True)
    for name, parts in {"broadleaf-a": broadleaf(3, 0.34, 13, 0.03), "broadleaf-b": broadleaf(8, 0.29, 11, -0.05), "pine": pine(5)}.items():
        for part in parts:
            assert all(np.isfinite(np.concatenate(a)).all() for a in (part.p, part.n)), name
        p, n, i = np.concatenate(parts[1].p), np.concatenate(parts[1].n), np.concatenate(parts[1].i)[:, None].reshape(-1, 3)
        assert (np.sum(np.cross(p[i[:, 1]] - p[i[:, 0]], p[i[:, 2]] - p[i[:, 0]]) * n[i[:, 0]], 1) > 0).all(), f"{name}: bark faces inwards"
        write_glb(models / f"{name}.glb", parts)
    leaf_texture().save(textures / "leaves.png", optimize=True)
    colour, normal = bark_texture()
    colour.save(textures / "bark.png", optimize=True)
    normal.save(textures / "bark-normal.png", optimize=True)
    plant()


if __name__ == "__main__":
    main()
