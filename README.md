<p align="center">
  <img src="resources/branding/aethercore-app-icon.png" alt="AetherCore logo" width="136">
</p>

<h1 align="center">AetherCore</h1>

<p align="center">
  <strong>A game engine for desktop and web.</strong><br>
  Make 2D and 3D games in one editor, script them in C# or Rust, and publish them to Windows or a web page.
</p>

<p align="center">
  <img alt="Vulkan 1.4" src="https://img.shields.io/badge/graphics-Vulkan%201.4-FF9429?style=flat-square&amp;labelColor=0F0D0B">
  <img alt=".NET 10" src="https://img.shields.io/badge/gameplay-.NET%2010-FF9429?style=flat-square&amp;labelColor=0F0D0B">
  <img alt="Rust gameplay" src="https://img.shields.io/badge/gameplay-Rust-FF9429?style=flat-square&amp;labelColor=0F0D0B">
</p>

<p align="center">
  <a href="https://alexmollard.github.io/AetherCore/demos/sunset-sanctuary/"><strong>Play a demo in your browser</strong></a> ·
  <a href="https://alexmollard.github.io/AetherCore/">Website</a> ·
  <a href="#quick-start">Quick start</a> ·
  <a href="#documentation">Documentation</a>
</p>

![Five projects made with AetherCore: Sunset Sanctuary in a browser, INKBOUND, Hollowtide, Sandbox and Oathmere](docs/images/showcase.webp?v=48ab371b)

Sunset Sanctuary running in a browser, above INKBOUND, Hollowtide, Sandbox and Oathmere. The browser demo is about 46 MB and needs WebGPU.

## What is AetherCore?

AetherCore is a C++ engine with its own editor. It draws with Vulkan on desktop and WebGPU in the browser.

- **Editor:** scenes, prefabs, tilemaps, pixel art, materials and particles, with 13 window layouts.
- **Gameplay:** C# and Rust SDKs, Jolt physics in 3D and Box2D in 2D, animation, UI, audio and C# multiplayer.
- **Rendering:** GPU-driven drawing through a render graph, with lights, shadows, sky, fog, grass and post-processing.
- **Publishing:** a Windows game folder, or a web page that any static HTTPS host can serve.
- **Tools:** profiling, GPU texture capture, and an MCP server that lets an AI agent or a script drive the live editor.

### Projects

| Project | What it is | Built with |
|---|---|---|
| [Anime Street](projects/AnimeNPR) | Toon-shaded characters in a realistically lit street | 3D, C# |
| [Sunset Sanctuary](projects/SunsetSanctuary) | A valley to explore, on desktop and in the browser | 3D, Rust |
| [Twinsanity](projects/Twinsanity) | An unofficial fan recreation of a PS2 level; needs your own disc | 3D, C# |
| [Sandbox](projects/Sandbox) | A co-op playground for physics and networking | 3D, C# |
| [Whisper](projects/Whisper) | A small multiplayer arena shooter | 2D, C# |
| [INKBOUND](projects/INKBOUND) | A platformer where you draw the platforms | 2D, C# |
| [Hollowtide](projects/Hollowtide) | A co-op idle game that is nearly all interface | 2D, C# |
| [Ember Run](projects/EmberRun) | A thirty-second arcade game, kept short to read | 2D, Rust |

Oathmere, the online role-playing game in the picture, is a separate project and its source is not here.

### Anime rendering

![Ember and Ash, two toon-shaded characters, on a Japanese street corner at sunset: on the crossing, in close-up, walking into the sun and in golden light](docs/images/anime-street.webp?v=fbfb5f16)

Toon shading is a material setting, so cel-shaded characters and a PBR street share one scene, one sun and the same shadows. VRM 1.0 and 0.x models bring their own look, expressions and spring bones. These are unretouched captures of the playable scene in [`projects/AnimeNPR`](projects/AnimeNPR). [Anime character guide →](docs/getting-started.md#anime-characters)

> [!NOTE]
> Under active development. APIs and asset formats may change. Browser builds support a subset of the desktop features; see [Web exports](docs/web-export.md) and [C# browser limitations](docs/csharp-web.md).

**Licence:** the source is public to read, but it has no licence yet, so ask before you reuse or redistribute it. See [distribution terms](docs/DISTRIBUTION.md) and [support policy](docs/support-policy.md).

## Quick start

There is no installer yet, so you build from source. On Windows you need:

- Visual Studio 2022 or 2026 with the C++ desktop workload
- CMake 4.0 or newer (4.2 or newer for Visual Studio 2026)
- the Vulkan SDK, and a graphics card and driver that support Vulkan 1.4
- the .NET 10 SDK, for C# gameplay

With Visual Studio 2022:

```powershell
git clone https://github.com/AlexMollard/AetherCore
cd AetherCore
cmake --preset default
cmake --build --preset default
cd build/default
./src/app/RelWithDebInfo/Launcher.exe
```

With Visual Studio 2026, use the preset `vs2026-msvc` in both `cmake` commands and start the Launcher from `build/vs2026-msvc`.

Create or open a project in the Launcher, then follow the [first game tutorial](docs/getting-started.md).
For Linux, ClangCL, build options and release packaging, see [Building and releases](docs/building.md).

## Documentation

| Guide | Covers |
|---|---|
| [Getting started](docs/getting-started.md) | Make a small 2D game, add physics and scripts, and publish it |
| [Editor and gameplay workflow](docs/editor-workflow.md) | Projects, sprite authoring, C# assembly reload and Rust iteration |
| [Script APIs and examples](docs/getting-started.md#script-apis-and-examples) | Public SDK declarations and working C#/Rust examples |
| [Rust gameplay](docs/rust-gameplay.md) | Rust project creation, safe APIs and publishing |
| [Web exports](docs/web-export.md) | Browser targets, content restrictions and export verification |
| [Building and releases](docs/building.md) | Toolchains, presets, diagnostics, local checks and packaging |
| [Engine architecture and assets](docs/architecture/overview.md) | Subsystem map, frame handoff, asset mounts and processing |
| [Engine MCP](docs/mcp-setup.md) | Editor automation and offline gameplay jobs |
| [Visual Studio debugger MCP](docs/VisualStudio-MCP.md) | Managed debugging setup |
| [Website development](docs/website.md) | Local preview, manual Pages deployment and hosting limits |

Verification runs locally with `./scripts/Run-DebugGauntlet.ps1`. GitHub workflows are manual-only; pushing does not run checks or publish a release.
