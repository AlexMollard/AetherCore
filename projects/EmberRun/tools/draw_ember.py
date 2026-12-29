"""Draws Ember Run's art: the forge floor, and the animated sprites, modelled and lit by its lava.

    python projects/EmberRun/tools/draw_ember.py

Needs numpy and Pillow. The sprites are distance fields seen from above at an angle.
"""
from multiprocessing import Pool
from pathlib import Path

import numpy as np
from PIL import Image

OUT = Path(__file__).resolve().parent.parent / "assets" / "ember"
F = np.float32
SUN = np.array((-0.45, 0.80, 0.40), F)
SUN /= np.linalg.norm(SUN)


def v(*a):
    return np.array(a, F)


def length(p):
    return np.sqrt((p * p).sum(-1))


def smooth(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


def noise(x, y, seed):
    xi, yi = np.floor(x), np.floor(y)
    fx, fy = x - xi, y - yi
    fx, fy = fx * fx * (3 - 2 * fx), fy * fy * (3 - 2 * fy)

    def h(a, b):
        s = np.sin(a * 127.1 + b * 311.7 + seed * 74.7) * 43758.5453
        return s - np.floor(s)

    return (h(xi, yi) * (1 - fx) + h(xi + 1, yi) * fx) * (1 - fy) + (h(xi, yi + 1) * (1 - fx) + h(xi + 1, yi + 1) * fx) * fy


def fbm(x, y, seed, octaves=5):
    return sum(noise(x * 2 ** i, y * 2 ** i, seed + i) * 0.5 ** (i + 1) for i in range(octaves))


# ── The floor: 16 by 9 units, the camera shows eight of the nine ─────────────────────

def arena(w=1920, h=1080):
    y, x = np.mgrid[0:h, 0:w].astype(np.float64)
    x, y = (x + 0.5) / w * 16 - 8, 4.5 - (y + 0.5) / h * 9
    wx, wy = x + (fbm(x, y, 3) - 0.5) * 0.10, y + (fbm(x, y, 9) - 0.5) * 0.10

    # Flagstones in uneven rows.
    row = np.floor(wy / 0.82)
    wide = 1.15 + 0.45 * noise(row, row * 0, 21)
    u = wx / wide + noise(row, row * 0 + 7, 22) * 3
    col = np.floor(u)
    gap = np.minimum(np.minimum(u - col, col + 1 - u) * wide, np.minimum(wy / 0.82 - row, row + 1 - wy / 0.82) * 0.82)
    tone = noise(col * 3.1, row * 5.7, 23)

    # An iron ring let into the middle, with eight spokes.
    r, a = np.hypot(x, y), np.arctan2(y, x)
    ring = np.minimum(np.abs(r - 2.15), np.abs(r - 1.72))
    spoke = np.where((r > 1.72) & (r < 2.15), np.abs(np.sin(a * 4)) * r / 4, 9)
    inlay = np.minimum(ring, spoke)

    edge = np.maximum(np.abs(x) - 6.35, np.abs(y) - 3.42)
    edge = edge + (fbm(x * 1.6, y * 1.6, 31) - 0.5) * 0.22  # ragged where the lava has eaten it

    height = smooth(0.0, 0.075, gap) * 0.075 + tone * 0.03 + fbm(x * 5, y * 5, 41) * 0.055
    height = np.where(inlay < 0.05, 0.075 + smooth(0.05, 0.02, inlay) * 0.03, height)
    height -= smooth(-0.10, 0.02, edge) * 0.30
    gy, gx = np.gradient(height, 9 / h, 16 / w)
    n = np.stack([-gx, gy, np.ones_like(gx)], -1)
    n /= length(n)[..., None]

    stone = v(0.040, 0.037, 0.046) * (0.72 + tone * 0.55 + fbm(x * 9, y * 9, 51) * 0.35)[..., None]
    iron = v(0.115, 0.066, 0.034) * (0.8 + 0.5 * fbm(x * 12, y * 12, 61))[..., None]
    base = np.where((inlay < 0.05)[..., None], iron, stone) * (0.35 + 0.65 * smooth(0.0, 0.05, gap))[..., None]
    key = np.clip(n @ v(-0.42, 0.55, 0.72), 0, 1)[..., None]
    img = base * (key * 1.5 + 0.35)

    # Lava light comes in over the edge and is caught by whatever faces it.
    near = np.exp(np.minimum(edge, 0) * 1.15)
    toward = np.stack([np.sign(x) * smooth(4.2, 6.2, np.abs(x)), np.sign(y) * smooth(1.6, 3.3, np.abs(y)), np.full_like(x, 0.55)], -1)
    img += base * (np.clip((n * toward).sum(-1), 0, 1.4) * near)[..., None] * v(9.0, 2.3, 0.45)
    # A few joints still glow.
    hot = smooth(0.030, 0.0, gap) * smooth(0.54, 0.74, fbm(x * 0.55 + 4, y * 0.55, 71)) * (inlay > 0.06)
    img += hot[..., None] * v(1.5, 0.42, 0.07)

    # The lava: bright veins between cooling plates.
    q = fbm(x * 0.9 + 3, y * 0.9, 81) * 2.4
    vein = 1 - np.abs(2 * fbm(x * 1.1 + q, y * 1.1 - q, 91) - 0.97) * 8.0
    heat = np.clip(vein, 0, 1) ** 1.8 * 0.62 + 0.055 + 0.22 * fbm(x * 0.7, y * 0.7, 95) ** 2 + 0.34 * np.exp(-np.maximum(edge, 0) * 4.5)
    lava = heat[..., None] * v(1.5, 0.0, 0.0) + (heat ** 1.9)[..., None] * v(0, 0.80, 0) + (heat ** 3.4)[..., None] * v(0, 0, 0.30)
    img = np.where((edge > 0)[..., None], lava, img)
    img *= (1 - 0.35 * smooth(5.0, 9.5, np.hypot(x, y * 1.5)))[..., None]
    img = (1 - np.exp(-img * 1.45)) ** (1 / 2.0)
    Image.fromarray((np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8)).save(OUT / "floor.png", optimize=True)


# ── The sprites ──────────────────────────────────────────────────────────────────────

def ball(p, c, r):
    return length(p - v(*c)) - r


def egg(p, c, r):
    q = (p - v(*c)) / v(*r)
    return (length(q) - 1) * min(r)


def rod(p, a, b, ra, rb):
    a, b = v(*a), v(*b)
    t = np.clip(((p - a) @ (b - a)) / ((b - a) @ (b - a)), 0, 1)
    return length(p - a - t[:, None] * (b - a)) - (ra + (rb - ra) * t)


def ring(p, c, big, small):
    q = p - v(*c)
    return np.hypot(np.hypot(q[:, 0], q[:, 2]) - big, q[:, 1]) - small


SOOT, BRASS, HOOD, SKIN, IRON, FLAME, RED = (
    (0.10, 0.09, 0.10), (0.62, 0.38, 0.15), (0.085, 0.20, 0.27), (0.05, 0.04, 0.05), (0.055, 0.042, 0.048), None, "red")


def spin(p, angle, i=0, j=2):
    q, c, s = p.copy(), np.cos(angle), np.sin(angle)
    q[:, i], q[:, j] = p[:, i] * c - p[:, j] * s, p[:, i] * s + p[:, j] * c
    return q


STRIDE = 0.90  # how far a walking keeper is turned to the right


def keeper(p, t, walking):
    """A small hooded keeper carrying a lit lantern. Standing, it breathes; walking, it bounces."""
    swing, beat = np.sin(t * 2 * np.pi), np.cos(t * 4 * np.pi)
    if walking:
        p = spin(p, STRIDE)
        p[:, 1] -= 0.05 - 0.05 * beat
        body = p.copy()
        body[:, 2] -= 0.20 * np.maximum(p[:, 1] - 0.1, 0)  # leaning into it
        body[:, 0] -= 0.05 * swing * p[:, 1]
        feet = [(-0.13, 0.05 + 0.11 * max(swing, 0), 0.21 * np.cos(t * 2 * np.pi)), (0.13, 0.05 + 0.11 * max(-swing, 0), -0.21 * np.cos(t * 2 * np.pi))]
        sway, drag = 0.10 * np.sin(t * 2 * np.pi - 1.1), 0.10
    else:
        body = p.copy()
        body[:, 1] /= 1 + 0.018 * swing
        feet = [(-0.13, 0.05, 0.10), (0.13, 0.05, 0.10)]
        sway, drag = 0.03 * swing, 0.0
    around = np.arctan2(body[:, 2], body[:, 0])
    folds = (0.018 * np.sin(around * 9) + drag * 0.35 * np.sin(around * 3 + t * 2 * np.pi)) * smooth(0.55, 0.05, body[:, 1])
    cloak = rod(body, (0, 0.20, -drag), (0, 0.66, 0), 0.33, 0.15) + folds
    hood = np.maximum(egg(body, (0, 0.92, -0.02), (0.27, 0.29, 0.27)), -egg(body, (0, 0.88, 0.24), (0.18, 0.20, 0.16)))
    tip = rod(body, (0, 1.10, -0.08), (0.04 + sway, 1.26 - drag * 0.6, -0.24 - drag), 0.12, 0.03)
    tail = rod(body, (0.05, 0.68, -0.15), (0.12 + sway, 0.52 + drag * 1.2 + sway * 0.5, -0.27 - drag * 2.4), 0.07, 0.045)
    hang = 0.6 * sway
    lamp = np.array([0.42, 0.44, 0.22 + hang], F)
    boots = np.minimum.reduce([egg(p, f, (0.09, 0.075, 0.13)) for f in feet])
    return [(np.minimum(np.minimum(cloak, hood), tip) * 0.8, HOOD), (np.minimum(ring(body, (0, 0.67, 0.0), 0.19, 0.065), tail), (0.70, 0.22, 0.08)),
            (ball(body, (0, 0.88, 0.03), 0.17), SKIN), (boots, (0.10, 0.055, 0.035)),
            (np.minimum(ball(body, (-0.07, 0.89, 0.20), 0.034), ball(body, (0.07, 0.89, 0.20), 0.034)), FLAME),
            (rod(body, (0.14, 0.56, 0.08), (0.40, 0.62, 0.22), 0.07, 0.05), HOOD),
            (np.minimum(ring(body, (0.42, 0.56, 0.22 + hang), 0.07, 0.025), ring(body, (0.42, 0.32, 0.22 + hang), 0.09, 0.03)), BRASS),
            (egg(body, lamp, (0.085, 0.11, 0.085)), FLAME)]


def hazard(p, t):
    """A spiked iron ball with a fire inside it, rolling to the right."""
    q = spin(p - v(0, 0.55, 0), t * 2 * np.pi, 0, 1)
    r = length(q)
    way = q / np.maximum(r, 1e-4)[:, None]
    g = (1 + 5 ** 0.5) / 2
    spikes = np.array([(s, u * g, 0) for s in (1, -1) for u in (1, -1)], F)
    spikes = np.concatenate([spikes, np.roll(spikes, 1, 1), np.roll(spikes, 2, 1)])
    spikes = spin(spikes / length(spikes)[:, None], 0.35)
    cos = np.clip((way @ spikes.T).max(1), -1, 1)
    along, off = r * cos, r * np.sqrt(np.maximum(1 - cos * cos, 0))
    thorn = np.maximum((off - 0.15 * np.clip((0.62 - along) / 0.32, 0, 1)) * 0.75, np.maximum(0.2 - along, along - 0.62))
    band = np.abs(np.abs(way @ v(0.3, 0.9, 0.3)) - 0.30) * r
    shell = np.maximum(r - 0.36, 0.075 - band)
    return [(np.minimum(shell, thorn) * 0.8, IRON), (r - 0.32, RED)]


def ember(p, t):
    """A shard of burning coal, afloat and turning a third of the way round in a loop."""
    q = spin(p - v(0, 0.57 + 0.05 * np.sin(t * 2 * np.pi), 0), t * 2 * np.pi / 3) * v(1, 0.66, 1)
    planes = [v(np.cos(k * np.pi / 3 + 0.3 * s), s * 0.75, np.sin(k * np.pi / 3 + 0.3 * s)) for k in range(6) for s in (1, -1)]
    return [((np.maximum.reduce([q @ (n / np.linalg.norm(n)) for n in planes]) - 0.235) * 0.8, FLAME)]


# The model, how many frames, seconds in each, and where it glows.
SPRITES = {
    "player": (lambda p, t: keeper(p, t, False), 8, 0.16, (0.42, 0.44, 0.22), 0.30, (1.0, 0.55, 0.16)),
    "walk": (lambda p, t: keeper(p, t, True), 8, 0.065, (0.43, 0.48, -0.14), 0.30, (1.0, 0.55, 0.16)),
    "hazard": (hazard, 16, 0.05, (0, 0.55, 0), 0.78, (1.0, 0.10, 0.05)),
    "ember": (ember, 16, 0.09, (0, 0.57, 0), 0.60, (1.0, 0.55, 0.12)),
}


def frame(job, size=192, over=2):
    name, index = job
    shape, count, _, (cx, cy, cz), reach, tint = SPRITES[name]
    model, n = (lambda p: shape(p, index / count)), size * over
    field = lambda q: np.minimum.reduce([d for d, _ in model(q)])
    pitch = 0.72
    fwd, up, right = v(0, -np.sin(pitch), -np.cos(pitch)), v(0, np.cos(pitch), -np.sin(pitch)), v(1, 0, 0)
    ys, xs = np.mgrid[0:n, 0:n].astype(F)
    sx, sy = ((xs + 0.5) / n * 2 - 1).ravel(), (1 - (ys + 0.5) / n * 2).ravel()
    centre = v(0, 0.55, 0)
    start = centre + sx[:, None] * right + sy[:, None] * up - fwd * 3
    t, hit, live = np.full(len(start), 1.6, F), np.zeros(len(start), bool), np.arange(len(start))
    for _ in range(90):
        d = field(start[live] + fwd * t[live, None])
        t[live] += d * 0.9
        hit[live[d < 0.002]] = True
        live = live[(d >= 0.002) & (t[live] < 4.6)]
        if not len(live):
            break

    # Its shadow on the floor, then its glow, then the thing itself.
    ground = start + fwd * (-start[:, 1] / fwd[1])[:, None]
    shade = 0.62 * smooth(0.55, 0.10, np.hypot(ground[:, 0] - 0.06, ground[:, 2] - 0.02))
    c = v(cx, cy, cz) - centre
    halo = np.exp(-((sx - c @ right) ** 2 + (sy - c @ up) ** 2) / (reach * 0.55) ** 2) * 0.70 * smooth(1.0, 0.7, np.maximum(np.abs(sx), np.abs(sy)))
    alpha = shade + halo * (1 - shade)
    rgb = v(*tint) * (halo / np.maximum(alpha, 1e-4))[:, None]

    at = np.flatnonzero(hit)
    p = start[at] + fwd * t[at, None]
    parts = model(p)
    which = np.argmin([d for d, _ in parts], 0)
    e = 0.004
    nrm = np.stack([field(p + v(*o)) - field(p - v(*o)) for o in ((e, 0, 0), (0, e, 0), (0, 0, e))], -1)
    nrm /= np.maximum(length(nrm)[:, None], 1e-6)
    ao = np.clip(1 - sum((s - field(p + nrm * s)) * w for s, w in ((0.05, 3.0), (0.13, 1.6), (0.28, 0.8))), 0.15, 1)
    lit, s = np.ones(len(p), F), 0.03
    while s < 1.2:
        lit = np.minimum(lit, np.clip(field(p + nrm * 0.012 + SUN * s) * 9 / s, 0, 1))
        s += max(0.04, s * 0.35)
    key = np.clip(nrm @ SUN, 0, 1) * lit
    face = np.clip(-(nrm @ fwd), 0, 1)
    rim = (1 - face) ** 2.5
    gleam = np.clip(nrm @ ((SUN - fwd) / np.linalg.norm(SUN - fwd)), 0, 1) ** 30 * key
    to = v(cx, cy, cz) - p
    dist = length(to)
    lamp = np.clip((nrm * to).sum(-1) / np.maximum(dist, 1e-3), 0, 1) / (0.12 + dist * dist * 6)
    out = np.zeros((len(p), 3), F)
    for k, (_, m) in enumerate(parts):
        on = which == k
        if m is FLAME:
            facet = (0.55 + 0.45 * np.clip(nrm @ v(-0.4, 0.8, 0.45), 0, 1))[:, None]
            out[on] = (v(1.7, 0.62, 0.10) * facet + v(1.2, 1.05, 0.55) * (face ** 3 * key)[:, None])[on]
        elif m == RED:
            out[on] = (v(2.3, 0.22, 0.05) * (0.5 + face[:, None]) + v(0.6, 0.6, 0.15) * (face ** 6)[:, None])[on]
        else:
            a = v(*m)
            col = a * (key[:, None] * v(2.6, 2.3, 2.1) + (ao * (0.5 + 0.3 * nrm[:, 1]))[:, None] * v(0.62, 0.55, 0.70))
            col += (rim * ao)[:, None] * v(0.85, 0.30, 0.09) + gleam[:, None] * v(0.5, 0.42, 0.34)
            out[on] = (col + (a + 0.04) * lamp[:, None] * v(*tint) * 0.9)[on]
    rgb[at], alpha[at] = (1 - np.exp(-out * 1.5)) ** (1 / 1.7), 1

    img = np.concatenate([rgb * alpha[:, None], alpha[:, None]], -1).reshape(size, over, size, over, 4).mean((1, 3))
    img[..., :3] /= np.maximum(img[..., 3:], 1e-4)
    return name, (np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8)


def sheet(name, frames):
    """The frames four to a row, with the atlas and the animation that play them."""
    size, rows = frames[0].shape[0], len(frames) // 4
    grid = np.concatenate([np.concatenate(frames[r * 4:r * 4 + 4], 1) for r in range(rows)])
    Image.fromarray(grid, "RGBA").save(OUT / f"{name}.png", optimize=True)
    ids = [f"{int.from_bytes(name.encode(), 'little') % 0xffffffff:08x}{i + 1:08x}" for i in range(len(frames))]
    atlas = ["# Written by tools/draw_ember.py", "", "[atlas]", 'filter = "linear"', 'import_preset = "grid"', 'import_provenance = "native"',
             f"pixels_per_unit = {size:.1f}", "schema_version = 2.0", f"sprite_count = {len(frames)}.0", f'texture = "project://assets/ember/{name}.png"',
             f"texture_height = {rows * size}.0", f"texture_width = {4 * size}.0", 'wrap = "clamp"', "", "[slice]", "alpha_threshold = 1.0",
             f"cell_height = {size}.0", f"cell_width = {size}.0", "columns = 0.0", 'origin = "top-left"', "padding_x = 0.0", "padding_y = 0.0",
             "rows = 0.0", "spacing_x = 0.0", "spacing_y = 0.0", "trim_alpha = false", "", "[sprite]"]
    clip = ["# Written by tools/draw_ember.py", "", "[animation]", f'atlas = "project://assets/ember/{name}.spriteatlas.toml"', "event_count = 0.0",
            f"frame_count = {len(frames)}.0", 'loop_mode = "loop"', f'name = "{name}"', "schema_version = 1.0", "", "[frame]"]
    for i, key in enumerate(ids):
        fields = {"border_bottom": 0.0, "border_left": 0.0, "border_right": 0.0, "border_top": 0.0, "collision_count": 0.0, "height": float(size), "id": key,
                  "name": f"{name}_{i}", "persistent_key": f"grid:{i % 4}:{i // 4}", "pivot_x": 0.5, "pivot_y": 0.5, "width": float(size),
                  "x": float(i % 4 * size), "y": float(i // 4 * size)}
        atlas += [f"{i}.{k} = " + (f'"{x}"' if isinstance(x, str) else str(x)) for k, x in fields.items()]
        clip += [f"{i}.duration = {SPRITES[name][2]}", f'{i}.sprite_id = "{key}"']
    (OUT / f"{name}.spriteatlas.toml").write_text("\n".join(atlas) + "\n", encoding="utf-8", newline="\r\n")
    (OUT / f"{name}.spriteanim.toml").write_text("\n".join(clip) + "\n", encoding="utf-8", newline="\r\n")


if __name__ == "__main__":
    arena()
    done = {name: [] for name in SPRITES}
    with Pool(4) as pool:
        for name, pixels in pool.imap(frame, [(name, i) for name in SPRITES for i in range(SPRITES[name][1])]):
            done[name].append(pixels)
    for name, frames in done.items():
        sheet(name, frames)
