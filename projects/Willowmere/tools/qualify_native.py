"""Drive a running Willowmere Editor through its normal input and public script API."""
from pathlib import Path
import argparse
import json
import math
import subprocess
import time

ROOT = Path(__file__).resolve().parents[3]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--ctl", type=Path, default=ROOT / "build/vs2026-msvc/tools/control-client/Debug/aether-ctl.exe")
parser.add_argument("--port", default="19010")
parser.add_argument("--entity", type=int, default=1048576)
parser.add_argument("--width", type=float, default=2560)
parser.add_argument("--height", type=float, default=1421)
parser.add_argument("--report-dir", type=Path, default=ROOT / "logs/willowmere")
args = parser.parse_args()
args.report_dir.mkdir(parents=True, exist_ok=True)


def call(method, params=None):
    command = [str(args.ctl), "--port", str(args.port), method]
    if params is not None:
        command.append(json.dumps(params))
    result = subprocess.run(command, capture_output=True, text=True, timeout=15)
    if result.returncode:
        raise RuntimeError(result.stderr or result.stdout)
    return json.loads(result.stdout)


def state():
    return call("scene.scripts", {"id": args.entity})["scripts"][0]["properties"]


def wait(check, timeout=35):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        current = state()
        if check(current):
            return current
        time.sleep(.25)
    raise AssertionError(state())


def click(at):
    camera = call("camera.info")["position"]
    yaw, pitch = math.radians(35), math.radians(48)
    delta = [at[i] - camera[i] for i in range(3)]
    right = (math.cos(yaw), 0, -math.sin(yaw))
    up = (-math.sin(yaw) * math.sin(pitch), math.cos(pitch), -math.cos(yaw) * math.sin(pitch))
    position = [args.width / 2 + sum(a * b for a, b in zip(delta, right)) * args.height / 36,
                args.height / 2 - sum(a * b for a, b in zip(delta, up)) * args.height / 36]
    call("engine.send_input", {"mouse_up": ["left"]})
    time.sleep(.1)
    call("engine.send_input", {"mouse_pos": position, "mouse_down": ["left"]})
    time.sleep(.15)
    call("engine.send_input", {"mouse_up": ["left"]})


report = {"status": "failed", "steps": []}
try:
    def record(step, current):
        report["steps"].append({"step": step, "state": current})
    record("connected", wait(lambda s: s["Connected"]))
    if not state()["QuestComplete"]:
        click((-4.5, 1.5, 3.5))
        record("gather-five-logs", wait(lambda s: s["Logs"] >= 5))
    click((2.5, 1, 2.5))
    record("guide-quest-reward", wait(lambda s: s["QuestComplete"] and s["Coins"] >= 5))
    click((9.5, .5, 3.5))
    record("mine-ore", wait(lambda s: s["Ore"] >= 1))
    click((14.5, .5, 12.5))
    record("combat-reward", wait(lambda s: s["Coins"] >= 7))
    for _ in range(9):
        click((-8.5, 0, -6.5))
    record("blocked-click-feedback", wait(lambda s: s["Connected"] and "blocked" in s["Feedback"].lower()))
    call("viewport.screenshot", {"path": str(args.report_dir / "native-gameplay.png")})
    report["status"] = "passed"
finally:
    call("engine.send_input", {"clear": True})
    (args.report_dir / "native-gameplay.json").write_text(json.dumps(report, indent=2))
print(json.dumps(report, indent=2))
