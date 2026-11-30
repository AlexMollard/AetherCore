# Willowmere vertical slice qualification

Qualified on 8 November 2026 in Australia/Sydney (7 November UTC). Source work is
uncommitted on `master`; no commit, push, release or cloud deployment was requested
for this implementation. This record covers this game and its used rendering
features, rather than claiming complete Vulkan/WebGPU engine feature parity.

## Delivered game

`projects/Willowmere` contains an original low-poly village, click-to-move around
building obstacles, renewable willow/copper gathering, a counted inventory,
Guide Elowen's five-log quest, and slime combat with damage, rewards and respawn.
The same C# script and authored scene run through native Vulkan and WebGPU.
The HUD adapts to available canvas space and keeps world interaction targets clear.

A separate renderer-free C++ server owns movement, paths, action range/cooldowns,
resources, HP, inventory, XP, quest rewards and persistence. Generic engine
`ServerConnection` supplies independent native ENet or browser gateway transport.
The existing peer-owner replication API retains its prior behavior. Anonymous
server-issued reconnect credentials identify prototype profiles; they are not an
account system. The world keeps ticking with no connected players.

## Local artifacts and operation

From the repository, start the optimized server, gateway and Web host:

```powershell
pwsh -NoProfile -File projects/Willowmere/Start-World.ps1 -ServerPath .temp/willowmere-server-build/Release/WillowmereServer.exe
```

Open `http://127.0.0.1:18991/` and press Play. The standalone native game is
`projects/Willowmere/Builds/Windows/Willowmere/AetherGame.exe`; it uses the same
world at `127.0.0.1:27050`. The browser uses the existing gateway on port 8788.
Stop with `projects/Willowmere/Stop-World.ps1`. Private world data defaults to
`.temp/willowmere-host/data`; preserve it across host restarts.

The native package includes its .NET runtime and notices. The Web ZIP lives at
`projects/Willowmere/Builds/Web/Willowmere/Willowmere.zip`. Build products and
qualification logs remain ignored machine-local artifacts. The host runs without
an editor and stops only its own verified process identities. See
[the project README](../../projects/Willowmere/README.md) for paths, ports,
Windows/Linux commands and optional operator-managed HTTPS/WSS termination.

## Verification evidence

All paths below are relative to the repository and retained under `logs/willowmere`.

| Check | Evidence and observed result |
| --- | --- |
| Final native gauntlet | `final-gauntlet.json`: guard, current build, all six CTest suites and both GPU smokes passed. 1,726 native cases / 242,534 assertions, zero failures; zero classified Vulkan validation findings. |
| Native gameplay | `native-full-loop.json`: fresh profile, five logs, quest reward, ore, slime kill; 7 coins, 145 XP, 76/100 HP. Real synthetic mouse input through the normal game API. |
| Native lifecycle | `native-lifecycle.json`: nine blocked clicks preserved the connection; three play/stop cycles returned to 14 authored entities and recreated 103 play entities, preserving profile and coins. |
| Mixed backends | `mixed-native-state.json` and `browser-gameplay.json`: Vulkan player 1004 and WebGPU player 1008 shared presence; adding a second independent browser profile made three visible players. Remote inventory/progression remained private. |
| Browser gameplay | `browser-gameplay.json`: movement, five logs, quest, ore, combat, nine blocked clicks, second-player join/leave, compact HUD disconnect/reconnect and page reload all passed. Final profile retained 7 coins, 145 XP, 76 HP and quest completion; zero page/console errors. |
| Rendered HUD | `webgpu-gameplay.png` and `webgpu-compact.png` visually show the earned inventory, HP/XP, quest completion, world and controls. Wire assertions establish authoritative state; screenshot inspection establishes the displayed HUD. |
| Browser publish | `web-publish.json`, job `1276d98c-ffaf-49f2-9a28-ccb61dee6544`: compilation, native imports/shared memory, all 334 allowed source units, relocated ZIP and iframe checks passed. Hardware AMD RDNA 4 adapter, Chrome for Testing 157.0.8103.38; actual scene drew 37 meshes. |
| Native delivered package | `desktop-publish.json`, job `848bd080-c219-4a13-85e6-d157257e2d44`: all nine publish stages passed with bundled .NET 10.0.11 and notices. The copied runtime joined the final local world alongside a browser client; `runtime-cleanup.json` records graceful exit 0 without termination. |
| Retained playable host | `selfhost-ready.json`: the final default local host served the current package, joined a real browser client and rendered 37 meshes without page/console errors. Qualification clients were closed; world/gateway/static host intentionally remain running for the user. |
| Client assertions | 70 assertions: picking, strict protocol/nickname validation, handshake/error feedback and responsive HUD layout. |
| Publisher guards | 48 Web preflight tests and 14 source-audit tests passed. Native transport has eight runtime regressions, including per-script ownership, teardown and strict browser-port override bounds. |
| Input regressions | `tick-input-ui.xml`, `focus-resume.xml`, and `node tools/web-runtime/test-input-tick.mjs`: one-shot click retention, held keys, UI activation, bounded buffering and focus-resume delta behavior passed. |
| Headless server | `linux-server-ctest.log`: current sources built with GNU 15.2 in WSL `AetherQualification`; core plus six Python host checks passed, 2/2 CTest targets. Windows Release standalone CTest also passed 2/2. No GPU/window dependencies. |
| Gameplay/restart | `gameplay-probe.json` and `restart-probe.json`: two actual ENet clients completed actions and observed shared resource/enemy state; a real process restart preserved identity, quest and seven coins. |
| Sustained local load | `load64-60-probe.json` / `load64-60-server.log`: 64 Release clients for 60 seconds, at least 1,199 ticks per client, 75,941 delivered snapshots, 438,832,634 received bytes. Mean server tick 10.82 ms, maximum 54.15 ms; server ran 1,300 ticks over its 65-second lifetime. |
| Flood isolation | `flood-probe.json`: the 200-command sender was disconnected while three healthy clients advanced at least 107 ticks over six seconds. |

The final gauntlet includes both added input regressions and supersedes earlier
iteration counts. Its native XML identity is recorded by `ctest-qualification.json`.

## Fixes exercised by the slice

- Strict pre-welcome handling tolerates independent ENet channel ordering. Ordinary
  blocked/unavailable actions show feedback without treating gameplay as abuse.
- Pending welcomes carry connection generations, preventing an ENet slot reused
  after disconnect from receiving another profile's reconnect credential.
- Persistence validates integer types/ranges before conversion; reconnects retain
  server cooldowns and atomic saves fail visibly.
- Portable camera/world/UI exports and factories are included in the browser
  closure. Optional mesh-renderer flags now have the same defaults as Vulkan.
- Browser input and UI advance on simulation ticks. Render-only frames retain
  bounded input, catch-up ticks consume each edge once, and focus return resyncs
  pointer position. The original render-frame sampling lost valid clicks.
- The self-host serves explicit JavaScript/WASM MIME types and a bounded public
  network override matching selected gateway URL, port, token and target. Private
  host control tokens and reconnect state are outside the served root.

## Practical limits

This is a local vertical slice, not an Internet deployment or an MMO capacity
claim. The 64-player result is a one-minute local Release measurement; Debug
serialization exceeded the 50 ms tick budget under that load. Co-located snapshot
traffic still grows quadratically, and long-duration Internet loss/latency,
sharding, production accounts and public operational hardening remain future work.
WebGPU on another machine requires an HTTPS/WSS secure context. The host supports
explicit public TLS URLs but does not install a proxy, certificates or firewall rules.
Full lighting/material cross-products remain outside this game's renderer coverage.

## Reproduction

See `projects/Willowmere/server/tests/Qualify.ps1` for real network gameplay,
restart, load and flood probes. `projects/Willowmere/tools/qualify_native.py`
drives a running Willowmere Editor using its control port and viewport pixel size.
`projects/Willowmere/tools/qualify_browser.mjs` drives a running self-host with
Playwright; set `AETHER_PLAYWRIGHT_MODULE` / `AETHER_CHROME_EXECUTABLE` as needed.
Set `WILLOWMERE_EXPECT_NATIVE=1` when separately running the Vulkan client.
These harnesses do not add a production gameplay test bridge.
