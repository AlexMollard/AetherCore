# Modular rendering and Anime/NPR

AetherCore keeps one frame graph, one resource registry and one `RenderQueue`. Rendering
styles are composable modules that contribute lifecycle work and graph passes; they do
not own separate engines, window loops or copies of the shared lighting/post stack.

## Boundaries

| Layer | Responsibility |
|---|---|
| `RenderingProfile` | Project authoring preset and default module composition. It is not a scene capability gate. |
| `RenderingModuleRegistry` | Backend checks, dependency ordering, initialization, extraction, frame begin, pass registration and reverse-order shutdown. |
| `RenderingSubsystem` | Shared native graph, targets, culling, shadows, lighting, post-processing and final presentation. |
| `RenderFramePacket` | Immutable producer-thread snapshot consumed by the render thread. Modules never read ECS state from the render thread. |
| `RenderQueue` | Shared geometry stream and generic module-data device address. PBR, Anime/NPR and custom material pipelines remain batchable. |
| `WorldRenderer` | ECS-to-queue extraction, including skinned outline copies for inverted-hull materials. |

The built-in modules are PBR 3D, Sprite 2D and Anime/NPR. Project profiles currently
describe `pbr`, `anime_npr`, `sprite_2d`, `hd2d` and `custom`. Missing project metadata
defaults to PBR, while 2D templates default to Sprite 2D.

## Anime/NPR vertical slice

`AnimeMaterialSettings` is optional per-material authored data. It is deliberately
separate from the fixed 112-byte `GpuMaterial` ABI and is packed into a lazily allocated
module buffer for the frame slot. The surface supports:

- three directional-light bands with artist-controlled thresholds and softness
- tinted shadow, rim and outline colors
- normal-map strength
- per-material roles for skin, face, hair, clothing, eyes and accessories
- face-shadow strength, plus global scene controls
- global enable, outline, rim and scaling toggles
- native front-culled inverted-hull outlines, including skinned draws
- WebGPU banded shading, material roles, rim and face-shadow controls

Native outlines are a material pipeline contribution. WebGPU does not yet have an
inverted-hull outline pass; the Web authoring contract intentionally preserves width
and colors but reports outline capability separately.

The optional Anime/NPR block in a material can be edited in the entity material
inspector or the material asset editor. Scene-level controls live on the **Anime
Rendering** component.

## Module lifecycle

Modules are initialized in dependency order and shut down in reverse order. A failed
initialization rolls back modules already started by the registry. Each frame follows:

1. The producer extracts ECS data into the packet through `ExtractFrame`.
2. The render thread starts module GPU data through `BeginFrame`.
3. The graph consumes packet/queue data through registered passes.
4. The queue and module buffers are discarded only after the frame slot is retired.

Module passes receive the shared graph, queue, scene color target, extent and bindless
service. The Sprite 2D module now owns its graph registration; the Anime module owns
material extraction and GPU upload. PBR remains the host's forward-pass anchor while
more specialized passes are migrated out incrementally.

## Adding a rendering module

1. Add a stable `RenderingModuleId` and a descriptor with backend support and dependencies.
2. Extract only immutable authored values into `RenderFramePacket`.
3. Upload render-thread-owned data into a slot-safe GPU buffer.
4. Register graph passes against shared products instead of allocating a second graph.
5. Use material templates or queue metadata to select pipelines without changing the
   base material ABI.
6. Add capability-qualified contract tests for native and Web before enabling the module
   in a project profile.

## HD-2D composition

HD-2D does not require a new scene type or a second frame graph. It is a
`RenderingProfile::Hd2D` composition of:

- the Sprite 2D module for billboards, tile art and 2D lighting
- a 3D module for environments, camera depth, shadows and post effects
- shared HDR/depth products and camera ordering
- optional Anime/NPR or a dedicated HD-2D material template

The remaining implementation seam is billboarding and projection policy per draw, not
engine duplication. A custom render style follows the same extension path: add a
module, packet contract, pass declaration and backend capability table while reusing
the shared graph and target ownership.

## Vertical slice project

`projects/AnimeNPR` combines a PBR cube, the CC0 VRoid sample character, a Sprite 2D
accent, UI and global Anime/NPR controls. The project preserves model provenance and
license metadata in `assets/models/README.md`.
