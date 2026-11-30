# Willowmere Hosted Prototype Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task.

**Goal:** Deliver a playable village shared by Vulkan/WebGPU clients against a persistent authoritative dedicated server.

**Architecture:** Separate headless game server; reusable engine server-message connection; shared C# client and canonical authored world. Reuse native ENet/browser gateway without changing peer-owner replication.

**Tech Stack:** Existing C++23/26 CMake/ENet/nlohmann_json, C# SDK, glTF, Vulkan/WebGPU, existing ASP.NET gateway.

**Spec:** `docs/superpowers/specs/2026-11-07-willowmere-hosted-prototype-design.md`

## Global constraints

- No git mutations/remote operations; no automatic CI or hooks.
- Same C# scene/gameplay on Vulkan and WebGPU; real server authority and persistent world.
- Keep game rules in `projects/Willowmere/server`; generic connection belongs in SDK/engine.
- Fixed20Hz simulation, bounded queues/commands, server-owned identities/inventory/damage.
- No cloud spend/public deployment until destination is known; local real networking first.

## Review focus

- Forged/malformed/stale commands must never grant items, damage or teleportation.
- Disconnect/reconnect/restart must preserve private progress without duplicate rewards/actors.
- Slow clients/floods must remain bounded and cannot block simulation or other clients.
- Browser and native must exercise identical gameplay against one world, with explicit failed-connection UX.
- Teardown and stale handles must release owned transports without touching a destroyed scene.

## Task 1: Reusable server connection

- [x] Write failing transport/handle/queue tests; verify RED.
- [x] Add `ServerConnection` native service and C# SDK using the existing NetworkSubsystem; browser gateway configuration fallback and correct explicit build closure.
- [x] Verify GREENS, SDK ABI/build checks and same-instance lifecycle isolation. No game rules in SDK.

## Task 2: Authoritative world server

- [x] Write failing deterministic world tests for path/range/cooldowns/seq/quest/persistence/disconnect and malformed input.
- [x] Add separate server library/executable/tests under `projects/Willowmere/server`, with explicit CMake integration and canonical world data.
- [x] Implement20Hz host, persisted profiles/world, proximity views, bounded message work and clean shutdown.
- [x] Verify core tests, real ENet/gateway clients, restart/reconnect and bounded multi-client load. Record actual limits.

## Task 3: Shared village client

- [x] Inspect existing C# reference through gameplay pipeline and read SDK declarations.
- [x] Create original low-poly village/art/scenes and shared C# input/picking/presentation/UI client using the frozen protocol contract.
- [x] Verify client build and actual Vulkan movement/gather/inventory/NPC/combat; no offline authority simulation.

## Task 4: Integration and qualification

- [x] Review/integrate independently owned transport/server/client changes.
- [x] Publish same project for WebGPU and native; run a hardware browser and Vulkan client together against dedicated server.
- [x] Exercise join/leave/zero-clients/reconnect/restart and gameplay; qualify manageable synthetic concurrency rather than claiming MMO scale.
- [x] Verify Linux headless server, relevant unit suites, native gauntlet, browser export and cleanup. Write run/deployment instructions and retained evidence.
- [x] Final code review, fixes and scoped re-verification; leave working tree reviewable/uncommitted.

## Execution notes

2026-11-07: User opted out of questions/design approval and authorized sensible defaults/direct implementation. Existing master workspace is clean at d3b23c83; use it without git mutation/worktree creation. Root coordinates project contracts and qualification; independent workers own transport, server and client files. All build execution coordinated by root to avoid shared build-tree races. Gameplay pipeline inspection requires `AETHER_BUILD_DIR=build/vs2026-msvc`; default auto-discovery omits that generator.
\n2026-11-08: Implementation, independent review and qualification complete. See docs/qualification/willowmere-2026-11-08.md and logs/willowmere/qualification-summary.json. Final gauntlet passed 1,726 native cases / all six suites / clean GPU smokes; same game passed actual Vulkan and WebGPU gameplay, mixed-client/reconnect/persistence and local 64-client one-minute Release qualification. Local optimized server/gateway/Web host intentionally retained; all qualification game clients closed. No git mutations or remote operations.\n