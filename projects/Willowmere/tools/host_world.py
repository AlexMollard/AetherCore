"""Local Willowmere process owner; standard library only, no installs or cloud actions."""
from __future__ import annotations

import argparse
import ctypes
import functools
import hmac
import http.server
import ipaddress
import io
import json
import os
import re
from pathlib import Path
import secrets
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
import urllib.parse

PROJECT = Path(__file__).resolve().parents[1]
REPOSITORY = PROJECT.parents[1]


def public_urls(web, gateway, allow_lan):
    if not web and not gateway:
        return None
    if not web or not gateway:
        raise ValueError("--public-web-url and --public-gateway-url must be supplied together")

    def normalize(value, scheme, paths):
        if not value.isascii() or "?" in value or "#" in value or any(character.isspace() or ord(character) < 32 for character in value):
            raise ValueError("Public URLs must be ASCII without whitespace or control characters")
        parsed = urllib.parse.urlsplit(value)
        if parsed.scheme != scheme or not parsed.hostname or parsed.username is not None or parsed.password is not None or parsed.query or parsed.fragment or parsed.path not in paths:
            raise ValueError("Public Web URL must be an HTTPS origin; public gateway URL must be WSS ending in /net, without credentials/query/fragment")
        hostname = parsed.hostname.lower()
        try:
            address = ipaddress.ip_address(hostname)
            loopback = address.is_loopback
            hostname = f"[{hostname}]" if address.version == 6 else hostname
        except ValueError:
            if not re.fullmatch(r"[a-z0-9](?:[a-z0-9.-]*[a-z0-9])?", hostname) or any(not label or len(label) > 63 or label.startswith("-") or label.endswith("-") for label in hostname.split(".")):
                raise ValueError("Public URL hostname is invalid")
            loopback = hostname == "localhost"
        if not loopback and not allow_lan:
            raise ValueError("Non-loopback public URLs require explicit --allow-lan")
        if parsed.netloc.endswith(":"):
            raise ValueError("Public URL port must not be empty")
        port = parsed.port
        if port == 0:
            raise ValueError("Public URL port must be 1..65535")
        authority = hostname + (f":{port}" if port and port != 443 else "")
        return f"{scheme}://{authority}"

    web_origin = normalize(web, "https", ("", "/"))
    gateway_origin = normalize(gateway, "wss", ("/net",))
    return web_origin + "/", gateway_origin + "/net", web_origin


def process_identity(pid):
    """A PID alone is insufficient: include the OS process creation identity."""
    try:
        if os.name == "nt":
            from ctypes import wintypes
            kernel = ctypes.WinDLL("kernel32", use_last_error=True)
            kernel.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
            kernel.OpenProcess.restype = wintypes.HANDLE
            kernel.GetProcessTimes.argtypes = (wintypes.HANDLE,) + (ctypes.POINTER(wintypes.FILETIME),) * 4
            kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
            handle = kernel.OpenProcess(0x1000, False, int(pid))
            if not handle:
                return None
            try:
                creation, exit_time, kernel_time, user_time = (wintypes.FILETIME() for _ in range(4))
                if not kernel.GetProcessTimes(handle, creation, exit_time, kernel_time, user_time):
                    return None
                return str((creation.dwHighDateTime << 32) | creation.dwLowDateTime)
            finally:
                kernel.CloseHandle(handle)
        stat = Path(f"/proc/{int(pid)}/stat").read_text()
        return stat[stat.rfind(")") + 2:].split()[19]
    except (OSError, ValueError, IndexError):
        return None


def matches_process(record):
    birth = process_identity(record.get("pid", 0))
    return bool(birth and hmac.compare_digest(birth, str(record.get("birth", ""))))


def validate_private_paths(web_root, private_paths):
    web_root = Path(web_root).resolve()
    for private in private_paths:
        private = Path(private).resolve()
        if private == web_root or private.is_relative_to(web_root) or web_root.is_relative_to(private):
            raise ValueError(f"Private state/data/log directories must not overlap the published Web root: {private}")


class StaticHandler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {**http.server.SimpleHTTPRequestHandler.extensions_map,
                      ".wasm": "application/wasm", ".js": "text/javascript", ".mjs": "text/javascript",
                      ".json": "application/json", ".data": "application/octet-stream"}

    def __init__(self, *args, project_source=None, **kwargs):
        self.project_source = project_source
        super().__init__(*args, **kwargs)

    def end_headers(self):
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        self.send_header("Cache-Control", "no-cache")
        super().end_headers()

    def send_head(self):
        if urllib.parse.urlsplit(self.path).path == "/project.js" and self.project_source is not None:
            self.send_response(200)
            self.send_header("Content-Type", "text/javascript; charset=utf-8")
            self.send_header("Content-Length", str(len(self.project_source)))
            self.end_headers()
            return io.BytesIO(self.project_source)
        resolved = Path(self.translate_path(self.path)).resolve()
        if not resolved.is_relative_to(Path(self.directory).resolve()):
            self.send_error(403, "Path leaves the published root")
            return None
        return super().send_head()

    def list_directory(self, path):
        self.send_error(403, "Directory listing is disabled")
        return None


def runtime_project_source(web_root, gateway_url, token, server_port):
    path = Path(web_root) / "project.js"
    if not path.is_file() or path.stat().st_size > 256 * 1024:
        raise ValueError("Published project.js is missing or oversized")
    source = path.read_text(encoding="utf-8").strip()
    prefix = "globalThis.aetherProject="
    if not source.startswith(prefix) or not source.endswith(";"):
        raise ValueError("Published project.js must use the engine's JSON assignment format")
    config = json.loads(source[len(prefix):-1])
    if config.get("schemaVersion") != 1 or not isinstance(config.get("network"), dict):
        raise ValueError("Published Willowmere export lacks its versioned network configuration")
    config["network"].update(gatewayUrl=gateway_url, authToken=token, targetAlias="willowmere", serverPort=server_port)
    return (prefix + json.dumps(config, ensure_ascii=True) + ";\n").encode("utf-8")


def atomic_json(path, value):
    temporary = path.with_suffix(".tmp")
    with temporary.open("w", encoding="utf-8") as file:
        json.dump(value, file, indent=2)
        file.flush()
        os.fsync(file.fileno())
    os.replace(temporary, path)


def private_directory(path):
    path.mkdir(parents=True, exist_ok=True)
    if os.name != "nt":
        path.chmod(0o700)


def endpoint_free(host, port, kind):
    with socket.socket(socket.AF_INET, kind) as test:
        if os.name == "nt":
            test.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        test.bind((host, port))


def options(parser):
    parser.add_argument("--web-root", default=str(PROJECT / "Builds/Web/Willowmere"))
    parser.add_argument("--build-root", default=str(REPOSITORY / "build/vs2026-msvc"))
    parser.add_argument("--config", default="Debug")
    parser.add_argument("--server", default="")
    parser.add_argument("--gateway", default="")
    parser.add_argument("--data-dir", default=str(REPOSITORY / ".temp/willowmere-host/data"))
    parser.add_argument("--state-dir", default=str(REPOSITORY / ".temp/willowmere-host/runtime"))
    parser.add_argument("--log-dir", default=str(REPOSITORY / "logs/willowmere/selfhost"))
    parser.add_argument("--bind", default="127.0.0.1")
    parser.add_argument("--public-host", default="")
    parser.add_argument("--public-web-url", default="")
    parser.add_argument("--public-gateway-url", default="")
    parser.add_argument("--allow-lan", action="store_true")
    parser.add_argument("--origins", default="")
    parser.add_argument("--gateway-token", default="willowmere-local")
    parser.add_argument("--server-port", type=int, default=27050)
    parser.add_argument("--gateway-port", type=int, default=8788)
    parser.add_argument("--web-port", type=int, default=18991)


def resolved_options(args):
    for name in ("web_root", "build_root", "data_dir", "state_dir", "log_dir"):
        setattr(args, name, Path(getattr(args, name)).resolve())
    validate_private_paths(args.web_root, [args.data_dir, args.state_dir, args.log_dir])
    if not (args.web_root / "index.html").is_file():
        raise ValueError(f"Publish the Web client first; index.html is missing from {args.web_root}. Use --web-root for an existing export.")
    tls_urls = public_urls(args.public_web_url, args.public_gateway_url, args.allow_lan)
    bind_address = ipaddress.ip_address(args.bind)
    if bind_address.version != 4:
        raise ValueError("This ENet host recipe requires an IPv4 bind address")
    if not bind_address.is_loopback and not args.allow_lan:
        raise ValueError("A non-loopback --bind requires explicit --allow-lan")
    if not bind_address.is_loopback and not args.public_host and tls_urls is None:
        raise ValueError("LAN hosting requires --public-host with the host's reachable LAN IP/name")
    for port in (args.server_port, args.gateway_port, args.web_port):
        if not 1 <= port <= 65535:
            raise ValueError("Ports must be between 1 and 65535")
    if args.gateway_port == args.web_port:
        raise ValueError("Gateway and Web TCP ports must differ")
    executable = "WillowmereServer.exe" if os.name == "nt" else "WillowmereServer"
    candidates = [REPOSITORY / ".temp/willowmere-server-build" / args.config / executable,
                  args.build_root / "projects/Willowmere/server" / args.config / executable,
                  args.build_root / "projects/Willowmere/server" / executable]
    args.server = Path(args.server).resolve() if args.server else next((p for p in candidates if p.is_file()), candidates[0])
    args.gateway = Path(args.gateway).resolve() if args.gateway else args.build_root / "tools/net-gateway" / args.config / "managed/NetGateway.dll"
    if not args.server.is_file():
        raise ValueError(f"Dedicated server is not built: {args.server}; use --server or build WillowmereServer")
    if not args.gateway.is_file():
        raise ValueError(f"Gateway is not built: {args.gateway}; use --gateway or build NetGateway")
    native = "aether_net_gateway.dll" if os.name == "nt" else "libaether_net_gateway.so"
    if not (args.gateway.parent / native).is_file():
        raise ValueError(f"Gateway native ENet library is missing: {args.gateway.parent / native}")
    if not shutil.which("dotnet"):
        raise ValueError("dotnet is required to run the already-built NetGateway; nothing will be installed")
    if not args.gateway_token:
        raise ValueError("Gateway admission token must be nonempty")
    local_host = "127.0.0.1" if args.bind == "0.0.0.0" else args.bind
    public_host = args.public_host or local_host
    args.public_web_url = tls_urls[0] if tls_urls else f"http://{public_host}:{args.web_port}/"
    args.public_gateway_url = tls_urls[1] if tls_urls else f"ws://{public_host}:{args.gateway_port}/net"
    public_origin = tls_urls[2] if tls_urls else f"http://{public_host}:{args.web_port}"
    args.allowed_origins = args.origins or ",".join(dict.fromkeys([public_origin, f"http://127.0.0.1:{args.web_port}", f"http://localhost:{args.web_port}"]))
    if public_origin not in [origin.strip() for origin in args.allowed_origins.split(",")]:
        raise ValueError("Explicit --origins must include the advertised public Web origin")
    args.project_source = runtime_project_source(args.web_root, args.public_gateway_url, args.gateway_token, args.server_port)
    return args


def child_record(name, process, command):
    return {"name": name, "pid": process.pid, "birth": process_identity(process.pid), "command": command}


def supervise(args):
    args = resolved_options(args)
    private_directory(args.state_dir)
    private_directory(args.data_dir)
    args.log_dir.mkdir(parents=True, exist_ok=True)
    lock = args.state_dir / "owner.lock"
    if lock.exists():
        previous = json.loads(lock.read_text())
        if matches_process(previous):
            raise ValueError("This Willowmere host is already running")
        lock.unlink()
    fd = os.open(lock, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
    with os.fdopen(fd, "w") as file:
        json.dump({"pid": os.getpid(), "birth": process_identity(os.getpid())}, file)
    state_path = args.state_dir / "runtime.json"
    stop_file = args.state_dir / ("stop-" + secrets.token_hex(12))
    stop_event = threading.Event()
    token = secrets.token_hex(32)
    children, streams, servers = [], [], []
    record = {"pid": os.getpid(), "birth": process_identity(os.getpid()), "ready": False,
              "children": [], "stopToken": token, "stopFile": str(stop_file)}

    class ControlHandler(http.server.BaseHTTPRequestHandler):
        def do_POST(self):
            if self.path != "/stop" or not hmac.compare_digest(self.headers.get("Authorization", ""), "Bearer " + token):
                self.send_error(403)
                return
            self.send_response(200)
            self.end_headers()
            self.wfile.write(b'{"stopping":true}')
            stop_event.set()

        def log_message(self, format, *values):
            pass

    def launch(name, command, environment=None):
        log = (args.log_dir / (name + ".log")).open("wb", buffering=0)
        streams.append(log)
        creationflags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
        process = subprocess.Popen(command, cwd=REPOSITORY, stdin=subprocess.DEVNULL,
                                   stdout=log, stderr=subprocess.STDOUT, env=environment,
                                   creationflags=creationflags)
        children.append((name, process))
        record["children"].append(child_record(name, process, command))
        atomic_json(state_path, record)
        return process

    try:
        endpoint_free(args.bind, args.server_port, socket.SOCK_DGRAM)
        endpoint_free(args.bind, args.gateway_port, socket.SOCK_STREAM)
        endpoint_free(args.bind, args.web_port, socket.SOCK_STREAM)
        control = http.server.ThreadingHTTPServer(("127.0.0.1", 0), ControlHandler)
        record["controlPort"] = control.server_address[1]
        servers.append(control)
        threading.Thread(target=control.serve_forever, daemon=True).start()
        game = launch("world", [str(args.server), "--world", str(PROJECT / "assets/world/world.json"),
                               "--data-dir", str(args.data_dir), "--port", str(args.server_port),
                               "--stop-file", str(stop_file), "--bind", args.bind])
        local_host = "127.0.0.1" if args.bind == "0.0.0.0" else args.bind
        public_host = args.public_host or local_host
        environment = {key: value for key, value in os.environ.items() if not key.startswith("Gateway__")}
        environment.update({"Gateway__Token": args.gateway_token, "Gateway__Origins": args.allowed_origins,
                            "Gateway__Listen": f"http://{args.bind}:{args.gateway_port}",
                            "Gateway__AllowPublic": str(args.allow_lan).lower(),
                            "Gateway__Targets__willowmere__Host": local_host,
                            "Gateway__Targets__willowmere__Port": str(args.server_port)})
        gateway = launch("gateway", [shutil.which("dotnet"), str(args.gateway)], environment)
        handler = functools.partial(StaticHandler, directory=str(args.web_root), project_source=args.project_source)
        web = http.server.ThreadingHTTPServer((args.bind, args.web_port), handler)
        servers.append(web)
        threading.Thread(target=web.serve_forever, daemon=True).start()
        deadline = time.monotonic() + 15
        while True:
            if game.poll() is not None or gateway.poll() is not None:
                raise RuntimeError(f"A child exited during startup; inspect {args.log_dir}")
            world_started = b"Willowmere listening on " in (args.log_dir / "world.log").read_bytes()[-8192:]
            try:
                with socket.create_connection((local_host, args.gateway_port), timeout=.25):
                    gateway_ready = True
            except OSError:
                gateway_ready = False
            if world_started and gateway_ready:
                break
            if time.monotonic() > deadline:
                raise RuntimeError("Timed out waiting for world/gateway readiness")
            time.sleep(.1)
        record.update({"ready": True, "webUrl": args.public_web_url, "gatewayUrl": args.public_gateway_url,
                       "nativeHost": public_host, "nativePort": args.server_port,
                       "webRoot": str(args.web_root), "dataDirectory": str(args.data_dir), "logDirectory": str(args.log_dir)})
        atomic_json(state_path, record)
        for sig in (signal.SIGTERM, signal.SIGINT):
            signal.signal(sig, lambda *_: stop_event.set())
        while not stop_event.wait(.25):
            for name, child in children:
                if child.poll() is not None:
                    raise RuntimeError(f"{name} exited unexpectedly with {child.returncode}; stopping the owned host")
    finally:
        stop_file.touch()
        for name, child in children:
            if name == "world" and child.poll() is None:
                try:
                    child.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    print("World did not acknowledge graceful stop within ten seconds", flush=True)
        for name, child in reversed(children):
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait()
        for server in servers:
            server.shutdown()
            server.server_close()
        for stream in streams:
            stream.close()
        stop_file.unlink(missing_ok=True)
        state_path.unlink(missing_ok=True)
        lock.unlink(missing_ok=True)


def start(args, argv):
    args = resolved_options(args)
    private_directory(args.state_dir)
    args.log_dir.mkdir(parents=True, exist_ok=True)
    state_path = args.state_dir / "runtime.json"
    if state_path.exists():
        previous = json.loads(state_path.read_text())
        if matches_process(previous):
            raise ValueError("This host is already running; use stop before changing its configuration")
    logfile = (args.log_dir / "supervisor.log").open("ab", buffering=0)
    flags = subprocess.CREATE_NO_WINDOW | subprocess.DETACHED_PROCESS if os.name == "nt" else 0
    process = subprocess.Popen([sys.executable, str(Path(__file__).resolve()), "_serve", *argv],
                               stdin=subprocess.DEVNULL, stdout=logfile, stderr=subprocess.STDOUT,
                               cwd=REPOSITORY, creationflags=flags, start_new_session=os.name != "nt")
    logfile.close()
    deadline = time.monotonic() + 20
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError(f"Host startup failed; inspect {args.log_dir / 'supervisor.log'}")
        if state_path.exists():
            state = json.loads(state_path.read_text())
            if state.get("ready") and state.get("pid") == process.pid and matches_process(state):
                print(json.dumps({key: state[key] for key in ("webUrl", "gatewayUrl", "nativeHost", "nativePort", "webRoot", "dataDirectory", "logDirectory")}, indent=2))
                return
        time.sleep(.1)
    raise RuntimeError("Host startup timed out; inspect its logs and use stop to clean up")


def stop(args):
    state_path = Path(args.state_dir).resolve() / "runtime.json"
    if not state_path.exists():
        print("Willowmere host is already stopped")
        return
    state = json.loads(state_path.read_text())
    if not matches_process(state):
        raise RuntimeError("Recorded supervisor identity is stale; no process was signalled. Inspect the private runtime record.")
    request = urllib.request.Request(f"http://127.0.0.1:{int(state['controlPort'])}/stop", data=b"",
                                     headers={"Authorization": "Bearer " + state["stopToken"]}, method="POST")
    with urllib.request.urlopen(request, timeout=3) as response:
        if response.status != 200:
            raise RuntimeError("Owned supervisor refused stop")
    deadline = time.monotonic() + 20
    while matches_process(state) and time.monotonic() < deadline:
        time.sleep(.1)
    if state_path.exists():
        raise RuntimeError("Supervisor has not finished stopping; inspect its log. No unrelated process was signalled.")
    print("Stopped the owned Willowmere world, gateway and Web server")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="action", required=True)
    for action in ("start", "_serve"):
        options(subparsers.add_parser(action))
    stop_parser = subparsers.add_parser("stop")
    stop_parser.add_argument("--state-dir", default=str(REPOSITORY / ".temp/willowmere-host/runtime"))
    args = parser.parse_args()
    try:
        if args.action == "start":
            start(args, sys.argv[2:])
        elif args.action == "_serve":
            supervise(args)
        else:
            stop(args)
        return 0
    except (OSError, ValueError, RuntimeError, urllib.error.URLError) as error:
        print(f"Willowmere hosting failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
