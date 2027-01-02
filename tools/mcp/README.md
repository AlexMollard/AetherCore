# AetherCore MCP server

A dependency-free (Python stdlib only) [Model Context Protocol](https://modelcontextprotocol.io)
server that lets an AI agent work on AetherCore:

1. **Run the test gauntlet** — build + unit + (optionally) GPU validation smokes,
   returning the structured pass/fail report. No running engine needed.
2. **Run project gameplay jobs** — inspect, create, build, test, run/relaunch and
   publish Rust/C# projects without a running editor, with persistent reports.
3. **Run an editor of its own** — launch, call and close a named background editor
   that shares nothing with the one you have open.
4. **Drive the live editor** — query engine state, author scenes, play, take
   screenshots and use the editor's own panels, by shelling out to the `aether-ctl`
   binary which speaks the editor's JSON-over-ENet control endpoint.

ENet is a C library with no maintained Python binding, so it lives entirely on
the C++ side (`src/editor/editor/ControlServer`, `tools/control-client/aether-ctl`).
This server only spawns subprocesses — it imports nothing beyond the stdlib.

```
 MCP client (opencode / Claude)
        │  JSON-RPC over stdio
        ▼
 aethercore_mcp.py ──subprocess──► pwsh Run-DebugGauntlet.ps1   (run_gauntlet)
        │
        └────────────subprocess──► aether-ctl ──ENet──► editor  (scene / rendergraph)
```

## Tools

A client sees under 50 tools, because models choose worse from longer lists: the offline
ones (gameplay jobs, gauntlets, Kenney packs, owned editors), the 33 engine methods used
most (`_LISTED_ENGINE_TOOLS`), and two that reach everything else:

- `engine_describe {filter}` searches every method and gives its description and parameters,
  with or without an editor running. No filter lists them all, one line each.
- `engine_call {method, arguments}` runs any of them in the editor the user has open;
  `agent_editor_call` does the same in an editor you launched.

The endpoint's own `describe` is where these come from, so a new C++ method is found and
callable with no change here. `manifest.json` caches it, and `engine_describe` refreshes
the cache. The table below is a **selection**; those without a tool go through `engine_call`.

For gameplay authoring, start with [Script APIs and examples](../../docs/getting-started.md#script-apis-and-examples).
The public SDK declarations and reference games answer which calls belong inside a
script. `describe`, component reflection and `list_script_types` answer editor/runtime
discovery questions; they are not a scripting API reference.

```powershell
aether-ctl describe                             # every method, with parameters and descriptions
aether-ctl describe '{"filter":"scene."}'       # only those whose name or tool contains this
```

What a caller can rely on:

- A method answers to its wire name (`scene.entities`) and its tool name (`list_entities`).
- A misspelt method gets the nearest real names back; a misspelt or mistyped parameter is
  refused with the list the method accepts, at any depth of a batch. So is a component value of
  the wrong kind, with the choices or shape the field takes, and nothing is changed.
- `create_entities` takes `components`, `scripts` and a `parent` (an id, or a name, also of an
  earlier item) for each entity. An item that fails leaves nothing of itself behind; the others stay.
- `ui_click`, `ui_drag`, `ui_hover`, `ui_input_text`, `ui_key` and `ui_scroll` answer once the
  editor has acted on them, so the next `ui_query` or `screenshot` shows the result. A
  disabled widget is refused rather than clicked to no effect.
- `ui_query` gives every widget the name a person would use (a field's label, a row's text, a
  tool button's tooltip), and `ui_click` takes it. A panel whose widget has only an `##id`
  label names it with `app::NameNextWidget` or `app::NameRow`.
- `undo` / `redo` answer once the step is taken, with `done` and the new depths.
  Every scene edit made through a tool is undoable; a batch is one step.
- `play` with `wait: true` answers once the game runs, or with the reason it did not.
- Tools that only read carry `readOnlyHint`; of the others, those that only add or are
  trivially reversed carry `destructiveHint: false`.
- Cancelling a gauntlet ends its build and test processes too.

## Protocol

The server speaks MCP [2026-07-28](https://modelcontextprotocol.io/specification/2026-07-28)
and nothing older. A client that still opens with `initialize` is told so (error -32022) and
needs updating: Claude Code 2.1.323 or later works, OpenCode 1.17 does not.

| Tool | Needs editor running? | Purpose |
|------|:---:|---------|
| `run_gauntlet` | no | Build Editor/GameRuntime/EngineTests, run the unit suite; `mode:"full"` also plays the AnimeNPR street scene in the editor and the standalone game under Vulkan validation. Returns `gauntlet-report.json`. |
| `kenney_list_packs` | no | List the Kenney CC0 asset packs available for import, from the checked-in `tools/assetpack/kenney_packs.toml` manifest. |
| `kenney_list_models` | no | List the `.glb`/`.gltf` models in one Kenney pack, by `slug`. First call for a pack downloads/caches its zip (a few seconds); later calls for the same pack/version are instant. |
| `kenney_import` | no | Import one CC0 Kenney model into a project as a spawnable prop: fetch/cache the pack, bake the model, append a `CREDITS.md` line, and register a bare-model-reference entry in `PropSpawner.cs` (the engine builds its collider as a convex hull from the baked mesh itself) - one call, idempotent. |
| `kenney_import_pack` | no | Bulk-import every model in a pack matching a filter (empty = whole pack - use deliberately) as spawnable props, one `kenney_import` per match; one bad model never poisons the batch. Idempotent. |
| `kenney_import_font` | no | Import a Kenney icon/text font (`.ttf` + optional glyph-map reference) into a project's `assets/fonts/`, baked with the engine's glyph-outline font pipeline. Not a model: no collider, never registered in `PropSpawner.cs`. |
| `launcher_info` / `list_projects` | Launcher | Inspect hub and recent-project state before handoff. |
| `gameplay_capabilities` | Launcher + Editor | Inspect desktop project language/profile, implemented operations and structured prerequisites. C# and Rust runtime/build/publish are implemented; inspect prerequisite failures before executing. Web publishing has separate target preflight. |
| `gameplay_job_start` / `gameplay_job_status` / `gameplay_job_cancel` | no | Persistent Rust/C# project inspection, creation, build, bounded run/relaunch/test, and desktop/Web publishing. Start with `operation: "inspect"`. Answers with the finished report, or the running one after `waitSeconds` (100 by default), which `gameplay_job_status` then follows. |
| `script_api` | no | The public C# gameplay API, read from the SDK source: every type with no `query`, a type's members by name, or the members that mention some words. |
| `reload_scripts` | yes | Build and load the project's C# scripts, answering with their names or the compile errors. |
| `open_project` / `create_project` | Launcher | Open an existing project or create a project, then hand the same control port to the Editor. `create_project.language` is `csharp` (default) or `rust`; Rust supports `blank_2d` / `blank_3d` authoring. |
| `engine_info` | yes | Scene name and 2D/3D kind, entity count, frame index, fps. |
| `get_console_log` | yes | Bounded, filterable live console tail with levels, categories, source locations, and monotonic sequence ids for polling. |
| `list_entities` | yes | Entities: id, name, world position. Narrow with `component`, `name` (contains, any case) and `limit`; `matched` counts all that fit. |
| `get_entity` | yes | One entity's full detail: name, position, scale, component types. |
| `select_entity` / `get_selection` | yes | Set / read the editor's entity selection (the Inspector shows the primary). `select_entity` first, then `set_window` the Inspector open, then `screenshot` to *see* an entity's components. |
| `list_windows` / `set_window` | yes | List every editor panel + visibility; open/close one by name (case-insensitive). Lets the agent stage the editor before a screenshot. |
| `inspect_component` | yes | Open the Inspector and scroll a named component's drawer into view (force-opening it), e.g. `Rigid Body`. Select an entity first, then screenshot that component. |
| `create_entity` | yes | Create an entity (`name`, `position`). Returns its id. |
| `create_entities` | yes | Create up to 10,000 entities in one request, including transforms and optional components with initial reflected values. Per-item failures are isolated and reported. |
| `rename_entity` | yes | Rename an entity by `id`. |
| `parent_entity` | yes | Set an entity's parent by `id` (`parent:0` unparents to root). |
| `set_transform` | yes | Set an entity's `position` / `rotationEuler` (deg) / `scale` by `id`. |
| `set_transforms` | yes | Batch transform updates for up to 10,000 entities with ordered per-item results. |
| `add_component` / `remove_component` | yes | Add/remove any component from `list_component_types` on an entity by `id`. |
| `add_components` / `remove_components` / `set_components` | yes | Batch component creation, removal, and reflected-field updates. `add_components` can initialize fields in the same call. |
| `delete_entity` | yes | Delete an entity by `id`. |
| `delete_entities` | yes | Batch deletion for up to 10,000 entities with partial-failure reporting. |
| `save_scene` | yes | Save the live scene to its committable `.scene.toml`. A scene that was never saved takes the `name` given; `startup: true` makes it the one the game opens. |
| `load_scene` | yes | Switch the editor to a scene by `name`. |
| `new_scene` | yes | Replace the live scene with the engine's starter scene; `empty: true` keeps only its camera and light. |
| `play` / `stop` / `toggle_play` | yes | Enter/exit Play mode (mirrors the editor Play button; `play` rebuilds + starts the scripts; `wait: true` holds the answer until the game runs). |
| `wait_for` | yes | While the game runs, answer once a script property compares true, or an entity appears or goes; `pause: true` freezes the game on that frame. |
| `set_main_camera` | yes | Make an entity's Camera the one the game looks through. |
| `query_rendergraph` | yes | Every compiled pass: type, dependencies, produced/consumed frame products, CPU time. |
| `render_stats` | yes | Render-graph frame profile: pass/barrier counts, transient cache hit/miss, transient GPU heap used vs. capacity, fps. |
| `render_benchmark` | yes | Per-pass CPU-time benchmark of the last frame, slowest-first, plus hottest pass and total graph CPU ms. Poll to sample min/avg/max. |
| `list_textures` | yes | Every registered texture / render target: name, format, aspect, extent, mips, layers, bindless slot. |
| `capture_texture` | yes | Capture *any* registered texture (name from `list_textures`) to a compressed `.png` — 8-bit color, depth (normalized grayscale), or HDR (tonemapped). Lets the agent *see* shadow maps, GBuffer, scene color, asset textures — not just the viewport. |
| `scene_stats` | yes | Per-component-type entity-count histogram over the live ECS. |
| `list_lights` | yes | Every light: id, name, type (point/spot), position, color, intensity, radius, shadow flag (spots add cone angles + aim). |
| `camera_info` | yes | Active camera: projection, world position, forward direction, vertical FOV, and orthographic height. |
| `get_settings` | yes | Read one engine setting by key, or every setting when no key is given. |
| `set_setting` | yes | Set one engine setting by key and apply it live, as the Settings panel does. |
| `list_component_types` | yes | Every component that can be added, with its category and fields. |
| `screenshot` | yes | Capture the current editor frame. The agent gets a picture back, at most 1568 px on its longer side, and the path of the full-size `.png`. `capture_texture` answers the same way; `preview: false` skips the picture. `view: "game"` captures the running game alone, at `size` if given. |
| `get_component` / `set_component` | yes | Read and write one component's reflected fields on an entity by catalog name. |
| `render_memory` | yes | GPU memory breakdown by texture and buffer; pass `limit:0` for the totals alone. |
| `add_model` | yes | Spawn a glTF model into the scene, baking it first if only the raw asset exists. |
| `select_asset` / `set_editor_camera` | yes | Focus an asset in the browser; move or read the edit-mode viewport camera. |
| `list_scene_assets` | yes | The scene and prefab **names** `load_scene` / `save_scene` / `add_prefab_instance` take, plus the scene loaded now. |
| `list_script_types` | yes | The C# script type names `add_script` accepts, from the project's built assembly. |
| `undo` / `redo` / `undo_status` | yes | Step the editor's history and read its depth and unsaved state. |
| `list_layouts` / `apply_layout` | yes | The named dock-layout presets, and switching to one. |
| Prefab tools | yes | `add_prefab_instance`, `apply_prefab_instance`, `revert_prefab_instance`, `unpack_prefab_instance`, `save_prefab` — save an entity as a new prefab, place a linked instance and manage its overrides. |
| Script tools | yes | `add_script`, `remove_script`, `list_scripts`, `set_script` — attach C# scripts, read their property values (live while the game runs) and change them. |
| Tile authoring | yes | `create_tile_assets`, `paint_tiles`, `fill_tiles`, `read_tiles`, `add_tile_layer`, `get_tile_map` — chunked tilemap editing that joins the editor's undo stack. `paint_tiles` and `read_tiles` can also use text, one character per tile. `set_tile_collision` makes tiles solid or not; it is saved at once and is not an undo step. |
| Sprite / atlas tools | yes | `slice_atlas`, `get_atlas`, `create_sprite_animation`, `list_assets` — build atlases and animations from textures. |
| Animation | yes | `get_animation`, `set_animation_graph`, `set_animation_parameter` — list a model's clips and bones, write its animation graph, and drive and read the graph while the game runs. `get_timeline`, `set_timeline` — read and write keyframes on any component field of an entity and its children, and its characters' imported animations and posed bones. `pose_limb` — bring a hand or foot to a world position, bending the arm or leg. |
| Pixel-art tools | yes | `pixel_new`, `pixel_set`, `pixel_line`, `pixel_fill_rect`, `pixel_bucket`, `pixel_clear`, `pixel_set_color`, `pixel_get`, `pixel_info`, `pixel_open`, `pixel_save` — author a PNG canvas in the editor. |
| UI automation | yes | `ui_query`, `ui_click`, `ui_drag`, `ui_hover`, `ui_input_text`, `ui_key`, `ui_scroll`, `ui_layout` — drive the editor's own interface, including panels scrolled out of view. |
| Input simulation | yes | `send_input`, `play_input_sequence`, `set_speed`, `step`, `pause`, `resume` — drive and time-control a running game headlessly. |
| Publish | yes | `publish_project`, `publish_status` — build a redistributable game and poll the run. |
| Recovery | yes | `recovery_list`, `recovery_restore` — inspect and restore autosaved recovery copies. |

Batch arguments are streamed to `aether-ctl` over stdin, avoiding the Windows
command-line length limit for large scene requests. The agent can also *see*
any GPU texture (`capture_texture`), not just the viewport, and query
render-graph, scene, light, camera and settings state across subsystems.

The editor exposes a **Control Server** panel (Window menu) to start/stop the
endpoint, pick the port, toggle auto-start, and watch live request stats.

## Prerequisites

```powershell
# 1. Build the editor and the control client
cmake --build --preset default --target Editor Launcher aether-ctl

# 2. Launch the hub. Its localhost MCP endpoint starts on 8787 by default, so
#    launcher_info, list_projects, open_project, create_project, and screenshot
#    are available immediately. The same port is handed to the spawned Editor:
cd build\default; .\src\app\RelWithDebInfo\Launcher.exe   # run from the build-tree root; open a project in the hub
```

`run_gauntlet` works without step 2.

### Launcher → Editor MCP handoff

The Launcher runs a small localhost control endpoint on its UiShell runtime. It exposes
only hub-safe methods: `launcher_info`, `list_projects`, `open_project`, `create_project`, and `screenshot`. When the user
opens or creates a project, the Launcher stops that endpoint immediately before spawning
the Editor; the Editor inherits the same `AETHER_CONTROL_PORT`. The MCP client therefore
stays on one port across the handoff. The cached MCP manifest retains the union of Launcher
and Editor tools, so fixed tool-list clients can drive both sides of the transition.
Resolution (read once at launcher startup from
`AETHER_CONTROL_PORT`):

| `AETHER_CONTROL_PORT` on the Launcher | Behaviour |
|---------------------------------------|-----------|
| unset (default)                       | **8787** - Launcher endpoint, then the spawned Editor |
| a port, e.g. `9000`                   | Launcher endpoint, then spawned Editor, on that port |
| `off` / `none` / `0`                  | disabled - no Launcher or spawned-Editor endpoint |

You can still bypass the Launcher and run the Editor directly:
`$env:AETHER_CONTROL_PORT="8787"; .\src\app\RelWithDebInfo\Editor.exe --project <path>`, from the build-tree root.

## Install into Codex / OpenCode / Claude Code (one command)

```powershell
./scripts/Install-Mcp.ps1            # all three; -Targets codex,opencode to pick
./scripts/Install-Mcp.ps1 -DryRun    # preview
./scripts/Install-Mcp.ps1 -Remove    # uninstall
```

It writes the entry in each tool's own format (Codex `~/.codex/config.toml`,
OpenCode `~/.config/opencode/opencode.jsonc`, Claude Code via `claude mcp add`),
idempotently and with a `.bak` backup. Restart each tool afterwards. The manual
steps below are the equivalent if you'd rather do it by hand.

## Registration (opencode)

Add to `opencode.jsonc` under `"mcp"`:

```jsonc
"aethercore": {
  "type": "local",
  "command": ["python", "D:\\AetherCore\\tools\\mcp\\aethercore_mcp.py"],
  "enabled": true,
  "env": { "AETHER_REPO": "D:\\AetherCore", "AETHER_CONTROL_PORT": "8787" }
}
```

## Configuration (environment)

| Var | Default | Meaning |
|-----|---------|---------|
| `AETHER_REPO` | two levels above this file | Repo root. |
| `AETHER_BUILD_DIR` | the preset folder Editor was last built in | CMake build dir; the only one searched when set. |
| `AETHER_CTL` | the newest build of it | Path to `aether-ctl(.exe)`. |
| `AETHER_CONTROL_PORT` | `8787` | Editor control port (must match the editor's `AETHER_CONTROL_PORT`). |
| `AETHER_PWSH` | `pwsh` | PowerShell used to run the gauntlet. |

### Rust installation environment on Windows

Gameplay jobs and owned-editor helper launches fill missing `RUSTUP_HOME` and `CARGO_HOME` from persisted Windows user settings, then machine settings. This handles a desktop MCP client started before those settings were saved. The user's configured Rust installation is available automatically to the launched compiler and its descendants, including jobs started through an already-running MCP connection: the detached job supervisor loads the current helper from disk.

Explicit process values (including empty values) take priority. Only these two home variables are recovered; PATH, toolchain selection, the parent environment and Windows settings are unchanged. The helper reads string/expandable-string settings and tolerates absent or inaccessible registry entries. Standard default Rust installations and Linux/macOS keep their inherited behavior. Rust/Cargo still need to be installed and discoverable through PATH or the existing `AETHERCORE_RUSTC` / `AETHERCORE_CARGO` overrides. Updating an already-running server's owned-editor helper code uses the normal MCP server reload.

## Testing the server

```powershell
python -m unittest discover -s tools/mcp
```

## Quick manual check (no MCP client)

```bash
cd tools/mcp
python -c "import json, mcp_request as m; print(json.dumps(m.request('server/discover'))); print(json.dumps(m.call('engine_describe', {'filter': 'prefab'}, 2)))" \
  | python aethercore_mcp.py
```

## Claude Code in a game's own folder

A project created from a source checkout gets a `.mcp.json` that starts this server and a
`CLAUDE.md` on building and testing the game with it (`new-project/CLAUDE.md` is the template), so
`claude` opened in that folder is ready to work. Copy both by hand into an older project. The server's
path is the checkout that made the project; set `AETHER_REPO` to use another.

## Gameplay jobs and owned editors

`gameplay_job_start/status/cancel` run persistent desktop Rust/C# project jobs without an editor. `agent_editor_launch/call/close` manage named editors with ownership receipts; launch defaults to a hidden window, disables autosave, and keeps settings, layout, game saves, logs and crash reports in `logs/agent-editor/user-data` (`userDataDir` in the receipt), apart from your own; set `AETHER_USER_DATA_DIR` to choose another folder. Calls go to the editor this server launched; pass its `receiptPath` when several are open, or after a server restart. Close it when finished. See [the gameplay pipeline guide](../../docs/architecture/gameplay-abi.md#agent-gameplay-pipeline) for request fields, PowerShell examples, limits and cleanup policy. Restart the MCP client after updating the server to discover these static tools.

Start with `operation: "inspect"` for resolved paths, language/build inputs, startup and
authored scenes; optional `scene` adds bounded entity/script records. Terminal status
includes `inspection` beside `report`, including available repair evidence on failed
inspection. This reads authored files without compiling or opening a window, and does
not certify runtime behavior or toolchain readiness. See
[project discovery](../../docs/architecture/gameplay-abi.md#read-only-project-discovery).

Desktop test jobs also accept `cases`: 1..32 uniquely named scenarios sharing one private compilation, with a fresh owned runtime and separate evidence per case. Scene/ticks/step/launchConfig inherit from the top-level request unless overridden; a supplied launchConfig replaces the whole object. Ordinary case failures do not prevent later cases; cancellation/deadline stops the suite and preserves valid partial evidence. Saves remain project-scoped. The aggregate is still AgentReport v1 with `case:<name>` checks, detailed assertion diagnostics and a suite-summary artifact. The PowerShell equivalent is `Run-GameplayPipeline.ps1 -Operation test -Cases <JSON-array-file>`. Examples, measured throughput and limits are in [agent iteration](../../docs/agent-iteration.md#build-once-test-suites).

The stdio entry point pins input/output to UTF-8, so raw Unicode project/case names remain intact when a Windows desktop client inherits a legacy console encoding. Reload an already-running server to load this entry-point change and discover the expanded cases schema.

### Browser verification

`run_browser_gauntlet` runs the same bounded `scripts/Run-BrowserGauntlet.ps1` entry point as the CLI, without an editor endpoint. It returns a versioned web-only report and marks blocked/failed/cancelled outcomes as MCP errors. The current project fixture is `projects/AgentPipelineRust`; other projects must use the target-aware Web publisher, which supports Rust and C# games. Use `skipBuild: true` only with existing automation and production artifacts. All browser checks remain local/manual; CI triggers are unchanged. See [browser automation](../../docs/architecture/browser-automation.md) for arguments, bridge boundaries, evidence and qualification limits. Restart the MCP client to discover this new static tool after updating the server.

### Autonomous creation-to-export qualification

Run `python tools/project/distribution.py --playwright-module <pinned-module-path> --slang-compiler <slangc-path>` for the Task 13 local gate. It creates a fresh Rust project through the same worker used by `gameplay_job_start`, proves a compiler failure/repair, runs native assertions, publishes and edits/re-publishes a Web game, measures its relocated package and sandboxed cross-origin iframe, then runs native/C#/Rust/browser regressions. It requires no live editor; child processes are hidden and owned. See [distribution qualification](../../docs/distribution-qualification.md) for deadlines, budgets, report fields and external-host limits. No upload is performed, and local success keeps external host qualification pending.
