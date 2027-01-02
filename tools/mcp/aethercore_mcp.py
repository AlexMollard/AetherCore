#!/usr/bin/env python3
"""AetherCore MCP server.

A dependency-free (stdlib-only) Model Context Protocol server over stdio.

  * run_gauntlet - runs scripts/Run-DebugGauntlet.ps1 and returns its report
                   (build + unit + optional GPU validation smokes). No running
                   engine required.
  * gameplay_job_start/status/cancel - persistent project pipeline jobs, with no
                   editor endpoint required.
  * engine/launcher tools - GENERATED from the editor control endpoint's "describe"
                   manifest. The endpoint (src/editor/editor/ControlMethods.cpp) is
                   the single source of truth; a capability added there is found by
                   engine_describe and run by engine_call with zero changes here.
                   Only the common ones (_LISTED_ENGINE_TOOLS) get their own tool. The
                   manifest is merged into manifest.json next to this file so
                   Launcher and Editor tools stay visible across handoff and
                   even when neither endpoint is running.

ENet is a C library with no maintained Python binding, so it lives entirely on
the C++ side; this server only spawns subprocesses (aether-ctl + PowerShell).

Path/port resolution (all overridable by environment):
  AETHER_REPO          repo root (default: two levels above this file)
  AETHER_BUILD_DIR     CMake build dir (default: the preset folder Editor was last built in)
  AETHER_CTL           path to aether-ctl(.exe) (default: the newest build of it)
  AETHER_CONTROL_PORT  editor control port (default: 8787)
  AETHER_PWSH          PowerShell executable for the gauntlet (default: pwsh)
  AETHER_PROJECT_TOOL  standalone aether-project worker (default: newest app bundle)
"""

import base64
import json
import os
import subprocess
import sys
import tempfile
import threading
import signal
import time
from pathlib import Path

sys.path[:0] = [str(Path(__file__).resolve().parent), str(Path(__file__).resolve().parents[1] / 'project')]
import gameplay_jobs
import owned_editor
import script_api
from toolchain_environment import child_environment

# ── Configuration ────────────────────────────────────────────────────────────

REPO = Path(os.environ.get("AETHER_REPO", Path(__file__).resolve().parents[2]))
PORT = os.environ.get("AETHER_CONTROL_PORT", "8787")
PWSH = os.environ.get("AETHER_PWSH", "pwsh")
MANIFEST_CACHE = Path(__file__).resolve().parent / "manifest.json"


# The presets someone may have built; the most recently built one wins.
_BUILD_DIR_NAMES = ("build/default", "build/vs2022-msvc", "build/vs2026-msvc", "build/vs2022-clang", "build/vs2026-clang", "build/ninja-clang", "build/linux-clang")


def _newest_binary(folder: str, name: str) -> Path | None:
    """The newest build of one program across every candidate build dir and config, or
    None. Looked up per call, so one built after the server started is found, and a
    stale tree on disk never wins over a fresh one. Single-config generators put the
    program straight in the folder."""
    env = os.environ.get("AETHER_BUILD_DIR")
    exe = name + (".exe" if os.name == "nt" else "")
    found = [candidate
             for base in ([env] if env else _BUILD_DIR_NAMES)
             for config in ("RelWithDebInfo", "Debug", "Release", "")
             if (candidate := REPO / base / folder / config / exe).is_file()]
    return max(found, key=lambda path: path.stat().st_mtime, default=None)


def _build_dir() -> Path:
    """AETHER_BUILD_DIR, else the tree Editor was last built in, else the first that exists."""
    if env := os.environ.get("AETHER_BUILD_DIR"):
        return REPO / env
    if editor := _newest_binary("src/app", "Editor"):
        return next(parent for parent in editor.parents if parent.parent == REPO / "build")
    return next((REPO / name for name in _BUILD_DIR_NAMES if (REPO / name).is_dir()), REPO / _BUILD_DIR_NAMES[0])


def _ctl_path() -> str:
    return os.environ.get("AETHER_CTL") or str(_newest_binary("tools/control-client", "aether-ctl") or "aether-ctl")


def _assetpacker_path() -> str:
    return str(_newest_binary("tools", "AssetPacker") or "AssetPacker")


def _missing_binary(target: str) -> dict:
    return {"error": f"{target} is not built (looked in {_build_dir()} and the other presets' folders under {REPO}). "
                     f"Build it: cmake --build {_build_dir()} --config RelWithDebInfo --target {target}"}


GAUNTLET = REPO / "scripts" / "Run-DebugGauntlet.ps1"
KENNEY_MANIFEST = REPO / "tools" / "assetpack" / "kenney_packs.toml"
KENNEY_CACHE_DIR = REPO / ".temp" / "kenney-cache"


# ── Subprocess bridges ───────────────────────────────────────────────────────

def _ctl(method: str, params: dict | None = None, *, ctl: str | None = None, port: int | str | None = None, timeout: float = 45) -> dict:
    """Invoke aether-ctl for one control-endpoint method; return a result dict
    ({"result": ...} on success, {"error": ...} on failure). Shared gameplay
    report failures retain both keys so MCP error content keeps the full report."""
    ctl = ctl or _ctl_path()
    if not Path(ctl).exists():
        return _missing_binary("aether-ctl")
    args = [ctl, "--port", str(port or PORT), method]
    input_json = None
    if params:
        # Avoid Windows' ~32 KiB command-line limit. Batch scene requests can
        # legitimately be hundreds of KiB, so stream JSON through stdin.
        args.append("-")
        input_json = json.dumps(params)
    try:
        # Generous: engine.play rebuilds C# scripts before replying.
        proc = subprocess.run(args, input=input_json, capture_output=True, text=True, encoding="utf-8", timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return {"error": f"aether-ctl failed to run: {exc}"}
    if proc.returncode != 0:
        try:
            payload = json.loads(proc.stdout)
        except json.JSONDecodeError:
            payload = None
        if isinstance(payload, dict) and payload.get("ok") is False:
            report = payload.get("report")
            if isinstance(report, dict) and type(report.get("schemaVersion")) is int and report["schemaVersion"] == 1:
                exit_code = report.get("exitCode")
                status = report.get("status")
                if isinstance(status, str) and type(exit_code) is int and exit_code == {"failed": 1, "cancelled": 130, "skipped": 3}.get(status):
                    message = payload.get("message")
                    return {"result": payload, "error": message if isinstance(message, str) and message else "Gameplay operation failed"}
        return {"error": (proc.stderr or proc.stdout or "aether-ctl error").strip()}
    out = proc.stdout.strip()
    try:
        return {"result": json.loads(out) if out else {}}
    except json.JSONDecodeError:
        return {"result": out}


class _Job:
    """One slow request, and the process it waits on, so that cancelling stops the work."""

    def __init__(self):
        self.lock = threading.Lock()
        self.cancelled = False
        self.process = None

    def watch(self, process: subprocess.Popen | None) -> None:
        with self.lock:
            self.process = process
            if self.cancelled and process is not None:
                _kill_tree(process)

    def cancel(self) -> None:
        with self.lock:
            self.cancelled = True
            if self.process is not None:
                _kill_tree(self.process)


_CURRENT = threading.local()


def _kill_tree(process: subprocess.Popen) -> None:
    if process.poll() is not None:
        return
    if os.name == 'nt':
        subprocess.run(['taskkill', '/PID', str(process.pid), '/T', '/F'], capture_output=True, timeout=30,
                       creationflags=subprocess.CREATE_NO_WINDOW)
    else:
        os.killpg(process.pid, signal.SIGKILL)


def _run_tree(args: list[str], timeout: float) -> tuple[int, str]:
    """Run a script that starts others, returning its exit code and output. Running out of
    time, or the client cancelling the request, ends all of them."""
    job = getattr(_CURRENT, 'job', None) or _Job()
    # A file, because a grandchild can hold a pipe open after the script is gone.
    with tempfile.TemporaryFile() as output:
        process = subprocess.Popen(args, cwd=REPO, stdin=subprocess.DEVNULL, stdout=output, stderr=output,
                                   creationflags=(subprocess.CREATE_NO_WINDOW | subprocess.CREATE_NEW_PROCESS_GROUP) if os.name == 'nt' else 0,
                                   start_new_session=os.name != 'nt')
        job.watch(process)
        try:
            code = process.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            _kill_tree(process)
            process.wait(timeout=30)
            raise
        finally:
            job.watch(None)
        output.seek(0)
        return code, output.read().decode('utf-8-sig', errors='replace')


def _kenney_import(arguments: dict, build_args) -> dict:
    """Run an import into projects/<project>, refusing a name that is not a folder there."""
    project = arguments.get("project", "")
    root = REPO / "projects" / project
    if not project or Path(project).name != project or not (root / "ProjectSettings.toml").is_file():
        return {"error": f"no project named '{project}' in {REPO / 'projects'}"}
    return _kenney([*build_args(str(root)), str(KENNEY_CACHE_DIR)])


def _kenney(args: list[str]) -> dict:
    """Invoke `AssetPacker kenney <args>`; return a result dict ({"result": ...} on
    success, {"error": ...} on failure). Every invocation prints exactly one line of
    JSON to stdout regardless of exit code, so it's parsed either way rather than
    gated on the return code (mirrors AssetPacker's kenney CLI contract)."""
    assetpacker = _assetpacker_path()
    if not Path(assetpacker).exists():
        return _missing_binary("AssetPacker")
    try:
        # Generous: a download may take up to three minutes, and a whole pack is then baked.
        proc = subprocess.run([assetpacker, "kenney", *args], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=600)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return {"error": f"AssetPacker failed to run: {exc}"}
    try:
        parsed = json.loads(proc.stdout.strip())
    except json.JSONDecodeError:
        return {"error": (proc.stderr or proc.stdout or "AssetPacker kenney failed").strip()}
    if parsed.get("ok"):
        return {"result": parsed}
    return {"error": parsed.get("error", proc.stderr.strip() or "AssetPacker kenney failed")}


def _run_gauntlet(mode: str, config: str) -> dict:
    if not GAUNTLET.exists():
        return {"error": f"gauntlet not found at {GAUNTLET}"}
    report = _build_dir() / "gauntlet-report.json"
    args = [PWSH, "-NoProfile", "-File", str(GAUNTLET), "-BuildDir", str(report.parent), "-Config", config]
    if mode == "ci":
        args.append("-CI")
    try:
        # A run that dies early writes no report, and the last run's must not stand in for it.
        report.unlink(missing_ok=True)
        code, output = _run_tree(args, timeout=1200)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return {"error": f"gauntlet failed to run: {exc}"}
    try:
        response = {"result": json.loads(report.read_text(encoding="utf-8-sig"))}
    except (OSError, json.JSONDecodeError) as exc:
        return {"error": f"gauntlet wrote no readable report ({exc}). Its last output:\n{output[-3000:]}"}
    if code != 0:
        response["error"] = "gauntlet failed"
    return response


# ── Tools ────────────────────────────────────────────────────────────────────

def _agent_editor_helper(script: str, params: list[str], timeout: float) -> dict:
    log_root = REPO / 'logs/agent-editor/requests'
    log_root.mkdir(parents=True, exist_ok=True)
    helper_logs = Path(tempfile.mkdtemp(prefix='helper-', dir=log_root))
    try:
        # A detached GUI child can retain inherited pipe handles after PowerShell
        # exits. Files let us wait for the helper itself, without waiting for EOF
        # from an editor that is intentionally still running.
        with (helper_logs / 'stdout.log').open('wb') as output, (helper_logs / 'stderr.log').open('wb') as errors:
            process = subprocess.run([PWSH, '-NoProfile', '-File', str(REPO / 'scripts' / script), *params],
                                     stdout=output, stderr=errors, text=True, encoding='utf-8', timeout=timeout, cwd=str(REPO),
                                     creationflags=subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0, env=child_environment())
    except (OSError, subprocess.TimeoutExpired) as exc:
        return {'error': f'Owned editor helper failed: {exc}. Close any successfully launched editor with agent_editor_close using its receiptPath.'}
    try:
        stdout = (helper_logs / 'stdout.log').read_text(encoding='utf-8-sig')
        stderr = (helper_logs / 'stderr.log').read_text(encoding='utf-8-sig')
    except (OSError, UnicodeError) as exc:
        return {'error': f'Could not read owned editor helper JSON: {exc}. Logs: {helper_logs}. Use the launch receipt with agent_editor_close for any editor requiring cleanup.'}
    try:
        payload = json.loads(stdout)
    except json.JSONDecodeError:
        message = (stderr or stdout or 'Owned editor helper produced no JSON receipt.').strip()
        return {'error': message + '\nUse the launch receipt with agent_editor_close for any editor that still requires cleanup.'}
    if not isinstance(payload, dict):
        return {'error': 'Owned editor helper returned an invalid JSON object.'}
    if '-Receipt' in params:
        payload.setdefault('receiptPath', params[params.index('-Receipt') + 1])
    payload.setdefault('cleanupInstructions', 'Close this owned editor with agent_editor_close using its receiptPath when finished.'
                       if payload.get('cleanupRequired', True) else 'This owned editor is closed; no cleanup remains.')
    response = {'result': payload}
    if process.returncode != 0 or payload.get('ok') is False:
        response['error'] = payload.get('message') or (stderr.strip() if stderr else 'Owned editor operation failed.')
    return response


# Editors this server launched and has not closed, oldest first: receipt path -> name.
_open_editors = {}


def _agent_editor(name: str, arguments: dict) -> dict:
    if name == 'agent_editor_launch':
        port = arguments.get('port')
        if type(port) is not int or not 1 <= port <= 65535:
            raise ValueError('Port must be an integer from 1 through 65535.')
        timeout = arguments.get('timeoutSeconds', 90)
        params = ['-Project', arguments.get('project', ''), '-Name', arguments.get('name', ''), '-Port', str(port), '-TimeoutSeconds', str(timeout)]
        params += ['-BuildDir', arguments.get('buildDir') or str(_build_dir())]
        if arguments.get('background', True) is False:
            params.append('-Visible')
        launched = _agent_editor_helper('Start-AgentEditor.ps1', params, timeout + 25)
        if launched.get('result', {}).get('receiptPath'):
            _open_editors[launched['result']['receiptPath']] = arguments.get('name', '')
        return launched
    receipt = arguments.get('receiptPath', arguments.get('receipt', ''))
    if not receipt:
        if len(_open_editors) != 1:
            return {'error': "Pass 'receiptPath': " + (f'several editors are open: {_open_editors}' if _open_editors else 'no editor was launched here; agent_editor_launch starts one')}
        receipt = next(iter(_open_editors))
    if name == 'agent_editor_close':
        timeout = arguments.get('timeoutSeconds', 30)
        params = ['-Receipt', receipt, '-TimeoutSeconds', str(timeout)]
        if arguments.get('discardChanges', False):
            params.append('-DiscardChanges')
        closed = _agent_editor_helper('Stop-AgentEditor.ps1', params, timeout + 5)
        if closed.get('result', {}).get('cleanupRequired') is False:
            _open_editors.pop(receipt, None)
        return closed
    return _agent_editor_call(receipt, arguments.get('method', ''), arguments.get('arguments', {}), arguments.get('timeoutMs', 45000))


def _agent_editor_call(receipt_path: str, method: str, params: dict, timeout_ms: int) -> dict:
    """One call to the editor the receipt names, refused unless it is still that editor."""
    envelope = {'ok': False}
    try:
        if not isinstance(params, dict):
            raise ValueError('Method arguments must be a JSON object.')
        if type(timeout_ms) is not int or not 1 <= timeout_ms <= 120000:
            raise ValueError('timeoutMs must be 1..120000.')
        receipt = json.loads(Path(receipt_path).read_text(encoding='utf-8-sig'))
        endpoint = {'ctl': receipt['controlClient'], 'port': receipt['port']}
        with owned_editor.held_process(receipt) as check:
            check()
            info = _ctl('info', **endpoint, timeout=5)
            if 'error' in info:
                raise RuntimeError(info['error'])
            owned_editor.check_identity(receipt, info['result'])
            check()
            answer = _ctl(method, params, **endpoint, timeout=timeout_ms / 1000)
    except (OSError, ValueError, KeyError, RuntimeError) as exc:
        message = f'The receipt has no {exc}.' if isinstance(exc, KeyError) else str(exc)
        return {'result': envelope | {'message': message}, 'error': message}
    if 'error' not in answer:
        return {'result': envelope | {'ok': True, 'result': answer['result']}}
    envelope['message'] = answer['error']
    if 'result' in answer:
        envelope['result'] = answer['result']
    return {'result': envelope, 'error': answer['error']}


AGENT_EDITOR_TOOLS = [
    {'name': 'agent_editor_launch',
     'description': 'Launch an owned, named editor on an explicit control port, in the background by default. Returns an ownership receipt and cleanup reminder. Use agent_editor_call for every call to this window; default engine tools may address another editor. Its settings, window layout, saves and crash reports live in the receipt\'s userDataDir, apart from the user\'s own. Close it with agent_editor_close when finished.',
     'inputSchema': {'type': 'object', 'properties': {
         'project': {'type': 'string', 'description': 'Project root holding ProjectSettings.toml.'},
         'name': {'type': 'string', 'description': 'Shown in the window title, so a person can tell whose editor it is.'},
         'port': {'type': 'integer', 'minimum': 1, 'maximum': 65535, 'description': 'Any free UDP port but 8787, which the user\'s own editor uses.'},
         'background': {'type': 'boolean', 'default': True},
         'buildDir': {'type': 'string', 'description': 'Build tree to run from. Default: the one Editor was last built in.'},
         'timeoutSeconds': {'type': 'integer', 'minimum': 1, 'maximum': 600, 'default': 90},
     }, 'required': ['project', 'name', 'port']}},
    {'name': 'agent_editor_call',
     'description': 'Call a wire method (such as info or scene.create) or MCP tool name (such as engine_info) on the editor you launched. receiptPath is only needed when you have several open. Validates PID, start time, executable, port, project, name, and autosave policy before calling, and never uses the default control port. engine_describe lists the methods and their parameters.',
     'inputSchema': {'type': 'object', 'properties': {
         'receiptPath': {'type': 'string'}, 'method': {'type': 'string'},
         'arguments': {'type': 'object', 'default': {}},
         'timeoutMs': {'type': 'integer', 'minimum': 1, 'maximum': 120000, 'default': 45000},
     }, 'required': ['method']}},
    {'name': 'agent_editor_close',
     'description': 'Gracefully close only the editor you launched (receiptPath picks one of several) and validate its exit. Saves changes by default; discardChanges must be explicit. Never kills another process. Returns cleanupRequired=false only after this owned editor exits.',
     'inputSchema': {'type': 'object', 'properties': {
         'receiptPath': {'type': 'string'}, 'discardChanges': {'type': 'boolean', 'default': False},
         'timeoutSeconds': {'type': 'integer', 'minimum': 1, 'maximum': 120, 'default': 30},
     }}},
]

RUN_BROWSER_GAUNTLET = {
    'name': 'run_browser_gauntlet',
    'description': 'Build automation and production browser artifacts, run bounded headless hardware Chromium checks, verify the production bridge is absent, and return a versioned web-only report. Does not require or open an editor. Currently qualifies AgentPipelineRust; selected Rust and C# games use gameplay_job_start with target web and operation publish. Browser processes and local servers are owned and closed by the runner.',
    'inputSchema': {'type': 'object', 'properties': {
        'project': {'type': 'string', 'default': 'projects/AgentPipelineRust'},
        'reportPath': {'type': 'string', 'default': 'logs/browser-report.json'},
        'skipBuild': {'type': 'boolean', 'default': False},
        'playwrightModule': {'type': 'string'}, 'browserExecutable': {'type': 'string'},
        'timeoutSeconds': {'type': 'integer', 'minimum': 1, 'maximum': 1200, 'default': 240},
    }},
}


def _run_browser_gauntlet(arguments: dict) -> dict:
    seconds = arguments.get('timeoutSeconds', 240)
    if type(seconds) is not int or not 1 <= seconds <= 1200:
        raise ValueError('TimeoutSeconds must be 1..1200')
    report = Path(arguments.get('reportPath', 'logs/browser-report.json'))
    if not report.is_absolute():
        report = REPO / report
    params = [PWSH, '-NoProfile', '-File', str(REPO / 'scripts/Run-BrowserGauntlet.ps1'),
              '-Project', arguments.get('project', 'projects/AgentPipelineRust'), '-ReportPath', str(report), '-TimeoutSeconds', str(seconds)]
    if arguments.get('skipBuild', False):
        params.append('-SkipBuild')
    for key, flag in (('playwrightModule', '-PlaywrightModule'), ('browserExecutable', '-BrowserExecutable')):
        if arguments.get(key):
            params.extend([flag, arguments[key]])
    report.parent.mkdir(parents=True, exist_ok=True)
    try:
        code, response_text = _run_tree(params, timeout=seconds + 30)
    except subprocess.TimeoutExpired:
        return {'result': {'schemaVersion': 1, 'status': 'cancelled', 'target': 'web', 'phase': 'timeout',
                           'diagnostics': [{'code': 'BROWSER_TIMEOUT', 'message': 'Owned browser process tree exceeded its bound'}]},
                'error': 'Browser verification timed out'}
    try:
        payload = json.loads(response_text)
    except (OSError, ValueError) as exc:
        return {'error': f'Browser runner produced no readable report: {exc}'}
    if code != 0 and payload.get('status') == 'passed':
        payload['status'] = 'failed'
        payload.setdefault('diagnostics', []).append({'code': 'BROWSER_PROCESS_EXIT', 'message': 'Browser process exited unsuccessfully'})
    result = {'result': payload}
    if code != 0 or payload.get('status') != 'passed':
        result['error'] = 'Browser verification ' + str(payload.get('status', 'failed'))
    return result


RUN_GAUNTLET = {
    "name": "run_gauntlet",
    "description": "Build Editor/GameRuntime/EngineTests, run the unit suite, and (in full mode, needs a GPU) smoke-run the editor + runtime under Vulkan validation. Returns the structured pass/fail report. Does not need the editor running.",
    "inputSchema": {
        "type": "object",
        "properties": {
            "mode": {"type": "string", "enum": ["full", "ci"], "default": "ci", "description": "'ci' = build + unit only; 'full' = also GPU validation smokes."},
            "config": {"type": "string", "enum": ["Debug", "RelWithDebInfo", "Release"], "default": "Debug", "description": "A config the build tree has not been built in yet is a full rebuild."},
        },
    },
}


GAMEPLAY_ASSERTION_SCHEMA = {'type': 'object', 'properties': {
    'entity': {'type': 'string'}, 'type': {'type': 'string'}, 'property': {'type': 'string'},
    'equals': {}, 'tolerance': {'type': 'number', 'minimum': 0}
}, 'required': ['entity', 'type', 'property', 'equals']}

GAMEPLAY_JOB_START = {
    'name': 'gameplay_job_start',
    'description': 'Start a persistent gameplay pipeline job and answer with its report once it ends, or still running after waitSeconds. Create, inspect, build, bounded run/relaunch/test, or publish a desktop/Web project without a running editor. Inspect returns a read-only authored project inventory in terminal status.inspection; optional scene adds entity/script details without compiling or runtime verification. Web publishing runs target preflight and relocated browser verification. Follow a longer job with gameplay_job_status; cancel only this job with gameplay_job_cancel.',
    'inputSchema': {
        'type': 'object',
        'properties': {
            'project': {'type': 'string', 'description': 'Project root path; create uses the destination root.'},
            'operation': {'type': 'string', 'enum': list(gameplay_jobs.OPERATIONS)},
            'target': {'type': 'string', 'enum': ['desktop', 'web'], 'default': 'desktop'},
            'scene': {'type': 'string', 'description': 'Bare scene name. For inspect, optionally include authored entity/script details; omitted means project inventory only.'},
            'name': {'type': 'string'},
            'template': {'type': 'string', 'enum': ['blank_2d', 'blank_3d', 'multiplayer_2d', 'multiplayer_3d'], 'default': 'blank_2d', 'description': 'For create.'},
            'language': {'type': 'string', 'enum': ['csharp', 'rust'], 'default': 'csharp', 'description': 'For create. Rust has the blank templates only.'},
            'waitSeconds': {'type': 'number', 'minimum': 0, 'maximum': 600, 'default': 100, 'description': 'How long to wait for the job to end; 0 answers at once.'},
            'ticks': {'type': 'integer', 'minimum': 1, 'maximum': 1000000, 'default': 60},
            'step': {'type': 'number', 'exclusiveMinimum': 0, 'maximum': 1, 'default': 1 / 60},
            'timeoutMs': {'type': 'integer', 'minimum': 100, 'maximum': 600000, 'default': 180000},
            'launchConfig': {
                'type': 'object',
                'properties': {
                    'profile': {'type': 'string', 'enum': ['native-headless-2d-v1', 'native-desktop-2d-v1'], 'default': 'native-headless-2d-v1'},
                    'readSaves': {'type': 'boolean', 'default': False},
                    'input': {'type': 'array', 'items': {'type': 'object', 'properties': {
                        'tick': {'type': 'integer', 'minimum': 0}, 'key': {'type': 'string'}, 'down': {'type': 'boolean'}
                    }, 'required': ['tick', 'key', 'down']}},
                    'assertions': {'type': 'array', 'items': GAMEPLAY_ASSERTION_SCHEMA},
                    'checkpoints': {'type': 'array', 'description': 'Desktop profile only; assert after these completed simulation ticks.',
                        'items': {'type': 'object', 'properties': {
                            'tick': {'type': 'integer', 'minimum': 1, 'maximum': 1000000},
                            'assertions': {'type': 'array', 'minItems': 1, 'items': GAMEPLAY_ASSERTION_SCHEMA}
                        }, 'required': ['tick', 'assertions']}},
                },
            },
        },
        'required': ['project', 'operation'],
    },
}

GAMEPLAY_JOB_START['inputSchema']['properties']['cases'] = {
    'type': 'array', 'minItems': 1, 'maxItems': 32,
    'description': 'Desktop test only. Build once, then run each named case in a fresh process. Omitted scene/ticks/step/launchConfig inherit the top-level values; launchConfig replaces the whole object. Saves remain project-scoped.',
    'items': {'type': 'object', 'additionalProperties': False, 'required': ['name'], 'properties': {
        'name': {'type': 'string', 'minLength': 1, 'maxLength': 128, 'description': 'Unique nonblank name, at most 128 UTF-8 bytes, no NUL.'},
        'scene': {'type': 'string'},
        'ticks': {'type': 'integer', 'minimum': 1, 'maximum': 1000000},
        'step': {'type': 'number', 'exclusiveMinimum': 0, 'maximum': 1},
        'launchConfig': GAMEPLAY_JOB_START['inputSchema']['properties']['launchConfig']
    }}
}

GAMEPLAY_JOB_TOOLS = [GAMEPLAY_JOB_START] + [
    {'name': 'gameplay_job_' + action,
     'description': description + ' Works across MCP restarts and needs no editor endpoint.',
     'inputSchema': {'type': 'object', 'properties': {'jobId': {'type': 'string'}} | extra, 'required': ['jobId']}}
    for action, description, extra in (
        ('status', 'Read the persisted snapshot or terminal schema-v1 report for one gameplay job. waitSeconds waits that long for it to end.',
         {'waitSeconds': {'type': 'number', 'minimum': 0, 'maximum': 600, 'default': 0}}),
        ('cancel', 'Request cancellation of this owned gameplay job and its worker tree; poll status for terminal cleanup.', {}),
    )
]

SCRIPT_API = {
    'name': 'script_api',
    'description': 'Look up the C# gameplay API that scripts are written against, read from the SDK source. No query lists every public type with a line each; a type name (EntityScript, Physics2D, Input) gives its members; any other words find the members that mention them all ("velocity 2d"). Needs no editor. For Rust read rust/aethercore/src/lib.rs.',
    'inputSchema': {'type': 'object', 'properties': {'query': {'type': 'string'}}},
}


KENNEY_LIST_PACKS = {
    "name": "kenney_list_packs",
    "description": "List the Kenney CC0 asset packs available for import, from the checked-in tools/assetpack/kenney_packs.toml manifest. Does not need the editor running.",
    "inputSchema": {
        "type": "object",
        "properties": {},
    },
}

KENNEY_LIST_MODELS = {
    "name": "kenney_list_models",
    "description": "List the .glb/.gltf models directly under one Kenney pack's model directory, by slug (from kenney_list_packs). The first call for a pack downloads and caches its zip (a few seconds); every later call for the same pack/version is instant. Does not need the editor running.",
    "inputSchema": {
        "type": "object",
        "properties": {
            "slug": {"type": "string", "description": "Pack slug from kenney_list_packs, e.g. 'factory-kit'."},
        },
        "required": ["slug"],
    },
}

KENNEY_IMPORT = {
    "name": "kenney_import",
    "description": "Import one CC0 Kenney model into a project as a spawnable prop: fetches/caches the pack, bakes the model, appends a CREDITS.md attribution line, and registers the prop in PropSpawner.cs (a bare model reference - the engine builds its collider as a convex hull from the baked mesh itself at spawn time, so there is no shape to pick here) - all in one call. Idempotent: importing the same model twice reports it already present instead of duplicating anything. Does not need the editor running.",
    "inputSchema": {
        "type": "object",
        "properties": {
            "slug": {"type": "string", "description": "Pack slug from kenney_list_packs, e.g. 'factory-kit'."},
            "zipMemberPath": {"type": "string", "description": "Model path inside the pack zip, from kenney_list_models."},
            "project": {"type": "string", "description": "Folder name under projects/, e.g. 'Sandbox'."},
            "category": {"type": "string", "description": "Prop category / models subfolder, e.g. 'Props'."},
            "propName": {"type": "string", "description": "PascalCase file stem for the imported prop."},
            "displayName": {"type": "string", "description": "Human-readable name shown in the prop spawner."},
            "mass": {"type": "number", "description": "Rigid-body mass in kg."},
            "registerInCatalog": {
                "type": "boolean",
                "default": True,
                "description": "Whether to add a PropSpawner.cs catalogue entry. False for viewmodel-style imports that must never appear in the spawn menu.",
            },
        },
        "required": ["slug", "zipMemberPath", "project", "category", "propName", "displayName", "mass"],
    },
}


KENNEY_IMPORT_PACK = {
    "name": "kenney_import_pack",
    "description": "Bulk-import every Kenney model in a pack matching a filter (empty filter = the whole pack) as spawnable props - the same per-item fetch/cache/bake/credit/catalogue operation as kenney_import, run once per matching model, so one bad model never poisons the rest of the batch (failures are reported by name and reason). Always check kenney_list_models first and pass an explicit filter: importing an entire multi-hundred-file pack unfiltered is rarely what you want. Idempotent: re-running the same filter reports everything as already-present instead of duplicating it. Does not need the editor running.",
    "inputSchema": {
        "type": "object",
        "properties": {
            "slug": {"type": "string", "description": "Pack slug from kenney_list_packs, e.g. 'factory-kit'."},
            "project": {"type": "string", "description": "Folder name under projects/, e.g. 'Sandbox'."},
            "category": {"type": "string", "description": "Destination folder under assets/models/ for the whole run. Omit for the default: PascalCase(slug), e.g. 'FactoryKit'."},
            "filter": {"type": "string", "description": "Case-insensitive substring match on each model's file name; omit or empty to import every model in the pack (use deliberately, not as a default)."},
            "mass": {"type": "number", "default": 1.0, "description": "Rigid-body mass in kg, applied to every imported model."},
            "registerInCatalog": {
                "type": "boolean",
                "default": True,
                "description": "Whether to add a PropSpawner.cs catalogue entry for each imported model.",
            },
        },
        "required": ["slug", "project"],
    },
}


KENNEY_IMPORT_FONT = {
    "name": "kenney_import_font",
    "description": "Import a Kenney icon/text font into a project's assets/fonts/: fetches/caches the pack, extracts the .ttf (+ an optional glyph-name-to-codepoint reference text file), bakes it with the engine's glyph-outline font pipeline (the same one 'AssetPacker bake-font' and every hand-authored project font use), and appends a CREDITS.md line. A genuinely different pipeline from kenney_import - fonts are not models, get no collider, and are never registered in PropSpawner.cs (they are UI assets). Idempotent. Does not need the editor running.",
    "inputSchema": {
        "type": "object",
        "properties": {
            "slug": {"type": "string", "description": "Pack slug from kenney_list_packs, e.g. 'input-prompts'."},
            "ttfZipMemberPath": {"type": "string", "description": "Path to the .ttf/.otf inside the pack zip."},
            "charMapZipMemberPath": {"type": "string", "description": "Path to a glyph-name -> codepoint reference text file inside the pack zip, if the pack ships one. Omit to skip."},
            "project": {"type": "string", "description": "Folder name under projects/, e.g. 'Sandbox'."},
            "fontName": {"type": "string", "description": "Output stem: assets/fonts/<fontName>.ttf/.fontcurves, and the exact string a script passes to Ui.SetFont."},
        },
        "required": ["slug", "ttfZipMemberPath", "project", "fontName"],
    },
}


_no_endpoint_until = 0.0


def _fetch_manifest(live: bool) -> list:
    """Return the union of cached and (when live) the running endpoint's methods.

    Launcher and Editor expose different method sets on the same port. Keeping
    their union makes a fixed MCP client tool list usable before and after the
    handoff; calls still go to whichever endpoint currently owns the port.
    """
    cached = []
    if MANIFEST_CACHE.exists():
        try:
            cached = json.loads(MANIFEST_CACHE.read_text(encoding="utf-8")).get("methods", [])
        except (OSError, ValueError):
            pass

    # Nobody answering costs seconds, so a miss stands for a while.
    global _no_endpoint_until
    result = _ctl("describe") if live and time.monotonic() >= _no_endpoint_until else {}
    if "error" in result:
        _no_endpoint_until = time.monotonic() + 60
    methods = result["result"].get("methods") if isinstance(result.get("result"), dict) else None
    if methods is not None:
        merged = list(cached)
        index_by_tool = {method.get("tool"): index for index, method in enumerate(merged) if method.get("tool")}
        for method in methods:
            tool = method.get("tool")
            if tool in index_by_tool:
                merged[index_by_tool[tool]] = method
            else:
                index_by_tool[tool] = len(merged)
                merged.append(method)
        if merged != cached:
            try:
                MANIFEST_CACHE.write_text(json.dumps({"methods": merged}, indent=2), encoding="utf-8")
            except OSError:
                pass
        return merged
    return cached


def _engine_tools(live: bool = True) -> list:
    tools = []
    for m in _fetch_manifest(live):
        tools.append({
            "name": m["tool"],
            "wire": m["name"],
            "description": m["description"],
            "inputSchema": m.get("paramsSchema") or {"type": "object", "properties": {}},
            "readOnly": not m.get("mutates", True),
        })
    return tools


# The engine methods that get a tool of their own. Models pick worse from a long list, so
# the rest are found with engine_describe and called with engine_call.
_LISTED_ENGINE_TOOLS = (
    "engine_info", "list_entities", "get_entity", "create_entities", "delete_entities", "set_transforms",
    "list_component_types", "get_component", "add_components", "set_components", "add_model",
    "load_scene", "save_scene", "undo", "play", "stop", "send_input", "play_input_sequence", "wait_for",
    "screenshot", "capture_texture", "get_console_log", "get_settings", "set_setting", "set_window", "set_editor_camera",
    "ui_query", "ui_click", "ui_input_text", "ui_key", "ui_scroll", "list_projects", "open_project",
)

ENGINE_DESCRIBE = {
    "name": "engine_describe",
    "description": "Search every engine and editor method, including those without a tool of their own: prefabs, scripts, tiles, sprites, animation, pixel art, publishing, streaming, lights, cameras, render graph and GPU memory, layouts, recovery, windows, pause and step. Without a filter it lists each method in one line; with one it gives the matching methods' descriptions and parameters. Works with no editor running.",
    "inputSchema": {"type": "object", "properties": {
        "filter": {"type": "string", "description": "Text in the method or tool name, such as 'prefab' or 'scene.'. When no name has it, descriptions are searched."},
    }},
}

ENGINE_CALL = {
    "name": "engine_call",
    "description": "Call any method engine_describe lists, by either of its names, in the editor or Launcher the user has open. For an editor you launched yourself, use agent_editor_call.",
    "inputSchema": {"type": "object", "properties": {
        "method": {"type": "string", "description": "Such as 'render.stats' or 'render_stats'."},
        "arguments": {"type": "object", "default": {}},
    }, "required": ["method"]},
}


def _engine_describe(text: str) -> dict:
    methods = _fetch_manifest(live=True)
    text = text.strip().lower()
    if text:
        found = [m for m in methods if text in m["name"].lower() or text in m["tool"].lower()] \
            or [m for m in methods if text in m["description"].lower()]
        if not found:
            return {"error": f"no method mentions '{text}'. Call engine_describe with no filter to see them all. It may be a component (list_component_types with filter '{text}'), a setting (get_settings with no key lists them, such as graphics.exposure) or part of the script API (script_api with query '{text}')."}
        if len(found) <= 20:
            return {"result": {"methods": found}}
        methods = found
    return {"result": {
        "methods": [f"{m['name']} ({m['tool']}): {m['description'].split('. ')[0][:140]}" for m in methods],
        "hint": "Narrow the filter to see parameters.",
    }}


# What a client may run without asking, and what it need not warn about. MCP takes a tool
# with no hints for one that may destroy things and reach the internet.
_READ_ONLY_TOOLS = {"script_api", "kenney_list_packs", "kenney_list_models", "gameplay_job_status", "engine_describe"}
_HARMLESS_TOOLS = {"agent_editor_launch", "create_entities", "add_components", "add_model", "select_entity", "play", "set_window", "set_editor_camera", "run_gauntlet"}


def _annotations(tool: dict) -> dict:
    name = tool["name"]
    hints = {"readOnlyHint": tool.get("readOnly", name in _READ_ONLY_TOOLS), "openWorldHint": name.startswith("kenney_")}
    if not hints["readOnlyHint"]:
        hints["destructiveHint"] = name not in _HARMLESS_TOOLS
    return hints


def _list_tools() -> list:
    # From the cache: with no editor open, asking would hold up a client's start by 3 s.
    engine = {tool["name"]: tool for tool in _engine_tools(live=False)}
    return [RUN_GAUNTLET, RUN_BROWSER_GAUNTLET, KENNEY_LIST_PACKS, KENNEY_LIST_MODELS, KENNEY_IMPORT, KENNEY_IMPORT_PACK, KENNEY_IMPORT_FONT] \
        + GAMEPLAY_JOB_TOOLS + [SCRIPT_API] + AGENT_EDITOR_TOOLS + [ENGINE_DESCRIBE, ENGINE_CALL] + [engine[name] for name in _LISTED_ENGINE_TOOLS if name in engine]


def _wait_for_job(result: dict, seconds: float) -> dict:
    """The job's report once it ends, or the newest one when the time is up. Cancelling the
    request stops only the waiting: gameplay_job_cancel is what ends a job."""
    request = getattr(_CURRENT, 'job', None)
    deadline = time.monotonic() + min(seconds, 600)
    while result['report']['status'] not in gameplay_jobs.TERMINAL and time.monotonic() < deadline and not (request and request.cancelled):
        time.sleep(0.25)
        result = gameplay_jobs.status_job(result['jobId'], repo=REPO)
    return result


def _call_tool(name: str, arguments: dict) -> dict:
    if name == "script_api":
        return script_api.lookup(REPO / "managed" / "AetherCore", arguments.get("query", ""))
    if name == "engine_describe":
        return _engine_describe(arguments.get("filter", ""))
    if name == "engine_call":
        return _engine_call(arguments.get("method", ""), arguments.get("arguments") or {})
    if name in ('agent_editor_launch', 'agent_editor_call', 'agent_editor_close'):
        return _agent_editor(name, arguments)
    if name in ('gameplay_job_start', 'gameplay_job_status', 'gameplay_job_cancel'):
        if name == 'gameplay_job_start':
            result = _wait_for_job(gameplay_jobs.start_job({key: value for key, value in arguments.items() if key != 'waitSeconds'}, repo=REPO),
                                   arguments.get('waitSeconds', 100))
        elif name == 'gameplay_job_status':
            result = _wait_for_job(gameplay_jobs.status_job(arguments.get('jobId'), repo=REPO), arguments.get('waitSeconds', 0))
        else:
            result = gameplay_jobs.cancel_job(arguments.get('jobId'), repo=REPO)
        response = {'result': result}
        if result['report']['status'] in ('failed', 'cancelled', 'skipped'):
            response['error'] = 'Gameplay job ' + result['report']['status']
        return response
    if name == "run_browser_gauntlet":
        return _run_browser_gauntlet(arguments)
    if name == "run_gauntlet":
        return _run_gauntlet(arguments.get("mode", "ci"), arguments.get("config", "Debug"))
    if name == "kenney_list_packs":
        return _kenney(["list-packs", str(KENNEY_MANIFEST)])
    if name == "kenney_list_models":
        return _kenney(["list-models", str(KENNEY_MANIFEST), arguments.get("slug", ""), str(KENNEY_CACHE_DIR)])
    if name == "kenney_import":
        return _kenney_import(arguments, lambda root: [
            "import", str(KENNEY_MANIFEST), arguments.get("slug", ""), arguments.get("zipMemberPath", ""),
            root, arguments.get("category", ""), arguments.get("propName", ""),
            arguments.get("displayName", ""), str(arguments.get("mass", 0)),
            *([] if arguments.get("registerInCatalog", True) else ["--no-catalog"]),
        ])
    if name == "kenney_import_pack":
        options = [f"--{key}={arguments[key]}" for key in ("category", "filter", "mass") if arguments.get(key) not in (None, "")]
        if not arguments.get("registerInCatalog", True):
            options.append("--no-catalog")
        return _kenney_import(arguments, lambda root: [
            "import-pack", str(KENNEY_MANIFEST), arguments.get("slug", ""), root, *options,
        ])
    if name == "kenney_import_font":
        return _kenney_import(arguments, lambda root: [
            "import-font", str(KENNEY_MANIFEST), arguments.get("slug", ""), arguments.get("ttfZipMemberPath", ""),
            arguments.get("charMapZipMemberPath") or "-", root, arguments.get("fontName", ""),
        ])
    return _engine_call(name, arguments)


def _engine_call(name: str, arguments: dict) -> dict:
    # The cached manifest is enough to route a call. A name it lacks goes to the endpoint
    # as it is: that takes tool names too, and suggests the nearest when it has no such one.
    wire = next((tool["wire"] for tool in _engine_tools(live=False) if tool["name"] == name), name)
    return _ctl(wire, arguments)


# ── Minimal MCP (JSON-RPC 2.0 over newline-delimited stdio) ───────────────────
# https://modelcontextprotocol.io/specification/2026-07-28 - stateless: no handshake, every
# request says which version it speaks.

PROTOCOL_VERSION = "2026-07-28"
SERVER_INFO = {"name": "aethercore", "version": "0.4.0"}
_META = "io.modelcontextprotocol/"
# The list follows the editor's build, which a developer may change at any time.
_CACHE = {"ttlMs": 60000, "cacheScope": "private"}

# Part of server/discover; clients put it in front of the model.
INSTRUCTIONS = """AetherCore engine tools. Three ways in:
- No editor needed: gameplay_job_start (create, inspect, build, test and publish a game), script_api, run_gauntlet, run_browser_gauntlet, kenney_*.
- Your own editor: agent_editor_launch, then agent_editor_call for every call, then agent_editor_close. Prefer this for any testing; it never touches the user's window, layout or settings.
- The editor or Launcher the user has open on the default port: every other tool. It is their live session, so change only what they asked for.
The common methods have a tool each. Find the rest (prefabs, scripts, tiles, sprites, publishing, pause and step, ...) with engine_describe, then use engine_call or agent_editor_call.

Working in an editor:
- An entity's name works wherever its id does. list_entities finds them, get_component and set_component edit them, list_component_types gives names and fields. Use the batch tools (create_entities, set_components, ...) for many edits; each is one undo step.
- See the result with screenshot. Check get_console_log with minimumLevel "warn" after changes.
- play with wait:true answers once the game runs. send_input and play_input_sequence reach the game; ui_* tools reach only the editor's own panels.
- While it runs, wait_for answers when a script property reaches a value or an entity appears or goes: never poll. set_script changes a script's properties. screenshot view:"game" shows the game alone.

Making a game:
- new_scene empty:true gives only a camera and light; save_scene with a name and startup:true makes it the scene the game opens.
- Look up script names with script_api instead of guessing. After writing a script, reload_scripts compiles and loads it, so it can be attached.
- create_entities takes components, scripts and a parent for each entity: one call can build a level. Values of the wrong kind are refused, and the message says what fits.
- Save the scene, then prove the change with a gameplay_job_start "test": scheduled keys, and assertions on script fields."""

# These run for minutes, so they get a thread each and the server keeps answering.
_SLOW_TOOLS = {"gameplay_job_start", "gameplay_job_status", "run_gauntlet","run_browser_gauntlet", "kenney_import", "kenney_import_pack", "kenney_import_font"}


def _result(msg_id, result):
    return {"jsonrpc": "2.0", "id": msg_id, "result": {"resultType": "complete", **result, "_meta": {_META + "serverInfo": SERVER_INFO}}}


def _error(msg_id, code, message, data=None):
    return {"jsonrpc": "2.0", "id": msg_id, "error": {"code": code, "message": message} | ({"data": data} if data else {})}


def _pictures(payload: dict) -> list:
    """The small copy of a screenshot, as content the model can look at. An owned editor's
    answer is one level down."""
    nested = payload.get("result")
    preview = payload.get("preview") or (nested.get("preview") if isinstance(nested, dict) else None)
    if not isinstance(preview, str) or not preview.endswith(".jpg"):
        return []
    try:
        data = Path(preview).read_bytes()
    except OSError:
        return []
    return [{"type": "image", "data": base64.b64encode(data).decode("ascii"), "mimeType": "image/jpeg"}]


def _handle(msg: dict):
    method = msg.get("method")
    msg_id = msg.get("id")
    params = msg.get("params") or {}
    if msg_id is None:
        return None

    # Each request names its protocol version. One that does not is from an older client,
    # whose own "initialize" carries the version it wanted.
    meta = params.get("_meta") or {}
    requested = meta.get(_META + "protocolVersion", params.get("protocolVersion") if method == "initialize" else None)
    if requested is not None and requested != PROTOCOL_VERSION or method == "initialize":
        return _error(msg_id, -32022, f"Unsupported protocol version: this server speaks only MCP {PROTOCOL_VERSION}. Update the client.",
                      {"supported": [PROTOCOL_VERSION], "requested": requested})
    missing = [key for key in ("protocolVersion", "clientCapabilities") if _META + key not in meta]
    if missing:
        return _error(msg_id, -32602, "missing _meta: " + ", ".join(_META + key for key in missing))

    if method == "server/discover":
        return _result(msg_id, {"supportedVersions": [PROTOCOL_VERSION], "capabilities": {"tools": {}}, "instructions": INSTRUCTIONS, **_CACHE})
    if method == "tools/list":
        listed = [{"name": t["name"], "description": t["description"], "inputSchema": t["inputSchema"],
                   "annotations": _annotations(t)} for t in _list_tools()]
        return _result(msg_id, {"tools": listed, **_CACHE})
    if method == "tools/call":
        name = params.get("name")
        arguments = params.get("arguments") or {}
        try:
            out = _call_tool(name, arguments)
        except Exception as exc:  # noqa: BLE001 - surface any tool error as text
            out = {"error": f"tool raised: {exc}"}
        is_error = isinstance(out, dict) and "error" in out
        payload = out.get("result", out.get("error")) if isinstance(out, dict) else out
        text = json.dumps(payload, separators=(",", ":"), ensure_ascii=False)
        if is_error and "does not contain a definition for" in text:
            if exist := script_api.hints(REPO / "managed" / "AetherCore", text):
                payload = (payload if isinstance(payload, dict) else {"message": payload}) | {"closestScriptApi": exist}
                text = json.dumps(payload, separators=(",", ":"), ensure_ascii=False)
        response = {"content": [{"type": "text", "text": text}], "isError": is_error}
        if isinstance(payload, dict):
            response['structuredContent'] = payload
            response['content'] += _pictures(payload)
        return _result(msg_id, response)

    return _error(msg_id, -32601, f"method not found: {method}")


def main():
    sys.stdin.reconfigure(encoding='utf-8')
    sys.stdout.reconfigure(encoding='utf-8')
    lock = threading.Lock()
    slow = {}  # request id -> the job its thread works on

    def answer(msg: dict, job: "_Job | None" = None) -> None:
        _CURRENT.job = job
        response = _handle(msg)
        with lock:
            if job is not None:
                slow.pop(msg.get("id"), None)
                # A cancelled request must get no answer.
                if job.cancelled:
                    return
            if response is not None:
                sys.stdout.write(json.dumps(response) + "\n")
                sys.stdout.flush()

    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            msg = json.loads(line)
        except json.JSONDecodeError:
            continue
        params = msg.get("params") or {}
        if msg.get("method") == "notifications/cancelled":
            with lock:
                job = slow.get(params.get("requestId"))
            if job is not None:
                job.cancel()
        elif msg.get("method") == "tools/call" and params.get("name") in _SLOW_TOOLS:
            job = _Job()
            with lock:
                slow[msg.get("id")] = job
            threading.Thread(target=answer, args=(msg, job)).start()
        else:
            answer(msg)


if __name__ == "__main__":
    main()
