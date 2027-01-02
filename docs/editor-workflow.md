# Editor and gameplay workflow

[Back to the project overview](../README.md) · [First game tutorial](getting-started.md)

## Editor workflow

1. Start `Launcher` and create or open a project; it spawns a dedicated `Editor` process and closes itself.
2. Build a scene with the hierarchy, inspector, viewport, asset browser, and component tools.
3. Author gameplay with the project's selected C# or Rust SDK under its `scripts/` directory.
4. Enter Play to run it. For C# assembly replacement, **Stop first**, then use **F5 / Reload Scripts** in a development build. Requests during Play are rejected; arbitrary live script state is not migrated. Rust uses rebuild/relaunch.
5. Use **Debug C#** in the Project panel to open scripts in Visual Studio with the debugger attached, or pack and publish a standalone build.
6. **File > Save & Return to Project Launcher…** saves and hands control back to the hub when switching projects.

Each project is rooted by `ProjectSettings.toml` and owns its assets, scenes, prefabs, scripts, build intermediates, and publish settings. Engine resources mount through `engine://`, project content through `project://`.

### Window layouts

**Window > Layouts** arranges the panels for a task, and the same names work in the command palette and `apply_layout`. **Reset Layout** returns to Default. Save your own arrangement with **Save Current As...**.

| Layout | Panels around the viewport |
| --- | --- |
| Default | Scene, files, inspector, console |
| 3D / Scene | Inspector and post-processing, with files and the model library in a tray underneath |
| 2D / Sprites | Tile palette, sprite animation, sprite slicer |
| Pixel Art / Animation | A large pixel canvas over the animation timeline |
| UI / HUD | A large UI canvas |
| Materials / Shading | The material graph in the centre, textures beside it |
| Animation / Characters | Timelines and a character's animation graph underneath, inspector beside it |
| Effects / Particles | Particle editor, inspector and post-processing |
| Rendering / Look-dev | Post-processing, render graph, textures |
| Assets / Import | Wide file explorer and model library, inspector, texture preview |
| Scripting / Debug | Tall console, control server, dev tools |
| Performance / Profiling | Frame timings, render graph, settings, dev tools |
| Build / Publish | Build, project, settings, console |
| Minimal | Scene and inspector only |

The built-in list is one table in [`WorkflowLayouts.hpp`](../src/editor/debug/WorkflowLayouts.hpp). A new panel must be added to at least one layout there; a unit test checks this.

## Character animation

1. In Files, choose **New > Animation graph**, and give it to the character with an **Animation Graph** component.
2. In the **Animation Graph** window, right-click the canvas to add a state for each clip, and drag from the dot at a state's right to another state to connect them. An arrow starts when its conditions hold. Arrows from **Any state** can start from everywhere.
3. Set the parameters from a script: `Animation.SetParameter(Self, "speed", 1.5f)` and `Animation.SetTrigger(Self, "jump")` in C#, `set_animation_parameter` and `trigger_animation` in Rust.

While the game runs, the window shows the current state and the live parameter values. Saving updates every running character that uses the graph.

The graph picks the character's base clip, so a script should not also set it. Animation layers still play on top.

## Timelines

A timeline moves, lights or changes an entity and its children with keyframes: a door, a lamp, a camera move. Almost any number, colour, switch or choice in the Inspector can have keys.

1. Select the entity, open the **Timeline** window and choose **Animate**. This makes a `.timeline.toml` file and gives the entity a **Timeline** component.
2. Press **Record**, drag the playhead along the ruler, and change something in the viewport or the Inspector. Each change becomes a key at the playhead. The scene keeps its own values, also when it is saved while recording. A field can also be added by hand with **Animate** above the names.
3. Pick a key to set its exact value and how it moves on to the next one. Drag keys to move them, and add events for scripts to react to.

Imported animations go on the same timeline, for a cutscene or a chest that opens. **Animate** lists those of the selected character first:

- Drag a clip to move it and its ends to trim it; longer than the animation, it repeats. Clips that overlap blend, and next to a gap they fade from and to whatever the character does otherwise, its animation graph included. Hold Alt to drag without snapping.
- Right-click a clip to split it. A clip that reaches the end of the timeline without a fade out holds its last pose there.
- **Events of the animation** go off whenever the character plays it, on a timeline or not, which suits footsteps. They are saved in its **Animation Events** component. Events in the top row belong to the timeline alone.

To pose a character, select it while recording. Its bones appear in the viewport:

- Click a bone and turn it with the rings; that becomes a key at the playhead. Click anywhere else to let go of it. The toolbar's snapping and local or world axes apply as usual.
- With the **Move** tool, a hand or foot gets arrows instead: drag it and the whole arm or leg follows. An elbow or knee swings round while the hand or foot stays where it is. They move freely whatever the snapping is set to; hold Ctrl to snap. This needs a hand or foot that hangs from its arm or leg in the model and is named like one; others only turn.
- Between two keys the bones turn from pose to pose, so a foot that has to stay on the spot wants a few more keys.
- The keys turn the bone on top of whatever the character is doing, so they can lift an arm in the middle of a walk or pose a character that stands still. 0, 0, 0 leaves the animation as it is. From one key to the next a bone turns the short way, so more than half a turn needs a key in between.
- **Animate** lists the bones too, for a key with exact degrees.

Tracks find children by name, so one file works for every copy of a door, and siblings that are animated need names of their own.

With **Play on start** off, a script starts it: `Self.Timeline.Play()` in C#, `ctx.play_timeline(entity)` in Rust. A speed of -1 plays it backwards, to close the door again. Events arrive with the clip events: `Animation.TryPopEvent` in C#, `pop_animation_event` in Rust. Stopping it halfway leaves characters in the pose they were in; to skip to the end instead, set its time to its length.

While the game runs, the window follows the entity, and the ruler moves it. Saving updates everything that uses the file.

## 2D workflow

Choose **Blank 2D** in the Launcher for an orthographic camera, 2D viewport grid and XY tools, and sprite rendering. It is the same project structure and editor shell as 3D, so scenes still share assets, C# gameplay, UI, packaging, and the render graph.

1. Import a texture or sprite sheet, then open the **Sprite Slicer** to create and refine non-destructive regions with grid, trim, and pivot tools.
2. Drag sprites into the 2D viewport or create **Sprite** and **Animated Sprite** entities from the hierarchy.
3. Create animation clips in the **Sprite Animation** timeline, edit frame durations and events, then preview playback in Edit or Play mode.
4. Save, script, and publish normally. Sprite regions keep stable identities across compatible re-slices, and published projects package their sprites, atlases, animations, and scenes.

Physics2D (Box2D) and chunked tilemaps have both shipped, alongside sprite authoring, animation, parallax, particles and 2D lighting.

## C# scripting

Managed gameplay is split across three assemblies with a deliberate boundary:

| Assembly | Role |
|---|---|
| `AetherCore` | Public gameplay SDK: entities, world, input, camera, physics, logging, and components |
| `AetherCore.Interop` | ABI and CoreCLR boot layer used by the native host; hidden from normal game code |
| `AetherGame` | Project gameplay scripts loaded into a collectible context for hot reload |

Scripts derive from `EntityScript`. Public fields appear in the editor inspector and serialize with the entity:

```csharp
using System.Numerics;
using AetherCore;

namespace AetherGame;

public sealed class Spinner : EntityScript
{
    public float DegreesPerSecond = 90.0f;

    public override void OnUpdate(float deltaTime)
    {
        Vector3 euler = Self.EulerDegrees;
        euler.Y = (euler.Y + DegreesPerSecond * deltaTime) % 360.0f;
        Self.EulerDegrees = euler;
    }
}
```

The CMake build runs `dotnet build` when the .NET SDK is present and deploys the managed assemblies next to the native executable. NuGet dependencies declared by the game project resolve into the script load context.

For exact declarations, SDK boundaries and working C#/Rust examples, start with
[Script APIs and examples](getting-started.md#script-apis-and-examples).
[Rust gameplay](rust-gameplay.md) covers the safe Rust SDK, project creation,
rebuild/relaunch and publishing; Rust does not use C#'s F5 hot-reload path.

## Rust gameplay

Select Rust when creating a project. The safe SDK supplies `Script`, `Context`, registration macros and access to the shared gameplay host; desktop builds load the native module, while browser publishing links the selected game into the WebAssembly player. C# remains the default for projects without language metadata.

Rust currently uses **rebuild/relaunch**, not the C# assembly-replacement path. Start with [Rust gameplay](rust-gameplay.md) and [paired SDK examples](getting-started.md#script-apis-and-examples).

## Editor automation

For live editor control, screenshots and offline gameplay jobs, use the [MCP setup guide](mcp-setup.md) and [engine MCP reference](../tools/mcp/README.md).
