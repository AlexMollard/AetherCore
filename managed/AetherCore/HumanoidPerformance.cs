using System;
using System.Collections.Generic;
using System.Numerics;

namespace AetherCore;

public enum CharacterEmotion
{
    Neutral,
    Warm,
    Curious,
    Surprised,
    Concerned,
    Angry,
    Excited,
}

/// <summary>Node and expression names used by a humanoid performance controller.</summary>
public sealed class HumanoidPerformanceRig
{
    public string Hips = "J_Bip_C_Hips";
    public string UpperChest = "J_Bip_C_UpperChest";
    public string Neck = "J_Bip_C_Neck";
    public string Head = "J_Bip_C_Head";
    public string LeftEye = "J_Adj_L_FaceEye";
    public string RightEye = "J_Adj_R_FaceEye";
    public string LeftUpperArm = "J_Bip_L_UpperArm";
    public string LeftLowerArm = "J_Bip_L_LowerArm";
    public string RightUpperArm = "J_Bip_R_UpperArm";
    public string RightLowerArm = "J_Bip_R_LowerArm";
    public string LeftUpperLeg = "J_Bip_L_UpperLeg";
    public string LeftLowerLeg = "J_Bip_L_LowerLeg";
    public string LeftFoot = "J_Bip_L_Foot";
    public string RightUpperLeg = "J_Bip_R_UpperLeg";
    public string RightLowerLeg = "J_Bip_R_LowerLeg";
    public string RightFoot = "J_Bip_R_Foot";

    public string Joy = "joy";
    public string Fun = "fun";
    public string Sorrow = "sorrow";
    public string Angry = "angry";
    public string Surprised = "surprised";
    public string VisemeA = "a";
    public string VisemeI = "i";
    public string VisemeU = "u";
    public string VisemeE = "e";
    public string VisemeO = "o";
    public string Blink = "blink";
}

/// <summary>Procedural idle, emotion, gaze, speech and motion controls for one skinned humanoid.</summary>
public sealed class HumanoidPerformance
{
    private readonly Entity _entity;
    private readonly object _gate = new();
    private readonly Dictionary<string, int> _motionClips = new(StringComparer.OrdinalIgnoreCase);
    private State _state;
    private uint _appliedMotionRevision;
    private uint _appliedLayerRevision;
    private bool _initialized;
    private bool _playingExternalMotion;
    private int _defaultClip;
    private float _elapsed;
    private float _joy = 0.16f;
    private float _fun;
    private float _sorrow;
    private float _angry;
    private float _surprised;
    private float _a = 0.025f;
    private float _i;
    private float _u;
    private float _e;
    private float _o;

    public HumanoidPerformance(Entity entity, HumanoidPerformanceRig? rig = null)
    {
        _entity = entity;
        Rig = rig ?? new HumanoidPerformanceRig();
    }

    public HumanoidPerformanceRig Rig { get; }

    /// <summary>The active entity driven by this controller.</summary>
    public Entity Entity => _entity;

    /// <summary>Emotion intensity and state are read by the next Update call.</summary>
    public void SetEmotion(CharacterEmotion emotion, float intensity = 1.0f)
    {
        lock (_gate)
        {
            _state.Emotion = emotion;
            _state.EmotionIntensity = Clamp01(intensity);
        }
    }

    /// <summary>Feed one normalized TTS phoneme frame. A provider may omit individual vowels.</summary>
    public void SetSpeechFrame(float energy, float a = 0.0f, float i = 0.0f, float u = 0.0f, float e = 0.0f, float o = 0.0f)
    {
        lock (_gate)
        {
            _state.Speaking = true;
            _state.SpeechEnergy = Clamp01(energy);
            _state.A = Clamp01(a);
            _state.I = Clamp01(i);
            _state.U = Clamp01(u);
            _state.E = Clamp01(e);
            _state.O = Clamp01(o);
        }
    }

    public void StopSpeech()
    {
        lock (_gate)
        {
            _state.Speaking = false;
            _state.SpeechEnergy = 0.0f;
            _state.A = _state.I = _state.U = _state.E = _state.O = 0.0f;
        }
    }

    public void LookAt(float yawDegrees, float pitchDegrees)
    {
        lock (_gate)
        {
            _state.HasDirectedGaze = true;
            _state.GazeYaw = Math.Clamp(yawDegrees, -22.0f, 22.0f);
            _state.GazePitch = Math.Clamp(pitchDegrees, -12.0f, 12.0f);
        }
    }

    /// <summary>Blend a procedural in-place humanoid walk into the current authored bind pose.</summary>
    public void SetLocomotion(float speed)
    {
        lock (_gate)
        {
            _state.LocomotionSpeed = Math.Clamp(speed, 0.0f, 2.0f);
        }
    }

    public void ReleaseGaze()
    {
        lock (_gate)
        {
            _state.HasDirectedGaze = false;
        }
    }

    /// <summary>Queue a registered motion by alias or animation clip name.</summary>
    public void PlayMotion(string name, float crossFadeSeconds = 0.35f)
    {
        QueueMotion(name, string.Empty, crossFadeSeconds);
    }

    /// <summary>Queue a motion, loading its portable .anim file if it is not registered yet.</summary>
    public void PlayMotion(string name, string animPath, float crossFadeSeconds = 0.35f)
    {
        QueueMotion(name, animPath, crossFadeSeconds);
    }

    public void ReturnToIdle(float crossFadeSeconds = 0.35f)
    {
        QueueMotion(string.Empty, string.Empty, crossFadeSeconds);
    }

    /// <summary>Layer a registered partial-body clip over the current full-body clip.</summary>
    public void PlayLayerMotion(string name, string animPath = "")
    {
        lock (_gate)
        {
            _state.LayerMotionName = name?.Trim() ?? string.Empty;
            _state.LayerMotionPath = animPath?.Trim() ?? string.Empty;
            _state.LayerMotionRevision++;
        }
    }

    public void ClearLayerMotion()
    {
        PlayLayerMotion(string.Empty);
    }

    /// <summary>Register and compile an external animation. The source may be any supported humanoid rig.</summary>
    public bool RegisterMotion(string name, string animPath, bool lockRoot = true)
    {
        if (string.IsNullOrWhiteSpace(name) || string.IsNullOrWhiteSpace(animPath))
        {
            return false;
        }
        int index = Animation.AddClip(_entity, animPath, lockRoot);
        if (index < 0)
        {
            return false;
        }
        Animation.Compile(_entity);
        _motionClips[name] = index;
        return true;
    }

    /// <summary>Apply one frame of motion, gaze, speech and facial performance.</summary>
    public void Update(float deltaTime)
    {
        if (!float.IsFinite(deltaTime) || deltaTime < 0.0f)
        {
            return;
        }
        if (!_initialized)
        {
            _defaultClip = Animation.CurrentClip(_entity);
            _initialized = true;
        }

        State state;
        lock (_gate)
        {
            state = _state;
        }
        ApplyMotionRequest(state);
        ApplyLayerRequest(state);

        _elapsed += deltaTime;
        float breath = MathF.Sin(_elapsed * 1.25f);
        float sway = MathF.Sin(_elapsed * 0.71f);
        float glanceYaw = 4.5f * MathF.Sin(_elapsed * 0.43f) + 2.0f * MathF.Sin(_elapsed * 0.19f + 1.3f);
        float glancePitch = 1.4f * MathF.Sin(_elapsed * 0.57f + 0.7f);
        float curiosity = MathF.Pow(MathF.Max(0.0f, MathF.Sin(_elapsed * 0.31f - 0.8f)), 4.0f);
        float attentionYaw = 6.0f * curiosity * (MathF.Sin(_elapsed * 0.17f) >= 0.0f ? 1.0f : -1.0f);
        if (state.HasDirectedGaze)
        {
            glanceYaw = Lerp(glanceYaw, state.GazeYaw, 0.78f);
            glancePitch = Lerp(glancePitch, state.GazePitch, 0.78f);
        }

        float emotion = Clamp01(state.EmotionIntensity);
        float speechNod = state.Speaking ? MathF.Sin(_elapsed * 9.2f) * state.SpeechEnergy * 0.6f : 0.0f;
        float emotionLift = state.Emotion switch
        {
            CharacterEmotion.Curious => -0.5f,
            CharacterEmotion.Surprised => 1.4f,
            CharacterEmotion.Concerned => -1.2f,
            CharacterEmotion.Excited => 0.6f,
            _ => 0.0f,
        } * emotion;

        float idleBodyWeight = _playingExternalMotion ? 0.0f : 1.0f;
        SetOffset(Rig.Hips, 0.0f, (-1.0f + sway * 0.45f) * idleBodyWeight, (0.5f - sway * 0.25f) * idleBodyWeight);
        SetOffset(Rig.UpperChest, breath * 0.45f, 2.0f + sway * 0.7f, -0.5f + sway * 0.35f);
        SetOffset(Rig.Neck, glancePitch * 0.45f, -1.0f + glanceYaw * 0.3f, 0.5f + sway * 0.4f);
        SetOffset(Rig.Head, 1.0f + glancePitch + emotionLift + speechNod, -3.0f + glanceYaw + attentionYaw, 1.5f - sway * 0.6f);
        SetOffset(Rig.LeftEye, glancePitch * 0.55f, glanceYaw + attentionYaw * 0.7f, 0.0f);
        SetOffset(Rig.RightEye, glancePitch * 0.55f, glanceYaw + attentionYaw * 0.7f, 0.0f);
        SetOffset(Rig.LeftUpperArm, breath * 0.2f * idleBodyWeight, 3.0f * idleBodyWeight, 48.0f * idleBodyWeight);
        SetOffset(Rig.LeftLowerArm, 0.0f, -5.0f * idleBodyWeight, -12.0f * idleBodyWeight);
        SetOffset(Rig.RightUpperArm, breath * 0.2f * idleBodyWeight, -3.0f * idleBodyWeight, -48.0f * idleBodyWeight);
        SetOffset(Rig.RightLowerArm, 0.0f, 5.0f * idleBodyWeight, 12.0f * idleBodyWeight);
        ApplyLocomotion(state.LocomotionSpeed, deltaTime);

        float blink = BlinkWeight();
        float idleSmile = 0.14f + 0.03f * MathF.Sin(_elapsed * 0.37f);
        float joy = idleSmile;
        float fun = curiosity * 0.045f;
        float sorrow = 0.0f;
        float angry = 0.0f;
        float surprised = curiosity * 0.012f;
        switch (state.Emotion)
        {
            case CharacterEmotion.Warm:
                joy += emotion * 0.48f;
                fun += emotion * 0.12f;
                break;
            case CharacterEmotion.Curious:
                joy += emotion * 0.08f;
                fun += emotion * 0.1f;
                surprised += emotion * 0.12f;
                break;
            case CharacterEmotion.Surprised:
                surprised += emotion * 0.62f;
                joy += emotion * 0.08f;
                break;
            case CharacterEmotion.Concerned:
                sorrow += emotion * 0.38f;
                joy *= 1.0f - emotion * 0.7f;
                break;
            case CharacterEmotion.Angry:
                angry += emotion * 0.36f;
                joy *= 1.0f - emotion;
                break;
            case CharacterEmotion.Excited:
                joy += emotion * 0.56f;
                fun += emotion * 0.2f;
                surprised += emotion * 0.08f;
                break;
        }

        _joy = Damp(_joy, joy, 7.0f, deltaTime);
        _fun = Damp(_fun, fun, 8.0f, deltaTime);
        _sorrow = Damp(_sorrow, sorrow, 6.0f, deltaTime);
        _angry = Damp(_angry, angry, 8.0f, deltaTime);
        _surprised = Damp(_surprised, surprised, 10.0f, deltaTime);
        float idleMouth = state.Speaking ? 0.0f : 0.025f + MathF.Max(0.0f, breath) * 0.018f;
        float fallbackSpeech = state.Speaking && state.SpeechEnergy > 0.0f
            ? state.SpeechEnergy * (0.42f + 0.3f * MathF.Sin(_elapsed * 13.0f))
            : 0.0f;
        _a = Damp(_a, Math.Max(idleMouth, Math.Max(state.A, fallbackSpeech)), 18.0f, deltaTime);
        _i = Damp(_i, state.I, 20.0f, deltaTime);
        _u = Damp(_u, state.U, 20.0f, deltaTime);
        _e = Damp(_e, state.E, 20.0f, deltaTime);
        _o = Damp(_o, state.O, 20.0f, deltaTime);

        SetMorph(Rig.Joy, _joy);
        SetMorph(Rig.Fun, _fun);
        SetMorph(Rig.Sorrow, _sorrow);
        SetMorph(Rig.Angry, _angry);
        SetMorph(Rig.Surprised, _surprised);
        SetMorph(Rig.VisemeA, _a);
        SetMorph(Rig.VisemeI, _i);
        SetMorph(Rig.VisemeU, _u);
        SetMorph(Rig.VisemeE, _e);
        SetMorph(Rig.VisemeO, _o);
        SetMorph(Rig.Blink, blink);
    }

    private void QueueMotion(string name, string path, float blendSeconds)
    {
        lock (_gate)
        {
            _state.MotionName = name?.Trim() ?? string.Empty;
            _state.MotionPath = path?.Trim() ?? string.Empty;
            _state.MotionBlendSeconds = Math.Clamp(blendSeconds, 0.0f, 2.0f);
            _state.MotionRevision++;
        }
    }

    private void ApplyMotionRequest(State state)
    {
        if (state.MotionRevision == _appliedMotionRevision)
        {
            return;
        }

        int clip = _defaultClip;
        string requested = state.MotionName;
        if (requested.Length != 0 && !_motionClips.TryGetValue(requested, out clip))
        {
            clip = Animation.Find(_entity, requested);
            if (clip < 0 && state.MotionPath.Length != 0)
            {
                clip = Animation.AddClip(_entity, state.MotionPath, true);
                if (clip >= 0)
                {
                    Animation.Compile(_entity);
                    _motionClips[requested] = clip;
                }
            }
        }
        if (clip >= 0)
        {
            Animation.CrossFade(_entity, clip, state.MotionBlendSeconds);
            _playingExternalMotion = requested.Length != 0;
        }
        _appliedMotionRevision = state.MotionRevision;
    }

    private void ApplyLocomotion(float speed, float deltaTime)
    {
        float locomotion = Math.Clamp(speed, 0.0f, 2.0f);
        if (locomotion <= 0.01f)
        {
            SetOffset(Rig.LeftUpperLeg, 0.0f, 0.0f, 0.0f);
            SetOffset(Rig.LeftLowerLeg, 0.0f, 0.0f, 0.0f);
            SetOffset(Rig.LeftFoot, 0.0f, 0.0f, 0.0f);
            SetOffset(Rig.RightUpperLeg, 0.0f, 0.0f, 0.0f);
            SetOffset(Rig.RightLowerLeg, 0.0f, 0.0f, 0.0f);
            SetOffset(Rig.RightFoot, 0.0f, 0.0f, 0.0f);
            return;
        }

        float stride = MathF.Sin(_elapsed * (7.0f + locomotion * 2.0f));
        float support = MathF.Max(0.0f, stride);
        float swing = MathF.Max(0.0f, -stride);
        SetOffset(Rig.LeftUpperArm, -stride * 18.0f * locomotion, 3.0f, 28.0f);
        SetOffset(Rig.RightUpperArm, stride * 18.0f * locomotion, -3.0f, -28.0f);
        SetOffset(Rig.LeftLowerArm, -support * 7.0f * locomotion, -5.0f, -8.0f);
        SetOffset(Rig.RightLowerArm, -swing * 7.0f * locomotion, 5.0f, 8.0f);
        SetOffset(Rig.LeftUpperLeg, stride * 24.0f * locomotion, 0.0f, stride * 1.8f);
        SetOffset(Rig.RightUpperLeg, -stride * 24.0f * locomotion, 0.0f, -stride * 1.8f);
        SetOffset(Rig.LeftLowerLeg, -support * 32.0f * locomotion, 0.0f, 0.0f);
        SetOffset(Rig.RightLowerLeg, -swing * 32.0f * locomotion, 0.0f, 0.0f);
        SetOffset(Rig.LeftFoot, -stride * 12.0f * locomotion, 0.0f, 0.0f);
        SetOffset(Rig.RightFoot, stride * 12.0f * locomotion, 0.0f, 0.0f);
    }

    private void ApplyLayerRequest(State state)
    {
        if (state.LayerMotionRevision == _appliedLayerRevision)
        {
            return;
        }
        if (state.LayerMotionName.Length == 0)
        {
            Animation.SetLayerClip(_entity, -1);
            _appliedLayerRevision = state.LayerMotionRevision;
            return;
        }

        int clip;
        if (!_motionClips.TryGetValue(state.LayerMotionName, out clip))
        {
            clip = Animation.Find(_entity, state.LayerMotionName);
            if (clip < 0 && state.LayerMotionPath.Length != 0)
            {
                clip = Animation.AddClip(_entity, state.LayerMotionPath, true);
                if (clip >= 0)
                {
                    Animation.Compile(_entity);
                    _motionClips[state.LayerMotionName] = clip;
                }
            }
        }
        if (clip >= 0)
        {
            Animation.SetLayerClip(_entity, clip);
        }
        _appliedLayerRevision = state.LayerMotionRevision;
    }

    private float BlinkWeight()
    {
        float phase = _elapsed % 5.6f;
        float blink = BlinkPulse(phase, 0.55f, 0.13f);
        if ((int)(_elapsed / 5.6f) % 3 == 1)
        {
            blink = MathF.Max(blink, BlinkPulse(phase, 0.78f, 0.11f));
        }
        return blink;
    }

    private void SetOffset(string joint, float pitch, float yaw, float roll)
    {
        if (joint.Length == 0)
        {
            return;
        }
        const float radians = MathF.PI / 180.0f;
        Animation.SetJointOffset(_entity, joint,
            Quaternion.CreateFromYawPitchRoll(yaw * radians, pitch * radians, roll * radians));
    }

    private void SetMorph(string expression, float weight)
    {
        if (expression.Length != 0)
        {
            Animation.SetMorphWeight(_entity, expression, weight);
        }
    }

    private static float BlinkPulse(float time, float start, float duration)
    {
        float local = (time - start) / duration;
        return local is >= 0.0f and <= 1.0f ? MathF.Sin(local * MathF.PI) : 0.0f;
    }

    private static float Damp(float current, float target, float speed, float deltaTime)
        => current + (target - current) * (1.0f - MathF.Exp(-speed * deltaTime));

    private static float Lerp(float start, float end, float amount) => start + (end - start) * amount;

    private static float Clamp01(float value) => Math.Clamp(value, 0.0f, 1.0f);

    private struct State
    {
        public CharacterEmotion Emotion;
        public float EmotionIntensity;
        public float LocomotionSpeed;
        public bool Speaking;
        public float SpeechEnergy;
        public float A, I, U, E, O;
        public bool HasDirectedGaze;
        public float GazeYaw, GazePitch;
        public string MotionName;
        public string MotionPath;
        public float MotionBlendSeconds;
        public uint MotionRevision;
        public string LayerMotionName;
        public string LayerMotionPath;
        public uint LayerMotionRevision;
    }
}
