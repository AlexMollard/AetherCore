using System;
using System.Numerics;
using AetherCore;

namespace AetherGame;

/// <summary>
/// The demo's player: a third-person walk around the corner. WASD or left stick to move, Shift to
/// run, mouse or right stick to look. She blinks, and glances at the camera when it is near.
/// Until someone takes the controls she strolls round the crossing herself, waving and stretching.
/// Attach to the character model's root. With Companion on, it is someone who walks at the lead's side.
/// </summary>
public sealed class StreetWalker : EntityScript
{
    // Ground each clip covers per second at normal speed, so feet do not slide.
    private const float WalkClipSpeed = 1.35f;
    private const float RunClipSpeed = 3.0f;
    private const float Radius = 0.25f;
    private const float HalfHeight = 0.5f;

    public float WalkSpeed = 1.45f;
    public float RunSpeed = 3.0f;
    public float CameraDistance = 2.7f;
    public float CameraHeight = 1.25f;
    /// <summary>How far back the camera sits while she strolls on her own.</summary>
    public float StrollDistance = 3.4f;
    /// <summary>Off for composed shots: the scene's own camera stays in charge.</summary>
    public bool DriveCamera = true;
    /// <summary>On for a VRM 1.0 model, which faces +Z at rest; off for a 0.x one, which faces -Z.</summary>
    public bool FacesPlusZ;
    /// <summary>Seconds without input before she strolls on her own. She also does so from the start.</summary>
    public float AloneAfter = 20.0f;
    /// <summary>Walks beside the lead instead of being her: no controls, no camera.</summary>
    public bool Companion;
    /// <summary>Leg length against Ember's, which the clips' ground speeds were measured on.</summary>
    public float LegScale = 1.0f;
    /// <summary>Height of the ankle joint above the sole.</summary>
    public float AnkleHeight = 0.122f;

    private static StreetWalker? _lead, _companion;
    private Entity _body;
    private Entity _camera;
    private float _yaw = 180.0f;
    private float _pitch = -6.0f;
    private float _facing;
    private float _speed;
    private float _nextBlink = 1.5f;
    private Vector3 _pivot;
    private float _distance;
    private float _orbit;
    private int _idle = -1;
    private int _walk = -1;
    private int _run = -1;
    private int _clip = -1;
    private int _shot = -1;

    private enum Gesture { None, Wave, LookAround, Stretch }

    private const float GestureSeconds = 3.9f;
    // The leg of her route she runs: the one leading to this stop.
    private const int RunLeg = 3;
    private float _untouched = float.MaxValue;
    private int _stop;
    private Gesture _gesture;
    private Gesture _lastGesture;
    private float _gestureTime;
    private float _clock;
    private float _lastSpeed;
    private float _lastFacing;
    // Springs, so nothing starts or stops dead: each part of an arm trails the one it hangs from.
    private Spring _waveArm, _waveForearm, _waveHand, _stretchArms, _stretchElbows, _dip, _side;
    private Spring _lean, _bank, _lookYaw, _lookPitch, _eyeYaw, _eyePitch;
    // How far she still has to turn to face where she is going.
    private float _ahead;
    private FootPlacementAnimator? _feet;

    public override void OnAttach()
    {
        // A controller never turns, so it walks on its own entity and the model follows.
        _body = World.Create();
        _body.Name = Companion ? "Companion Body" : "Lead Body";
        _body.AddTransform();
        _body.Position = Self.Position;
        CharacterController.Add(_body, Radius, HalfHeight);
        // Already on her way to the first stop, seen from her front quarter.
        Vector2 way = Route[0].At - new Vector2(Self.Position.X, Self.Position.Z);
        _facing = MathF.Atan2(-way.X, -way.Y) * Mathf.Rad2Deg;
        _yaw = _facing + 180.0f - 35.0f;
        _pivot = Self.Position + new Vector3(0.0f, CameraHeight, 0.0f);
        _distance = StrollDistance;
        if (Companion)
        {
            _companion = this;
            DriveCamera = false;
            // Two people never blink or sway in step.
            _nextBlink = 2.7f;
            _clock = 3.7f;
        }
        else
        {
            _lead = this;
        }
        if (DriveCamera)
        {
            _camera = Camera.CreateFree(Self.Position + new Vector3(0.0f, CameraHeight, CameraDistance), 42.0f);
            Camera.SetMain(_camera);
            Input.CursorLockRequested = true;
        }
    }

    public override void OnDetach()
    {
        _lead = _lead == this ? null : _lead;
        _companion = _companion == this ? null : _companion;
        if (DriveCamera)
        {
            Input.CursorLockRequested = false;
        }
    }

    public override void OnUpdate(float dt)
    {
        if (_walk < 0)
        {
            _idle = Animation.AddClip(Self, "project://animations/Street_Idle.anim");
            _run = Animation.AddClip(Self, "project://animations/Street_Run.anim");
            _walk = Animation.AddClip(Self, "project://animations/Street_Walk.anim", lockRoot: true);
            if (_walk < 0)
            {
                return;
            }
            Animation.Compile(Self);
            // The playtest's proof that the game's scripts run. Not a stop on her walk: a nudge of the
            // real mouse takes over from it.
            Log.Info(Companion ? "Companion is ready" : "Lead is ready");
        }
        _feet ??= FindFeet();

        ChooseShot();
        if (_shot >= 0)
        {
            Glance(dt);
            return;
        }

        Vector2 look = Companion ? Vector2.Zero : Input.MouseDelta * 0.09f + Gamepad.RightStick * new Vector2(150.0f, -110.0f) * dt;
        Vector2 input = Companion ? Vector2.Zero : new Vector2(Input.GetAxisRaw(Key.A, Key.D), Input.GetAxisRaw(Key.S, Key.W)) + Gamepad.LeftStick;
        _untouched = input.Length() > 0.05f || look.Length() > 0.05f ? 0.0f : _untouched + dt;
        bool alone = _untouched >= AloneAfter;

        _yaw -= look.X;
        _pitch = Mathf.Clamp(_pitch - look.Y, -35.0f, 40.0f);
        float yaw = _yaw * Mathf.Deg2Rad;
        Vector3 forward = new(-MathF.Sin(yaw), 0.0f, -MathF.Cos(yaw));
        Vector3 right = new(-forward.Z, 0.0f, forward.X);
        Vector3 wanted = Companion ? Accompany() : alone ? Stroll() : forward * input.Y + right * input.X;
        // He may walk a little faster than she does, or he could never catch up without running.
        float push = MathF.Min(wanted.Length(), Companion ? 1.25f : 1.0f);
        bool run = Companion ? _hurry : alone ? _stop == RunLeg : Input.IsKeyDown(Key.LeftShift) || Gamepad.LeftTrigger > 0.4f;
        _speed = Mathf.MoveTowards(_speed, push * (run ? RunSpeed : WalkSpeed), 6.0f * dt);
        if (push > 0.05f)
        {
            _gesture = Gesture.None;
        }

        _ahead = 0.0f;
        if (push > 0.05f)
        {
            float target = MathF.Atan2(-wanted.X, -wanted.Z) * Mathf.Rad2Deg;
            float turn = MathF.IEEERemainder(target - _facing, 360.0f);
            _ahead = turn;
            _facing += turn * (1.0f - MathF.Exp((alone ? -4.0f : -9.0f) * dt));
        }
        float heading = _facing * Mathf.Deg2Rad;
        CharacterController.Move(_body, new Vector3(-MathF.Sin(heading), 0.0f, -MathF.Cos(heading)), _speed);
        Stand(_body.Position);

        // Running ends at a lower speed than it starts, so she never flickers between the two.
        float running = _clip == _run ? 1.8f : 2.2f;
        Play(_speed > running ? _run : _speed > 0.15f ? _walk : _idle);
        Animation.SetPlaybackSpeed(Self, _clip == _idle ? 1.0f : Mathf.Clamp(_speed / ((_clip == _run ? RunClipSpeed : WalkClipSpeed) * LegScale), 0.5f, 2.0f));
        Gesticulate(dt);
        Carry(dt);

        if (DriveCamera)
        {
            if (alone)
            {
                // Drift round to her front quarter like an operator on foot: slow to start, never fast.
                float behind = MathF.IEEERemainder(_facing + 180.0f - 30.0f - _yaw, 360.0f);
                _orbit = Mathf.MoveTowards(_orbit, Mathf.Clamp(behind * 0.5f, -24.0f, 24.0f), 20.0f * dt);
                _yaw += _orbit * dt;
                _pitch += (-3.0f - _pitch) * (1.0f - MathF.Exp(-0.9f * dt));
            }
            else
            {
                _orbit = 0.0f;
            }
            Follow(dt, alone ? StrollDistance : CameraDistance);
        }
        Glance(dt);
        Blink();
        // Last, on the finished pose. Running feet are down too briefly to be worth holding.
        _feet?.Update(MathF.Max(dt, 0.0001f), dt, Ground, _speed < 2.0f);
    }

    // Her own round of the crossing, kept on the road between the kerbs, and what she does at each stop.
    private static readonly (Vector2 At, Gesture Then)[] Route =
    {
        (new(-1.3f, 7.0f), Gesture.Wave),
        (new(-1.3f, -4.6f), Gesture.LookAround),
        (new(1.5f, -4.6f), Gesture.Stretch),
        (new(1.5f, 7.0f), Gesture.LookAround),
    };

    // Which way to walk on her own; zero while she lingers at a stop.
    private Vector3 Stroll()
    {
        if (_gesture != Gesture.None)
        {
            return Vector3.Zero;
        }
        Vector2 to = Route[_stop].At - new Vector2(_body.Position.X, _body.Position.Z);
        if (to.Length() < 0.25f)
        {
            Begin(Route[_stop].Then);
            _stop = (_stop + 1) % Route.Length;
            return Vector3.Zero;
        }
        to = Vector2.Normalize(to);
        return new Vector3(to.X, 0.0f, to.Y);
    }

    private bool _hurry;
    // Which side of the lead he walks on: 1 is her left.
    private float _flank = 1.0f;

    // Which way to walk to stay beside the lead, and how briskly (1 is full speed).
    private Vector3 Accompany()
    {
        if (_lead == null)
        {
            return Vector3.Zero;
        }
        // When she turns round, her other side is the near one: he takes that instead of running round her.
        Vector3 lead = _lead._body.Position;
        if (Vector3.Distance(Beside(lead, _lead._facing, -_flank), _body.Position) + 0.4f < Vector3.Distance(Beside(lead, _lead._facing, _flank), _body.Position))
        {
            _flank = -_flank;
        }
        Vector3 to = Beside(lead, _lead._facing, _flank) - _body.Position;
        to.Y = 0.0f;
        float away = to.Length();
        // Near enough while she stands: no shuffling after the last few centimetres.
        if (_lead._speed < 0.1f && away < (_speed < 0.05f ? 0.6f : 0.15f))
        {
            return Vector3.Zero;
        }
        // Her own velocity plus a correction, held short of it so he slows down rather than turning back.
        float heading = _lead._facing * Mathf.Deg2Rad;
        float limit = _lead._speed < 0.1f ? WalkSpeed : MathF.Max(0.7f * _lead._speed, away - 0.8f);
        Vector3 pace = new Vector3(-MathF.Sin(heading), 0.0f, -MathF.Cos(heading)) * _lead._speed
                       + to * MathF.Min(1.5f, limit / MathF.Max(away, 0.01f));
        _hurry = pace.Length() > (_hurry ? 1.7f : _lead._speed > 2.0f ? 2.0f : 2.6f);
        return pace / (_hurry ? RunSpeed : WalkSpeed);
    }

    private static Vector3 Beside(Vector3 lead, float facing, float flank)
    {
        float heading = facing * Mathf.Deg2Rad;
        return lead + new Vector3(-MathF.Cos(heading), 0.0f, MathF.Sin(heading)) * (0.95f * flank);
    }

    private void Begin(Gesture gesture)
    {
        _gesture = _lastGesture = gesture;
        _gestureTime = 0.0f;
    }

    // Arm and spine poses added on top of the clip, so she keeps breathing and swaying underneath.
    // Written for a rest pose facing -Z with the right arm along +X; the left arm mirrors it.
    private void Gesticulate(float dt)
    {
        _gestureTime += dt;
        if (_gestureTime > GestureSeconds)
        {
            _gesture = Gesture.None;
            // Left standing by the player, she finds something to do now and then.
            if (!Companion && _speed < 0.05f && _gestureTime > GestureSeconds + 5.0f)
            {
                Begin((Gesture)((int)_lastGesture % 3 + 1));
            }
        }
        float time = _gestureTime;
        float waving = _gesture == Gesture.Wave && time < 2.7f ? 1.0f : 0.0f;
        _waveArm.Step(waving, 9.0f, 0.75f, dt);
        _waveForearm.Step(waving * Smooth(0.08f, 0.2f, time), 10.0f, 0.55f, dt);
        _waveHand.Step(_waveForearm.Value, 11.0f, 0.45f, dt);

        // A stretch starts with a dip, goes up slowly, sways once each way and drops.
        bool stretching = _gesture == Gesture.Stretch;
        _dip.Step(stretching && time < 0.35f ? 1.0f : 0.0f, 9.0f, 0.7f, dt);
        _stretchArms.Step(stretching && time is > 0.3f and < 3.1f ? 1.0f : 0.0f, time < 3.1f ? 4.2f : 6.0f, 0.8f, dt);
        _stretchElbows.Step(_stretchArms.Value, 7.0f, 0.7f, dt);
        _side.Step(stretching && time is > 1.3f and < 3.0f ? MathF.Sin((time - 1.3f) * 3.7f) : 0.0f, 6.0f, 0.8f, dt);

        float wave = _waveArm.Value, fore = _waveForearm.Value, hand = _waveHand.Value;
        float up = _stretchArms.Value, straight = _stretchElbows.Value;
        float beat = time * 10.5f - 1.0f;
        float swing = MathF.Sin(beat) * Smooth(0.35f, 0.7f, time) * waving;
        float drag = MathF.Sin(beat - 0.9f) * Smooth(0.4f, 0.8f, time) * waving;
        // Lifting an arm starts at the collarbone, and the turn that brings the palm round is shared
        // by the whole arm: all of it at one joint wrings the sleeve like a sweet wrapper.
        Pose("J_Bip_R_Shoulder", Turn(0.0f, 0.0f, 13.0f * wave + 28.0f * up - 5.0f * _dip.Value));
        Pose("J_Bip_L_Shoulder", Turn(0.0f, 0.0f, -28.0f * up + 5.0f * _dip.Value + 2.0f * wave));
        float roll = 45.0f * MathF.Max(wave, up);
        Pose("J_Bip_R_UpperArm", Turn(roll, 0.0f, (40.0f + 4.0f * swing) * wave + 112.0f * up));
        Pose("J_Bip_L_UpperArm", Turn(45.0f * up, 0.0f, -112.0f * up));
        float bend = 14.0f * straight + 45.0f * MathF.Max(up - straight, 0.0f);
        Pose("J_Bip_R_LowerArm", Turn(-roll, 0.0f, 0.0f, (76.0f + 15.0f * swing) * fore + bend, roll + 18.0f * MathF.Max(fore, up)));
        Pose("J_Bip_L_LowerArm", Turn(-45.0f * up, 0.0f, 0.0f, -bend, 63.0f * up));
        Pose("J_Bip_R_Hand", Turn(17.0f * MathF.Max(hand, up), 0.0f, 16.0f * drag + 10.0f * (hand - fore)));
        Pose("J_Bip_L_Hand", Turn(17.0f * up, 0.0f, 0.0f));
        for (int i = 0; i < Fingers.Length; ++i)
        {
            // Little finger last, so the hand opens like a fan.
            float late = 1.0f + 0.12f * (i / 3);
            Pose("J_Bip_R_" + Fingers[i], Turn(0.0f, 0.0f, 14.0f * MathF.Max(MathF.Pow(MathF.Max(hand, 0.0f), late), up) + 5.0f * drag));
            Pose("J_Bip_L_" + Fingers[i], Turn(0.0f, 0.0f, -14.0f * up));
        }
    }

    // Her body answering what she is doing: weight, lean, and small wandering that never repeats in step.
    private void Carry(float dt)
    {
        _clock += dt;
        if (dt > 0.0f)
        {
            _lean.Step(Mathf.Clamp((_speed - _lastSpeed) / dt * 1.6f, -9.0f, 9.0f), 7.0f, 0.55f, dt);
            float turning = MathF.IEEERemainder(_facing - _lastFacing, 360.0f) / dt;
            _bank.Step(Mathf.Clamp(turning * _speed * 0.025f, -9.0f, 9.0f), 6.0f, 0.7f, dt);
        }
        _lastSpeed = _speed;
        _lastFacing = _facing;

        float drift = MathF.Sin(_clock * 0.71f) + 0.6f * MathF.Sin(_clock * 1.13f + 1.0f);
        float still = 1.0f - Mathf.Clamp(_speed / 0.8f, 0.0f, 1.0f);
        // Hips go one way and the chest the other; the feet stay put because they are placed afterwards.
        float weight = still * (1.6f * drift + 3.0f * _waveArm.Value + 3.5f * _side.Value);
        float forward = _lean.Value + 6.0f * _dip.Value - 7.0f * _stretchArms.Value;
        float twist = 0.9f * drift + 7.0f * _waveArm.Value + 0.16f * _lookYaw.Value;
        Pose("J_Bip_C_Hips", Turn(-0.25f * _lean.Value, 0.0f, weight));
        Pose("J_Bip_C_Spine", Turn(-0.45f * forward, 0.4f * twist, 0.5f * _bank.Value - 1.1f * weight - 5.0f * _side.Value));
        Pose("J_Bip_C_Chest", Turn(-0.35f * forward, 0.6f * twist, 0.5f * _bank.Value - 0.4f * weight - 6.0f * _side.Value));
    }

    private static float Smooth(float from, float to, float value)
    {
        float t = Mathf.Clamp((value - from) / (to - from), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    // `speed` is roughly how many radians a second it moves at; damping under 1 overshoots a little.
    private struct Spring
    {
        public float Value;
        private float _velocity;

        public void Step(float target, float speed, float damping, float dt)
        {
            for (float left = MathF.Min(dt, 0.25f); left > 0.0f; left -= 1.0f / 120.0f)
            {
                float step = MathF.Min(left, 1.0f / 120.0f);
                _velocity += ((target - Value) * speed * speed - 2.0f * damping * speed * _velocity) * step;
                Value += _velocity * step;
            }
        }
    }

    // Opened out for a gesture; the clips leave them relaxed.
    private static readonly string[] Fingers =
    {
        "Index1", "Index2", "Index3", "Middle1", "Middle2", "Middle3", "Ring1", "Ring2", "Ring3", "Little1", "Little2", "Little3",
    };

    // The engine's leg IK, which holds a planted foot still and follows kerbs. Null until the model loads.
    private FootPlacementAnimator? FindFeet()
    {
        int Joint(string name) => Animation.FindJoint(Self, "J_Bip_" + name);
        FootPlacementLeg Leg(string side) => new(Joint(side + "_UpperLeg"), Joint(side + "_LowerLeg"), Joint(side + "_Foot"), Joint(side + "_ToeBase"), AnkleHeight);
        return Joint("C_Hips") < 0 ? null : new FootPlacementAnimator(Self, Self, new FootPlacementRig(Joint("C_Hips"), Leg("L"), Leg("R")));
    }

    private static GroundContact? Ground(Vector3 at)
    {
        RaycastHit hit = Physics.Raycast(at + new Vector3(0.0f, 0.3f, 0.0f), -Vector3.UnitY, 0.9f);
        return hit.DidHit ? new GroundContact(hit.Position, hit.Normal) : null;
    }

    private void Stand(Vector3 at) => Self.SetTransform(at, new Vector3(0.0f, FacesPlusZ ? _facing + 180.0f : _facing, 0.0f), Self.Scale);

    // A model facing the other way is the same pose turned half round, which flips the turn's X and Z.
    private void Pose(string joint, Quaternion turn)
        => Animation.SetJointOffset(Self, joint, FacesPlusZ ? new Quaternion(-turn.X, turn.Y, -turn.Z, turn.W) : turn);

    // Degrees; the twist about X comes first, then Y, then Z.
    private static Quaternion Turn(float x, float y, float z)
        => Quaternion.CreateFromAxisAngle(Vector3.UnitZ, z * Mathf.Deg2Rad)
           * Quaternion.CreateFromAxisAngle(Vector3.UnitY, y * Mathf.Deg2Rad)
           * Quaternion.CreateFromAxisAngle(Vector3.UnitX, x * Mathf.Deg2Rad);

    // The same, but with the bone rolled back by `unroll` first, for a bend below an already rolled joint.
    private static Quaternion Turn(float unroll, float x, float y, float z, float roll)
        => Turn(unroll, 0.0f, 0.0f) * Turn(x, y, z) * Turn(roll, 0.0f, 0.0f);

    /// <summary>A composed photo: where she stands, the frame of the clip she holds, and the lens.</summary>
    private readonly record struct Shot(Vector3 Stand, float Facing, bool Walking, float ClipTime, float HeadTilt,
        Vector3 Eye, Vector3 Target, float Fov, float Aperture);

    // Keys 1 to 4; 0 returns to play.
    private static readonly Shot[] Shots =
    {
        new(new(-1.3f, 0.0f, 5.2f), 172.0f, true, 0.22f, 0.0f, new(-1.9f, 0.7f, 9.0f), new(-0.9f, 1.18f, 4.0f), 36.0f, 0.0f),
        new(new(-2.2f, 0.0f, 6.2f), 200.0f, false, 2.0f, 6.0f, new(-2.75f, 1.38f, 7.45f), new(-2.03f, 1.4f, 6.2f), 32.0f, 2.8f),
        new(new(-1.2f, 0.0f, 3.6f), 14.0f, true, 0.7f, 0.0f, new(-2.6f, 1.5f, 10.4f), new(0.6f, 3.0f, -6.0f), 52.0f, 0.0f),
        new(new(-0.9f, 0.0f, -4.6f), -14.0f, true, 0.22f, 0.0f, new(0.5f, 0.45f, -8.2f), new(-1.9f, 1.9f, 0.5f), 46.0f, 0.0f),
    };

    private void ChooseShot()
    {
        int wanted = _shot;
        for (int i = 0; i < Shots.Length; ++i)
        {
            wanted = Input.IsKeyPressed(Key.Num1 + i) ? i : wanted;
        }
        wanted = Input.IsKeyPressed(Key.Num0) ? -1 : wanted;
        if (wanted == _shot || !(DriveCamera || Companion))
        {
            return;
        }
        _shot = wanted;
        _untouched = 0.0f;
        if (_shot < 0 && Companion)
        {
            _clip = -1;
            return;
        }
        ComponentAccess lens = Companion ? default : _camera.Component("Camera");
        if (_shot < 0)
        {
            Camera.SetPerspective(_camera, 42.0f);
            lens.SetBool("depth_of_field", false);
            _clip = -1;
            return;
        }

        Shot shot = Shots[_shot];
        if (Companion)
        {
            // Beside her, out of step.
            shot = shot with { Stand = Beside(shot.Stand, shot.Facing, 1.0f), ClipTime = shot.ClipTime + 0.5f };
        }
        _facing = shot.Facing;
        _speed = 0.0f;
        _lookYaw = _lookPitch = _eyeYaw = _eyePitch = _lean = _bank = default;
        _waveArm = _waveForearm = _waveHand = _stretchArms = _stretchElbows = _dip = _side = default;
        _lastSpeed = 0.0f;
        _lastFacing = _facing;
        _clock = 0.0f;
        _feet?.Clear();
        CharacterController.Move(_body, Vector3.Zero, 0.0f);
        _body.Position = shot.Stand + new Vector3(0.0f, 0.05f, 0.0f);
        Stand(shot.Stand);
        _clip = shot.Walking ? _walk : _idle;
        Animation.SetClip(Self, _clip);
        Animation.SetTime(Self, shot.ClipTime);
        Animation.SetPlaybackSpeed(Self, 0.0f);
        Animation.SetMorphWeight(Self, "blink", 0.0f);
        _gesture = Gesture.None;
        Gesticulate(0.0f);
        Carry(0.0f);

        if (Companion)
        {
            return;
        }
        Vector3 view = Vector3.Normalize(shot.Target - shot.Eye);
        Camera.SetPosition(_camera, shot.Eye);
        Camera.SetYawPitch(_camera, MathF.Atan2(-view.X, -view.Z) * Mathf.Rad2Deg, MathF.Asin(view.Y) * Mathf.Rad2Deg);
        Camera.SetPerspective(_camera, shot.Fov);
        lens.SetBool("depth_of_field", shot.Aperture > 0.0f);
        if (shot.Aperture > 0.0f)
        {
            lens.SetFloat("aperture", shot.Aperture);
            lens.SetFloat("focus_distance", Vector3.Dot(shot.Stand + new Vector3(0.0f, 1.45f, 0.0f) - shot.Eye, view));
        }
    }

    private void Play(int clip)
    {
        if (clip != _clip)
        {
            Animation.CrossFade(Self, clip, _clip < 0 ? 0.0f : 0.28f);
            _clip = clip;
        }
    }

    private void Follow(float dt, float reach)
    {
        float yaw = _yaw * Mathf.Deg2Rad;
        float pitch = _pitch * Mathf.Deg2Rad;
        Vector3 back = new(MathF.Sin(yaw) * MathF.Cos(pitch), -MathF.Sin(pitch), MathF.Cos(yaw) * MathF.Cos(pitch));
        Vector3 pivot = Self.Position + new Vector3(0.0f, CameraHeight, 0.0f);
        // Locked to her along the ground: physics moves her by the previous frame's time, so easing after
        // her with this frame's shakes her in the picture whenever the two differ. Only kerbs are eased.
        _pivot = pivot with { Y = MathF.Abs(pivot.Y - _pivot.Y) > 1.0f ? pivot.Y : Mathf.Lerp(_pivot.Y, pivot.Y, 1.0f - MathF.Exp(-9.0f * dt)) };
        // Stay on the player's side of walls: in at once, back out gently.
        RaycastHit hit = Physics.SphereCast(_pivot + back * 0.5f, back, 0.15f, reach - 0.5f);
        bool wall = hit.DidHit && hit.Entity.Id != _companion?._body.Id;
        float room = wall ? 0.5f + hit.Fraction * (reach - 0.5f) : reach;
        _distance = wall && room < _distance ? room : Mathf.MoveTowards(_distance, room, 1.5f * dt);
        Camera.SetPosition(_camera, _pivot + back * _distance);
        Camera.SetYawPitch(_camera, _yaw, _pitch);
    }

    // Head and neck share a turn toward the viewer, if the viewer is roughly in front of her.
    private void Glance(float dt)
    {
        Vector2 target = Vector2.Zero;
        Entity camera = Camera.Main;
        if (_gesture == Gesture.LookAround && _shot < 0)
        {
            target = new Vector2(48.0f * MathF.Sin(_gestureTime * 1.85f), 5.0f);
        }
        else if (MathF.Abs(_ahead) > 12.0f && _shot < 0)
        {
            // Into the turn, before the body gets there.
            target = new Vector2(Mathf.Clamp(_ahead, -55.0f, 55.0f), 0.0f);
        }
        else if (camera.IsValid)
        {
            Vector3 to = camera.Position - (Self.Position + new Vector3(0.0f, 1.45f, 0.0f));
            float side = MathF.IEEERemainder(MathF.Atan2(-to.X, -to.Z) * Mathf.Rad2Deg - _facing, 360.0f);
            if (to.Length() < 5.0f && MathF.Abs(side) < 80.0f)
            {
                float lift = MathF.Atan2(to.Y, MathF.Sqrt(to.X * to.X + to.Z * to.Z)) * Mathf.Rad2Deg;
                target = new Vector2(Mathf.Clamp(side, -50.0f, 50.0f), Mathf.Clamp(lift, -15.0f, 20.0f));
            }
        }
        _lookYaw.Step(target.X, 6.0f, 0.75f, dt);
        _lookPitch.Step(target.Y, 6.0f, 0.75f, dt);
        // The chest has already taken a share of the turn.
        Quaternion half = Quaternion.CreateFromYawPitchRoll(_lookYaw.Value * 0.38f * Mathf.Deg2Rad, _lookPitch.Value * 0.45f * Mathf.Deg2Rad, 0.0f);
        Pose("J_Bip_C_Neck", half);
        float tilt = _shot >= 0 ? Shots[_shot].HeadTilt * Mathf.Deg2Rad : 0.0f;
        Pose("J_Bip_C_Head", half * Quaternion.CreateFromAxisAngle(Vector3.UnitZ, tilt));

        // The eyes jump to the target and give the turn back as the head catches up. Between jumps
        // they flick about a little, as eyes do.
        float flick = MathF.Floor(_clock * 0.8f);
        _eyeYaw.Step(target.X - 0.92f * _lookYaw.Value + 3.0f * MathF.Sin(flick * 12.9898f), 26.0f, 0.9f, dt);
        _eyePitch.Step(target.Y - 0.9f * _lookPitch.Value + 2.0f * MathF.Sin(flick * 78.233f), 26.0f, 0.9f, dt);
        float up = EyeTurn(_eyePitch.Value, 10.0f);
        Pose("J_Adj_L_FaceEye", Eye(EyeTurn(_eyeYaw.Value, _eyeYaw.Value > 0.0f ? 12.0f : 8.0f), up));
        Pose("J_Adj_R_FaceEye", Eye(EyeTurn(_eyeYaw.Value, _eyeYaw.Value > 0.0f ? 8.0f : 12.0f), up));
    }

    // Eases into the limit her VRM file gives the eyes, reaching most of it at 30 degrees off centre.
    private static float EyeTurn(float degrees, float limit) => limit * MathF.Tanh(degrees / 25.0f);

    private static Quaternion Eye(float yaw, float pitch)
        => Quaternion.CreateFromYawPitchRoll(yaw * Mathf.Deg2Rad, pitch * Mathf.Deg2Rad, 0.0f);

    private void Blink()
    {
        float now = Time.TotalTime;
        float phase = (now - _nextBlink) / 0.16f;
        Animation.SetMorphWeight(Self, "blink", phase is > 0.0f and < 1.0f ? MathF.Sin(phase * MathF.PI) : 0.0f);
        if (phase >= 1.0f)
        {
            _nextBlink = now + 2.0f + 3.0f * MathF.Abs(MathF.Sin(now * 12.9898f + _clock));
        }
    }
}
