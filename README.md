<p align="center">
  <img src="resources/branding/aethercore-app-icon.png" alt="AetherCore logo" width="112">
</p>

<h1 align="center">AetherCore</h1>

<p align="center">
  A C++ game engine with its own editor, for 2D and 3D games on Windows and the web.<br>
  Games are written in C# or Rust.
</p>

<p align="center">
  <a href="https://alexmollard.github.io/AetherCore/">Website</a> ·
  <a href="https://alexmollard.github.io/AetherCore/demos/sunset-sanctuary/">Browser demo</a> ·
  <a href="#quick-start">Quick start</a> ·
  <a href="#documentation">Documentation</a>
</p>

![Sunset Sanctuary open in the AetherCore editor beside its sky, fog and colour grade settings](website/assets/editor-look.webp)

## Features

- **Rendering:** Vulkan on desktop and WebGPU in the browser, with PBR and cel shading, shadows, sky, fog and grass
- **2D:** tilemaps, sprite animation, lights, Box2D physics and a pixel art editor
- **3D:** Jolt physics, ragdolls, character controllers, animation blending and leg IK
- **Characters:** VRM 0.x and 1.0 import, with expressions and spring bones
- **Multiplayer:** hosting, joining and replication from C#, including browser players through a gateway
- **Automation:** an MCP server that lets scripts and AI agents drive the live editor

![Two cel-shaded characters on a realistically lit street, from the Anime Street project](website/assets/anime-closeup.webp)

## Quick start

**[Download for Windows](https://github.com/AlexMollard/AetherCore/releases/latest)**: run `AetherCoreEngine-win-Setup.exe`. It needs Windows 10 or 11 and a graphics card and driver that support Vulkan 1.4. The installer is not code-signed yet, so Windows may ask you to confirm.

To build from source on Windows instead, you need:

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

## Example projects

| Project | What it is | Built with |
|---|---|---|
| [Anime Street](projects/AnimeNPR) | Cel-shaded characters in a PBR street | 3D, C# |
| [Sunset Sanctuary](projects/SunsetSanctuary) | A valley to explore, on desktop or in a browser | 3D, Rust |
| [Sandbox](projects/Sandbox) | A co-op playground for physics and networking | 3D, C# |
| [Twinsanity](projects/Twinsanity) | An unofficial rebuild of a PS2 level; needs your own disc | 3D, C# |
| [Whisper](projects/Whisper) | A small multiplayer arena shooter | 2D, C# |
| [INKBOUND](projects/INKBOUND) | A platformer where you draw the platforms | 2D, C# |
| [Hollowtide](projects/Hollowtide) | A co-op idle game that is nearly all interface | 2D, C# |
| [Ember Run](projects/EmberRun) | A thirty-second arcade game, kept short to read | 2D, Rust |

## Repository layout

| Path | Contents |
|---|---|
| `src/engine/` | Engine library |
| `src/app/` | Editor and Launcher |
| `managed/`, `rust/` | C# and Rust gameplay SDKs |
| `projects/` | Example projects |
| `tools/` | Asset packer, MCP server and other tools |
| `tests/` | Unit tests |
| `docs/`, `website/` | Guides and the project website |

## Documentation

- **Making games:** [getting started](docs/getting-started.md), [editor workflow](docs/editor-workflow.md), [script APIs](docs/getting-started.md#script-apis-and-examples), [Rust](docs/rust-gameplay.md), [multiplayer](docs/multiplayer.md)
- **Publishing:** [building and releases](docs/building.md), [web exports](docs/web-export.md), [C# in the browser](docs/csharp-web.md)
- **Working on the engine:** [architecture](docs/architecture/overview.md), [code conventions](docs/CONVENTIONS.md), [MCP setup](docs/mcp-setup.md), [website](docs/website.md)

Run the checks locally with `./scripts/Run-DebugGauntlet.ps1`. GitHub workflows only run when started by hand.

## Licence

AetherCore is free to use, and you can sell games made with it without paying royalties. You can't redistribute or resell the engine itself. See the [full terms](docs/DISTRIBUTION.md) and [support policy](docs/support-policy.md).
