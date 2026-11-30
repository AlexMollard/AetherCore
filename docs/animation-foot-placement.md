# Procedural foot placement

`Animation.SamplePose` returns blended node globals in model space, including local joint rotation offsets and excluding previous procedural corrections. It does not read back the GPU or change animation clocks. `Animation.TryGetModelToWorld` supplies the actual animator mesh transform, including imported orientation and scale.

Scripts run before `AnimationSystem` on native and WebGPU. Select clips and playback speed first, then pass the current simulation delta to `SamplePose` so the query evaluates the pose that will be displayed this tick. Passing zero queries the current clock instead. A short destination buffer stays unchanged and the return value gives the required node count; zero means the animator is unavailable.

Resolve skeleton node indices once with `Animation.FindJoint`. Configure a `FootPlacementRig` from the actual pelvis and hip/knee/ankle/toe chains; up to eight legs are supported. The reusable engine `FootPlacementAnimator` owns pose sampling, buffers, contact history, solving, submission and clearing on unavailable models. Supply a surface callback returning a world-space position and outward normal, or null when no valid support exists. Use the same triangle surface as rendering and movement, including floors; do not probe through an interior floor to outdoor terrain.

```csharp
// Construct once after resolving this model's rig.
var grounding = new FootPlacementAnimator(actorRoot, model, rig);

// Each tick, after selecting animation clips and playback rates:
grounding.Update(Time.DeltaTime, Time.DeltaTime, SampleWalkableSurface, enabled: !dead);
```

`SetPoseOverrides` replaces model-space global joint corrections on an animator and its direct spawned mesh children. All parts must share the same node layout and model-space transforms. This keeps modular clothing, boots and held meshes on the same solved skeleton. An empty span clears the corrections. Invalid batches leave the existing pose unchanged; callers should explicitly clear stale corrections when their rig or model becomes unavailable.

The native renderer sends these corrections through the existing global skeletal override path. WebGPU applies the same globals before rebuilding descendant transforms and skin palettes. During one extraction, it shares complete poses across mesh parts with identical asset, animation and correction contents; correction keys are snapshotted, and no pose survives into the next extraction. Ragdoll drives take priority on native. Neither path changes server-authoritative actor positions, physics or movement.

The lower-level `FootPlacement` solver is also public for custom animation pipelines. Its rig supports bounded authored sole points and weighted sole vertices, with at most 96 support vertices per leg and four influences per vertex. Rig inputs are copied at initialization. Weighted vertices describe skinned soles; use rigid sole points as a fallback or for intentionally additional supports, rather than querying the same geometry twice. `SurfaceBodyPlacement` is the engine's support-body alternative for legless creatures.

Pose inputs must contain finite affine globals for every joint consumed by the rig. Pose outputs use exact affine matrix rows. General matrix inversion can round the homogeneous `1` to `0.99999994`, especially on scalar/browser paths. The solver validates consumed inputs and computed outputs before canonicalizing that numerical noise; genuine projective or nonfinite transforms remain invalid and clear contact history. The validated global-pose boundary applies the same contract. This preserves strict WebGPU skin-palette checks.

Calibrate contact geometry from the actual footwear or creature mesh. A weighted influence names its skeleton node, bind-local position and weight; its anchor selects the nearest solved hip, knee or ankle ancestor. An ankle height alone cannot describe a heel, an articulated toe or a boot weighted partly to the calf. Include interior sole vertices when skinning can move them below the boundary. Qualify actual skinned soles as well as bone lengths, swing clearance, stance slip, first contact, stationary turns and transitions across triangle edges.
