# Motion clips

Clips here are not made for one character. AssetPacker stores each humanoid clip with the rest pose it was
authored against, and the engine retargets it to whichever humanoid skeleton loads it, so one clip
serves every character. Recognised bone names: Mixamo, VRoid (`J_Bip_*`) and Unreal.

To add one:

1. Export any humanoid animation as glTF without renaming its bones. For a Mixamo FBX,
   `scripts/Import-MixamoAnimation.ps1 <file.fbx>` does steps 1 and 2 (needs Blender on `PATH`).
2. `AssetPacker bake <clip.gltf> <project folder>` writes `animations/<file>_<clip>.anim`.
3. `Animation.AddClip(entity, "project://animations/<name>.anim")`, then `Animation.Compile(entity)`.
   If the clip travels, as a walk usually does, pass `lockRoot: true` and move the entity yourself.

| File | Source |
|---|---|
| `Street_Idle.anim`, `Street_Walk.anim` | What the street scene plays: the two Mixamo takes below with the posture straightened and new arms |
| `Street_Run.anim` | Run, made from code |
| `MixamoHumanoid_mixamo.com.anim` | Idle, baked from this repository's `HumanDemo` Human model |
| `MixamoHumanoid_Walk.anim` | Walk, same model; it travels |

The Mixamo takes, and the two clips built on them, stay under Mixamo's terms. To change a `Street_*`
clip, edit and run the generator (needs Python with numpy):

    python projects/AnimeNPR/tools/motion/build_clips.py
