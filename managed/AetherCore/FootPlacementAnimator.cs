using System;
using System.Numerics;

namespace AetherCore;

/// <summary>
/// Owns sampling, contact history and pose submission for one animated actor. The game supplies
/// its rig and walkable surfaces; this controller changes presentation, never actor movement.
/// Call after selecting clips and rates, before AnimationSystem advances the clocks.
/// </summary>
public sealed class FootPlacementAnimator
{
    private readonly Entity root, model;
    private readonly FootPlacement placement;
    private Matrix4x4[] pose=new Matrix4x4[96];
    private int nodeCount;
    private readonly JointPoseOverride[] output;
    private int overrideCount;

    public bool Ready { get; private set; }
    public Matrix4x4 ModelToWorld { get; private set; }=Matrix4x4.Identity;
    public ReadOnlySpan<Matrix4x4> SampledPose=>pose.AsSpan(0,nodeCount);
    public ReadOnlySpan<JointPoseOverride> Overrides=>output.AsSpan(0,overrideCount);

    public FootPlacementAnimator(Entity root,Entity model,FootPlacementRig rig)
    {
        this.root=root;this.model=model;
        placement=new(rig);
        output=new JointPoseOverride[1+rig.Legs.Length*3];
    }

    /// <summary>Clear contact history and any previously submitted corrections.</summary>
    public void Clear()
    {
        placement.Reset();nodeCount=overrideCount=0;Ready=false;
        Animation.SetPoseOverrides(root,ReadOnlySpan<JointPoseOverride>.Empty);
    }

    /// <summary>AdvanceSeconds is this tick's simulation delta; deltaTime controls contact smoothing.</summary>
    public bool Update(float deltaTime,float advanceSeconds,Func<Vector3,GroundContact?> ground,bool enabled=true)
    {
        Ready=false;
        if(!float.IsFinite(deltaTime) || deltaTime<=0 || !float.IsFinite(advanceSeconds) || advanceSeconds<0 || advanceSeconds>1 || ground==null)
        {
            Clear();return false;
        }
        int count=Animation.SamplePose(model,pose,advanceSeconds);
        if(count>pose.Length && count<=4096)
        {
            pose=new Matrix4x4[count];count=Animation.SamplePose(model,pose,advanceSeconds);
        }
        if(count<=0 || count>pose.Length || !Animation.TryGetModelToWorld(model,out Matrix4x4 world))
        {
            Clear();return false;
        }
        ReadOnlySpan<JointPoseOverride> corrections=placement.Update(pose.AsSpan(0,count),world,deltaTime,ground,enabled);
        if(!Animation.SetPoseOverrides(root,corrections))
        {
            Clear();return false;
        }
        corrections.CopyTo(output);
        overrideCount=corrections.Length;nodeCount=count;ModelToWorld=world;Ready=true;
        return true;
    }
}
