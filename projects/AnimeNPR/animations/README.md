# Vita motion library

The demo consumes external `.anim` clips by bone name, so Mixamo clips do not
need to share Vita's joint indices or transform order. The importer supports
core body, limb, hand, and finger channels from Mixamo's 52-bone humanoid rig.
Vita's `J_Bip_*` and `J_Adj_*` facial joints remain available for procedural TTS
eye, head, blink, viseme, and breathing layers.

## Import pipeline

1. Select a Mixamo humanoid animation and export it as **FBX 7.4 Binary** at
   **30 FPS**, with **In Place** enabled whenever the website offers it.
2. Download without skin for external clips. Keep the Mixamo bone naming
   convention; do not rename joints.
3. With Blender on `PATH`, run
   `.\scripts\Import-MixamoAnimation.ps1 <downloaded-fbx>`. The script uses a
   headless Blender export to produce animation-only glTF, then bakes the
   name-based `.anim` files into this directory.
4. Use `HumanoidPerformance.PlayMotion("Clip Name", "project://animations/...anim")`
   from a TTS/provider script the first time a new clip is requested. Vita
   caches it for later `PlayMotion("Clip Name")` calls.
   `HumanoidPerformance.ReturnToIdle()` restores the authored idle.

`AssetPacker` writes animation-only glTF sources as name-based clips and does
not require mesh geometry. Root translation must be locked at load time for
controller-driven locomotion and gestures; `SliceMarker` already does this for
the bundled clips.

## Bundled now

| Runtime name | Purpose | Source |
|---|---|---|
| `Idle` | Quiet standing baseline | Existing repository Mixamo `mixamo.com` take |
| `Walk` | In-place controller locomotion | Existing repository Mixamo `Walk` take |

## Acquisition set

Keep one clean in-place and one loopable version where applicable. Prefer clips
with restrained head/face motion because TTS gaze and visemes are layered at
runtime.

| Group | Mixamo search/preview targets |
|---|---|
| Locomotion | Walking, Running, Sprinting, Jog Forward, Left Strafe, Right Strafe, Turn 90 Left, Turn 90 Right, Start Walking, Stop Walking |
| Conversation | Talking, Talking While Standing, Listening, Head Nod Yes, Head Shake No, Waving, Pointing, Thinking, Shrugging, Looking Around |
| Sitting | Sit Down, Sitting Idle, Sitting Talking, Stand Up, Chair Enter, Chair Exit |
| Emotion | Happy, Excited, Surprised, Angry Gesture, Sad, Relieved, Laughing, Clapping, Applause |
| Interaction/IK | Reaching, Pick Up, Carrying, Pushing, Pulling, Open Door, Leaning Forward, Ascending Stairs, Descending Stairs |
| Recovery | Trip, Fall, Falling, Get Up, Brace Impact, Light Hit Reaction, Heavy Hit Reaction |

All clips above still require an authenticated Adobe Mixamo account for their
official downloads. Do not scrape or substitute redistributed third-party FBX
packs. Record the selected source animation name and the Mixamo download
settings in the project's asset receipt when adding each clip.

## Runtime behavior

- `HumanoidPerformance.SetEmotion(...)` controls VRM expression weights.
- `HumanoidPerformance.SetSpeechFrame(...)` controls five vowel visemes plus speech energy.
- `HumanoidPerformance.LookAt(...)` drives eye/head attention.
- `HumanoidPerformance.PlayMotion(...)` crossfades to a named external/full-body clip.
- `HumanoidPerformance.ReturnToIdle()` crossfades back to the authored base pose.
- Procedural breathing, blinking, head motion, eye motion, visemes, and emotion
  remain active around imported clips.
