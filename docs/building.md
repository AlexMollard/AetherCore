# Building and releases

[Back to the project overview](../README.md) · [First game tutorial](getting-started.md)

Build commands assume the repository root unless stated otherwise.

## Quick start

### Windows

Requirements:

- Visual Studio 2022 or 2026 with the Desktop development with C++ workload
- CMake 4.0+ (4.2+ for Visual Studio 2026)
- Vulkan SDK, and a GPU and driver that support Vulkan 1.4
- .NET 10 SDK for managed gameplay scripting

Configure and build the default MSVC development preset:

```powershell
cmake --preset default
cmake --build --preset default
```

The `default` preset needs Visual Studio 2022. With Visual Studio 2026, use `vs2026-msvc` in both commands and
`build/vs2026-msvc` in place of `build/default` below.

This builds both the project hub and the editor. Start with the Launcher:

```powershell
cd build/default
./src/app/RelWithDebInfo/Launcher.exe
```

Return to the repository root before running the build commands below.

For ClangCL:

```powershell
cmake --preset vs2022-clang
cmake --build --preset vs2022-clang
```

Open `managed/AetherCore.slnx` in **Visual Studio 2026** or Rider to edit the engine managed code (the `AetherCore` SDK and `AetherCore.Interop` boot assembly). A project's gameplay scripts live in `projects/<name>/scripts/` and are edited there. The `net10.0` projects do not load in VS 2022, but VS 2022 can still build the native C++ targets through CMake.

### Linux

The Linux preset uses Clang, Ninja, and `RelWithDebInfo`:

```bash
cmake --preset linux-clang
cmake --build --preset linux-clang
```

Requires the Vulkan loader and driver, Clang, Ninja, and GLFW's platform development packages. The .NET 10 SDK is optional-managed scripting is skipped when it is absent.

### Useful presets

| Preset | Purpose |
|---|---|
| `default` | VS 2022 MSVC development build (`RelWithDebInfo`) |
| `vs2022-clang` | VS 2022 generator with ClangCL |
| `clangd` | Ninja + clang-cl compilation database and clang-tidy target |
| `linux-clang` | Linux Ninja + Clang development build |
| `vs2022-msvc-release` | Ship configuration |
| `vs2022-msvc-retail` | Retail configuration with LTCG and stripped diagnostics |

## Releases

A Release package includes the editor, runtime, native dependencies, managed
SDK/compiler and a bundled .NET runtime. Native C# gameplay compilation uses bundled
Roslyn without a system .NET SDK. Rust, custom Slang authoring and Web export retain
their [per-action prerequisites](production-qualification.md). Clean-machine execution
must be qualified separately before promising that an artifact is self-contained.

No workflow in this repository runs automatically - not on push, not on a pull request,
and not on a tag. Hosted Windows minutes are billed, the build is long, and the same
build already happens locally. Verification is
[`scripts/Run-DebugGauntlet.ps1`](../scripts/Run-DebugGauntlet.ps1); GitHub Actions is a
manual, deliberate button.

### Publishing a release

1. Set the new version in `project(AetherCore VERSION ...)` in the root `CMakeLists.txt`.
   Nothing else holds a version. Push it.
2. Run [`release.yml`](../.github/workflows/release.yml) from the Actions tab. It builds and
   tests `Release`, packages it, and uploads a **draft** GitHub release.
3. Download `AetherCoreEngine-win-Setup.exe` from the draft, install it and open a project.
4. Write the release notes and publish the draft as the latest release, not as a
   pre-release. Installed copies then offer the update, and the website's Download button
   serves it.

Never rename or remove the files `vpk` uploaded: installed copies read `releases.win.json`
from the latest release and download the packages it names. To withdraw a bad release,
publish a fixed one with a higher version.

### Packaging locally

To test a package without GitHub, from a Visual Studio developer prompt:

```powershell
cmake --preset ci-windows-release
```

```powershell
cmake --build --preset ci-windows-release --target Editor GameRuntime Launcher
```

```powershell
python scripts/package_release.py
```

The result is in `dist/`. Do not publish a local package: its provenance manifest records
this computer's paths and tools.

What ships is declared in one place - the `_aether_payload` list in
[`src/app/CMakeLists.txt`](../src/app/CMakeLists.txt) - which drives both the build-tree
staging and the install rules, so the two cannot disagree.

The verifier is the guard against the failure mode that matters here: a package missing a
file that every developer's machine happens to have anyway, from a source tree or a
system-wide install, and which is therefore invisible until a stranger tries to use it.

### Installing and updating

The installer and the updates are made with [Velopack](https://docs.velopack.io). It
installs for the current user, without elevation, to `%LOCALAPPDATA%\AetherCoreEngine`.
An update replaces that folder's `current` directory and an uninstall empties the whole
folder, so nothing of the user's may be written there. Settings stay in
`%LOCALAPPDATA%\AetherCore`, which is why the package must never be renamed to
`AetherCore`: Velopack would install over them and delete them.

Only the installed Launcher looks for updates. It downloads one when asked, and refuses
while an Editor or game is running from the install, because the updater closes those
without saving. One version is installed at a time. To keep an older one for a project,
use that release's `AetherCoreEngine-win-Portable.zip` beside it.

**The .NET split.** A complete release package bundles the runtime and Roslyn compiler.
The editor compiles desktop C# gameplay in process for Play without an installed .NET
SDK. Source builds still need the .NET 10 SDK to build the engine's managed assemblies.
External IDE/MSBuild workflows also need that SDK; Visual Studio 2026 or a compatible
IDE is needed for the checked-in `net10.0` solution. C# browser exports have separate
SDK/workload requirements in [C# Web](csharp-web.md). Native Rust gameplay requires
the Rust toolchain, and browser Rust requires its WebAssembly target and the export
tools in [Web exports](web-export.md). These are separate actions: launching a complete
desktop package does not prove that an external toolchain or browser export is installed.

See [support and release policy](support-policy.md)
for target platforms, qualification gates and version/migration rules. A package should
only be described as SDK-free after its isolated delivered-product test passes.

**Model cache upgrades.** Model bake receipts now fingerprint source/dependency
contents and every derived output. A missing legacy receipt causes a rebuild.
Generated material names shared by different models must have identical contents;
conflicts stop the bake before replacing another model's material. For ambiguous
legacy ownership or intentional edits, use a uniquely named material or an authored
material override. Keep the previous project copy when resolving a conflict. Failed
writes retain ownership evidence so a corrected I/O failure can be retried.

**Packaged shader authoring.** Strict delivered-product mode requires a bundled
`slangc` and shader headers under `data/sdk/shaders` for custom Slang sources. A
package without these prerequisites reports the missing tools; it cannot silently
use the build machine's Vulkan SDK. Built-in compiled shaders do not need this tool.

## Build targets

| Target | Output |
|---|---|
| `Engine` | Native static engine library |
| `Editor` | AetherCore editor executable |
| `Launcher` | Standalone project hub that starts a separate Editor for each selected project |
| `GameRuntime` | Standalone runtime executable (`AetherGame`) |
| `AssetPacker` | Asset import, conversion, and PAK command-line tool |
| `ManagedAssemblies` | Builds and deploys `AetherCore`, `AetherCore.Interop`, and project gameplay assemblies |

## Build tiers and diagnostics

| Tier | Configuration | Profiling and checks |
|---|---|---|
| Debug | `Debug` | Tracy enabled, full assertions |
| Dev | `RelWithDebInfo` | Optimized with Tracy enabled |
| Ship | `Release` | Profiling disabled, minimal checks |
| Retail | `Release` + `AETHERCORE_RETAIL=ON` | Diagnostics stripped, LTCG where configured |

Common options:

| Option | Default | Effect |
|---|---:|---|
| `AETHERCORE_ENABLE_ASAN` | `OFF` | AddressSanitizer on first-party targets |
| `AETHERCORE_ENABLE_TRACY_GPU` | `ON` | Vulkan GPU timeline instrumentation |
| `AETHERCORE_ENABLE_TRACY_PLOTS` | `ON` | Tracy plot and counter streams |
| `AETHERCORE_ENABLE_TRACY_MEMORY` | `ON` | CPU allocation and named GPU-memory reporting |
| `AETHERCORE_ENABLE_SLANG` | `ON` | Slang shader compilation when `slangc` is available |
| `AETHERCORE_RETAIL` | `OFF` | Retail stripping and optimization policy |

## Development notes

- Third-party dependencies are fetched with CPM and should not be edited under build directories.
- `clangd` users should regenerate `build/ninja-clang/compile_commands.json` with `cmake --preset clangd` after changing C++ source lists or CMake files.
- Verify locally before pushing - no workflow will do it for you: `./scripts/Run-DebugGauntlet.ps1` (GPU abstraction guard, build, unit suite, and a validated playtest of the AnimeNPR street scene in the editor and the standalone game). The playtest needs Python 3 with Pillow; accept an intended new look with `tools/playtest/playtest.py editor ... --update-references`. `ctest --test-dir build/default -C RelWithDebInfo -N` lists the suites registered for your configuration; these include `EngineTests` and, when their prerequisites are available, managed and gameplay API checks.
- Generated shader binaries and local tool state are intentionally excluded from source control.
