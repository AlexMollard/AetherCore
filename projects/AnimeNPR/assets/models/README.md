# Vita

`Vita/Vita.glb` is the unmodified skinned VRoid character "Vita" with its glTF
morph targets and VRM expression metadata intact. AetherCore imports the
skeleton, inverse bind matrices and facial blend shapes natively; the demo's
subtle cover pose and blink are applied at runtime. Its embedded VRM metadata
identifies the author as VRoid Project and grants everyone permission for
personal and commercial use, modification, and redistribution.

- Author: VRoid Project
- Model title: Vita
- License: [VRoid Hub permissions](https://hub.vroid.com/license?allowed_to_use_user=everyone&characterization_allowed_user=everyone&corporate_commercial_use=allow&credit=unnecessary&modification=allow&personal_commercial_use=profit&redistribution=allow&sexual_expression=allow&version=1&violent_expression=allow), as recorded in the model's embedded VRM metadata
- Attribution: not required

## Humanoid motion clips

The files `animations/MixamoHumanoid_mixamo.com.anim` and
`animations/MixamoHumanoid_Walk.anim` are portable, name-based conversions of
the existing Mixamo idle and walk takes already present in this repository's
Sandbox/Human asset. The animation import keeps every `mixamorig` source bone
name, and AetherCore maps the Mixamo humanoid roles onto Vita's VRM
`J_Bip_*` skeleton at load time. They are reused under the source asset's
existing Mixamo terms; no CC0 claim is made for these motions.

See `animations/README.md` for the acquisition and retargeting contract for the
rest of the TTS/full-body motion library.

## Shrine environment

The files under `environment/` are sourced from Mint's CC0 model library:

- [Fushimi Inari Torii Path](https://mint.gg/free-3d-models/fushimi-inari-torii-path)
- [Cherry Blossom Tree](https://mint.gg/free-3d-models/cherry-blossom-tree)
- [Stone Pagoda Lantern](https://mint.gg/free-3d-models/stone-pagoda-lantern)
- License: [CC0 1.0 Universal](https://creativecommons.org/publicdomain/zero/1.0/)

The models and their embedded textures may be used, modified, and redistributed
without attribution.

The terrain, trails, grass exclusion mesh, sanctuary tree and rock models, and
ground textures under `sanctuary-landscape/` (plus `assets/textures/sanctuary-*`)
are adapted from the original AetherCore FoxShowcase project. That authored
geometry and texture work is part of this repository.
