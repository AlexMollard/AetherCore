# AetherCore game

`ProjectSettings.toml` names this project. Gameplay is in `scripts/`, scenes in `scenes/`, art and
sound in `assets/`. `Builds/` and `data/` are generated.

The `aethercore` MCP server (in `.mcp.json`) builds, edits, plays and tests the game. Pass it this
folder's absolute path as `project`.

## Making a change

1. **Look.** `gameplay_job_start` with operation `inspect` and a `scene` lists the scripts, scenes and entities.
2. **Write the script.** Look up names with `script_api` rather than guessing. `script_api` with no
   query lists every type; `script_api {"query": "Physics2D"}` shows its members.
3. **Build the scene in an editor of your own**: `agent_editor_launch`, then `agent_editor_call`.
   - `reload_scripts` compiles and loads the scripts, and answers with any compile errors.
   - `list_component_types {"filter": "2D"}` gives the fields and the allowed values of each choice.
   - `create_entities` takes components, scripts, and a parent for each entity, so one call can make a level.
   - `new_scene {"kind": "3d", "empty": true}` starts a scene with only a camera and light.
   - `play {"wait": true}`, `send_input`, then `screenshot {"view": "game"}` to see it and `list_scripts` to read the scripts' live fields.
   - `wait_for {"entity": "Player", "property": "Score", "op": ">=", "value": 3, "pause": true}` stops on the moment you want to see, without polling.
   - `set_script` changes an attached script's properties, in the scene or in the running game.
   - `stop`, `save_scene {"name": "main", "startup": true}` to make it the scene the game opens, then `agent_editor_close`.
4. **Prove it.** `gameplay_job_start` with operation `test` runs a scene for a set number of ticks with
   scheduled key presses and checks script fields. It needs no editor. Keep each test's request in
   `tests/` so the next change can run it again.
5. **Publish it.** `gameplay_job_start` with operation `publish` and `target` `desktop` or `web`. It starts the
   finished game once to prove it runs, and lists script errors as warnings. A square `assets/icon.png` is its icon.

## Worth knowing

- Save the scene with the editor before running a job: jobs read the files on disk.
- Scene transforms are world-space, also for children. 2D is the XY plane, Y up, with positions still `[x, y, z]`.
- A `Collider 2D` alone is a static wall, or a pickup with `is_trigger`. What should fall or be pushed also needs a
  `Rigid Body 2D` with `body_type: dynamic`. Move it with `Physics2D`, not `Self.Position`.
- In 3D, writing `Self.Position` teleports a dynamic body. A kinematic one travels there, so it pushes and carries
  what it touches: use that for moving platforms and doors.
- 2D colliders call `OnTriggerEnter2D` and `OnCollisionEnter2D`; the names without `2D` are for 3D colliders.
- A tile level: `slice_atlas`, `create_tile_assets` with `solidTiles` for the walls, then `paint_tiles` with the level
  drawn as text in `rows`. Scripts change it with `Tiles`, for breakable walls and doors.
- A 3D collider is added by its shape: `Box Collider`, `Sphere Collider`, `Capsule Collider` or `Cylinder Collider`.
- A 2D collider's `size` is multiplied by the entity's scale, so a scaled sprite keeps a size of 1.
- UI needs a `UI Canvas` entity with the `UI Rect` elements as its children. Its y runs down: anchor `[0, 0]` is the top left.
- Public script fields show in the Inspector and save with the scene. Tests can read them too.
- Use the headless test profile for logic, and `native-desktop-2d-v1` when the scene has UI or audio.
  Both run faster than real time, so a test may cover a long stretch of play.
