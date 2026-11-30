# Willowmere dedicated world

The server runs the complete authoritative village simulation without linking Engine,
Vulkan, GLFW, the editor, or either scripting host. It owns paths, movement speed,
range and action timers, resources, inventory, XP, quest rewards, combat and profiles.
Clients send versioned JSON intents. Disconnecting removes the live actor while the
world clock and respawn timers continue at 20 Hz.

## Build

The normal native root build supports `-DAETHERCORE_BUILD_WILLOWMERE_SERVER=ON`.
Targets are `WillowmereServer`, `WillowmereServerTests` and `WillowmereProbe`.
Alternatively, configure this directory independently:

```powershell
cmake -S projects/Willowmere/server -B .temp/willowmere-server-build -G "Visual Studio 18 2026" -DBUILD_TESTING=ON -DWILLOWMERE_DEPENDENCY_DIR=C:/Users/alexm/source/repos/AetherCore/build/vs2026-msvc/_deps
cmake --build .temp/willowmere-server-build --config Release --parallel --target WillowmereServer WillowmereServerTests WillowmereProbe
ctest --test-dir .temp/willowmere-server-build -C Release --output-on-failure
```

`WILLOWMERE_DEPENDENCY_DIR` reuses already downloaded ENet and nlohmann_json
sources. It is optional; the standalone project otherwise fetches the same existing
project dependency versions, ENet 1.3.18 and nlohmann_json 3.11.3. There are no new
libraries. A Linux host uses the same source directory with Ninja or Unix Makefiles:

```sh
cmake -S projects/Willowmere/server -B .temp/willowmere-linux -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build .temp/willowmere-linux --parallel
ctest --test-dir .temp/willowmere-linux --output-on-failure
```

## Run locally

```powershell
.temp/willowmere-server-build/Release/WillowmereServer.exe --data-dir .temp/willowmere-private-data
```

The default endpoint is **127.0.0.1:27050 UDP**. Supply `--bind` explicitly to listen
elsewhere. Native clients connect directly; the existing WebSocket/ENet gateway
uses a configured target alias `willowmere` pointing at this loopback endpoint.
The server has no gateway/admin secret to embed in a client build. Browser gateway
URLs, allowed origins and access tokens are operator configuration.

Options: `--world <world.json>`, `--data-dir <directory>` (required), `--bind <ip>`,
`--port <1..65535>`, `--max-peers <1..128>` (default 64),
`--interest-radius <2..100>` (default 32 metres), `--run-seconds <duration>`
(bounded qualification run). SIGINT/SIGTERM perform a final save. The shutdown
report includes tick cost and actual traffic/player counts.
`--stop-file <private-path>` also requests graceful shutdown when that file appears;
the local host supervisor uses this so Windows shutdown saves before process exit.

For a copied installation, copy the executable and canonical
`../assets/world/world.json`, then pass `--world` with its installed path. The
compiled default path is a development convenience. Keep one server process per
data directory. The data directory must be private and writable only by the server
operator; it contains bearer reconnect credentials. Configure the Windows account
ACL accordingly. Newly created Linux data directories receive owner-only access.

Profiles and world state are saved together through a flushed temporary file and
atomic replacement, every five seconds, after joins/leaves, and on graceful exit.
Welcome credentials are persisted before they are sent. Load validates the save
before accepting clients; a corrupt/unwritable save fails visibly. Do not edit the
save while the server runs. A crash can lose up to the last periodic interval of
gameplay, while a graceful restart preserves progress and pending respawn timers.
Cooldowns survive reconnect and restart. Restart resumes the saved world clock;
offline wall-clock catch-up is not simulated.

## Protocol and limits

Packets are raw UTF-8 JSON with `v:1`. Channel 0 is reliable for hello, welcome,
commands and explicit error replies; channel 1 carries sequenced unreliable full
snapshots. The contract is in
`docs/superpowers/specs/2026-11-07-willowmere-hosted-prototype-design.md`.
Item keys are **`log`, `ore`, `coin`**. Elowen exchanges five logs for five coins
once, with 50 XP. Trees yield 10 XP, ore yields 15 XP, and a slime yields two coins
and 30 XP. Death restores player HP at the village spawn and preserves belongings.

Commands are capped at 2 KiB, JSON nesting at eight levels, 40 commands/player per
second, and eight received packets/peer per simulation interval. The host processes
at most 256 events or two milliseconds per polling batch. Unknown fields, forged
items/damage, nonfinite destinations, stale sequences and unknown credentials are
rejected. Repeated invalid commands or floods disconnect that peer. A hello must
arrive within five seconds. ENet incoming waiting data is bounded at 64 KiB/peer;
outgoing command queues are bounded at 256 entries/256 KiB. Snapshots are capped
at 64 KiB. Only the recipient receives inventory/XP/quest progress; distant actors,
resources and enemies are omitted. Profile storage has a 10,000-profile ceiling.

Reconnect credentials use 256 bits from BCryptGenRandom on Windows and getrandom
on Linux. They are anonymous prototype bearer credentials, not production account
authentication. Native UDP is not encrypted; keep this development host private.
A public deployment needs the operator's selected destination, TLS gateway/origin
policy, firewall and process supervision, private storage/backups, and an account
authentication decision. No public deployment or paid infrastructure is installed.

## Qualification

`WillowmereServerTests` checks authority, movement speed and paths around houses,
range/cooldowns, malformed/oversized/nonfinite/stale commands, private progression,
single-use rewards, death/respawn, depletion/respawn, reconnect/restart cooldowns,
proximity, empty-world ticking, and corrupt/unwritable storage.

The real ENet probe supports `--clients N --seconds N`, `--exercise` (gather,
quest, combat and shared-state assertions), `--resume-file <private-file>`
(reconnect across a restart), and `--flood` (one hostile peer while healthy peers
continue). A Windows end-to-end run starts detached local servers, exercises the
world, restarts it, then runs 64-client and flood checks:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File projects/Willowmere/server/tests/Qualify.ps1 -BuildDirectory .temp/willowmere-server-build/Release
```

Use `-LoadOnly` or `-FloodOnly` to repeat just those checks. Evidence is retained
under `logs/willowmere/`; server data and credentials stay in ignored `.temp/`.

Measured on this development machine (Windows Release, 2026-11-07): 64 simultaneous
loopback ENet clients for six seconds, 7,616 delivered snapshots and 44.8 MB read by
the probe; minimum client tick span 118. The server averaged 7.57 ms/tick and peaked
at 17.58 ms including serialization, periodic persistence and flushing. A 200-command
flood disconnected its sender while three healthy clients continued for 118 ticks.
Two-client gameplay and a real process restart preserved player identity, the
completed quest and seven earned coins. Linux GCC 15 independently built all
targets, passed the core suite and ran 40 headless ticks in two seconds.

These are bounded local prototype measurements, not Internet/MMO capacity claims.
The current proximity filter scans connected players, and co-located clients still
produce quadratic snapshot traffic. Measure representative hardware/network loads
before selecting an operational peer limit.
