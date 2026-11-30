# Willowmere hosted village prototype

User request: RuneScape-inspired village, click-to-move, gathering, inventory, NPC and basic combat, with the same client game on Vulkan and WebGPU. The world must be server hosted, remain alive without players, and accept joins/leaves. The user explicitly chose sensible defaults and direct implementation rather than a design approval round.

## Architecture decision

Build a separate, headless C++ game-server project under `projects/Willowmere/server`, and add only reusable, bounded server-message transport to the engine SDK. Reuse ENet for native clients and the existing WebSocket-to-ENet gateway for browsers. Do not change legacy peer-owner replication or pretend it is server authority. Server owns movement/pathfinding, resource depletion/respawn, inventory/XP, NPC quest rewards, damage/death and persistent profiles. Client sends intents, never authoritative positions/items/damage.

Shared C# gameplay, one authored 3D scene and the same world data serve native Vulkan and WebGPU. Use the existing `webgpu-3d-v1` publish pipeline and hardware browser checks. New world art uses local generated low-poly glTF with explicit material colours; avoid undeclared external assets. Name/art/layout are original, inspired by the genre rather than copied RuneScape content.

## First playable game

Willowmere is a compact village with warm roofed houses, paths, trees, rocks, a village guide and a small slime clearing. Left-click ground walks around buildings; click a tree/rock gathers logs/ore after reaching it; click the guide talks and delivers a small gathering quest; click a slime approaches and attacks on a server timer. Inventory, health, XP, current action, connection status and quest text are visible. Other players appear and disappear as they join/leave. Disconnection stops interaction; reconnect resumes a server-issued profile without making another player a host. No offline fake authority fallback.

## Transport and protocol contract

The public SDK class is `AetherCore.ServerConnection : IDisposable`: `Connect(string host, int port, string gatewayUrl = "", string gatewayToken = "", string targetAlias = "")`, `Poll()`, `Send(string message, bool reliable = true)`, `TryReceive(out string message)`, `Disconnect()`, `IsConnected`, `LastError`. Each instance owns a bounded independent `NetworkSubsystem`; it must not feed custom packets into legacy `NetSession` replication. Browser clients read configured gateway values when arguments are empty. Native connections use host/port. Scene/service teardown owns cleanup; stale handles fail safely.

UTF-8 JSON packets have `v:1`. Client hello: `{type:"hello",name:"Traveller",resume:""}`. Welcome: `{type:"welcome",player:1000,resume:"opaque-server-token",tick:0,rate:20}`. Commands have monotonically increasing `seq`: `{type:"move",seq:1,x:3,z:4}`, `{type:"gather",seq:2,target:1}`, `{type:"talk",seq:3,target:101}`, `{type:"attack",seq:4,target:201}`, `{type:"stop",seq:5}`. Server snapshots: `{type:"state",tick:123,you:1000,players:[{id,name,x,z,hp,maxHp,action,xp,inventory:[{item,count}]}],resources:[{id,available,remaining}],enemies:[{id,x,z,hp,maxHp,alive}],message:"...",questComplete:false}`. Only the local player's inventory/progression is transmitted. Unknown/malformed/oversized/nonfinite/out-of-order messages fail explicitly and cannot mutate authoritative state.

Canonical `projects/Willowmere/assets/world/world.json`: world bounds/grid, rectangular blocked building footprints, resource definitions (tree/ore IDs), village guide ID101 and slime ID201. Root coordinates are X/Z metres, ground Y=0. Server's deterministic grid pathfinding, reach checks and action cooldowns decide outcomes; rendering never becomes a source of truth. Clients use the same authored positions for picking/presentation.

## Hosting and scale

Server is a continuous process with a fixed 20Hz simulation, bounded input work, proximity-filtered snapshots and slow-client/backpressure limits. It never exits when a player leaves. Default UDP port27050; gateway target alias `willowmere`; loopback-first development. Persist server profiles/world state with atomic replacement under an explicitly selected data directory; client saves only its opaque reconnect credential. Do not embed a privileged server secret in Web exports. Initial identity is anonymous reconnect credentials, not a claim of production account authentication.

Build local hosting and a deployable server/gateway recipe before public deployment. No paid provider, public endpoint, cloud resource or credentials have been selected. Supply explicit deployment prerequisites and request the missing destination only when ready to deploy. Measure concurrent connections and simulation cost; configuration limits are not player-capacity promises. Prototype is one world process; sharding/zoning and production authentication/operations are future work, not preemptive infrastructure.

## Acceptance

Tests prove invalid movement/items/damage cannot be injected, paths avoid houses, gathering/combat require range and cooldowns, quest reward is single-use, disconnect cleans live actors but preserves progress, server survives zero clients/restarts, malformed clients and bounded queues cannot starve simulation. Real native and browser clients must join the same server and observe each other and shared resource changes. Verify real click movement, gathering, inventory, NPC and combat on both clients; save/reconnect and server restart. Build server on Windows and Linux; check no renderer/window initialization is required. Hardware browser publish/readback and Vulkan smokes retain reports under `logs/willowmere/`.

No git mutations or remote operations are authorized by this prototype request; work in the existing workspace and leave reviewable changes. CI remains manual-only. Existing Vulkan/engine lifecycle invariants remain binding.
