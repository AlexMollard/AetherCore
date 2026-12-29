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
    /// Layer <paramref name="clipIndex"/> at full weight over the clip playing now: the layer
    /// overwrites exactly the nodes it animates and the base clip keeps posing the rest. Intended
    /// for partial clips (a clip that animates only a few joints). A negative index clears the
    /// layer. A later CrossFade/SetClip also clears it.
    /// </summary>
    public static void SetLayerClip(Entity entity, int clipIndex)
        => Native.aether_anim_set_layer_clip(entity.Id, clipIndex);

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
    /// NOT IMPLEMENTED. Pose sampling runs on the GPU and nothing reads the hips back, so no
    /// delta is ever accumulated: this flag gates nothing and <see cref="GetRootMotionDelta"/>
    /// always returns zero. Move a character from script instead.
    /// </summary>
    public static void SetRootMotionEnabled(Entity entity, bool enabled)
        => Native.aether_anim_set_root_motion_enabled(entity.Id, enabled ? 1 : 0);

    /// <summary>NOT IMPLEMENTED - see <see cref="SetRootMotionEnabled"/>.</summary>
    public static bool GetRootMotionEnabled(Entity entity) => Native.aether_anim_get_root_motion_enabled(entity.Id) != 0;

    /// <summary>
    /// NOT IMPLEMENTED: always returns zero. Nothing computes root motion, so a character
    /// driven from this will simply never move. The engine warns once if you call it.
    /// </summary>
    public static Vector3 GetRootMotionDelta(Entity entity) => Native.aether_anim_get_root_motion_delta(entity.Id);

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
