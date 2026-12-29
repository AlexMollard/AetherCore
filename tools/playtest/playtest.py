"""Play a project under Vulkan validation and judge what happened.

One launch phase of scripts/Run-DebugGauntlet.ps1, which passes everything in:

  editor   open the project, press Play, check the hero walks on her own and take the
           project's fixed shots.
  runtime  run the same project in the standalone game and check its scripts run.

Either way the log must be clean: any error, validation message or unexplained warning
fails (an unresolved mesh, a texture that did not load, a leaked GPU resource), and so
does a crash, a hang or an unclean exit. Writes one JSON phase; exits 1 on failure.

What a project expects is in <project>/playtest/playtest.json. Without that file only the
log, startup and shutdown are judged.

A shot fails only if it is broken on its own terms: blank, or showing the missing-texture
colour. One that merely differs from its checked-in reference is reported as a changed look
and passes, because effects and scenes are meant to change; accept the new look by rerunning
with --update-references.
"""
import argparse
import ctypes
import json
import math
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import time
from pathlib import Path

WINDOWS = os.name == 'nt'
EXE = '.exe' if WINDOWS else ''
READY = re.compile(r'Startup scene .* loaded')

# Mirrors Measure-ValidationFindings in scripts/Qualification.Common.ps1: what the Vulkan
# loader says about layers other programs installed. A VUID is always ours.
LOADER_NOISE = re.compile(
    r'Validation: General: (Removing layer .* because it is a duplicate'
    r'|Layer .* uses API version .* older than the application specified API version'
    r'|Layer .* forced disabled because name matches filter of env var'
    r'|loader_get_json: Failed to open JSON file .*[\\/]EOSOverlayVkLayer-Win(32|64)\.json)')
# Warnings about this machine rather than the project.
MACHINE_WARNINGS = re.compile(r'Swapchain MAILBOX present mode unsupported|NVIDIA Aftermath DLL not found')

# Looks are compared as a coarse grid, so particles, hair and driver rounding do not count
# as a change but a missing object or different light does.
GRID = (48, 27)
MEAN_LIMIT = 6.0
CELL_LIMIT = 48.0
# Share of the picture in the missing-texture magenta, and the least contrast of a real picture.
MAGENTA_LIMIT = 0.0005
CONTRAST_LIMIT = 4.0


def classify(lines):
    found = dict(errors=[], warnings=[], advisories=[], project=[], benign=[])
    for line in lines:
        noise = LOADER_NOISE.search(line) and not re.search(r'\bVUID-|Validation (Error|Warning)', line)
        if re.search(r'\b(ERRO|ERROR|FATAL)\b', line):
            found['benign' if noise else 'errors'].append(line)
        elif re.search(r'\bWARN\b', line):
            if noise or MACHINE_WARNINGS.search(line):
                found['benign'].append(line)
            else:
                found['warnings' if 'Validation:' in line else 'project'].append(line)
        elif re.search(r'\bINFO\b.*Validation:', line):
            found['advisories'].append(line)
    return found


def compare(reference, capture):
    """(mean, worst cell) difference in 0..255 between two images' common central view."""
    from PIL import Image, ImageChops
    images = [Image.open(path).convert('RGB') for path in (reference, capture)]
    # The vertical field of view is fixed, so a wider window only adds to the sides.
    aspect = min(image.width / image.height for image in images)
    grids = []
    for image in images:
        margin = (image.width - image.height * aspect) / 2
        grids.append(image.resize(GRID, Image.Resampling.BOX, (margin, 0, image.width - margin, image.height)))
    channels = ImageChops.difference(*grids).tobytes()
    cells = [max(channels[i:i + 3]) for i in range(0, len(channels), 3)]
    return sum(cells) / len(cells), max(cells)


def broken(capture):
    """Why a capture cannot be right whatever the scene is meant to look like, or None."""
    from PIL import Image, ImageStat
    image = Image.open(capture).convert('RGB')
    if ImageStat.Stat(image.convert('L').resize(GRID, Image.Resampling.BOX)).stddev[0] < CONTRAST_LIMIT:
        return 'is blank'
    # Light and tone mapping dim and tint the marker, so test the hue rather than one colour.
    pixels = image.resize((480, 270), Image.Resampling.NEAREST).tobytes()
    magenta = sum(1 for r, g, b in zip(pixels[0::3], pixels[1::3], pixels[2::3]) if min(r, b) > 90 and g < 0.3 * min(r, b) and max(r, b) < 1.6 * min(r, b))
    if magenta > MAGENTA_LIMIT * 480 * 270:
        return f'shows missing-texture magenta over {magenta / (480 * 270):.1%} of the picture'
    return None


def hang_stacks(pid):
    """Our own frames from every thread of a process that stopped responding."""
    roots = [os.environ.get(name, '') for name in ('ProgramFiles(x86)', 'ProgramFiles')]
    cdb = next((path for root in roots for path in Path(root).glob('Windows Kits/1*/Debuggers/x64/cdb.exe')), None) if WINDOWS else None
    if cdb is None:
        return ['<cdb not installed - install the Windows SDK Debuggers for hang stacks>']
    try:
        # Attach, dump, detach; never "go", which would wait for a fault that is not coming.
        output = subprocess.run([str(cdb), '-p', str(pid), '-c', '~*k 24; qd'], capture_output=True, text=True, errors='replace', timeout=120).stdout
    except subprocess.TimeoutExpired:
        return ['<cdb timed out>']
    sites = [line.split()[-1] for line in output.splitlines() if re.search(r'!aether::|!main\b|condition_variable::wait', line)]
    return list(dict.fromkeys(sites))[:24] or ['<no engine frames>']


def request_close(pid):
    if not WINDOWS:
        windows = subprocess.run(['wmctrl', '-lp'], capture_output=True, text=True).stdout if shutil.which('wmctrl') else ''
        for line in windows.splitlines():
            if line.split()[2] == str(pid):
                subprocess.run(['wmctrl', '-ic', line.split()[0]])
        return
    from ctypes import wintypes
    user32 = ctypes.windll.user32

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def close(window, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(wintypes.HWND(window), ctypes.byref(owner))
        name = ctypes.create_unicode_buffer(64)
        user32.GetClassNameW(wintypes.HWND(window), name, 64)
        # Not GLFW's hidden message window, which has a class of its own.
        if owner.value == pid and name.value.startswith('GLFW') and 'elper' not in name.value:
            user32.PostMessageW(wintypes.HWND(window), 0x0010, 0, 0)  # WM_CLOSE
        return True

    user32.EnumWindows(close, 0)


class Playtest:
    def __init__(self, args):
        self.args = args
        self.failures = []
        self.shots = []
        self.walked = None
        multi = any(line.startswith('CMAKE_CONFIGURATION_TYPES:')
                    for line in (args.build_root / 'CMakeCache.txt').read_text(errors='replace').splitlines())
        config = args.config if multi else ''
        name = 'Editor' if args.target == 'editor' else 'AetherGame'
        self.exe = args.build_root / 'src/app' / config / (name + EXE)
        self.client = args.build_root / 'tools/control-client' / config / ('aether-ctl' + EXE)
        self.log = args.user_state / 'logs' / (name + '.log')
        self.captures = args.user_state / 'shots'
        expectations = args.project / 'playtest/playtest.json'
        self.expected = json.loads(expectations.read_text(encoding='utf-8')) if expectations.exists() else {}
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            probe.bind(('127.0.0.1', 0))
            self.port = probe.getsockname()[1]

    def fail(self, message):
        self.failures.append(message)

    def lines(self):
        text = self.log.read_text(encoding='utf-8', errors='replace') if self.log.exists() else ''
        return re.sub(r'\x1b\[[0-9;]*m', '', text).splitlines()

    def call(self, method, **params):
        done = subprocess.run([str(self.client), '--port', str(self.port), method, '-'], input=json.dumps(params),
                              capture_output=True, text=True, encoding='utf-8', timeout=45)
        if done.returncode != 0:
            raise RuntimeError(f'{method}: {(done.stderr or done.stdout).strip()}')
        return json.loads(done.stdout or '{}')

    def wait(self, seconds, condition, step=0.25):
        """The first truthy result of condition(), or None on timeout or if the process ends."""
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline and self.process.poll() is None:
            result = condition()
            if result:
                return result
            time.sleep(step)
        return None

    def launch(self):
        arguments = [str(self.exe), '--validation']
        environment = dict(os.environ, AETHER_USER_DATA_DIR=str(self.args.user_state), AETHER_CONTROL_PORT='off')
        if self.args.target == 'editor':
            arguments += ['--project', str(self.args.project), '--agent', '--background', '--agent-name', 'gauntlet', '--control-port', str(self.port)]
        else:
            # The documented override: it beats a data/project.pak left in the build tree.
            environment['AETHER_PROJECT_DIR'] = str(self.args.project)
        startup = None
        if WINDOWS:
            startup = subprocess.STARTUPINFO()
            startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW  # hidden: SW_HIDE is the default
        # shaders:// and engine.pak resolve against the working directory.
        self.process = subprocess.Popen(arguments, cwd=self.args.build_root, env=environment, startupinfo=startup,
                                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def play_in_editor(self):
        self.call('engine.play')
        if not self.wait(120, lambda: self.call('info').get('playState') == 'playing'):
            return self.fail('Play never started')
        started = time.monotonic()
        hero = self.expected.get('hero')
        if hero:
            entity = next((e['id'] for e in self.call('scene.entities')['entities'] if e['name'] == hero), None)
            if entity is None:
                return self.fail(f"No entity named '{hero}' in the scene")
            position = lambda: self.call('scene.get', id=entity)['position']
            start = position()
            self.walked = 0.0

            def moved():
                self.walked = max(self.walked, math.dist(start, position()))
                return self.walked >= self.expected['walkMeters']
            if not self.wait(max(20, self.args.run_seconds), moved):
                self.fail(f"'{hero}' moved {self.walked:.2f} m; expected {self.expected['walkMeters']} m")
        self.wait(self.args.run_seconds - (time.monotonic() - started), lambda: False)
        for shot in self.expected.get('shots', []):
            self.shoot(shot)
        self.call('engine.stop')
        if not self.wait(30, lambda: self.call('info').get('playState') not in ('playing', 'paused')):
            self.fail('Play never stopped')

    def shoot(self, shot):
        self.call('engine.send_input', down=[shot['key']])
        time.sleep(0.2)
        self.call('engine.send_input', up=[shot['key']])
        time.sleep(2.5)  # hair and exposure settle
        self.captures.mkdir(parents=True, exist_ok=True)
        capture = self.captures / (shot['name'] + '.png')
        self.call('render.capture_texture', name='PostProcess.FinalColor', path=str(capture))
        sizes = [0, -1]

        def written():
            sizes[:] = [capture.stat().st_size if capture.exists() else 0, sizes[0]]
            return sizes[0] > 0 and sizes[0] == sizes[1]
        if not self.wait(20, written):
            return self.fail(f"Shot '{shot['name']}' was never captured")
        problem = broken(capture)
        if problem:
            self.shots.append(dict(name=shot['name'], status='fail', detail=problem, capture=str(capture)))
            return self.fail(f"Shot '{shot['name']}' {problem}; see {capture}")
        reference = self.args.project / 'playtest' / (shot['name'] + '.png')
        if self.args.update_references:
            from PIL import Image
            image = Image.open(capture).convert('RGB')
            image.resize((image.width * 180 // image.height, 180), Image.Resampling.LANCZOS).save(reference, optimize=True)
        if not reference.exists():
            return self.fail(f'No reference for shot; create it with --update-references: {reference}')
        mean, worst = compare(reference, capture)
        changed = mean > MEAN_LIMIT or worst > CELL_LIMIT
        self.shots.append(dict(name=shot['name'], status='changed' if changed else 'pass', mean=round(mean, 2), worstCell=worst,
                               reference=str(reference), capture=str(capture)))

    def run_game(self):
        started = time.monotonic()
        wanted = self.expected.get('scriptLog')
        if wanted and not self.wait(max(30, self.args.run_seconds), lambda: any(wanted in line for line in self.lines())):
            self.fail(f"The game's scripts never logged '{wanted}'")
        self.wait(self.args.run_seconds - (time.monotonic() - started), lambda: False)

    def shut_down(self):
        if self.args.target == 'editor':
            try:
                if self.call('app.quit').get('unsaved'):
                    self.fail('Playing left unsaved changes in the scene')
            except (RuntimeError, ValueError, subprocess.TimeoutExpired):
                pass  # A clean editor exits before it can answer; its exit code decides.
        else:
            request_close(self.process.pid)
        try:
            code = self.process.wait(30)
            if code != 0:
                self.fail(f'Exit code {code & 0xFFFFFFFF:#010x}')
            return dict(status='pass' if code == 0 else 'fail', exitCode=code, forced=False)
        except subprocess.TimeoutExpired:
            self.fail('Did not close within 30 s')
            return dict(status='fail', detail='deadline exceeded', forced=True, stack=hang_stacks(self.process.pid))

    def run(self):
        phase = dict(name=self.args.target, status='fail', reachedReady=False)
        needed = [self.exe] + ([self.client] if self.args.target == 'editor' else [])
        for path in needed:
            if not path.exists():
                self.fail(f'Not built: {path}')
        if self.failures:
            return dict(phase, failures=self.failures, detail=self.failures[0])
        self.log.unlink(missing_ok=True)
        crash = None
        shutdown = None
        self.launch()
        try:
            phase['reachedReady'] = bool(self.wait(self.args.ready_timeout, lambda: any(READY.search(line) for line in self.lines()), 0.5))
            if phase['reachedReady']:
                try:
                    self.play_in_editor() if self.args.target == 'editor' else self.run_game()
                except (RuntimeError, KeyError, ValueError, OSError, subprocess.TimeoutExpired) as error:
                    self.fail(f'{type(error).__name__}: {error}')
            if self.process.poll() is not None:
                code = f'{self.process.returncode & 0xFFFFFFFF:#010x}'
                reports = sorted((self.args.user_state / 'crashes').rglob('*.*')) if (self.args.user_state / 'crashes').exists() else []
                crash = dict(exitCode=code, reports=[str(path) for path in reports])
                self.fail(f'Exited by itself with {code}')
            elif not phase['reachedReady']:
                crash = dict(exitCode='hang', stack=hang_stacks(self.process.pid))
                self.fail(f'The scene was not ready after {self.args.ready_timeout} s')
            else:
                shutdown = self.shut_down()
        finally:
            if self.process.poll() is None:
                self.process.kill()
                self.process.wait()

        lines = self.lines()
        found = classify(lines)
        tier = next((line[line.index('validation layer enabled'):] for line in lines if 'validation layer enabled' in line), 'unknown')
        # No findings and no validation look the same, so the layer must say it was there.
        if tier == 'unknown':
            self.fail('Ran without the validation layer, so a clean log means nothing')
        shutdown_logged = any('Application shutdown complete.' in line for line in lines)
        if not shutdown_logged:
            self.fail('The log has no shutdown marker')
        messages = found['errors'] + found['warnings'] + found['advisories'] + found['project']
        if messages:
            self.fail(f'{len(messages)} log finding(s), first: {messages[0]}')
        phase.update(
            status='fail' if self.failures else 'pass', failures=self.failures, shutdown=shutdown, shutdownLogVerified=shutdown_logged,
            validationTier=tier, messages=messages[:30], crash=crash, walkedMeters=self.walked, shots=self.shots, log=str(self.log),
            findings=dict(errors=len(found['errors']), warnings=len(found['warnings']), advisories=len(found['advisories']),
                          projectWarnings=len(found['project']), benignWarnings=len(found['benign'])))
        return phase


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('target', choices=('editor', 'runtime'))
    parser.add_argument('--build-root', type=Path, required=True)
    parser.add_argument('--config', default='RelWithDebInfo')
    parser.add_argument('--project', type=Path, required=True)
    parser.add_argument('--user-state', type=Path, required=True, help='fresh directory for settings, logs and captures')
    parser.add_argument('--report', type=Path, required=True)
    parser.add_argument('--run-seconds', type=float, default=12)
    parser.add_argument('--ready-timeout', type=float, default=240)
    parser.add_argument('--update-references', action='store_true')
    args = parser.parse_args()
    for name in ('build_root', 'project', 'user_state', 'report'):
        setattr(args, name, getattr(args, name).resolve())
    args.user_state.mkdir(parents=True, exist_ok=True)
    phase = Playtest(args).run()
    args.report.parent.mkdir(parents=True, exist_ok=True)
    args.report.write_text(json.dumps(phase, indent=2), encoding='utf-8')
    print(f"{phase['name']}: {phase['status']}")
    for failure in phase['failures']:
        print('  ' + failure)
    for shot in phase.get('shots', []):
        if shot['status'] == 'changed':
            print(f"  look changed (not a failure): {shot['name']}\n    before {shot['reference']}\n    after  {shot['capture']}")
    return 0 if phase['status'] == 'pass' else 1


if __name__ == '__main__':
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(1))  # so finally still stops the app
    sys.exit(main())
