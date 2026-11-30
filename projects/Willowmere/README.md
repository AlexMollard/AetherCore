# Willowmere

An original village prototype with shared C# gameplay on native Vulkan and browser
WebGPU, backed by one persistent headless authoritative world. Click the ground to
walk around houses, a willow to gather logs, a copper rock to mine ore, Guide Elowen
to talk, or the meadow slime to approach and attack. Deliver five logs to Elowen for
five coins. Inventory, HP, XP, current action and connection feedback appear in the
HUD. Stop cancels an action. Disconnect/Reconnect resumes the server-issued profile.

## Start the local world

After the server, NetGateway and browser export have been built, run from the repo:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File projects/Willowmere/Start-World.ps1 -ServerPath .temp/willowmere-server-build/Release/WillowmereServer.exe
```

Open **http://127.0.0.1:18991/** in a WebGPU-capable desktop browser. The browser
connects through **ws://127.0.0.1:8788/net**. Native Willowmere connects directly to
**127.0.0.1:27050 UDP**. Multiple native/browser clients join the same world.
The world continues when the last player leaves.

Stop the owned host with a final world save:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File projects/Willowmere/Stop-World.ps1
```

These scripts start/stop a hidden local supervisor, the dedicated server, the existing
NetGateway, and a static Web server with explicit WASM MIME and browser isolation
headers. They perform no build, download, installation, paid action or cloud deployment.
Prerequisites are an existing Python 3.10+ interpreter, the .NET runtime required by
NetGateway, the built executables and a completed Web export. Missing dependencies,
occupied ports, invalid exports and unavailable storage fail visibly.

Defaults match this workspace:

| Setting | Default |
| --- | --- |
| Web export | `projects/Willowmere/Builds/Web/Willowmere` |
| Server executable | `.temp/willowmere-server-build/Debug/WillowmereServer.exe` |
| Gateway assembly | `build/vs2026-msvc/tools/net-gateway/Debug/managed/NetGateway.dll` |
| Private world data | `.temp/willowmere-host/data` |
| Private process/control state | `.temp/willowmere-host/runtime` |
| Logs | `logs/willowmere/selfhost` |

`-BuildRoot` and `-Configuration` select another existing root build/configuration.
`-ServerPath`, `-GatewayPath` and `-WebRoot` accept explicit built artifact paths.
`-DataDirectory`, `-StateDirectory` and `-LogDirectory` relocate private state;
all three must remain outside the published Web root. The server fallback also
recognizes a root-build `projects/Willowmere/server/<configuration>` executable.
For example:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File projects/Willowmere/Start-World.ps1 -Configuration Release -ServerPath .temp/willowmere-server-build/Release/WillowmereServer.exe -WebRoot projects/Willowmere/Builds/Web/Willowmere
```

The supervisor records each owned process PID **and OS creation identity** in its
private runtime record. Stop authenticates to that supervisor over loopback and
requests graceful server shutdown; it never stops arbitrary processes by name or
an unverified stale PID. If a recorded identity is stale, Stop reports it without
signalling another process. A detected child failure stops the other owned children. Keep one
world process per data directory. Preserve that directory across restarts to keep
profiles, inventory, XP, quest rewards and shared resource/enemy state.

The local gateway uses public admission token `willowmere-local`, target alias
`willowmere` and exact allowed Web origins on port 18991. That token is public client
routing configuration, not a privileged secret. The Web server serves an in-memory
`project.js` network override matching the selected gateway URL/token/target and
server UDP port; it leaves the published export unchanged. Reconnect credentials
and host control tokens remain private and are never served.

## Optional LAN configuration

Loopback is the default. Explicit LAN binding requires both `-AllowLan` and a reachable
`-PublicHost`, for example:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File projects/Willowmere/Start-World.ps1 -AllowLan -Bind 0.0.0.0 -PublicHost 192.168.1.20
```

The resulting endpoints are `http://192.168.1.20:18991/`,
`ws://192.168.1.20:8788/net` and native `192.168.1.20:27050 UDP`.
The gateway allowlist includes that exact Web origin plus the local loopback origins;
`-Origins` supplies an explicit comma-separated replacement. `-ServerPort`,
`-GatewayPort`, `-WebPort` and `-GatewayToken` override their matching local settings.
Use the same `-StateDirectory` when stopping a custom instance.

LAN HTTP is useful for serving/testing, but WebGPU in another machine's browser
requires a secure context: provide HTTPS/WSS through an operator-managed local TLS
proxy before expecting remote browser play. Once that proxy is configured, advertise
its paired public URLs explicitly while keeping the local listeners on HTTP:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File projects/Willowmere/Start-World.ps1 -AllowLan -PublicWebUrl https://willowmere.example -PublicGatewayUrl wss://willowmere.example/net
```

Forward the HTTPS site to local HTTP port 18991 and WSS `/net` to local HTTP port
8788, preserving the browser Origin header. These options require HTTPS and WSS
together, an origin-only Web URL, and gateway path `/net`; credentials, query and
fragment are rejected. The served client uses the WSS URL, the printed Web address
uses HTTPS, and the gateway permits that exact HTTPS origin. An explicit `-Origins`
replacement must include the advertised Web origin. The scripts configure no TLS
certificate or proxy. Native LAN clients use their configured
UDP host/port. No firewall rule, router mapping or certificate is installed by these
scripts. This recipe does not create an Internet deployment.

On Linux, use the same standard-library supervisor through the shell wrappers,
passing the already-built Linux paths:

```sh
sh projects/Willowmere/Start-World.sh --server /path/to/WillowmereServer --gateway /path/to/NetGateway.dll --web-root /path/to/Willowmere --state-dir /private/willowmere/runtime --data-dir /private/willowmere/data --log-dir /private/willowmere/logs
sh projects/Willowmere/Stop-World.sh --state-dir /private/willowmere/runtime
```

## Build and verification

See [server/README.md](server/README.md) for standalone Windows/Linux builds,
protocol/authority limits, persistence behavior and network qualification commands.
[CLIENT.md](CLIENT.md) documents client controls, original generated art, picking,
export dependencies and observation fields.

Measured Windows Release loopback qualification joined 64 simultaneous clients for
six seconds; one run delivered 7,616 snapshots/44.8 MB and maintained at least 118
ticks per client, with server mean 7.57 ms and maximum 17.58 ms/tick. Gameplay,
restart/profile restoration and flood isolation have separate assertions and retained
reports under `logs/willowmere/`. Linux independently builds and runs the headless core.
These are local prototype measurements, not MMO or Internet capacity claims.

The longer Release check kept 64 clients connected for 60 seconds, with at least
1,199 ticks per client, 75,941 delivered snapshots and 438.8 MB received. Mean
server tick was 10.82 ms, maximum 54.15 ms. Use Release for capacity checks;
Debug serialization exceeded the 50 ms tick budget under the 64-client load.
See the [vertical slice qualification record](../../docs/qualification/willowmere-2026-11-08.md)
for cross-backend gameplay, persistence, lifecycle and package evidence.
