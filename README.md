<p align="center">
  <img src="resources/branding/aethercore-app-icon.png" alt="AetherCore logo" width="112">
</p>

<h1 align="center">AetherCore</h1>

<p align="center">
  <strong>A game engine for desktop and web.</strong><br>
  Build 2D and 3D games in C# or Rust, with one editor from first scene to finished build.
</p>

<p align="center">
  <a href="https://alexmollard.github.io/AetherCore/demos/sunset-sanctuary/"><strong>Play a demo in your browser</strong></a> ·
  <a href="https://alexmollard.github.io/AetherCore/">Website</a> ·
  <a href="#quick-start">Quick start</a> ·
  <a href="#documentation">Documentation</a>
</p>

<a href="https://alexmollard.github.io/AetherCore/demos/sunset-sanctuary/"><img src="website/assets/sunset-trail.webp" alt="Sunset Sanctuary running in a browser: a traveller on a trail through flowers and grass at sunset" width="100%"></a>

<p align="center"><sub>Sunset Sanctuary, running in a browser. The demo is about 46 MB and needs WebGPU.</sub></p>

## Features

<table>
  <tr>
    <td width="50%" valign="top">
      <img src="website/assets/editor-look.webp" alt="Sunset Sanctuary in the editor beside its sky, fog and colour grade settings" width="100%">
      <p><b>Graphics</b><br>Vulkan on desktop and WebGPU in the browser. GPU-driven drawing, physical sky, volumetrics and up to a million blades of grass.</p>
    </td>
    <td width="50%" valign="top">
      <img src="website/assets/anime-closeup.webp" alt="Ember and Ash, two cel-shaded characters, on a realistically lit street at sunset" width="100%">
      <p><b>Anime characters</b><br>Cel-shaded characters and PBR scenes share one sun and the same shadows. Imports VRM 1.0 and 0.x.</p>
    </td>
  </tr>
  <tr>
    <td valign="top">
      <img src="website/assets/editor-2d.webp" alt="INKBOUND’s first level in the editor with its tile palette and sprite animation" width="100%">
      <p><b>2D worlds</b><br>Tilemaps, sprite sheets, 2D lights, Box2D physics and a pixel art editor.</p>
    </td>
    <td valign="top">
      <img src="website/assets/editor-animation.webp" alt="Ember’s walk playing in the editor beside its clip, speed and time" width="100%">
      <p><b>Physics and animation</b><br>Jolt bodies, joints, ragdolls and character controllers, with clip blending and leg IK.</p>
    </td>
  </tr>
  <tr>
    <td valign="top">
      <img src="website/assets/feature-networking.webp" alt="A live Whisper match seen by the player who joined" width="100%">
      <p><b>Multiplayer</b><br>Host, join and replicate from C#, with room codes and lag compensation. Browser players join through a gateway.</p>
    </td>
    <td valign="top">
      <img src="website/assets/editor-agents.webp" alt="The editor while an agent drives it over MCP" width="100%">
      <p><b>Scripts and agents drive the editor</b><br>An MCP server can build scenes, press Play and take screenshots in the live editor.</p>
    </td>
  </tr>
</table>

[See every feature, and where desktop and browser differ →](https://alexmollard.github.io/AetherCore/#features)

## Projects

<table>
  <tr>
    <td width="33%" valign="top"><a href="projects/AnimeNPR"><img src="website/assets/anime-golden.webp" alt="Ember and Ash in low golden light at a street junction" width="100%"></a><p><a href="projects/AnimeNPR"><b>Anime Street</b></a> · 3D, C#<br>Cel-shaded characters in a PBR street.</p></td>
    <td width="33%" valign="top"><a href="projects/SunsetSanctuary"><img src="website/assets/sunset-meadow.webp" alt="A meadow in Sunset Sanctuary" width="100%"></a><p><a href="projects/SunsetSanctuary"><b>Sunset Sanctuary</b></a> · 3D, Rust<br>A valley to explore, on desktop or in a browser.</p></td>
    <td width="33%" valign="top"><a href="projects/Twinsanity"><img src="website/assets/twinsanity-hub.webp" alt="The Twinsanity hub level rebuilt in AetherCore" width="100%"></a><p><a href="projects/Twinsanity"><b>Twinsanity</b></a> · 3D, C#<br>An unofficial rebuild of a PS2 level. You need your own disc.</p></td>
  </tr>
  <tr>
    <td valign="top"><a href="https://alexmollard.github.io/AetherCore/articles/online-world.html"><img src="website/assets/project-oathmere.webp" alt="A traveller in iron armour by a campfire in Oathmere’s village at dusk" width="100%"></a><p><a href="https://alexmollard.github.io/AetherCore/articles/online-world.html"><b>Oathmere</b></a> · 3D, C#<br>An online role-playing game. Its source is not in this repository.</p></td>
    <td valign="top"><a href="projects/Sandbox"><img src="website/assets/project-sandbox.webp" alt="A physics gun holding a box in Sandbox" width="100%"></a><p><a href="projects/Sandbox"><b>Sandbox</b></a> · 3D, C#<br>A co-op playground for physics and networking.</p></td>
    <td valign="top"><a href="projects/Whisper"><img src="website/assets/project-whisper.webp" alt="A moonlit Whisper arena with four players" width="100%"></a><p><a href="projects/Whisper"><b>Whisper</b></a> · 2D, C#<br>A small multiplayer arena shooter.</p></td>
  </tr>
  <tr>
    <td valign="top"><a href="projects/INKBOUND"><img src="website/assets/project-inkbound.webp" alt="A platform drawn in ink across a gap in INKBOUND" width="100%"></a><p><a href="projects/INKBOUND"><b>INKBOUND</b></a> · 2D, C#<br>A platformer where you draw the platforms.</p></td>
    <td valign="top"><a href="projects/Hollowtide"><img src="website/assets/project-hollowtide.webp" alt="Hollowtide’s flooded parish beside its ledger" width="100%"></a><p><a href="projects/Hollowtide"><b>Hollowtide</b></a> · 2D, C#<br>A co-op idle game that is nearly all interface.</p></td>
    <td valign="top"><a href="projects/EmberRun"><img src="website/assets/project-ember-run.webp" alt="Ember Run’s lava arena" width="100%"></a><p><a href="projects/EmberRun"><b>Ember Run</b></a> · 2D, Rust<br>A thirty-second arcade game, kept short to read.</p></td>
  </tr>
</table>

## Quick start

There is no installer yet, so you build from source. On Windows you need:

- **Visual Studio 2022 or 2026** with the C++ desktop workload
- **CMake 4.0** or newer (4.2 for Visual Studio 2026)
- **Vulkan SDK**, and a graphics card and driver that support Vulkan 1.4
- **.NET 10 SDK**, for C# gameplay

```powershell
git clone https://github.com/AlexMollard/AetherCore
cd AetherCore
cmake --preset default
cmake --build --preset default
cd build/default
./src/app/RelWithDebInfo/Launcher.exe
```

These commands are for Visual Studio 2022. For 2026, use the preset `vs2026-msvc` in both `cmake` commands and start the Launcher from `build/vs2026-msvc`.

Then [make your first 2D game](docs/getting-started.md). For Linux, ClangCL and release packaging, see [Building and releases](docs/building.md).

> [!NOTE]
> AetherCore is under active development, so APIs and asset formats may change. Browser builds support [some of the desktop features](docs/web-export.md).

## Documentation

| | |
|---|---|
| **Make a game** | [Getting started](docs/getting-started.md) · [Editor workflow](docs/editor-workflow.md) · [Script APIs and examples](docs/getting-started.md#script-apis-and-examples) · [Rust gameplay](docs/rust-gameplay.md) · [Multiplayer](docs/multiplayer.md) |
| **Ship it** | [Building and releases](docs/building.md) · [Web exports](docs/web-export.md) · [C# in the browser](docs/csharp-web.md) |
| **Work on the engine** | [Architecture](docs/architecture/overview.md) · [Engine MCP](docs/mcp-setup.md) · [Visual Studio debugger MCP](docs/VisualStudio-MCP.md) · [Website](docs/website.md) |

Checks run locally with `./scripts/Run-DebugGauntlet.ps1`. GitHub workflows are manual-only, so pushing does not run checks or publish a release.

## Licence

The source is public to read, but it has no licence yet, so ask before you reuse or redistribute it. See the [distribution terms](docs/DISTRIBUTION.md) and [support policy](docs/support-policy.md).
