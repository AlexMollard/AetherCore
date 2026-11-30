using System;
using System.Collections.Generic;
using System.Numerics;

namespace AetherCore;

/// <summary>A three-joint leg and optional toe, with ankle-to-sole height in model metres.</summary>
public readonly record struct FootPlacementLeg(int Hip, int Knee, int Ankle, int Toe, float SoleHeight = .08f)
{
    /// <summary>Optional shoe sole support points in the ankle joint's local space, measured at bind pose.</summary>
    public Vector3[]? SolePoints { get; init; }
    /// <summary>Skinned shoe hull vertices; each influence is authored in its joint's bind-local space.</summary>
    public FootPlacementSoleVertex[]? SoleVertices { get; init; }
}

public readonly record struct FootPlacementInfluence(int Joint, Vector3 Position, float Weight, int Anchor);
public readonly record struct FootPlacementSoleVertex(FootPlacementInfluence[] Influences);

/// <summary>A walkable world-space surface point and its outward normal.</summary>
public readonly record struct GroundContact(Vector3 Position, Vector3 Normal);

/// <summary>Skeleton indices resolved once after the model loads. Distances are world metres.</summary>
public sealed class FootPlacementRig
{
    public int Pelvis { get; }
    public FootPlacementLeg[] Legs { get; }
    public float MaximumStep { get; init; } = .4f;
    public float MaximumPelvisOffset { get; init; } = .22f;
    public FootPlacementRig(int pelvis, params FootPlacementLeg[] legs)
    {
        Pelvis = pelvis;
        Legs = (FootPlacementLeg[])(legs ?? throw new ArgumentNullException(nameof(legs))).Clone();
        if (legs.Length == 0 || legs.Length > 8) throw new ArgumentOutOfRangeException(nameof(legs));
    }
}

/// <summary>
/// Post-animation two-bone IK with stance locking and pelvis compensation. Sample the uncorrected
/// pose each frame, then apply the returned model-space globals to every mesh of this skeleton.
/// Each actor owns one solver. Update reuses its buffers and never changes simulation position.
/// </summary>
public sealed class FootPlacement
{
    private struct ContactState
    {
        public bool Planted;
        public float Weight;
        public Vector3 Anchor, Target, Normal, PlantHeading;
    }
    private struct CachedSoleVertex
    {
        public Vector3[] BaseWorld;
        public byte[] Anchors;
        public bool MetadataValid;
        public int MinimumJoint, MaximumJoint;
        public bool Usable;
        public float TotalWeight;
    }
    private readonly FootPlacementRig rig;
    private readonly FootPlacementLeg[] legs;
    private readonly int[] consumedJoints;
    private readonly CachedSoleVertex[][] cachedSoles;
    private readonly ContactState[] contacts;
    private readonly JointPoseOverride[] output;
    private readonly Vector3[] targets, normals;
    private readonly bool[] valid;
    private Vector3 previousRoot, previousHeading;
    private bool initialized;
    private float pelvisOffset, turnReleaseRemaining;

    public FootPlacement(FootPlacementRig rig)
    {
        this.rig = rig ?? throw new ArgumentNullException(nameof(rig));
        legs = (FootPlacementLeg[])rig.Legs.Clone();
        cachedSoles = new CachedSoleVertex[legs.Length][];
        HashSet<int> consumed = new() { rig.Pelvis };
        for (int i = 0; i < legs.Length; i++)
        {
            FootPlacementLeg leg = legs[i];
            consumed.Add(leg.Hip); consumed.Add(leg.Knee); consumed.Add(leg.Ankle); consumed.Add(leg.Toe);
            if (leg.SolePoints is { Length: > 96 } || leg.SoleVertices is { Length: > 96 })
                throw new ArgumentOutOfRangeException(nameof(rig), "A foot supports at most 96 sole points or skinned vertices");
            FootPlacementSoleVertex[]? vertices = leg.SoleVertices == null ? null : (FootPlacementSoleVertex[])leg.SoleVertices.Clone();
            cachedSoles[i] = vertices == null ? Array.Empty<CachedSoleVertex>() : new CachedSoleVertex[vertices.Length];
            if (vertices != null)
            {
                for (int vertex = 0; vertex < vertices.Length; vertex++)
                {
                    FootPlacementInfluence[] influences = vertices[vertex].Influences;
                    if (influences == null || influences.Length is 0 or > 4)
                        throw new ArgumentOutOfRangeException(nameof(rig), "A sole vertex needs one to four skin influences");
                    vertices[vertex] = new FootPlacementSoleVertex((FootPlacementInfluence[])influences.Clone());
                    ref CachedSoleVertex cached = ref cachedSoles[i][vertex];
                    cached.BaseWorld = new Vector3[influences.Length];
                    cached.Anchors = new byte[influences.Length];
                    cached.MetadataValid = true;
                    cached.MinimumJoint = int.MaxValue; cached.MaximumJoint = int.MinValue;
                    for (int influenceIndex = 0; influenceIndex < influences.Length; influenceIndex++)
                    {
                        FootPlacementInfluence influence = influences[influenceIndex];
                        consumed.Add(influence.Joint);
                        cached.MinimumJoint = Math.Min(cached.MinimumJoint, influence.Joint);
                        cached.MaximumJoint = Math.Max(cached.MaximumJoint, influence.Joint);
                        if (!float.IsFinite(influence.Weight) || influence.Weight < 0 || !Finite(influence.Position))
                        { cached.MetadataValid = false; continue; }
                        // Zero weights still validate their joint/position, but never consume an anchor.
                        if (influence.Weight == 0) continue;
                        if (influence.Anchor == leg.Hip) cached.Anchors[influenceIndex] = 0;
                        else if (influence.Anchor == leg.Knee) cached.Anchors[influenceIndex] = 1;
                        else if (influence.Anchor == leg.Ankle) cached.Anchors[influenceIndex] = 2;
                        else { cached.MetadataValid = false; continue; }
                        cached.TotalWeight += influence.Weight;
                    }
                }
            }
            legs[i] = leg with { SolePoints = leg.SolePoints == null ? null : (Vector3[])leg.SolePoints.Clone(), SoleVertices = vertices };
        }
        consumedJoints = new int[consumed.Count];
        consumed.CopyTo(consumedJoints);
        contacts = new ContactState[legs.Length];
        targets = new Vector3[legs.Length];
        normals = new Vector3[legs.Length];
        valid = new bool[legs.Length];
        output = new JointPoseOverride[1 + legs.Length * 3];
    }

    public void Reset()
    {
        Array.Clear(contacts);
        initialized = false;
        pelvisOffset = 0;
        turnReleaseRemaining = 0;
    }

    public ReadOnlySpan<JointPoseOverride> Update(ReadOnlySpan<Matrix4x4> pose, Matrix4x4 modelToWorld,
        float deltaTime, Func<Vector3, GroundContact?> ground, bool enabled = true)
    {
        if (ground == null || !float.IsFinite(deltaTime) || deltaTime <= 0 || !Affine(modelToWorld)
            || !Matrix4x4.Invert(modelToWorld, out Matrix4x4 worldToModel) || !Finite(worldToModel)
            || !Index(rig.Pelvis, pose.Length) || !Finite(pose[rig.Pelvis])
            || !float.IsFinite(rig.MaximumStep) || rig.MaximumStep <= 0
            || !float.IsFinite(rig.MaximumPelvisOffset) || rig.MaximumPelvisOffset < 0)
        {
            Reset();
            return ReadOnlySpan<JointPoseOverride>.Empty;
        }
        foreach (int joint in consumedJoints)
        {
            if (Index(joint, pose.Length) && !Affine(pose[joint]))
            {
                Reset();
                return ReadOnlySpan<JointPoseOverride>.Empty;
            }
        }
        Vector3 root = modelToWorld.Translation;
        if (initialized && Vector3.DistanceSquared(root, previousRoot) > .8f * .8f) Reset();
        float dt = MathF.Min(deltaTime, .1f), response = 1 - MathF.Exp(-18 * dt);
        Vector3 heading = HeadingOf(modelToWorld);
        // A planted foot must not stay behind its hip during a stationary turn. Replant only
        // after facing settles, while terrain contact continues to run throughout the turn.
        turnReleaseRemaining = initialized && Vector3.DistanceSquared(heading, previousHeading) > .0001f * .0001f
            ? .12f : MathF.Max(0, turnReleaseRemaining - dt);
        previousRoot = root;
        previousHeading = heading;
        initialized = true;
        float soleScale = Vector3.TransformNormal(Vector3.UnitY, modelToWorld).Length();
        float desiredPelvis = 0;
        bool any = false;
        for (int i = 0; i < legs.Length; i++)
        {
            valid[i] = false;
            FootPlacementLeg leg = legs[i];
            ref ContactState state = ref contacts[i];
            if (!Index(leg.Hip, pose.Length) || !Index(leg.Knee, pose.Length) || !Index(leg.Ankle, pose.Length)
                || !Finite(pose[leg.Hip]) || !Finite(pose[leg.Knee]) || !Finite(pose[leg.Ankle])
                || !float.IsFinite(leg.SoleHeight) || leg.SoleHeight < 0)
            {
                state = default;
                continue;
            }
            Vector3 ankle = (pose[leg.Ankle] * modelToWorld).Translation;
            Vector3 hipPosition = (pose[leg.Hip] * modelToWorld).Translation;
            Vector3 kneePosition = (pose[leg.Knee] * modelToWorld).Translation;
            float upperLength = Vector3.Distance(hipPosition, kneePosition), lowerLength = Vector3.Distance(kneePosition, ankle);
            if (!Finite(ankle) || !float.IsFinite(upperLength) || !float.IsFinite(lowerLength)
                || !float.IsFinite(upperLength * upperLength + lowerLength * lowerLength)
                || upperLength < .0001f || lowerLength < .0001f)
            {
                state = default;
                continue;
            }
            float sole = leg.SoleHeight * soleScale;
            float clearance = MathF.Max(0, ankle.Y - root.Y - sole);
            float contactWeight = enabled ? 1 - SmoothStep(.025f, .13f, clearance) : 0;
            // Also release after three accumulated degrees if each frame's turn was below the noise threshold.
            bool turning = turnReleaseRemaining > 0 || state.Planted && Vector3.DistanceSquared(heading, state.PlantHeading) > .00274f;
            if (state.Planted && (turning || contactWeight < .25f || HorizontalDistanceSquared(ankle, state.Anchor) > .3f * .3f)) state.Planted = false;
            Vector3 probe = state.Planted ? state.Anchor : ankle;
            GroundContact? hit = enabled ? ground(probe) : null;
            bool hasGround = TrySurface(hit, root.Y, rig.MaximumStep, out GroundContact surface);
            if (hasGround)
            {
                GroundContact groundHit = surface;
                Vector3 target = new(probe.X, groundHit.Position.Y + sole + clearance, probe.Z);
                state.Normal = groundHit.Normal;
                if (!state.Planted && !turning && contactWeight > .65f)
                {
                    state.Anchor = target;
                    state.PlantHeading = heading;
                    state.Planted = true;
                }
                state.Target = target;
            }
            else if (enabled)
            {
                contactWeight = 0;
                state.Planted = false;
            }
            state.Weight += (contactWeight - state.Weight) * response;
            if (state.Weight < .001f)
            {
                state.Weight = 0;
                continue;
            }
            // The base animation's lift stays intact; only stance feet lock to the ground.
            targets[i] = Vector3.Lerp(ankle, state.Target, state.Weight);
            normals[i] = Vector3.Normalize(Vector3.Lerp(Vector3.UnitY, state.Normal, state.Weight));
            valid[i] = true;
            any = true;
            desiredPelvis = MathF.Min(desiredPelvis, (state.Target.Y - ankle.Y) * state.Weight);
        }
        if (!any)
        {
            pelvisOffset = 0;
            return ReadOnlySpan<JointPoseOverride>.Empty;
        }
        desiredPelvis = Math.Clamp(desiredPelvis, -rig.MaximumPelvisOffset, rig.MaximumPelvisOffset);
        pelvisOffset += (desiredPelvis - pelvisOffset) * (1 - MathF.Exp(-12 * dt));
        Vector3 pelvisShift = new(0, pelvisOffset, 0);
        Matrix4x4 pelvis = pose[rig.Pelvis] * modelToWorld;
        pelvis.Translation += pelvisShift;
        int count = 0;
        Matrix4x4 pelvisModel = pelvis * worldToModel;
        if (!Affine(pelvisModel))
        {
            Reset();
            return ReadOnlySpan<JointPoseOverride>.Empty;
        }
        output[count++] = new JointPoseOverride { Joint = rig.Pelvis, Transform = CanonicalAffine(pelvisModel) };
        for (int i = 0; i < legs.Length; i++)
        {
            if (!valid[i]) continue;
            FootPlacementLeg leg = legs[i];
            Matrix4x4 hipMatrix = pose[leg.Hip] * modelToWorld;
            Matrix4x4 kneeMatrix = pose[leg.Knee] * modelToWorld;
            Matrix4x4 ankleMatrix = pose[leg.Ankle] * modelToWorld;
            Vector3 oldHip = hipMatrix.Translation, oldKnee = kneeMatrix.Translation, oldAnkle = ankleMatrix.Translation;
            float upper = Vector3.Distance(oldHip, oldKnee), lower = Vector3.Distance(oldKnee, oldAnkle);
            if (upper < .0001f || lower < .0001f) continue;
            Vector3 hip = oldHip + pelvisShift, target = targets[i];
            // A rigid foot can straddle two terrain triangles or a stair edge. Probe its toe
            // as well as its ankle so tilting to one triangle cannot drive the other end under it.
            Vector3 normal = normals[i];
            float angle = MathF.Acos(Math.Clamp(normal.Y, -1, 1));
            if (angle > .61f) normal = Vector3.Normalize(Vector3.Lerp(Vector3.UnitY, normal, .61f / angle));
            Quaternion footTilt = FromTo(Vector3.UnitY, normal);
            if (enabled && Index(leg.Toe, pose.Length) && Finite(pose[leg.Toe]))
            {
                Vector3 originalToe = (pose[leg.Toe] * modelToWorld).Translation;
                Vector3 toeOffset = Vector3.Transform(originalToe - oldAnkle, footTilt);
                Vector3 toeProbe = target + toeOffset;
                GroundContact? toeHit = ground(toeProbe);
                if (TrySurface(toeHit, root.Y, rig.MaximumStep, out GroundContact toeSurface))
                {
                    float lift = MathF.Max(0, oldAnkle.Y - root.Y - leg.SoleHeight * soleScale);
                    float toeClearance = Math.Clamp(originalToe.Y - root.Y - lift, 0, leg.SoleHeight * soleScale);
                    float minimumAnkle = toeSurface.Position.Y + toeClearance + lift - toeOffset.Y;
                    target.Y = MathF.Max(target.Y, oldAnkle.Y + (minimumAnkle - oldAnkle.Y) * contacts[i].Weight);
                }
            }
            if (enabled && leg.SolePoints is { } solePoints)
            {
                Matrix4x4 footBasis = ankleMatrix * Matrix4x4.CreateFromQuaternion(footTilt);
                float lift = MathF.Max(0, oldAnkle.Y - root.Y - leg.SoleHeight * soleScale);
                foreach (Vector3 support in solePoints)
                {
                    if (!Finite(support)) continue;
                    Vector3 offset = Vector3.TransformNormal(support, footBasis);
                    GroundContact? supportHit = ground(target + offset);
                    if (TrySurface(supportHit, root.Y, rig.MaximumStep, out GroundContact supportSurface))
                    {
                        float minimumAnkle = supportSurface.Position.Y + lift - offset.Y;
                        target.Y = MathF.Max(target.Y, oldAnkle.Y + (minimumAnkle - oldAnkle.Y) * contacts[i].Weight);
                    }
                }
            }
            if (!Matrix4x4.Invert(hipMatrix, out Matrix4x4 inverseHip) || !Finite(inverseHip)
                || !Matrix4x4.Invert(kneeMatrix, out Matrix4x4 inverseKnee) || !Finite(inverseKnee)
                || !Matrix4x4.Invert(ankleMatrix, out Matrix4x4 inverseAnkle) || !Finite(inverseAnkle))
            {
                Reset();
                return ReadOnlySpan<JointPoseOverride>.Empty;
            }
            SolvedLeg solved = default;
            bool success = false;
            // Authored metadata is compiled once; only sampled world points vary this frame.
            if (enabled && leg.SoleVertices is { } sourceVertices)
            {
                for (int vertexIndex = 0; vertexIndex < sourceVertices.Length; vertexIndex++)
                {
                    ref CachedSoleVertex cached = ref cachedSoles[i][vertexIndex];
                    cached.Usable = cached.MetadataValid && cached.MinimumJoint >= 0 && cached.MaximumJoint < pose.Length;
                    if (!cached.Usable) continue;
                    FootPlacementInfluence[] influences = sourceVertices[vertexIndex].Influences;
                    for (int influenceIndex = 0; influenceIndex < influences.Length; influenceIndex++)
                    {
                        FootPlacementInfluence influence = influences[influenceIndex];
                        if (influence.Weight == 0) continue;
                        cached.BaseWorld[influenceIndex] = Vector3.Transform(Vector3.Transform(influence.Position, pose[influence.Joint]), modelToWorld);
                    }
                }
            }
            for (int iteration = 0; iteration < 4; iteration++)
            {
                success = SolveLeg(hipMatrix, kneeMatrix, ankleMatrix, pelvisShift, target, footTilt, modelToWorld, out solved);
                if (!success || !enabled || leg.SoleVertices is not { } vertices) break;
                float penetration = 0;
                Matrix4x4 hipCorrection = inverseHip * solved.Hip, kneeCorrection = inverseKnee * solved.Knee, ankleCorrection = inverseAnkle * solved.Ankle;
                for (int vertexIndex = 0; vertexIndex < vertices.Length; vertexIndex++)
                {
                    FootPlacementInfluence[] influences = vertices[vertexIndex].Influences;
                    ref CachedSoleVertex cached = ref cachedSoles[i][vertexIndex];
                    if (!cached.Usable || cached.TotalWeight < .0001f) continue;
                    Vector3 point = Vector3.Zero;
                    for (int influenceIndex = 0; influenceIndex < influences.Length; influenceIndex++)
                    {
                        FootPlacementInfluence influence = influences[influenceIndex];
                        if (influence.Weight == 0) continue;
                        Matrix4x4 correction;
                        byte anchor = cached.Anchors[influenceIndex];
                        if (anchor == 0) correction = hipCorrection;
                        else if (anchor == 1) correction = kneeCorrection;
                        else correction = ankleCorrection;
                        point += Vector3.Transform(cached.BaseWorld[influenceIndex], correction) * influence.Weight;
                    }
                    if (!Finite(point)) continue;
                    point /= cached.TotalWeight;
                    GroundContact? supportHit = ground(point);
                    if (TrySurface(supportHit, root.Y, rig.MaximumStep, out GroundContact supportSurface))
                    {
                        float lift = MathF.Max(0, oldAnkle.Y - root.Y - leg.SoleHeight * soleScale);
                        penetration = MathF.Max(penetration, supportSurface.Position.Y + lift - point.Y);
                    }
                }
                // Contact must clear solids immediately. Only downward settling and release are smoothed.
                if (penetration <= .00005f) break;
                target.Y += penetration;
            }
            if (!success) continue;
            Matrix4x4 hipModel = solved.Hip * worldToModel, kneeModel = solved.Knee * worldToModel, ankleModel = solved.Ankle * worldToModel;
            if (!Affine(hipModel) || !Affine(kneeModel) || !Affine(ankleModel))
            {
                Reset();
                return ReadOnlySpan<JointPoseOverride>.Empty;
            }
            output[count++] = new JointPoseOverride { Joint = leg.Hip, Transform = CanonicalAffine(hipModel) };
            output[count++] = new JointPoseOverride { Joint = leg.Knee, Transform = CanonicalAffine(kneeModel) };
            output[count++] = new JointPoseOverride { Joint = leg.Ankle, Transform = CanonicalAffine(ankleModel) };
        }
        return output.AsSpan(0, count);
    }

    private struct SolvedLeg
    {
        public Matrix4x4 Hip, Knee, Ankle;
    }
    private static bool SolveLeg(Matrix4x4 hipMatrix, Matrix4x4 kneeMatrix, Matrix4x4 ankleMatrix,
        Vector3 shift, Vector3 target, Quaternion footTilt, Matrix4x4 modelToWorld, out SolvedLeg result)
    {
        result = default;
        Vector3 oldHip = hipMatrix.Translation, oldKnee = kneeMatrix.Translation, oldAnkle = ankleMatrix.Translation;
        float upper = Vector3.Distance(oldHip, oldKnee), lower = Vector3.Distance(oldKnee, oldAnkle);
        Vector3 hip = oldHip + shift, direction = target - hip;
        float distance = direction.Length();
        if (!float.IsFinite(distance) || distance < .0001f || !float.IsFinite(upper * upper + lower * lower)) return false;
        direction /= distance;
        float reach = Math.Clamp(distance, MathF.Abs(upper - lower) + .00001f, upper + lower - .00001f);
        target = hip + direction * reach;
        Vector3 pole = oldKnee - oldHip;
        pole -= direction * Vector3.Dot(pole, direction);
        if (pole.LengthSquared() < .000001f)
        {
            pole = Vector3.TransformNormal(Vector3.UnitZ, modelToWorld);
            pole -= direction * Vector3.Dot(pole, direction);
            if (pole.LengthSquared() < .000001f) pole = Vector3.Cross(direction, Vector3.UnitX);
            if (pole.LengthSquared() < .000001f) pole = Vector3.Cross(direction, Vector3.UnitZ);
        }
        pole = Vector3.Normalize(pole);
        float along = (upper * upper - lower * lower + reach * reach) / (2 * reach);
        Vector3 knee = hip + direction * along + pole * MathF.Sqrt(MathF.Max(0, upper * upper - along * along));
        Quaternion hipTurn = FromTo(oldKnee - oldHip, knee - hip);
        Quaternion kneeTurn = FromTo(Vector3.Transform(oldAnkle - oldKnee, hipTurn), target - knee);
        hipMatrix *= Matrix4x4.CreateFromQuaternion(hipTurn);
        kneeMatrix *= Matrix4x4.CreateFromQuaternion(Quaternion.Concatenate(hipTurn, kneeTurn));
        ankleMatrix *= Matrix4x4.CreateFromQuaternion(footTilt);
        hipMatrix.Translation = hip;
        kneeMatrix.Translation = knee;
        ankleMatrix.Translation = target;
        result = new SolvedLeg { Hip = hipMatrix, Knee = kneeMatrix, Ankle = ankleMatrix };
        return Finite(hipMatrix) && Finite(kneeMatrix) && Finite(ankleMatrix);
    }

    private static Matrix4x4 CanonicalAffine(Matrix4x4 value)
    {
        // General inverses can round M44 to .99999994. Skin palettes require exact affine rows.
        value.M14=value.M24=value.M34=0;value.M44=1;return value;
    }
    private static bool Affine(Matrix4x4 value) => Finite(value) && MathF.Abs(value.M14)<=1e-5f
        && MathF.Abs(value.M24)<=1e-5f && MathF.Abs(value.M34)<=1e-5f && MathF.Abs(value.M44-1)<=1e-5f;
    private static bool Index(int index, int count) => index >= 0 && index < count;
    private static bool TrySurface(GroundContact? contact, float rootHeight, float maximumStep, out GroundContact surface)
    {
        surface = default;
        if (contact is not GroundContact hit || !Finite(hit.Position) || !Finite(hit.Normal)
            || MathF.Abs(hit.Position.Y - rootHeight) > maximumStep) return false;
        if (hit.Normal.X == 0 && hit.Normal.Z == 0 && hit.Normal.Y > 0)
        {
            surface = new GroundContact(hit.Position, Vector3.UnitY);
            return true;
        }
        // Normalize after scaling so both tiny and large finite normal magnitudes remain valid.
        float magnitude = MathF.Max(MathF.Abs(hit.Normal.X), MathF.Max(MathF.Abs(hit.Normal.Y), MathF.Abs(hit.Normal.Z)));
        if (magnitude <= 0) return false;
        Vector3 normal = Vector3.Normalize(hit.Normal / magnitude);
        if (normal.Y <= .25f) return false;
        surface = new GroundContact(hit.Position, normal);
        return true;
    }
    private static Vector3 HeadingOf(Matrix4x4 transform)
    {
        Vector3 heading = new(transform.M11, 0, transform.M13);
        if (MathF.Max(MathF.Abs(heading.X), MathF.Abs(heading.Z)) < .000001f) heading = new(transform.M31, 0, transform.M33);
        float magnitude = MathF.Max(MathF.Abs(heading.X), MathF.Abs(heading.Z));
        return magnitude > 0 ? Vector3.Normalize(heading / magnitude) : Vector3.UnitX;
    }
    private static float HorizontalDistanceSquared(Vector3 a, Vector3 b) => (a.X - b.X) * (a.X - b.X) + (a.Z - b.Z) * (a.Z - b.Z);
    private static float SmoothStep(float low, float high, float value)
    {
        float t = Math.Clamp((value - low) / (high - low), 0, 1);
        return t * t * (3 - 2 * t);
    }
    private static Quaternion FromTo(Vector3 from, Vector3 to)
    {
        from = Vector3.Normalize(from); to = Vector3.Normalize(to);
        float dot = Math.Clamp(Vector3.Dot(from, to), -1, 1);
        if (dot > .999999f) return Quaternion.Identity;
        if (dot < -.999999f)
        {
            Vector3 axis = Vector3.Cross(from, Vector3.UnitX);
            if (axis.LengthSquared() < .000001f) axis = Vector3.Cross(from, Vector3.UnitZ);
            return Quaternion.CreateFromAxisAngle(Vector3.Normalize(axis), MathF.PI);
        }
        Vector3 cross = Vector3.Cross(from, to);
        return Quaternion.Normalize(new Quaternion(cross, 1 + dot));
    }
    private static bool Finite(Vector3 value) => float.IsFinite(value.X) && float.IsFinite(value.Y) && float.IsFinite(value.Z);
    private static bool Finite(Matrix4x4 m) =>
        float.IsFinite(m.M11) && float.IsFinite(m.M12) && float.IsFinite(m.M13) && float.IsFinite(m.M14)
        && float.IsFinite(m.M21) && float.IsFinite(m.M22) && float.IsFinite(m.M23) && float.IsFinite(m.M24)
        && float.IsFinite(m.M31) && float.IsFinite(m.M32) && float.IsFinite(m.M33) && float.IsFinite(m.M34)
        && float.IsFinite(m.M41) && float.IsFinite(m.M42) && float.IsFinite(m.M43) && float.IsFinite(m.M44);
}
