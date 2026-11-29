# Mesh memory scalability for authored worlds

Alex requested engine improvements instead of shrinking Oathmere's larger world
to fit hard-coded WebGPU ceilings. Native Vulkan is the primary experience;
existing browser support remains secondary during this pass.

The expanded authored geometry exposes two independent 64 MiB policies: decoded
PAK assets and total WebGPU model residency. The device already requests supported
buffer limits, but mesh admission still uses fixture-era aggregate/count limits.
Initial meshes also bypass the streaming ledger.

Implement the existing configured budget policy for bootstrap and streamed mesh
residency, preserving pending/resident/retiring lifetime accounting. Validate
each vertex/index buffer against actual device limits with overflow-safe sizing.
Use reservation-aware decoded reads for large assets and preserve a bounded
fallback for callers without a reservation. Avoid an extra initial upload clone.

Add lossless full-attribute vertex reuse to the shared asset loader after source
identity capture. Preserve normal/UV/color/skin seams, draw order, primitive
identity and cache compatibility. Keep raw cooked topology compatible: changing
it before identity capture would break historical geometry references. Do not
reduce authored detail or weld normals.

Run relevant unit/security/identity/streaming checks, build the actual engine
tools, republish the same game and qualify native Vulkan and hardware WebGPU.
Measure actual memory and frame behavior. No commit, push or damaged live-save
recovery is authorized by this task.

## Qualification result

Completed locally on 29 November 2026. Full Debug gauntlet passes all four suites,
1744 native cases and 244275 assertions, plus editor/runtime GPU validation and
graceful shutdown with zero findings. Fresh Oathmere Windows Release and hardware
WebGPU packages pass startup, atlas input and elevated-world traversal checks.
The native package passes three lifecycle cycles; measured producer p95 is
14.22 ms at 1280x720. Evidence: `logs/2026-11-29-world-atlas-gauntlet.json` and
the sibling Oathmere `docs/qualification/2026-11-29-world-atlas.md`.

Runtime compaction preserves original legacy geometry aliases; cooker identity
and mesh version remain unchanged. Bootstrap mesh accounting now uses configured
budgets, while bootstrap texture accounting retains its pre-existing separate
path. No general all-resource memory completeness or large-player load claim.
