# Web foliage sunlight

Native `gltf_mesh.slang` wraps the sunlight cosine for materials marked foliage:
`saturate(dot(N,L) * 0.5 + 0.5)`. The browser mesh PBR path previously used the
ordinary cosine for those materials, darkening side-facing leaf cards differently.

`resources/web/sunlight.slangh` now provides that wrapped cosine to the browser's
four sunlight BRDF evaluations. Opaque surfaces keep their previous cosine.
Point/spot and material-graph lighting retain their existing behavior, matching
the native distinction. No native shader or material flag layout changed.

Qualification evidence:

- `logs/foliage-lighting-red.log`: regression before the correction.
- `logs/foliage-lighting-green.log`: focused correction checks.
- `logs/foliage-lighting-shader-suite.log`: all 31 shader-tooling tests passed.
- The actual helper was compiled and executed with Clang across 201 angles,
  including explicit back/side/front and clamping checks for foliage and opaque.
- Installed Slang compiled the complete browser mesh vertex, fragment, shadow
  and auxiliary entry points to WGSL successfully.

Joined Vulkan/WebGPU visual comparison remains pending. This source check does
not establish general rendering parity. Oathmere must pin the eventual engine
commit and publish matching executable/WASM packages before visual acceptance.
