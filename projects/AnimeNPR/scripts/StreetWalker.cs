using System;
using System.Numerics;
using AetherCore;

namespace AetherGame;

/// <summary>
/// The demo's player: a third-person walk around the corner. WASD or left stick to move, Shift to
/// hurry, mouse or right stick to look. She blinks, and glances at the camera when it is near.
/// Until someone takes the controls she strolls round the crossing herself, waving and stretching.
/// Attach to the character model's root.
/// </summary>
public sealed class StreetWalker : EntityScript
{
    // Ground the walk clip covers per second at normal speed, so feet do not slide.
    private const float ClipSpeed = 1.35f;
    private const float Radius = 0.25f;
    private const float HalfHeight = 0.5f;

    public float WalkSpeed = 1.45f;
    public float HurrySpeed = 2.6f;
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

    private Entity _body;
    private Entity _camera;
    private float _yaw = 180.0f;
    private float _pitch = -6.0f;
    private float _facing;
    private float _speed;
    private float _nextBlink = 1.5f;
    private Vector2 _look;
    private Vector3 _pivot;
    private float _distance;
    private float _orbit;
    private int _idle = -1;
    private int _walk = -1;
    private int _clip = -1;
    private int _shot = -1;

    private enum Gesture { None, Wave, LookAround, Stretch }

    private const float GestureSeconds = 3.4f;
    // The leg of her route she hurries along: the one leading to this stop.
    private const int HurryLeg = 3;
    private float _untouched = float.MaxValue;
    private int _stop;
    private Gesture _gesture;
    private Gesture _lastGesture;
    private float _gestureTime;
    private float _wave;
    private float _stretch;
    private float _run;
    // The idle clip stands leaning back on bent knees; this much of the correction is on.
    private float _upright;

    public override void OnAttach()
    {
        // A controller never turns, so it walks on its own entity and the model follows.
        _body = World.Create();
        _body.Name = "Lead Body";
        _body.AddTransform();
        _body.Position = Self.Position;
        CharacterController.Add(_body, Radius, HalfHeight);
        // Already on her way to the first stop, seen from her front quarter.
        Vector2 way = Route[0].At - new Vector2(Self.Position.X, Self.Position.Z);
        _facing = MathF.Atan2(-way.X, -way.Y) * Mathf.Rad2Deg;
        _yaw = _facing + 180.0f - 35.0f;
        _pivot = Self.Position + new Vector3(0.0f, CameraHeight, 0.0f);
        _distance = StrollDistance;
        if (DriveCamera)
        {
            _camera = Camera.CreateFree(Self.Position + new Vector3(0.0f, CameraHeight, CameraDistance), 42.0f);
            Camera.SetMain(_camera);
            Input.CursorLockRequested = true;
        }
    }

    public override void OnDetach()
    {
        if (DriveCamera)
        {
            Input.CursorLockRequested = false;
        }
    }

    public override void OnUpdate(float dt)
    {
        if (_walk < 0)
        {
            _idle = Animation.AddClip(Self, "project://animations/MixamoHumanoid_mixamo.com.anim");
            _walk = Animation.AddClip(Self, "project://animations/MixamoHumanoid_Walk.anim", lockRoot: true);
            if (_walk < 0)
            {
                return;
            }
            Animation.Compile(Self);
        }

        ChooseShot();
        if (_shot >= 0)
        {
            Glance(dt);
            return;
        }

        Vector2 look = Input.MouseDelta * 0.09f + Gamepad.RightStick * new Vector2(150.0f, -110.0f) * dt;
        Vector2 input = new Vector2(Input.GetAxisRaw(Key.A, Key.D), Input.GetAxisRaw(Key.S, Key.W)) + Gamepad.LeftStick;
        _untouched = input.Length() > 0.05f || look.Length() > 0.05f ? 0.0f : _untouched + dt;
        bool alone = _untouched >= AloneAfter;

        _yaw -= look.X;
        _pitch = Mathf.Clamp(_pitch - look.Y, -35.0f, 40.0f);
        float yaw = _yaw * Mathf.Deg2Rad;
        Vector3 forward = new(-MathF.Sin(yaw), 0.0f, -MathF.Cos(yaw));
        Vector3 right = new(-forward.Z, 0.0f, forward.X);
        Vector3 wanted = alone ? Stroll() : forward * input.Y + right * input.X;
        float push = MathF.Min(wanted.Length(), 1.0f);
        bool hurry = alone ? _stop == HurryLeg : Input.IsKeyDown(Key.LeftShift) || Gamepad.LeftTrigger > 0.4f;
        _speed = Mathf.MoveTowards(_speed, push * (hurry ? HurrySpeed : WalkSpeed), 6.0f * dt);
        if (push > 0.05f)
        {
            _gesture = Gesture.None;
        }

        if (push > 0.05f)
        {
            float target = MathF.Atan2(-wanted.X, -wanted.Z) * Mathf.Rad2Deg;
            float turn = MathF.IEEERemainder(target - _facing, 360.0f);
            _facing += turn * (1.0f - MathF.Exp((alone ? -4.0f : -9.0f) * dt));
        }
        float heading = _facing * Mathf.Deg2Rad;
        CharacterController.Move(_body, new Vector3(-MathF.Sin(heading), 0.0f, -MathF.Cos(heading)), _speed);
        Stand(_body.Position);

        Play(_speed > 0.15f ? _walk : _idle);
        Animation.SetPlaybackSpeed(Self, _clip == _walk ? Mathf.Clamp(_speed / ClipSpeed, 0.5f, 2.0f) : 1.0f);
        Gesticulate(dt);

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
            Log.Info($"Lead reached stop {_stop}"); // The gauntlet's proof that the game's scripts run.
            _stop = (_stop + 1) % Route.Length;
            return Vector3.Zero;
        }
        to = Vector2.Normalize(to);
        return new Vector3(to.X, 0.0f, to.Y);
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
            if (_speed < 0.05f && _gestureTime > GestureSeconds + 5.0f)
            {
                Begin((Gesture)((int)_lastGesture % 3 + 1));
            }
        }
        float ease = 1.0f - MathF.Exp(-6.0f * dt);
        float time = _gestureTime;
        _wave += ((_gesture == Gesture.Wave ? 1.0f : 0.0f) - _wave) * ease;
        _stretch += ((_gesture == Gesture.Stretch ? 1.0f : 0.0f) - _stretch) * ease * 0.6f;
        _run += (Mathf.Clamp((_speed - WalkSpeed) / (HurrySpeed - WalkSpeed), 0.0f, 1.0f) - _run) * ease;

        _upright += ((_clip == _idle ? 1.0f : 0.0f) - _upright) * ease;

        float swing = 20.0f * MathF.Sin(time * 11.0f);
        // Hanging arms are held clear of a wide coat; the forearm twist turns raised palms forward.
        float clear = Mathf.Lerp(10.0f, 15.0f, _upright) * (1.0f - _stretch);
        Pose("J_Bip_R_UpperArm", Turn(0.0f, 0.0f, 78.0f * _wave + 150.0f * _stretch + clear * (1.0f - _wave)));
        Pose("J_Bip_R_LowerArm", Turn(80.0f * (_wave + _stretch) + 10.0f * _run, 45.0f * _run, (68.0f + swing) * _wave + 25.0f * _stretch + 18.0f * _run));
        Pose("J_Bip_L_UpperArm", Turn(0.0f, 0.0f, -150.0f * _stretch - clear));
        Pose("J_Bip_L_LowerArm", Turn(80.0f * _stretch + 10.0f * _run, -45.0f * _run, -25.0f * _stretch - 18.0f * _run));
        Pose("J_Bip_C_Spine", Turn(-7.0f * _run + 6.0f * _stretch - 5.0f * _upright, 0.0f, 5.0f * _stretch * MathF.Sin(time * 1.6f)));
        Pose("J_Bip_C_UpperChest", Turn(-4.0f * _upright, 0.0f, 0.0f));
        // Per leg, hip + knee + foot come to nothing, so the soles stay flat and level.
        Pose("J_Bip_L_UpperLeg", Turn(-5.0f * _upright, 0.0f, 0.0f));
        Pose("J_Bip_L_LowerLeg", Turn(10.0f * _upright, 0.0f, 0.0f));
        Pose("J_Bip_L_Foot", Turn(-5.0f * _upright, 0.0f, 0.0f));
        Pose("J_Bip_R_UpperLeg", Turn(-7.0f * _upright, 0.0f, 0.0f));
        Pose("J_Bip_R_LowerLeg", Turn(16.0f * _upright, 0.0f, 0.0f));
        Pose("J_Bip_R_Foot", Turn(-9.0f * _upright, 0.0f, 0.0f));
    }

    // Straightening the idle's knees puts her feet 18 mm lower.
    private void Stand(Vector3 at) => Self.SetTransform(at + new Vector3(0.0f, 0.018f * _upright, 0.0f), new Vector3(0.0f, FacesPlusZ ? _facing + 180.0f : _facing, 0.0f), Self.Scale);

    // A model facing the other way is the same pose turned half round, which flips the turn's X and Z.
    private void Pose(string joint, Quaternion turn)
        => Animation.SetJointOffset(Self, joint, FacesPlusZ ? new Quaternion(-turn.X, turn.Y, -turn.Z, turn.W) : turn);

    // Degrees; the twist about X comes first, then Y, then Z.
    private static Quaternion Turn(float x, float y, float z)
        => Quaternion.CreateFromAxisAngle(Vector3.UnitZ, z * Mathf.Deg2Rad)
           * Quaternion.CreateFromAxisAngle(Vector3.UnitY, y * Mathf.Deg2Rad)
           * Quaternion.CreateFromAxisAngle(Vector3.UnitX, x * Mathf.Deg2Rad);

    /// <summary>A composed photo: where she stands, the frame of the clip she holds, and the lens.</summary>
    private readonly record struct Shot(Vector3 Stand, float Facing, bool Walking, float ClipTime, float HeadTilt,
        Vector3 Eye, Vector3 Target, float Fov, float Aperture);

    // Keys 1 to 4; 0 returns to play.
    private static readonly Shot[] Shots =
    {
        new(new(-1.3f, 0.0f, 5.2f), 172.0f, true, 0.22f, 0.0f, new(-1.9f, 0.7f, 9.0f), new(-0.9f, 1.18f, 4.0f), 36.0f, 0.0f),
        new(new(-2.2f, 0.0f, 6.2f), 200.0f, false, 2.0f, 6.0f, new(-2.75f, 1.38f, 7.45f), new(-2.36f, 1.4f, 6.2f), 32.0f, 2.8f),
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
        if (wanted == _shot || !DriveCamera)
        {
            return;
        }
        _shot = wanted;
        ComponentAccess lens = _camera.Component("Camera");
        _untouched = 0.0f;
        if (_shot < 0)
        {
            Camera.SetPerspective(_camera, 42.0f);
            lens.SetBool("depth_of_field", false);
            _clip = -1;
            return;
        }

        Shot shot = Shots[_shot];
        _facing = shot.Facing;
        _speed = 0.0f;
        _look = Vector2.Zero;
        CharacterController.Move(_body, Vector3.Zero, 0.0f);
        _body.Position = shot.Stand + new Vector3(0.0f, 0.05f, 0.0f);
        _upright = shot.Walking ? 0.0f : 1.0f;
        Stand(shot.Stand);
        _clip = shot.Walking ? _walk : _idle;
        Animation.SetClip(Self, _clip);
        Animation.SetTime(Self, shot.ClipTime);
        Animation.SetPlaybackSpeed(Self, 0.0f);
        Animation.SetMorphWeight(Self, "blink", 0.0f);
        _gesture = Gesture.None;
        _wave = _stretch = _run = 0.0f;
        Gesticulate(0.0f);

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
        float room = hit.DidHit ? 0.5f + hit.Fraction * (reach - 0.5f) : reach;
        _distance = hit.DidHit && room < _distance ? room : Mathf.MoveTowards(_distance, room, 1.5f * dt);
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
        _look = Vector2.Lerp(_look, target, 1.0f - MathF.Exp(-5.0f * dt));
        Quaternion half = Quaternion.CreateFromYawPitchRoll(_look.X * 0.45f * Mathf.Deg2Rad, _look.Y * 0.45f * Mathf.Deg2Rad, 0.0f);
        Pose("J_Bip_C_Neck", Turn(6.0f * _upright, 0.0f, 0.0f) * half);
        float tilt = _shot >= 0 ? Shots[_shot].HeadTilt * Mathf.Deg2Rad : 0.0f;
        Pose("J_Bip_C_Head", half * Quaternion.CreateFromAxisAngle(Vector3.UnitZ, tilt));
    }

    private void Blink()
    {
        float now = Time.TotalTime;
        float phase = (now - _nextBlink) / 0.16f;
        Animation.SetMorphWeight(Self, "blink", phase is > 0.0f and < 1.0f ? MathF.Sin(phase * MathF.PI) : 0.0f);
        if (phase >= 1.0f)
        {
            _nextBlink = now + 2.0f + 3.0f * MathF.Abs(MathF.Sin(now * 12.9898f));
        }
    }
}
