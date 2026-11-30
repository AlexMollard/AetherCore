# Lit foliage wind

The existing shared wind shader supports lit vegetation, but the model baker
previously admitted only prelit foliage. This correction uses the same material
flags, mesh format and renderer deformation function.

## Authoring contract

Set `extras.foliage` to the JSON boolean `true` on an unskinned leaf material.
Ordinary lit vegetation leaves `baked_lighting` absent or false. UV2 becomes the
baked motion channel: X is attachment freedom, Y is reserved. Bark and excluded
materials retain their authored UV2.

`foliage`, `baked_lighting`, `sky`, `object_lit` and `character` now require exact
top-level boolean values. False, nested, string and numeric values cannot enable
these flags accidentally. Sky and independently animated lit actors are excluded;
skinned primitives never receive generated foliage weights.

Lit leaf islands use size-relative contacts against rigid geometry. Detached
leaves attach toward the nearest branch; free reach normalizes the weights even
for small, horizontal or tilted leaves. Other leaves do not act as rigid supports.
Legacy prelit tuft/fringe/decal attachment rules are preserved.

The model-bake behavior revision advances from 1 to 2, invalidating older current
receipts without changing mesh formats, primitive identities, UIDs or material
ownership. Legacy receipts remain usable as ownership evidence.

## Renderer consistency

Forward/depth/shadow passes on both backends use `SharedFoliageWindOffset`.
Native static visibility spheres now include a 10 cm world-space margin, matching
the existing conservative WebGPU margin and covering the approximately 6.7 cm
maximum displacement. Skinned bounds and contact-shadow dimensions are unchanged.
The native directional shadow's 60 cm legacy caster offset now applies only to
prelit foliage. Lit leaves retain their actual swayed depth on both backends.

## Verification

- Full Release native suite: **1,778 cases / 253,253 assertions passed**, 8 skipped,
  `logs/lit-foliage-full-engine-tests.log`.
- Focused actual-bake/contact tests: **5 cases / 404 assertions passed**,
  `logs/lit-leaf-final-tests.log`. Includes small tilted/flat leaves, leaf neighbours,
  rigid attachments, prelit decals, exact material flags and skinned exclusions.
- Culling/cache integration: **6 cases / 277 assertions passed**,
  `logs/lit-foliage-combined-tests.log`. Legacy receipts rebuild once, stabilize,
  and retain authored overrides, generated ownership and UID bytes.
- Actual Release AssetPacker CLI: all 12 Oathmere tree representations retain
  stationary bark plus both stationary and moving leaf vertices. All non-UV2
  mesh bytes match the baseline; `.temp/lit-foliage-production-proof/receipt.json`.
- Native shadow Slang compiles to SPIR-V with the project's actual flags,
  `logs/lit-foliage-shadow-compile.log`. The related Web sunlight correction also
  compiles the complete mesh entry points to WGSL.
- Required clangd configure completed, `logs/lit-foliage-clangd-configure.log`.

Rendered motion, silhouettes and shadows still require joined native/WebGPU
visual acceptance. Unit tests and compiled shaders do not prove that visual gate.
