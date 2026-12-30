# Twinsanity

An unofficial fan recreation of the first hub of Crash Twinsanity (PS2, 2004) in AetherCore.
It is not affiliated with or endorsed by the game's publisher.

**No game files are in this repository.** You need your own PAL disc image. `tools/tw-extract`
reads it and writes the models, textures and audio to `assets/`, which git ignores.
The sharper textures in the screenshots come from CRASHARKI's fan-made `ctwin-tp` HD pack, which
is optional and not included. What is
tracked here is the C# gameplay, the scenes and prefabs that place things, and one UI shader.

## What it uses in the engine

- One seamless level assembled from nine area scenes with scene includes.
- Prefabs for every crate, creature, pickup and prop, with per-instance overrides.
- The original baked vertex lighting, plus the engine's shadows, ambient occlusion and water.
- C# gameplay: Crash, the follow camera, crates, creatures, the cannon, the sled and cutscenes.
- Skinned characters, positional sound, particles and video playback.

## Set it up

1. Build the engine ([docs/building.md](../../docs/building.md)).
2. Extract your disc with the commands in
   [docs/twinsanity-editor.md](../../docs/twinsanity-editor.md#extracting-assets-toolstw-extract).
3. Open this folder in the editor and press Play. It opens on `scenes/Beach`, the whole hub.

If you skip step 2 the scenes still open, but their models are missing.

## Controls

| Action | Keys |
|---|---|
| Move | WASD or arrow keys |
| Jump | Space |
| Spin | E or left mouse button |
| Crouch | C, Ctrl or right mouse button |
| Look | Mouse |
| Skip a cutscene | Hold the key shown on screen |

## Scenes

| Scene | Contents |
|---|---|
| `Beach` | The playable hub. It includes every area below |
| `HubBeach`, `HubA`–`HubD`, `Pier`, `HighPath`, `BossArea`, `AlwaysOn` | One area each. Edit an area here, not in `Beach` |
| `Playground` | Test level for single mechanics |
| `Workbench` | Empty scene for inspecting extracted models |
