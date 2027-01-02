using System;
using System.Numerics;
using System.Text;
using System.Runtime.InteropServices;

namespace AetherCore;

/// <summary>A model-space global joint transform applied after clip blending.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct JointPoseOverride
{
    public int Joint;
    public Matrix4x4 Transform;
    public JointPoseOverride(int joint, Matrix4x4 transform) { Joint=joint; Transform=transform; }
}

/// <summary>A moment an animation clip passed: its name, the clip's index and seconds into it.</summary>
public readonly record struct AnimationEvent(string Name, int Clip, float Time);

/// <summary>
/// Skeletal animation control for entities with a skinned mesh. Clip indices span
/// the compiled database clips followed by pending (added-but-not-compiled) clips.
/// </summary>
public static unsafe class Animation
{
    /// <summary>Resolve a skeleton node by name, or -1 while unavailable. Cache per rig.</summary>
    public static int FindJoint(Entity entity, string name) => Native.aether_anim_find_joint(entity.Id,name);

    /// <summary>Read the animator mesh's full world transform, including authored scale and orientation.</summary>
    public static bool TryGetModelToWorld(Entity entity, out Matrix4x4 matrix)
    {
        matrix=Matrix4x4.Identity;
        fixed(Matrix4x4* data=&matrix) return Native.aether_anim_get_model_to_world(entity.Id,data)!=0;
    }

    /// <summary>Sample blended model-space globals before procedural corrections. Advance by this tick's simulation delta when called before AnimationSystem. A short buffer is unchanged; returns required count, or zero while unavailable.</summary>
    public static int SamplePose(Entity entity, Span<Matrix4x4> buffer, float advanceSeconds=0)
    {
        fixed(Matrix4x4* data=buffer) return Native.aether_anim_sample_pose(entity.Id,data,buffer.Length,advanceSeconds);
    }

    /// <summary>Replace procedural globals on this animator and spawned mesh children. Empty clears.</summary>
    public static bool SetPoseOverrides(Entity entity, ReadOnlySpan<JointPoseOverride> corrections)
    {
        fixed(JointPoseOverride* data=corrections) return Native.aether_anim_set_pose_overrides(entity.Id,data,corrections.Length)!=0;
    }

    /// <summary>
    /// Load a .anim clip and queue it as pending. Returns its future clip index
    /// (valid after <see cref="Compile"/>), or -1 on failure. When
    /// <paramref name="lockRoot"/> is true, the character stays put: a humanoid clip
    /// loses the ground it covers but keeps its bob and sway, any other clip its root translation.
    /// </summary>
    public static int AddClip(Entity entity, string animPath, bool lockRoot = false)
        => Native.aether_anim_add(entity.Id, animPath, lockRoot ? 1 : 0);

    /// <summary>Backwards-compatible alias for <see cref="AddClip"/> without root lock.</summary>
    public static int LoadExternal(Entity entity, string animPath) => Native.aether_anim_load_external(entity.Id, animPath);

    /// <summary>Bake all pending clips into the entity's animation database.</summary>
    public static void Compile(Entity entity) => Native.aether_anim_compile(entity.Id);

    public static void ClearPending(Entity entity) => Native.aether_anim_clear_pending(entity.Id);

    public static void SetClip(Entity entity, int clipIndex) => Native.aether_anim_set_clip(entity.Id, clipIndex);

    public static int CurrentClip(Entity entity) => Native.aether_anim_get_current(entity.Id);

    public static void SetPlaybackSpeed(Entity entity, float speed) => Native.aether_anim_set_playback_speed(entity.Id, speed);

    public static float GetPlaybackSpeed(Entity entity) => Native.aether_anim_get_playback_speed(entity.Id);

    public static void SetTime(Entity entity, float seconds) => Native.aether_anim_set_time(entity.Id, seconds);

    public static float GetTime(Entity entity) => Native.aether_anim_get_time(entity.Id);

    public static int ClipCount(Entity entity) => Native.aether_anim_get_count(entity.Id);

    public static string ClipName(Entity entity, int index)
    {
        Span<byte> buffer = stackalloc byte[128];
        fixed (byte* ptr = buffer)
        {
            int written = Native.aether_anim_get_name(entity.Id, index, ptr, buffer.Length);
            return written > 0 ? Encoding.UTF8.GetString(ptr, written) : string.Empty;
        }
    }

    /// <summary>Duration of the current clip, in seconds.</summary>
    public static float ClipDuration(Entity entity) => Native.aether_anim_get_duration(entity.Id);

    /// <summary>Find a clip index by name, or -1 if not found.</summary>
    public static int Find(Entity entity, string name) => Native.aether_anim_find(entity.Id, name);

    /// <summary>
    /// Start <paramref name="clipIndex"/> from time 0 while the clip playing now keeps running and
    /// fades out over <paramref name="seconds"/>. seconds &lt;= 0 switches outright, like SetClip.
    /// </summary>
    public static void CrossFade(Entity entity, int clipIndex, float seconds)
        => Native.aether_anim_crossfade(entity.Id, clipIndex, seconds);

    /// <summary>
    /// Loop <paramref name="clipIndex"/> at full weight on layer 0, over the clip playing now: it
    /// overwrites exactly the nodes it animates and the clip below keeps posing the rest. Intended
    /// for partial clips (a clip that animates only a few joints). A negative index clears the
    /// layer. <see cref="PlayLayer"/> does the same with a weight, a fade and a body part.
    /// </summary>
    public static void SetLayerClip(Entity entity, int clipIndex)
        => Native.aether_anim_set_layer_clip(entity.Id, clipIndex);

    /// <summary>Layers run from 0 to LayerCount - 1; higher ones go over lower ones.</summary>
    public const int LayerCount = 16;

    /// <summary>
    /// Play <paramref name="clipIndex"/> on <paramref name="layer"/>, over the clip SetClip and
    /// CrossFade control - such as waving while walking. It reaches <paramref name="weight"/> (0..1)
    /// over <paramref name="fadeSeconds"/> while whatever the layer was playing fades out.
    /// <paramref name="joint"/> limits it to that joint and everything under it ("spine" for the
    /// upper body); leave it out for the whole body. With <paramref name="loop"/> false it plays
    /// once and fades out by itself. Layers stay when the clip below them changes. Returns false
    /// for a bad argument, an unknown joint, or a joint on a model that has not loaded yet.
    /// </summary>
    public static bool PlayLayer(Entity entity, int layer, int clipIndex, float weight = 1, float fadeSeconds = 0, string? joint = null, bool loop = true, float speed = 1)
        => Native.aether_anim_play_layer(entity.Id, layer, clipIndex, weight, fadeSeconds, joint, loop ? 1 : 0, speed) != 0;

    /// <summary>Fade a layer out over <paramref name="fadeSeconds"/>, or end it at once with 0.</summary>
    public static bool StopLayer(Entity entity, int layer, float fadeSeconds = 0)
        => Native.aether_anim_stop_layer(entity.Id, layer, fadeSeconds) != 0;

    /// <summary>Move a layer's weight (0..1). Returns false when the layer plays nothing.</summary>
    public static bool SetLayerWeight(Entity entity, int layer, float weight, float fadeSeconds = 0)
        => Native.aether_anim_set_layer_weight(entity.Id, layer, weight, fadeSeconds) != 0;

    /// <summary>A layer's weight right now, or 0 when it plays nothing.</summary>
    public static float GetLayerWeight(Entity entity, int layer) => Native.aether_anim_get_layer_weight(entity.Id, layer);

    /// <summary>
    /// Report <paramref name="name"/> through <see cref="TryPopEvent"/> each time the clip called
    /// <paramref name="clip"/> passes <paramref name="time"/> seconds - a footstep, a hit. Works on
    /// the playing clip and on layers, but not on a clip that is fading out. The Animation Events
    /// component holds the same list for the editor.
    /// </summary>
    public static bool AddEvent(Entity entity, string clip, float time, string name)
        => Native.aether_anim_add_event(entity.Id, clip, time, name) != 0;

    /// <summary>Remove every event of the entity, and those still waiting to be popped.</summary>
    public static void ClearEvents(Entity entity) => Native.aether_anim_clear_events(entity.Id);

    /// <summary>
    /// Take the oldest event not read yet. Call it in a loop each update: clips can pass several.
    /// Events arrive one update after the clip passes them; past 256 unread, the oldest are dropped.
    /// </summary>
    public static bool TryPopEvent(Entity entity, out AnimationEvent animationEvent)
    {
        animationEvent = default;
        Span<byte> buffer = stackalloc byte[128];
        while (true)
        {
            int length, clip;
            float time;
            fixed (byte* ptr = buffer)
            {
                length = Native.aether_anim_pop_event(entity.Id, ptr, buffer.Length, &clip, &time);
            }
            if (length < 0)
            {
                return false;
            }
            if (length <= buffer.Length)
            {
                animationEvent = new AnimationEvent(Encoding.UTF8.GetString(buffer[..length]), clip, time);
                return true;
            }
            buffer = new byte[length];
        }
    }

    /// <summary>
    /// Turn joint <paramref name="jointName"/> by <paramref name="rotation"/> in its own local
    /// space, on top of whatever clip is playing (post-multiplied after sampling and blending, so
    /// its children turn with it) - e.g. a head look. Stays until changed;
    /// <see cref="Quaternion.Identity"/> clears it. Names match the model's node names
    /// (case-insensitive). Needs the model loaded; before that the call does nothing.
    /// </summary>
    public static void SetJointOffset(Entity entity, string jointName, Quaternion rotation)
        => Native.aether_anim_set_joint_offset(entity.Id, jointName, new Vector4(rotation.X, rotation.Y, rotation.Z, rotation.W));

    /// <summary>
    /// Set a glTF morph target or VRM expression by name. VRM bindings (for example
    /// "joy", "blink", "a" or a custom expression) are resolved from the imported model
    /// and applied to every spawned primitive. Values use model weight units (normally 0..1).
    /// </summary>
    public static bool SetMorphWeight(Entity entity, string name, float weight)
        => Native.aether_anim_set_morph_weight(entity.Id, name, weight) != 0;

    /// <summary>
    /// Hand the ground a clip covers to the script: the model then plays in place, and
    /// <see cref="GetRootMotionDelta"/> says how far it should have moved. Nothing moves the entity
    /// for you. Turning and height stay in the animation.
    /// </summary>
    public static void SetRootMotionEnabled(Entity entity, bool enabled)
        => Native.aether_anim_set_root_motion_enabled(entity.Id, enabled ? 1 : 0);

    public static bool GetRootMotionEnabled(Entity entity) => Native.aether_anim_get_root_motion_enabled(entity.Id) != 0;

    /// <summary>
    /// World-space movement of the last animation update, for the script to add to the position or
    /// to divide by the frame time for a character controller. Zero while root motion is off and
    /// for clips that stay in place.
    /// </summary>
    public static Vector3 GetRootMotionDelta(Entity entity) => Native.aether_anim_get_root_motion_delta(entity.Id);

    /// <summary>
    /// Set a parameter of the entity's animation graph, which picks the clips from then on. False
    /// when the entity has no graph or the graph no such parameter.
    /// </summary>
    public static bool SetParameter(Entity entity, string name, float value)
        => Native.aether_anim_set_graph_parameter(entity.Id, name, value) != 0;

    public static bool SetParameter(Entity entity, string name, bool on) => SetParameter(entity, name, on ? 1f : 0f);

    /// <summary>Turn a trigger on. The transition it starts turns it off again.</summary>
    public static bool SetTrigger(Entity entity, string name) => SetParameter(entity, name, 1f);

    /// <summary>A flag or trigger reads as 1 when it is on, and a missing parameter as 0.</summary>
    public static float GetParameter(Entity entity, string name) => Native.aether_anim_get_graph_parameter(entity.Id, name);

    /// <summary>Name of the animation graph's current state, or empty without a graph.</summary>
    public static string GetState(Entity entity)
    {
        Span<byte> buffer = stackalloc byte[128];
        while (true)
        {
            int length;
            fixed (byte* ptr = buffer)
            {
                length = Native.aether_anim_get_graph_state(entity.Id, ptr, buffer.Length);
            }
            if (length <= buffer.Length)
            {
                return Encoding.UTF8.GetString(buffer[..length]);
            }
            buffer = new byte[length];
        }
    }

    public static int GetEntitiesWithAnimator(Span<Entity> buffer)
    {
        if (buffer.IsEmpty)
        {
            return 0;
        }
        fixed (Entity* ptr = buffer)
        {
            return Native.aether_anim_get_entities_with_animator((uint*)ptr, buffer.Length);
        }
    }
}
