"""Builds the street lead's motion clips: idle, walk and run.

    python projects/AnimeNPR/tools/motion/build_clips.py

Writes projects/AnimeNPR/animations/Street_*.anim. Idle and walk start from the Mixamo takes beside
them, with the posture straightened and the arms rebuilt; the run is made here from foot contacts.

Everything is a turn from a T-pose relative to the parent bone, in the engine's shared humanoid frame
(character's left +X, up +Y, forward +Z), so the clips fit any humanoid character.
"""
import struct
from pathlib import Path

import numpy as np

CLIPS = Path(__file__).resolve().parents[2] / "animations"
FINGERS = [f"{side}Hand{finger}{joint}" for side in ("Left", "Right") for finger in ("Index", "Middle", "Ring", "Pinky") for joint in "123"]
THUMBS = [f"{side}HandThumb{joint}" for side in ("Left", "Right") for joint in "123"]

# Leg measurements for the run, in metres; clips store hips movement in hip heights.
THIGH, SHIN, ANKLE, HIP_WIDTH = 0.353, 0.415, 0.123, 0.077
HIP_HEIGHT = 0.8075
RUN_SECONDS, RUN_SPEED = 0.68, 3.0


# Quaternions are xyzw arrays whose leading axes are keys.
def mul(a, b):
    a, b = np.broadcast_arrays(a, b)
    av, aw, bv, bw = a[..., :3], a[..., 3:], b[..., :3], b[..., 3:]
    return np.concatenate([aw * bv + bw * av + np.cross(av, bv), aw * bw - (av * bv).sum(-1, keepdims=True)], -1)


def inv(q):
    return q * np.array([-1, -1, -1, 1])


def turn(axis, degrees):
    half = np.radians(np.asarray(degrees, float))[..., None] / 2
    return np.concatenate([np.sin(half) * np.eye(3)["xyz".index(axis)], np.cos(half)], -1)


def chain(*turns):
    out = turns[0]
    for q in turns[1:]:
        out = mul(out, q)
    return out


def rotate(q, v):
    return mul(mul(q, np.append(np.asarray(v, float), 0.0)), inv(q))[..., :3]


def mean(q):
    q = q * np.where((q @ q[0])[:, None] < 0, -1, 1)
    return q.sum(0) / np.linalg.norm(q.sum(0))


def from_axes(x, y, z):
    m = np.stack([x, y, z], -1)
    # The turns here stay well under 180 degrees, so w never nears zero.
    w = np.sqrt(np.maximum(1 + m[:, 0, 0] + m[:, 1, 1] + m[:, 2, 2], 1e-9)) / 2
    return np.stack([(m[:, 2, 1] - m[:, 1, 2]) / (4 * w), (m[:, 0, 2] - m[:, 2, 0]) / (4 * w), (m[:, 1, 0] - m[:, 0, 1]) / (4 * w), w], -1)


def load(name):
    """Rotations in the shared frame, plus the hips' movement in hip heights."""
    data = (CLIPS / name).read_bytes()
    _, count, name_length, _ = struct.unpack_from("<IIHH", data, 4)
    at, turns, hips, times = 16 + name_length, {}, None, None
    for _ in range(count):
        _, path, _, _, _, keys, _ = struct.unpack_from("<IBBBBII", data, at)
        length = struct.unpack_from("<H", data, at + 16)[0]
        bone = data[at + 18:at + 18 + length].decode().replace("mixamorig:", "")
        at += 18 + length
        bind = np.frombuffer(data, "<f4", 20, at).astype(float)
        times = np.frombuffer(data, "<f4", keys, at + 80).astype(float)
        values = np.frombuffer(data, "<f4", keys * 4, at + 80 + keys * 4).reshape(-1, 4).astype(float)
        at += 80 + keys * 20
        if path == 1:
            turns[bone] = chain(bind[:4], values, bind[4:8])
        elif path == 0 and bone == "Hips":
            hips = (values[:, :3] - bind[8:11]) @ bind[11:].reshape(3, 3)
    return times, turns, hips


def save(name, times, turns, hips):
    bind = np.array([0, 0, 0, 1] * 2 + [0, 0, 0] + [1, 0, 0, 0, 1, 0, 0, 0, 1], "<f4").tobytes()
    channels = [("Hips", 0, np.pad(hips, ((0, 0), (0, 1))))] + [(bone, 1, q) for bone, q in turns.items()]
    out = [b"ANIM", struct.pack("<IIHH", 5, len(channels), len(name), 3), name.encode()]
    for bone, path, values in channels:
        values = np.broadcast_to(values, (len(times), 4)).copy()
        if path == 1:
            for i in range(1, len(values)):
                values[i] *= -1 if values[i] @ values[i - 1] < 0 else 1
        out += [struct.pack("<IBBBBIIH", 0, path, 0, 0, 0, len(times), 0, len(bone)), bone.encode(), bind,
                times.astype("<f4").tobytes(), values.astype("<f4").tobytes()]
    (CLIPS / f"{name}.anim").write_bytes(b"".join(out))
    print(f"wrote {name}.anim")


def arm(side, forward, out, elbow, inward=0.0):
    """Upper arm and forearm for an arm hanging down, swung `forward`, held `out` from the body."""
    s = 1 if side == "Left" else -1
    return {f"{side}Arm": chain(turn("x", -np.asarray(forward, float)), turn("y", -s * np.asarray(inward, float)), turn("z", -s * (90 - np.asarray(out, float)))),
            f"{side}ForeArm": turn("y", -s * np.asarray(elbow, float))}


def curl(degrees):
    return {bone: turn("z", (-1 if bone.startswith("Left") else 1) * degrees) for bone in FINGERS}


def idle():
    times, turns, hips = load("MixamoHumanoid_mixamo.com.anim")
    # The take stands leaning back on bent knees. Per leg, hip + knee + foot come to nothing, so the soles stay flat.
    for bone, degrees in {"Spine": 5, "Spine2": 4, "Neck": -6, "LeftUpLeg": 5, "LeftLeg": -10, "LeftFoot": 5,
                          "RightUpLeg": 7, "RightLeg": -16, "RightFoot": 9}.items():
        turns[bone] = mul(turns[bone], turn("x", degrees))
    hips = hips + [0, 0.022, 0]
    # New arms, clear of a wide coat, that keep the take's small movements.
    for side in ("Left", "Right"):
        for bone, q in {**arm(side, 2, 25, 16), f"{side}Hand": turn("x", 0)}.items():
            turns[bone] = chain(q, inv(mean(turns[bone])), turns[bone])
    pick = np.r_[0:len(times) - 1:3, len(times) - 1]
    save("Street_Idle", times[pick], {bone: q[pick] for bone, q in turns.items()}, hips[pick])
    return {bone: mean(turns[bone]) for bone in FINGERS + THUMBS}


def walk(hands):
    times, turns, hips = load("MixamoHumanoid_Walk.anim")
    turns["Spine"] = mul(turns["Spine"], turn("x", 2))
    for side, other in (("Left", "Right"), ("Right", "Left")):
        # Each arm swings with the opposite leg.
        thigh = rotate(turns[f"{other}UpLeg"], [0, -1, 0])
        pitch = np.degrees(np.arctan2(thigh[:, 2], -thigh[:, 1]))
        swing = (pitch - pitch.mean()) * 0.8
        turns.update(arm(side, swing - 1, 14, 20 + 0.45 * swing))
        turns[f"{side}Shoulder"] = mean(turns[f"{side}Shoulder"])
        turns[f"{side}Hand"] = turn("x", 0)
    save("Street_Walk", times, {**turns, **hands}, hips)


def loop(phase, knots):
    """A smooth closed curve through (phase, value...) knots."""
    knots = np.array(knots, float)
    at, value = knots[:, 0], knots[:, 1:]
    at = np.r_[at[-2:] - 1, at, at[:2] + 1]
    value = np.r_[value[-2:], value, value[:2]]
    slope = np.zeros_like(value)
    slope[1:-1] = (value[2:] - value[:-2]) / (at[2:] - at[:-2])[:, None]
    i = np.searchsorted(at, phase, "right") - 1
    width = (at[i + 1] - at[i])[:, None]
    u = ((phase - at[i])[:, None]) / width
    return ((2 * u**3 - 3 * u**2 + 1) * value[i] + (u**3 - 2 * u**2 + u) * width * slope[i]
            + (3 * u**2 - 2 * u**3) * value[i + 1] + (u**3 - u**2) * width * slope[i + 1])


def run(hands):
    stance, front = 0.32, 0.27  # share of the cycle a foot is down, and how far ahead of the hips it lands
    toe = np.array([0.11, -0.063])  # ankle to ball of the foot: forward, up
    phase = np.linspace(0, 1, 33)
    down = np.linspace(0, stance, 6)
    keys = len(phase)

    # Once a stride and twice a stride, both peaking over the planted right foot. `late` makes a part
    # follow the one it hangs from, which is what keeps the body from moving as one stiff piece.
    def once(late=0.0):
        return np.cos(2 * np.pi * (phase - 0.17 - late))

    def twice(late=0.0):
        return np.cos(4 * np.pi * (phase - 0.17 - late))

    def ankle_down(p, pitch):
        c, s = np.cos(np.radians(pitch)), np.sin(np.radians(pitch))
        ball = np.array([front - RUN_SPEED * RUN_SECONDS * p, ANKLE + toe[1]])
        return ball - [c * toe[0] + s * toe[1], c * toe[1] - s * toe[0]]

    # Heel lift through the stride, then where the ankle is: planted on the ground, then through the air.
    lifts = np.interp(down, [0, 0.14, stance], [0, 0, 50])
    foot = [(p, *ankle_down(p, lift), lift) for p, lift in zip(down, lifts)]
    foot += [(0.46, -0.45, 0.39, 80), (0.60, -0.20, 0.45, 62), (0.74, 0.13, 0.35, 22), (0.88, 0.31, 0.20, -10)]

    def yaw(late=0.0):
        return 10 * np.cos(2 * np.pi * (phase - 0.9 - late))  # the hips follow the right leg forward

    # The hips dip and lean over the planted foot, dropping on the side that is in the air.
    pelvis = chain(turn("y", yaw()), turn("z", 5 * once(0.02)), turn("x", 5 + 2 * twice(0.04)))
    centre = np.stack([-0.014 * once(), 0.845 - 0.034 * twice(), np.zeros(keys)], -1)
    turns = {"Hips": pelvis}
    for side, late in (("Right", 0.0), ("Left", 0.5)):
        s = 1 if side == "Left" else -1
        curve = loop((phase + late) % 1, foot)
        hip = centre + rotate(pelvis, [s * HIP_WIDTH, -0.04, 0])
        ankle = np.stack([np.full(keys, s * 0.045), curve[:, 1], curve[:, 0]], -1)
        reach = ankle - hip
        length = np.minimum(np.linalg.norm(reach, axis=1), (THIGH + SHIN) * 0.995)
        along = reach / np.linalg.norm(reach, axis=1)[:, None]
        hinge = np.cross(along, [0, 0, 1])
        hinge *= np.sign(hinge[:, :1]) / np.linalg.norm(hinge, axis=1)[:, None]
        open_hip = np.arccos(np.clip((THIGH**2 + length**2 - SHIN**2) / (2 * THIGH * length), -1, 1))[:, None]
        knee_way = np.cross(along, hinge)
        knee_way *= np.sign(knee_way[:, 2:])
        thigh = np.cos(open_hip) * along + np.sin(open_hip) * knee_way
        shin = along * length[:, None] - thigh * THIGH
        shin /= np.linalg.norm(shin, axis=1)[:, None]
        world = {bone: from_axes(hinge, -way, np.cross(hinge, -way)) for bone, way in (("UpLeg", thigh), ("Leg", shin))}
        lift = curve[:, 2]
        world["Foot"] = turn("x", lift)
        # Toes stay on the ground while the heel comes up.
        world["ToeBase"] = turn("x", np.where((phase + late) % 1 <= stance, 0, lift * 0.75))
        parent = pelvis
        for bone, q in world.items():
            turns[f"{side}{bone}"] = mul(inv(parent), q)
            parent = q

        # Each arm swings with the opposite leg; the forearm, then the hand, trail behind it.
        def swing(lag):
            at = 2 * np.pi * (phase - 0.87 + late + 0.5 - lag)
            return np.cos(at) + 0.15 * np.cos(2 * at)

        size = 1.0 if side == "Left" else 0.9  # nobody runs evenly
        turns.update(arm(side, -8 + size * 36 * swing(0), 23 - 4 * swing(0.04), 92 + 17 * swing(0.07), 2 + 5 * swing(0.02)))
        turns[f"{side}Shoulder"] = chain(turn("y", -s * 8 * swing(-0.03)), turn("z", s * (2 - 4 * twice(0.09))))
        turns[f"{side}Hand"] = chain(turn("z", -s * (6 - 12 * swing(0.16))), turn("y", s * 5 * twice(0.14)))
    # The twist, the lean and the give of each landing travel up the back a little later at every bone.
    for i, bone in enumerate(("Spine", "Spine1", "Spine2")):
        lag = 0.03 * (i + 1)
        turns[bone] = chain(turn("y", -0.8 * yaw(lag)), turn("z", -2 * once(0.02 + lag)), turn("x", 2.5 + 2 * twice(lag)))
    # The head keeps looking where she is going, with a small nod after each landing.
    turns["Neck"] = chain(turn("y", 0.6 * yaw(0.09)), turn("z", 0.5 * once(0.1)), turn("x", -9 - 2.5 * twice(0.06)))
    turns["Head"] = chain(turn("y", 0.6 * yaw(0.09)), turn("z", 0.5 * once(0.1)), turn("x", -8 - 1.5 * twice(0.02)))
    hips = np.stack([centre[:, 0] / HIP_HEIGHT, (centre[:, 1] - ANKLE) / HIP_HEIGHT - 1, np.zeros(keys)], -1)
    save("Street_Run", phase * RUN_SECONDS, {**turns, **{b: hands[b] for b in THUMBS}, **curl(36)}, hips)


if __name__ == "__main__":
    relaxed = idle()
    walk(relaxed)
    run(relaxed)
