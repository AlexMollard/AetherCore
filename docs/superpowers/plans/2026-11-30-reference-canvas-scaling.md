# Reference Canvas Scaling Implementation Plan

> **For agentic workers:** Use superpowers:executing-plans to implement this plan task by task. Steps use checkboxes for tracking. Coordinate exclusive source ownership and CPU/GPU qualification with the root agent; no concurrent rendering clients.

**Goal:** Make Oathmere readable at 2560x1440 using reusable engine canvas scaling, while preserving its existing 1280x720 presentation, compact layouts, physical input ABI, and Vulkan/WebGPU parity.

**Architecture:** Complete the existing `UICanvas::ScaleMode` implementation. Layout and public hit rectangles remain in physical output pixels; authored offsets and drawing metrics scale uniformly. Explicit canvas coordinate conversion APIs let Oathmere calculate layouts in logical units while world projection and input remain physical.

**Tech Stack:** C++23/MSVC or C++26/Clang, shared ECS UI layout/draw construction, Vulkan and WebGPU, C# public gameplay SDK, doctest and xUnit, Oathmere C# client checks.

**Spec:** This plan's acceptance contract below records the coordinator's approved scope and the source audit on 2026-11-30. Alex already authorized sensible defaults and direct implementation; no additional design approval gate.

## Acceptance contract and constraints

- Implement only the existing `ConstantPixel` / `ScaleWithReference` modes. Keep the engine default `ConstantPixel` and existing default reference `1920x1080`.
- Reference scale is `min(outputWidth/referenceWidth, outputHeight/referenceHeight)`, uniform and unstretched. Canvas logical size is physical output size divided by that scale; there is no letterbox origin offset.
- Oathmere uses reference `1280x720`, selecting constant pixels when the reference ratio is at most one, and reference mode above one. Its effective scale is therefore `max(1, min(W/1280, H/720))` without a new engine policy/configuration field.
- `Input.MousePosition`, relative camera input, camera projection, `UIRect::resolvedRect`, `Ui.GetRect`, and `Ui.Contains` retain physical pixel semantics. Authored `Ui.SetRect`, offsets, font sizes and widget metrics use canvas units; `GetFontSize` returns authored size.
- At 640x360 compact layout and 1280x720, existing coordinates/sizes stay unchanged. At 2560x1440, authored 13-unit text becomes 26 output pixels and the 1280x720 layout occupies the corresponding doubled rectangles. Ultrawide retains extra logical width.
- Existing constant-pixel projects must be unchanged. No global input scaling, scene/game balance changes, rendering scheduling changes, extra dependencies or automatic CI triggers.
- Keep render-thread/ECS separation: scaling is resolved and extracted before rendering; renderers consume draw packets only.
- No source/build changes are part of writing this plan. Preserve the current frozen native/Web baseline and its evidence before implementation.

## Verified source map

Engine paths below are relative to `C:/Users/alexm/source/repos/AetherCore`; game paths are relative to `C:/Users/alexm/source/repos/Oathmere`.

| File / symbol | Current responsibility and required change |
|---|---|
| `src/engine/ui/UiComponents.hpp`: `UICanvas`, `UIRect` | Existing scale mode/reference fields; add runtime resolved scale to rectangles, default one, never serialize it. |
| `src/engine/ui/UiLayoutSystem.hpp/.cpp`: `ResolveRect`, `ResolveSubtree`, `ResolveCanvases` | Currently ignores canvas scale fields. Calculate scale once per canvas, scale authored offsets, propagate scale through descendants. |
| `src/app/scene/reflection/MoreComponents.reflect.cpp`: `UI Canvas` declaration | Already serializes `scale_mode` and `reference`; retain these names and enum values. No new reflected policy required. |
| `src/engine/ui/UiDrawBuilder.cpp`: `EmitImage`, `EmitText`, `EmitSlider`, `EmitToggle`, `EmitProgressBar`, `EmitButton`, `EmitTextBox`, `Walk` | Shared draw construction. Apply resolved scale to authored font sizes, radii, padding, handle dimensions, caret widths and other pixel constants. |
| `src/engine/ui/UiTextBoxSystem.cpp`: `Update` | Uses raw padding/font/scroll and mouse position for caret/selection. Convert local physical coordinates to authored units consistently. |
| `src/engine/ui/UiNavigationSystem.cpp`, `UiWidgetSystem.cpp` | Hit/navigation/slider operations use resolved physical rectangles. Preserve this coordinate contract; do not scale mouse twice. |
| `src/app/scripting/interop/UiExports.cpp` | Add validated canvas configuration and conversion exports beside existing canvas sort/get-rect/contains exports. |
| `managed/AetherCore/Ui.cs`, `Internal/Native.cs` | Public enum/configuration/conversion declarations and existing ABI-generation conventions. |
| `managed/AetherCore/Internal/EngineBackend.cs` | Add the conversion seam required by `WorldLabel`, following existing UI backend methods. |
| `managed/AetherCore/WorldLabel.cs`: `Track` | Convert physical projected position plus physical screen offset to authored canvas units before positioning text and outlines. |
| `src/engine/ui/UiRenderer.cpp`: `PrepareFrame` | Native resolves canvas layout before extracting UI draw commands; preserve. |
| `src/app/web/WebGameplay.cpp`: `SampleInputTick`; `WebSceneUi.cpp` | Web resolves the same canvases before widget input and uses shared `BuildDrawCommands`; verify parity, avoid a second implementation. |
| `resources/web/platform.js`: `pointer` | Already maps DOM/CSS coordinates to backing-canvas pixels. Preserve; browser DPR must not be applied twice. |
| Game `game/scripts/OathmereClient.cs`: `OnUpdate`, `LayoutHud`, `Place`, `TryGround`, `CameraRay` | Separate physical viewport from logical HUD dimensions and convert only UI pointer math. |
| Game `HudLayout.cs`, `VillageHudLayout.cs`, `VillageMapLayout.cs`, `ChatUiLogic.cs`, `WardrobeUiLogic.cs`, `ActivityUiLogic.cs`, `InventoryUiLogic.cs` | Existing pure layouts consume logical dimensions unchanged. |
| Game `OathmereInventory.cs`, `OathmereMap.cs`, `OathmereSocial*.cs`, `OathmereActivityHud.cs`, `OathmereUiFlow.cs` | Custom hit rectangles, dragging, popup clamps, map transforms and social obstacles need matching logical pointer/rect conversions. |
| Game `OathmereHudTheme.cs`: `PlaceSkin`, `UpdateHudSkins` | Existing authored fonts/insets naturally scale with the canvas; do not multiply them again. |

## Review focus

1. Two canvases with different scale modes must not leak scale into each other; nested canvas roots retain existing full-screen semantics and must not be resolved twice under the wrong owner.
2. Textbox clicking, selection, horizontal scrolling and caret drawing must agree at fractional and doubled scales, including resizing during editing.
3. World labels can stay at the same projected physical position while scale changes; position caching must include converted coordinates/scale so labels and outlines still move correctly.
4. Oathmere mixes custom cached rectangles with native `Ui.Contains`; only custom UI math changes coordinates. Ground clicks, world labels and map targets must not drift.
5. Zero/minimized extents, nonfinite/invalid references and first-frame layout must never introduce division by zero, NaNs, stale scale or an endless HUD resize loop.

### Task 1: Resolve physical rectangles with existing canvas modes

**Files:** `UiComponents.hpp`, `UiLayoutSystem.hpp/.cpp`; tests `tests/ui/UiLayoutTests.cpp`.

**Interfaces:** Add `float ResolveCanvasScale(const UICanvas&, glm::vec2 outputExtent)`; retain current two-argument `ResolveRect` compatibility through an optional scale parameter or an overload. Add `UIRect::resolvedScale = 1.f` as runtime-only state. Root canvas rect remains the physical screen rectangle.

- [ ] Add failing tests for constant pixels, 1280x720 reference at 2560x1440 (scale two), fractional scale 1.5, ultrawide, point and stretch anchors, descendant propagation and independent/nested canvas ownership.
- [ ] Add invalid reference/zero extent cases. Invalid configuration exports reject the update; defensively resolving invalid scene-authored data uses finite scale one. Zero extents resolve without division and recover on resize.
- [ ] Run the focused tests and retain RED evidence against ignored current scale fields.
- [ ] Implement scale calculation and physical offset resolution. Preserve anchor fractions; multiply authored offsets exactly once. Stop parent traversal at another canvas root and resolve that root independently.
- [ ] Run layout tests GREEN and existing constant-pixel tests unchanged.

### Task 2: Scale all built-in drawing and text-edit metrics coherently

**Files:** `UiDrawBuilder.cpp`, `UiTextBoxSystem.cpp`; tests `UiDrawBuilderTests.cpp`, `UiTextBoxSystemTests.cpp`, `UiNavigationSystemTests.cpp`, `UiWidgetSystemTests.cpp`.

**Interfaces:** Draw builder consumes `UIRect::resolvedScale` and physical `resolvedRect`. Textbox persisted/runtime edit state `scrollX` stays in authored units; convert local mouse X and available inner width into authored units for existing text-edit helpers, and multiply scroll displacement when drawing.

- [ ] Add RED draw-command assertions: text glyph size/position, wrapping, button labels, image corners, slider/toggle/progress dimensions, textbox padding/selection/caret and nested clip rectangles at scales one/two/1.5.
- [ ] Add an actual font-backed textbox test clicking a known glyph boundary at two scales, dragging selection, scrolling to the end and resizing while editing. Selection/caret character indices must match scale-one behavior.
- [ ] Implement resolved-scale multiplication at metric consumption sites, including fixed draw constants. Do not mutate authored component values, text content, colors, UVs, normalized values or arbitrary material parameters.
- [ ] Keep native navigation and slider hit/value math in physical coordinates. Scale textbox double-click distance consistently with its canvas while keeping timing unchanged.
- [ ] Run focused UI tests GREEN. Verify custom `UIMaterial`/`UIEffect` rectangle and clipping extraction stays physical; shader-specific authored uniforms are not blindly multiplied.

### Task 3: Expose shared SDK configuration and conversions; preserve WorldLabel semantics

**Files:** `UiExports.cpp`, `managed/AetherCore/Ui.cs`, `Internal/Native.cs`, `Internal/EngineBackend.cs`, `WorldLabel.cs`; tests `tests/scripting/UiWidgetFactoryTests.cpp`, `managed/AetherCore.Tests/WorldLabelTests.cs`, `TestEngineBackend.cs` and existing SDK API test location.

**Proposed public interfaces:** `UiScaleMode` with existing numeric values; `bool Ui.SetCanvasScaling(Entity canvas, UiScaleMode mode, Vector2 referenceResolution)`; `float Ui.GetCanvasScale(Entity canvasOrElement)`; `Vector2 Ui.GetCanvasSize(Entity canvasOrElement)` (logical units); `Vector2 Ui.ScreenToCanvas(Entity canvasOrElement, Vector2 screenPoint)`; `Vector2 Ui.CanvasToScreen(Entity canvasOrElement, Vector2 canvasPoint)`. Resolve the nearest owning canvas for elements. Invalid entities use finite identity conversion/zero logical size; setters return false without mutation. Document physical `GetRect` versus logical `GetCanvasSize` explicitly.

- [ ] Add RED native/SDK tests for validation, unknown modes, NaN/zero references, owning-canvas resolution, conversion round trips and constant-pixel identity behavior.
- [ ] Implement through the existing shared UI export path. `src/app/CMakeLists.txt` already includes `UiExports.cpp` for Web; use existing ABI binding/export generation, not bespoke browser implementations.
- [ ] Extend the backend seam and fake backend for world-label conversion. Preserve existing `WorldLabel.Track(..., screenOffset)` **physical pixel offset** semantics: add offset in physical space, then convert using the actual label element's owning canvas. Do not reinterpret existing offsets silently.
- [ ] Test default/explicit canvas ownership, physical anchor preservation, all four outline copies, fractional scale and scale changes while world position stays fixed; retain behind-camera/nonfinite hiding and lifecycle tests.
- [ ] Run SDK and native export tests GREEN. Confirm Web binding/source audits include the new exports.

### Task 4: Integrate Oathmere logical HUD layout without changing world input

**Files:** Game `OathmereClient.cs`, UI partials listed in the source map, and focused existing client tests (`HudChecks.cs`, `MapChecks.cs`, `SocialLabelChecks.cs`, inventory-dispatch and hud-skins suites).

**Interfaces:** Introduce one game-owned viewport adapter for physical size, logical HUD size and canvas scale; expose logical `HudPointer` and physical screen pointer separately. Existing `HudWidth/HudHeight` become logical dimensions only after physical viewport users have been explicitly separated. Keep scale/dimensions as floats through conversion; integer layout decisions must be stable across repeated frames.

- [ ] Add RED tests for 640x360, 1280x720, 1920x1080, 2560x1440 and 3440x1440. Assert compact branches at 640, identical baseline rectangles at 1280, doubled physical rectangles/text at 2560, and stable resize detection.
- [ ] Select existing canvas mode using physical reference ratio, configure reference1280x720, then compute logical size consistently before dispatching input. Avoid first-frame stale scale and compare physical-to-physical dimensions for resize detection. On real resize cancel inventory gesture/context using existing behavior and suppress new action dispatch for that layout frame: GetRect/Contains reflect the last resolved layout until the next shared layout pass, whereas configuration queries reflect current settings immediately.
- [ ] Convert custom UI pointer consumers: inventory slots/drag/context/tooltip, atlas pan/zoom/select, chat/party/activity panels and wardrobe. Native `Ui.Contains` continues receiving physical `Input.MousePosition`.
- [ ] Keep terrain rays (`TryGround`/`CameraRay`), world target projection/picking and camera drag in physical viewport coordinates. Add corresponding tests proving the same normalized click produces the same ray at 1280 and2560.
- [ ] Convert social label layout anchors and physical `Ui.GetRect` obstacles to logical canvas space. Convert chosen label centers back to physical before computing existing physical `WorldLabel.Track` offsets. Verify actual hit rectangles match rendered placements and crowd fallback.
- [ ] Let existing skin/font authoring scale through the engine; do not multiply constants again. Check preview camera framing uses the appropriate logical UI geometry and physical projection aspect.
- [ ] Run main ClientTests, inventory-dispatch and hud-skins GREEN, plus Game Release compilation with the intended engine SDK root. Add ordinary drag-out drop/map/context test assertions, not only layout snapshots.

### Task 5: Qualify real native and hardware WebGPU behavior

**Evidence:** Preserve the frozen baseline capture `logs/lit-world-native-joined-capture/reference.png`. Create a unique qualification directory with source/package hashes, adapter, physical resolution, browser CSS size/DPR, screenshots, commands and cleanup status. Use an authorized isolated/QA world and legitimate profiles; restore inventory/equipment/profile changes.

- [ ] Run relevant native unit/SDK/game suites, rebuild both target packages through existing project tooling, and verify source/package identity before claiming parity. No automatic CI or workflow changes.
- [ ] Native: capture joined gameplay at1280x720 and2560x1440 with equivalent camera/world position. Capture inventory, skills/unlocks, chat/party, context menu, map, dialogue, gear/appearance and crowded world labels. At640x360 verify compact controls remain usable.
- [ ] Perform actual physical input at scaled button centers and edges: Enter/Escape chat/name textboxes, caret placement/selection, inventory rearrange and drag-out drop, right-click action selection, atlas pan/zoom/destination and ground click. Verify resulting authoritative actions, not screenshot appearance alone.
- [ ] Hardware WebGPU: repeat1280x720 and2560x1440, including CSS1280x720 with DPR2/backing2560x1440; verify pointer mapping once. Record actual hardware adapter and no software fallback.
- [ ] Confirm physical world label anchors/rays agree across sizes, text/carets/clips align, no HUD input leaks into world commands and no resize loop. Restore profiles and close owned clients.
- [ ] Reconcile actual evidence with acceptance; retain failed attempts and fix reachable defects. Coordinator commits coherent engine work, updates game pin and commits game only when authorized; this plan grants no Git mutation.

## Focused verification commands

Implementation checkpoint (2026-11-30): the shared engine/interop/C# implementation is present. `logs/reference-canvas-red.log` records the original ignored-scale geometry failure; `logs/reference-canvas-ui-green.log` records 147 native cases / 1,443 assertions passed after the fix, including fractional/double font metrics, textbox click/drag/scroll and nested-canvas draw ownership. `logs/reference-canvas-sdk-green.log` records 219 managed tests passed and four existing actual-rig tests skipped without their fixture environment. Game integration is owned separately. New-package native/WebGPU render/input qualification and export audits are still pending; this checkpoint does not mark those steps complete.

Review closure: `logs/reference-canvas-visibility-red.log` reproduces nested canvases rendering beneath a disabled ancestor in both scale modes. The shared draw entry now applies the existing ancestor-disabled predicate, matching widget input. Re-enabling the ancestor emits the nested canvas exactly once at its own scale. Release build passed; `logs/reference-canvas-visibility-ui-green.log` records 148 cases / 1,455 assertions passed. Actual package render qualification remains coordinator-owned.

Run only after coordinating CPU ownership; use explicit repository working directories. Filters below target existing UI suites by their test-case prefixes; inspect actual registered names if a filter matches zero tests.

```powershell
# Engine root
cmake --build build/vs2026-msvc --config Release --target EngineTests --parallel 1
./build/vs2026-msvc/tests/Release/EngineTests.exe --test-case="*UI*,*Ui*,*ResolveRect*,*ResolveCanvases*" --no-colors
dotnet test managed/AetherCore.Tests/AetherCore.Tests.csproj --configuration Release

# Oathmere root; use the actual intended engine root property when needed
dotnet run --project client-tests/ClientTests.csproj --configuration Release
dotnet run --project client-tests/inventory-dispatch/InventoryDispatchTests.csproj --configuration Release
dotnet run --project client-tests/hud-skins/HudSkinTests.csproj --configuration Release
dotnet build game/scripts/AetherGame.csproj --configuration Release
```

No new translation units/CMake edits are expected. If implementation adds them, run the required clangd configure/sync before final verification. Publishing, live hosts and GPU captures remain coordinator-serialized operations.

### Task 6: Expose effective display density without changing canvas/input semantics

The actual browser DPR2 compact baseline (CSS574x322.875 / backing1148x646) proved that resolution-only policy can produce approximately6.5 CSS-pixel body text and the wrong layout branch. Density is a separate runtime input to the game's existing canvas policy. This task adds that input; it does not redesign UI layouts.

**Files:** Engine `src/engine/platform/Window.hpp/.cpp` (`GetContentScale`), `PlatformSubsystem.hpp` (`TryGetWindow`), `src/engine/ui/UiLayoutSystem.hpp/.cpp` (`ResolveDisplayScale`), `src/app/scripting/interop/UiExports.cpp`, SDK `Ui.cs`/`Internal/Native.cs`; tests `UiLayoutTests.cpp` and `UiWidgetFactoryTests.cpp`. Game policy is separately owned by the integration worker.

**Interface:** `float Ui.GetDisplayScale()` returns finite positive backing pixels per display point. Native queries current GLFW content scale and uses maximum X/Y; unavailable/uninitialized windows return1. Browser uses maximum of actual canvas backing width/CSS width and backing height/CSS height; missing/hidden/invalid dimensions or nonrepresentable ratios return1. This includes the existing4096 backing-size limit and rounding rather than reading raw `devicePixelRatio`. No persistent DPI state, new canvas enum or changed physical input/GetRect contract.

- [x] Verify installed Emscripten declarations and implementation: `html5.h` canvas getter writes integer backing dimensions; CSS getter writes double bounding-rectangle dimensions; return status and missing target are checked. Existing platform pointer mapping already uses the same backing/CSS coordinate spaces.
- [x] Add focused numeric tests for density1/2, fractional/max-axis behavior,4096 clamp, valid subunit ratios, zero/negative/NaN/infinite dimensions and float overflow/underflow fallback; add ABI headless/missing service/uninitialized window/no callback tests.
- [x] Retain missing-API/helper RED link evidence (`logs/reference-canvas-dpi-red-build.log`), implement the minimal stateless query, rebuild Release EngineTests and run focused tests GREEN (`logs/reference-canvas-dpi-green.log`:2 cases /21 assertions). SDK Release build succeeded without warnings/errors (`reference-canvas-dpi-sdk-build.log`).
- [ ] Integrate the game's target scale `max(displayScale,min(W/1280,H/720))`, configuring existing reference mode with desired logical viewport. Keep public probe/input coordinates physical. The game worker owns its source/tests/full compile evidence.
- [ ] After UI mockup/design review, qualify actual browser compact DPR2 readability, input/hit placement and normal native behavior using jointly bound new packages. Do not treat CPU API coverage or pre-density screenshots as this result.

Task6 engine API is frozen at the checkpoint above. Alex subsequently prioritized proper UI mockups; further layout implementation/publishing waits for that design work. This is a scope boundary, not a claim that the browser readability issue is already qualified.

### Task 7: Exact text metrics prerequisite for the approved UI

Alex subsequently approved the mockups with smaller persistent elements and denser usable chat. Character-count width estimates cannot measure proportional fonts and UTF-8 names; this narrowly scoped engine prerequisite supplies the real metrics to the game-owned wrapping policy.

**Interfaces:** `float Ui.MeasureTextWidth(Entity element,string text)` returns maximum explicit-line advance in authored units, independent of display/canvas density. Valid empty text returns0; missing service/font, invalid element or font size returns-1. Text-bearing selection follows existing getters: UIText, then UITextBox, then UIButton. `bool Ui.SetTextLineHeight(Entity text,float lineHeight)` accepts only UIText and finite nonnegative authored units; zero preserves default font leading. No new registry, shaping system, packet or shader contract.

**Source:** Reuse one UTF-8 decoder in `src/engine/ui/FontRegistry.cpp` for `MeasureTextWidth` and `ShapeText`; preserve existing malformed/missing-glyph behavior. Optional line-height parameter updates word carry, line baselines and vertical block alignment consistently, with the original arithmetic retained when default0 is used. Append default0 `UIText.lineHeight` for aggregate compatibility, reflect `line_height`, and scale the authored override once in shared `UiDrawBuilder`.

Native already registers its UiRenderer-owned FontRegistry in rendering services. Web registers the existing `WebScene::Fonts()` instance immediately after scene construction, before script callbacks, and unregisters it after host/script teardown but before scene destruction. Measurement uses the same cached/lazy CPU font loader as drawing; GPU upload is not required for advances. Missing font remains explicit rather than silently substituting a different typeface.

- [x] Add RED UTF-8/narrow/wide/missing/newline width and explicit-leading tests; retain missing-entrypoint linker failure in `logs/approved-ui-metrics-red-build.log`.
- [x] Implement shared decoder, line-height component/reflection, public SDK/interop and Web registry lifetime wiring without changing legacy ASCII textbox edit indexing.
- [x] Compile SDK Release without warnings/errors; full managed suite219PASS/4existing actual-rig fixture skips (`logs/approved-ui-metrics-sdk-green.log`).
- [x] Run native font/layout/draw/API/serialization regressions, including explicit20-unit line spacing at1/1.5/2 scales and legacy alignment compatibility. `logs/approved-ui-metrics-focused-green.log`:17 cases/736assertions PASS; `logs/approved-ui-metrics-ui-font-green.log`:153 cases/1,527assertions PASS. Release EngineTests build passed. Reflection capture/TOML/apply preserves explicit24-unit leading; old positional UIText initialization remains compatible because the new field is appended.
- [ ] Game owner replaces guessed-width wrapping with a measurement callback, supplies chat row height explicitly, handles unavailable metrics/retry and qualifies actual native/Web text visibility and scrolling. Coordinator owns packages and GPU evidence.

Additional observed RED: the first focused run reached10 assertions before missing-font lookup triggered `FileSystem::ReadFile() called before Initialize()` (20:35:33). Cached font metrics now work headlessly; lazy load occurs only when the existing `FileSystem::IsInitialized()` primitive permits it, otherwise measurement returns-1. The successful rerun reused the focused log path; this paragraph retains the failed attempt rather than treating the final green log as the whole history. Actual Web compilation/registry lifetime rendering remains part of joint package qualification, not covered by native CPU tests.
