using System;
using System.Linq;
using System.Numerics;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Diagnostics;
using AetherCore;
using Xunit;

namespace AetherCore.Tests;

public sealed class FootPlacementTests
{
    [Fact]
    public void EmitsExactAffineGlobalsAfterWorldInverseRoundoff()
    {
        for(int heading=0;heading<360;heading++)
        {
            Matrix4x4 root=Matrix4x4.CreateScale(.96469547f)*Matrix4x4.CreateRotationY(heading*MathF.PI/180)*Matrix4x4.CreateTranslation(.5f,.003827193f,-9.5f);
            var result=Create().Update(Pose(),root,1f/60,p=>new GroundContact(new(p.X,root.Translation.Y,p.Z),Vector3.UnitY)).ToArray();
            Assert.NotEmpty(result);
            foreach(var correction in result)
            {
                Assert.Equal(0,correction.Transform.M14);
                Assert.Equal(0,correction.Transform.M24);
                Assert.Equal(0,correction.Transform.M34);
                Assert.Equal(1,correction.Transform.M44);
            }
        }
    }
    [Fact]
    public void RejectsProjectiveWorldTransforms()
    {
        Matrix4x4 projective=Matrix4x4.Identity;projective.M14=.1f;
        Assert.Empty(Create().Update(Pose(),projective,.016f,p=>new GroundContact(new(p.X,0,p.Z),Vector3.UnitY)).ToArray());
    }
    [Theory]
    [InlineData(0)]
    [InlineData(1)]
    [InlineData(2)]
    [InlineData(3)]
    [InlineData(4)]
    [InlineData(5)]
    [InlineData(6)]
    [InlineData(7)]
    [InlineData(8)]
    public void ProjectiveJointGlobalsResetContactsInsteadOfBeingFlattened(int joint)
    {
        var solver=Create();var pose=Pose();
        Func<Vector3,GroundContact?> ground=p=>new GroundContact(new(p.X,.1f,p.Z),Vector3.UnitY);
        Settle(solver,pose,Matrix4x4.Identity,ground);
        var invalid=(Matrix4x4[])pose.Clone();invalid[joint].M14=.2f;
        Assert.Empty(solver.Update(invalid,Matrix4x4.Identity,1f/60,ground).ToArray());
        Assert.Equal(7,solver.Update(pose,Matrix4x4.Identity,1f/60,ground).Length);
    }
    [Fact]
    public void UnusedProjectiveJointIsNeitherConsumedNorChanged()
    {
        var pose=Pose();var unused=Matrix4x4.Identity;unused.M14=.2f;
        var extended=pose.Append(unused).ToArray();Func<Vector3,GroundContact?> ground=p=>new GroundContact(new(p.X,.1f,p.Z),Vector3.UnitY);
        var expected=Create().Update(pose,Matrix4x4.Identity,1f/60,ground).ToArray();
        var actual=Create().Update(extended,Matrix4x4.Identity,1f/60,ground).ToArray();
        Assert.Equal(expected.Length,actual.Length);
        for(int i=0;i<actual.Length;i++){Assert.Equal(expected[i].Joint,actual[i].Joint);Assert.Equal(expected[i].Transform,actual[i].Transform);}
        Assert.Equal(unused,extended[^1]);
    }
    [Fact]
    public void ConsumedWeightedLeafStillRejectsProjectiveGlobalsAndResetsContacts()
    {
        var pose=Pose().Append(At(-.15f,.04f,.18f)).ToArray();
        var sole=new[]{new FootPlacementSoleVertex(new[]{new FootPlacementInfluence(9,new(0,-.04f,0),1,3)})};
        var solver=new FootPlacement(new FootPlacementRig(0,new(1,2,3,4){SoleVertices=sole},new(5,6,7,8)));
        Func<Vector3,GroundContact?> ground=p=>new GroundContact(new(p.X,.1f,p.Z),Vector3.UnitY);
        Settle(solver,pose,Matrix4x4.Identity,ground);
        var invalid=(Matrix4x4[])pose.Clone();invalid[9].M24=.2f;
        Assert.Empty(solver.Update(invalid,Matrix4x4.Identity,1f/60,ground).ToArray());
        Assert.Equal(7,solver.Update(pose,Matrix4x4.Identity,1f/60,ground).Length);
    }
    [Fact]
    public void MissingLegAndInfluenceIndicesKeepTheirExistingFallbacks()
    {
        Func<Vector3,GroundContact?> ground=p=>new GroundContact(new(p.X,0,p.Z),Vector3.UnitY);
        var missingLeg=new FootPlacement(new FootPlacementRig(0,new(999,2,3,4),new(5,6,7,8)));
        Assert.Equal(4,missingLeg.Update(Pose(),Matrix4x4.Identity,1f/60,ground).Length);
        var sole=new[]{new FootPlacementSoleVertex(new[]{new FootPlacementInfluence(999,Vector3.Zero,1,3)})};
        var missingInfluence=new FootPlacement(new FootPlacementRig(0,new(1,2,3,4){SoleVertices=sole},new(5,6,7,8)));
        Assert.Equal(7,missingInfluence.Update(Pose(),Matrix4x4.Identity,1f/60,ground).Length);
    }
    [Fact]
    public void CompiledSoleMetadataPreservesZeroWeightValidationOrdering()
    {
        var pose=Pose();Func<Vector3,GroundContact?> ground=p=>new GroundContact(new(p.X,.12f,p.Z),Vector3.UnitY);
        JointPoseOverride[] Solve(FootPlacementInfluence[]? influences)
        {
            var sole=influences==null ? null : new[]{new FootPlacementSoleVertex(influences)};
            var solver=new FootPlacement(new FootPlacementRig(0,new(1,2,3,4){SoleVertices=sole},new(5,6,7,8)));
            return solver.Update(pose,Matrix4x4.Identity,1f/60,ground).ToArray();
        }
        var weighted=new FootPlacementInfluence(3,new(0,-.08f,0),1,3);
        var baseline=Solve(null);var active=Solve(new[]{weighted});
        void Equal(JointPoseOverride[] expected,JointPoseOverride[] actual)
        {
            Assert.Equal(expected.Length,actual.Length);
            for(int i=0;i<expected.Length;i++){Assert.Equal(expected[i].Joint,actual[i].Joint);Assert.Equal(expected[i].Transform,actual[i].Transform);}
        }
        Equal(baseline,Solve(new[]{weighted,new FootPlacementInfluence(999,Vector3.Zero,0,999)}));
        Equal(baseline,Solve(new[]{weighted,new FootPlacementInfluence(3,new(float.NaN,0,0),0,999)}));
        Equal(active,Solve(new[]{weighted,new FootPlacementInfluence(3,Vector3.Zero,0,999)}));
        Equal(baseline,Solve(new[]{weighted with{Anchor=999}}));
        Equal(baseline,Solve(new[]{weighted with{Weight=-1}}));
        Equal(baseline,Solve(new[]{weighted with{Weight=float.NaN}}));
        Assert.NotEqual(baseline.Single(x=>x.Joint==3).Transform,active.Single(x=>x.Joint==3).Transform);
    }
    [Fact]
    public void CompiledSoleJointBoundsTrackChangingSampledPoseSizes()
    {
        var shortPose=Pose();var fullPose=shortPose.Append(At(-.15f,.04f,.18f)).ToArray();
        var sole=new[]{new FootPlacementSoleVertex(new[]{new FootPlacementInfluence(9,new(0,-.04f,0),1,3)})};
        FootPlacement CreateWithLeaf()=>new(new FootPlacementRig(0,new(1,2,3,4){SoleVertices=sole},new(5,6,7,8)));
        var solver=CreateWithLeaf();Func<Vector3,GroundContact?> ground=p=>new GroundContact(new(p.X,.12f,p.Z),Vector3.UnitY);
        Assert.Equal(7,solver.Update(fullPose,Matrix4x4.Identity,1f/60,ground).Length);
        solver.Reset();
        var missing=solver.Update(shortPose,Matrix4x4.Identity,1f/60,ground).ToArray();
        var baseline=Create().Update(shortPose,Matrix4x4.Identity,1f/60,ground).ToArray();
        for(int i=0;i<baseline.Length;i++)Assert.Equal(baseline[i].Transform,missing[i].Transform);
        solver.Reset();
        var restored=solver.Update(fullPose,Matrix4x4.Identity,1f/60,ground).ToArray();
        var fresh=CreateWithLeaf().Update(fullPose,Matrix4x4.Identity,1f/60,ground).ToArray();
        for(int i=0;i<fresh.Length;i++)Assert.Equal(fresh[i].Transform,restored[i].Transform);
    }
    [Fact]
    public void VerticalNormalFastPathKeepsMagnitudeAndInvalidInputSemantics()
    {
        var pose=Pose();
        var expected=Create().Update(pose,Matrix4x4.Identity,1f/60,p=>new GroundContact(new(p.X,.1f,p.Z),Vector3.UnitY)).ToArray();
        foreach(float height in new[]{1e-30f,1f,1e30f})
        {
            var actual=Create().Update(pose,Matrix4x4.Identity,1f/60,p=>new GroundContact(new(p.X,.1f,p.Z),new(0,height,0))).ToArray();
            Assert.Equal(expected.Length,actual.Length);for(int i=0;i<expected.Length;i++)Assert.Equal(expected[i].Transform,actual[i].Transform);
        }
        foreach(float height in new[]{0f,-1f,float.NaN,float.PositiveInfinity})
            Assert.Empty(Create().Update(pose,Matrix4x4.Identity,1f/60,p=>new GroundContact(new(p.X,.1f,p.Z),new(0,height,0))).ToArray());
    }
    private static Matrix4x4 At(float x,float y,float z=0) => Matrix4x4.CreateTranslation(x,y,z);
    private static Matrix4x4[] Pose() => new[] { At(0,1), At(-.15f,1), At(-.15f,.55f,.13f), At(-.15f,.08f), At(-.15f,.04f,.18f), At(.15f,1), At(.15f,.55f,.13f), At(.15f,.08f), At(.15f,.04f,.18f) };
    private static FootPlacement Create() => new(new FootPlacementRig(0,new(1,2,3,4),new(5,6,7,8)));
    private static Matrix4x4[] Settle(FootPlacement solver,Matrix4x4[] pose,Matrix4x4 root,Func<Vector3,GroundContact?> ground,int frames=120,bool enabled=true)
    {
        Matrix4x4[] result=(Matrix4x4[])pose.Clone();
        for(int i=0;i<frames;i++)
        {
            result=(Matrix4x4[])pose.Clone();
            foreach(var correction in solver.Update(pose,root,1f/60,ground,enabled)) result[correction.Joint]=correction.Transform;
        }
        return result;
    }
    [Fact]
    public void PlantsFeetOnUnevenGroundWithoutStretchingBones()
    {
        var pose=Pose();var root=Matrix4x4.Identity;
        var corrected=Settle(Create(),pose,root,p=>new GroundContact(new(p.X,.5f*p.X,p.Z),Vector3.Normalize(new(-.5f,1,0))));
        foreach(var chain in new[]{new[]{1,2,3},new[]{5,6,7}})
        {
            Vector3 ankle=corrected[chain[2]].Translation;
            // The ankle may rise slightly to keep the tilted toe's sole above the same plane.
            Assert.InRange(ankle.Y-(.5f*ankle.X+.08f),-.0001f,.006f);
            for(int i=0;i<2;i++)Assert.InRange(MathF.Abs(Vector3.Distance(corrected[chain[i]].Translation,corrected[chain[i+1]].Translation)-Vector3.Distance(pose[chain[i]].Translation,pose[chain[i+1]].Translation)),0,.0001f);
        }
        Assert.True(corrected[0].Translation.Y<pose[0].Translation.Y);
    }
    [Fact]
    public void PreservesSwingClearanceAndAnimatedKneeSide()
    {
        var pose=Pose();pose[3]=At(-.15f,.32f,.08f);pose[4]=At(-.15f,.28f,.26f);
        var corrected=Settle(Create(),pose,Matrix4x4.Identity,p=>new GroundContact(new(p.X,0,p.Z),Vector3.UnitY));
        Assert.InRange(corrected[3].Translation.Y,.30f,.34f);
        Assert.True(corrected[2].Translation.Z>0);
    }
    [Fact]
    public void UsesWorldSpaceUnderRotatedTranslatedNonuniformRoots()
    {
        var pose=Pose();var root=Matrix4x4.CreateScale(.8f,1.2f,.9f)*Matrix4x4.CreateRotationX(-MathF.PI/2)*Matrix4x4.CreateTranslation(9,3,-5);
        Matrix4x4.Invert(root,out var inverse);
        // Express the same upright world skeleton through an arbitrary authored root.
        var world=Pose();for(int i=0;i<pose.Length;i++)pose[i]=world[i]*Matrix4x4.CreateTranslation(9,3,-5)*inverse;
        var corrected=Settle(Create(),pose,root,p=>new GroundContact(new(p.X,3+.2f*(p.X-9),p.Z),Vector3.Normalize(new(-.2f,1,0))));
        foreach(int foot in new[]{3,7})
        {
            Vector3 ankle=(corrected[foot]*root).Translation;
            Assert.InRange(MathF.Abs(ankle.Y-(3+.2f*(ankle.X-9)+.08f*1.2f)),0,.012f);
        }
    }
    [Fact]
    public void RejectsMissingInvalidAndUnreachableGround()
    {
        var pose=Pose();var solver=Create();
        Assert.Empty(solver.Update(pose,Matrix4x4.Identity,.016f,_=>null).ToArray());
        Assert.Empty(solver.Update(pose,Matrix4x4.Identity,.016f,p=>new GroundContact(new(p.X,float.NaN,p.Z),Vector3.UnitY)).ToArray());
        Assert.Empty(solver.Update(pose,Matrix4x4.Identity,.016f,p=>new GroundContact(new(p.X,100,p.Z),Vector3.UnitY)).ToArray());
        Assert.Empty(solver.Update(pose,default,.016f,_=>null).ToArray());
        Assert.Empty(solver.Update(pose,Matrix4x4.Identity,float.NaN,_=>null).ToArray());
    }
    [Fact]
    public void ReleasesContactsOnDisableAndReacquiresAfterTeleport()
    {
        var solver=Create();var pose=Pose();
        Settle(solver,pose,Matrix4x4.Identity,p=>new GroundContact(new(p.X,.1f,p.Z),Vector3.UnitY));
        Settle(solver,pose,Matrix4x4.Identity,p=>new GroundContact(new(p.X,.1f,p.Z),Vector3.UnitY),120,false);
        Assert.Empty(solver.Update(pose,Matrix4x4.Identity,.016f,_=>null,false).ToArray());
        var root=Matrix4x4.CreateTranslation(20,0,0);
        var corrected=Settle(solver,pose,root,p=>new GroundContact(new(p.X,0,p.Z),Vector3.UnitY));
        Assert.InRange((corrected[3]*root).Translation.X,19.84f,19.86f);
    }
    [Fact]
    public void UpdateDoesNotAllocateAfterInitialization()
    {
        var solver=Create();var pose=Pose();Func<Vector3,GroundContact?> ground=p=>new GroundContact(new(p.X,0,p.Z),Vector3.UnitY);
        for(int i=0;i<100;i++)solver.Update(pose,Matrix4x4.Identity,.016f,ground);
        long before=GC.GetAllocatedBytesForCurrentThread();
        for(int i=0;i<100;i++)solver.Update(pose,Matrix4x4.Identity,.016f,ground);
        Assert.Equal(before,GC.GetAllocatedBytesForCurrentThread());
    }
    [Fact]
    public void WeightedSoleSupportClearsUpStepsImmediatelyWithoutAllocations()
    {
        FootPlacementSoleVertex[] Sole(int ankle)=>new[]{new FootPlacementSoleVertex(new[]{new FootPlacementInfluence(ankle,new(0,-.08f,0),1,ankle)})};
        var solver=new FootPlacement(new FootPlacementRig(0,new(1,2,3,4){SoleVertices=Sole(3)},new(5,6,7,8){SoleVertices=Sole(7)}));
        var pose=Pose();Func<Vector3,GroundContact?> ground=p=>new GroundContact(new(p.X,.12f,p.Z),Vector3.UnitY);
        var result=solver.Update(pose,Matrix4x4.Identity,1f/60,ground).ToArray();
        foreach(var item in result.Where(x=>x.Joint is 3 or 7))Assert.InRange(item.Transform.Translation.Y-.08f,.1199f,.1201f);
        for(int i=0;i<100;i++)solver.Update(pose,Matrix4x4.Identity,.016f,ground);
        long before=GC.GetAllocatedBytesForCurrentThread();
        for(int i=0;i<100;i++)solver.Update(pose,Matrix4x4.Identity,.016f,ground);
        Assert.Equal(before,GC.GetAllocatedBytesForCurrentThread());
    }
    [Fact]
    public void HoldsStanceInWorldSpaceAndReleasesTheSwingFoot()
    {
        var solver=Create();var pose=Pose();Func<Vector3,GroundContact?> ground=p=>new GroundContact(new(p.X,0,p.Z),Vector3.UnitY);
        Settle(solver,pose,Matrix4x4.Identity,ground);
        var step=Settle(solver,pose,Matrix4x4.CreateTranslation(.06f,0,0),ground,1);
        Assert.InRange((step[3]*Matrix4x4.CreateTranslation(.06f,0,0)).Translation.X,-.151f,-.149f);
        pose[3]=At(-.15f,.32f,.08f);pose[4]=At(-.15f,.28f,.26f);
        step=Settle(solver,pose,Matrix4x4.CreateTranslation(.06f,0,0),ground,1);
        Assert.InRange(step[3].Translation.Y,.30f,.34f);
        Assert.InRange(step[3].Translation.X,-.151f,-.149f);
    }
    [Fact]
    public void NeverEmitsInvalidMatricesFromFiniteOverflowingInput()
    {
        var pose=Pose();pose[1]=At(float.MaxValue,1);pose[2]=At(-float.MaxValue,.5f);
        foreach(var item in Create().Update(pose,Matrix4x4.Identity,.016f,p=>new GroundContact(new(p.X,0,p.Z),Vector3.UnitY)))
        {
            Assert.True(float.IsFinite(item.Transform.M11));
            Assert.True(float.IsFinite(item.Transform.M22));
            Assert.True(float.IsFinite(item.Transform.M33));
            Assert.True(float.IsFinite(item.Transform.M41));
        }
    }
    [Fact]
    public void KeepsToesAboveAnUnevenSurfaceUnderTheSameRigidFoot()
    {
        var pose=Pose();
        var result=Settle(Create(),pose,Matrix4x4.Identity,p=>new GroundContact(new(p.X,p.Z>.1f ? .07f : 0,p.Z),Vector3.UnitY));
        Matrix4x4.Invert(pose[3],out var ankleInverse);
        Vector3 toe=(pose[4]*ankleInverse*result[3]).Translation;
        Assert.InRange(toe.Y,.109f,.112f);
        Assert.InRange(Vector3.Distance(result[1].Translation,result[2].Translation),Vector3.Distance(pose[1].Translation,pose[2].Translation)-.0001f,Vector3.Distance(pose[1].Translation,pose[2].Translation)+.0001f);
    }
    [Fact]
    public void PoseOverrideMatchesTheNativeBlittableLayout()
    {
        Assert.Equal(68,Marshal.SizeOf<JointPoseOverride>());
        Assert.Equal(4,Marshal.OffsetOf<JointPoseOverride>(nameof(JointPoseOverride.Transform)).ToInt32());
    }
    [Fact]
    public void ReleasesStationaryFeetDuringHeadingChangesAndReplantsAfterward()
    {
        var pose=Pose();var solver=Create();Func<Vector3,GroundContact?> ground=p=>new GroundContact(new(p.X,0,p.Z),Vector3.UnitY);
        Settle(solver,pose,Matrix4x4.Identity,ground);
        for(int degrees=1;degrees<=180;degrees++)
        {
            var root=Matrix4x4.CreateRotationY(degrees*MathF.PI/180);
            foreach(var item in solver.Update(pose,root,1f/60,ground))
            {
                if(item.Joint is 3 or 7)Assert.InRange(Vector2.Distance(new(item.Transform.M41,item.Transform.M43),new(pose[item.Joint].M41,pose[item.Joint].M43)),0,.015f);
            }
        }
        // A network snapshot can also change facing in one frame.
        foreach(var item in solver.Update(pose,Matrix4x4.Identity,1f/60,ground))
            if(item.Joint is 3 or 7)Assert.InRange(Vector2.Distance(new(item.Transform.M41,item.Transform.M43),new(pose[item.Joint].M41,pose[item.Joint].M43)),0,.015f);
        Settle(solver,pose,Matrix4x4.Identity,ground,30);
        var shift=Matrix4x4.CreateTranslation(.04f,0,0);
        foreach(var item in solver.Update(pose,shift,1f/60,ground))
            if(item.Joint is 3 or 7)Assert.InRange((item.Transform*shift).Translation.X,pose[item.Joint].Translation.X-.001f,pose[item.Joint].Translation.X+.001f);
        solver.Reset();Settle(solver,pose,Matrix4x4.Identity,ground);
        for(int frame=1;frame<=1800;frame++)
        {
            var root=Matrix4x4.CreateRotationY(frame*.003f*MathF.PI/180);
            foreach(var item in solver.Update(pose,root,1f/60,ground))
                if(item.Joint is 3 or 7)Assert.InRange(Vector2.Distance(new(item.Transform.M41,item.Transform.M43),new(pose[item.Joint].M41,pose[item.Joint].M43)),0,.015f);
        }
    }
    [Fact]
    public void BoundsAndSnapshotsAuthoredSupportWork()
    {
        Assert.Throws<ArgumentOutOfRangeException>(()=>new FootPlacement(new FootPlacementRig(0,new FootPlacementLeg(1,2,3,4){SolePoints=new Vector3[97]})));
        Assert.Throws<ArgumentOutOfRangeException>(()=>new FootPlacement(new FootPlacementRig(0,new FootPlacementLeg(1,2,3,4){SoleVertices=new[]{new FootPlacementSoleVertex(new FootPlacementInfluence[5])}})));
        var points=new[]{new Vector3(0,-.08f,0)};
        var rig=new FootPlacementRig(0,new FootPlacementLeg(1,2,3,4){SolePoints=points});
        var solver=new FootPlacement(rig);
        points[0]=new(0,-100,0);
        rig.Legs[0]=new(999,999,999,999);
        var result=Settle(solver,Pose(),Matrix4x4.Identity,p=>new GroundContact(new(p.X,0,p.Z),Vector3.UnitY));
        Assert.InRange(result[3].Translation.Y,.079f,.081f);
    }
    [FootPlacementFixtureFact]
    public void ActualIdleRigTurnsNinetyAndOneEightyDegreesWithoutTwistedPlants()
    {
        using var json=JsonDocument.Parse(File.ReadAllText(Environment.GetEnvironmentVariable("AETHER_FOOT_IK_FIXTURE")!));
        var fixture=json.RootElement;
        string[] names=fixture.GetProperty("names").EnumerateArray().Select(x=>x.GetString()!).ToArray();
        var parents=fixture.GetProperty("parents").EnumerateObject().ToDictionary(x=>int.Parse(x.Name),x=>x.Value.GetInt32());
        int[] joints=fixture.GetProperty("skinJoints").EnumerateArray().Select(x=>x.GetInt32()).ToArray();
        Matrix4x4[] inverseBind=fixture.GetProperty("inverseBind").EnumerateArray().Select(ReadMatrix).ToArray();
        var pose=fixture.GetProperty("motion").EnumerateArray().First(x=>x.GetProperty("clip").GetString()=="Idle").GetProperty("pose").EnumerateArray().Select(ReadMatrix).ToArray();
        float scale=fixture.GetProperty("scale").GetSingle(),worstPenetration=0,maxPlanarError=0,maxStep=0;
        int checks=0;
        Func<Vector3,GroundContact?> ground=p=>new GroundContact(new(p.X,.22f*p.X+.1f*p.Z,p.Z),Vector3.Normalize(new(-.22f,1,-.1f)));
        foreach(var footwear in fixture.GetProperty("feet").EnumerateArray())
        {
            var solver=ImportedSolver(fixture,names,footwear.GetProperty("body").GetString());
            var root=Matrix4x4.CreateScale(scale)*Matrix4x4.CreateTranslation(0,.003827193f,0);
            Settle(solver,pose,root,ground);
            var previousAnkle=new Dictionary<int,Vector3>();
            for(int degrees=1;degrees<=180;degrees++)
            {
                root=Matrix4x4.CreateScale(scale)*Matrix4x4.CreateRotationY(degrees*MathF.PI/180)*Matrix4x4.CreateTranslation(0,.003827193f,0);
                var overrides=new Dictionary<int,Matrix4x4>();foreach(var item in solver.Update(pose,root,1f/60,ground))overrides[item.Joint]=item.Transform;
                var globals=new Matrix4x4[pose.Length];var visited=new bool[pose.Length];
                Matrix4x4 Global(int node)
                {
                    if(visited[node])return globals[node];visited[node]=true;
                    if(overrides.TryGetValue(node,out var value))return globals[node]=value;
                    if(!parents.TryGetValue(node,out int parent))return globals[node]=pose[node];
                    Assert.True(Matrix4x4.Invert(pose[parent],out var inverse));return globals[node]=pose[node]*inverse*Global(parent);
                }
                foreach(string side in new[]{"l","r"})
                {
                    int hip=Array.IndexOf(names,"thigh_"+side),knee=Array.IndexOf(names,"calf_"+side),ankle=Array.IndexOf(names,"foot_"+side);
                    Vector3 corrected=(Global(ankle)*root).Translation,expected=(pose[ankle]*root).Translation;
                    maxPlanarError=MathF.Max(maxPlanarError,Vector2.Distance(new(corrected.X,corrected.Z),new(expected.X,expected.Z)));
                    if(previousAnkle.TryGetValue(ankle,out var previous))maxStep=MathF.Max(maxStep,Vector3.Distance(previous,corrected));
                    previousAnkle[ankle]=corrected;
                    foreach(var pair in new[]{(hip,knee),(knee,ankle)})Assert.InRange(MathF.Abs(Vector3.Distance((Global(pair.Item1)*root).Translation,(Global(pair.Item2)*root).Translation)-Vector3.Distance((pose[pair.Item1]*root).Translation,(pose[pair.Item2]*root).Translation)),0,.0001f);
                }
                var positions=footwear.GetProperty("positions").EnumerateArray().ToArray();var weights=footwear.GetProperty("weights").EnumerateArray().ToArray();var indices=footwear.GetProperty("joints").EnumerateArray().ToArray();
                for(int i=0;i<positions.Length;i++)
                {
                    var values=positions[i].EnumerateArray().Select(v=>v.GetSingle()).ToArray();Vector3 position=new(values[0],values[1],values[2]);
                    var weight=weights[i].EnumerateArray().Select(v=>v.GetSingle()).ToArray();var joint=indices[i].EnumerateArray().Select(v=>v.GetInt32()).ToArray();
                    Vector3 skinned=Vector3.Zero;for(int k=0;k<4;k++)skinned+=Vector3.Transform(position,inverseBind[joint[k]]*Global(joints[joint[k]]))*weight[k];
                    Vector3 world=Vector3.Transform(skinned,root);worstPenetration=MathF.Max(worstPenetration,.22f*world.X+.1f*world.Z-world.Y);checks++;
                }
            }
        }
        Console.WriteLine($"Actual stationary turns: {checks} sole contacts; penetration {worstPenetration:F6}m; planar error {maxPlanarError:F6}m; perframe ankle step {maxStep:F6}m");
        Assert.InRange(worstPenetration,0,.002f);Assert.InRange(maxPlanarError,0,.005f);Assert.InRange(maxStep,0,.012f);
    }
    [FootPlacementFixtureFact]
    public void ActualImportedRigKeepsBroadAndLeanShoeSolesOnSlopes()
    {
        using var json=JsonDocument.Parse(File.ReadAllText(Environment.GetEnvironmentVariable("AETHER_FOOT_IK_FIXTURE")!));
        var fixture=json.RootElement;
        string[] names=fixture.GetProperty("names").EnumerateArray().Select(x=>x.GetString()!).ToArray();
        var parents=fixture.GetProperty("parents").EnumerateObject().ToDictionary(x=>int.Parse(x.Name),x=>x.Value.GetInt32());
        int[] joints=fixture.GetProperty("skinJoints").EnumerateArray().Select(x=>x.GetInt32()).ToArray();
        Matrix4x4[] inverseBind=fixture.GetProperty("inverseBind").EnumerateArray().Select(ReadMatrix).ToArray();
        int Joint(string name)=>Array.IndexOf(names,name);
        float scale=fixture.GetProperty("scale").GetSingle();
        var root=Matrix4x4.CreateScale(scale)*Matrix4x4.CreateTranslation(0,.003827193f,0);
        float worstPenetration=0;string worst="";int checks=0;
        foreach(var sample in fixture.GetProperty("samples").EnumerateArray())
        foreach(var slope in new[]{new Vector2(.3f,0),new Vector2(-.3f,0),new Vector2(0,.3f),new Vector2(0,-.3f)})
        foreach(int settleFrames in new[]{0,120})
        foreach(var footwear in fixture.GetProperty("feet").EnumerateArray())
        {
            var pose=sample.GetProperty("pose").EnumerateArray().Select(ReadMatrix).ToArray();
            var solver=ImportedSolver(fixture,names,footwear.GetProperty("body").GetString());
            Func<Vector3,GroundContact?> ground=p=>new GroundContact(new(p.X,slope.X*p.X+slope.Y*p.Z,p.Z),Vector3.Normalize(new(-slope.X,1,-slope.Y)));
            if(settleFrames>0)Settle(solver,pose,root,ground,settleFrames);
            var overrides=new Dictionary<int,Matrix4x4>();
            foreach(var item in solver.Update(pose,root,1f/60,ground))overrides[item.Joint]=item.Transform;
            var globals=new Matrix4x4[pose.Length];var visited=new bool[pose.Length];
            Matrix4x4 Global(int node)
            {
                if(visited[node])return globals[node];
                visited[node]=true;
                if(overrides.TryGetValue(node,out var value))return globals[node]=value;
                if(!parents.TryGetValue(node,out int parent))return globals[node]=pose[node];
                Assert.True(Matrix4x4.Invert(pose[parent],out var inverse));
                return globals[node]=pose[node]*inverse*Global(parent);
            }
            foreach(var feet in new[]{footwear})
            {
                var positions=feet.GetProperty("positions").EnumerateArray().ToArray();
                var weights=feet.GetProperty("weights").EnumerateArray().ToArray();
                var indices=feet.GetProperty("joints").EnumerateArray().ToArray();
                for(int i=0;i<positions.Length;i++)
                {
                    var values=positions[i].EnumerateArray().Select(x=>x.GetSingle()).ToArray();
                    Vector3 position=new(values[0],values[1],values[2]);
                    int foot=Joint(position.X>0 ? "foot_l" : "foot_r");
                    float soleHeight=feet.GetProperty("profile").GetProperty(position.X>0 ? "leftSoleHeight" : "rightSoleHeight").GetSingle();
                    if((pose[foot]*root).Translation.Y-root.Translation.Y-soleHeight*scale>.025f)continue;
                    Vector3 skinned=Vector3.Zero;
                    var weight=weights[i].EnumerateArray().Select(x=>x.GetSingle()).ToArray();
                    var joint=indices[i].EnumerateArray().Select(x=>x.GetInt32()).ToArray();
                    for(int k=0;k<4;k++)skinned+=Vector3.Transform(position,inverseBind[joint[k]]*Global(joints[joint[k]]))*weight[k];
                    Vector3 world=Vector3.Transform(skinned,root);
                    float penetration=slope.X*world.X+slope.Y*world.Z-world.Y;
                    if(penetration>worstPenetration){worstPenetration=penetration;worst=$"{sample.GetProperty("clip").GetString()} {sample.GetProperty("time").GetSingle()} {feet.GetProperty("body").GetString()} {slope} settleFrames={settleFrames}";}
                    checks++;
                }
            }
        }
        Assert.True(checks>1000,$"Only {checks} actual shoe contacts checked");
        Console.WriteLine($"Foot IK actual soles: worst penetration {worstPenetration:F6}m ({worst}); {checks} contacts");
        Assert.True(worstPenetration<=.002f,$"Actual shoe penetration {worstPenetration:F5}m in {worst}; {checks} contacts; source {fixture.GetProperty("sourceHash").GetString()}");
    }
    [FootPlacementFixtureFact]
    public void ActualMovingRigClearsTriangleSeamsFromItsFirstFrame()
    {
        using var json=JsonDocument.Parse(File.ReadAllText(Environment.GetEnvironmentVariable("AETHER_FOOT_IK_FIXTURE")!));
        var fixture=json.RootElement;
        string[] names=fixture.GetProperty("names").EnumerateArray().Select(x=>x.GetString()!).ToArray();
        var parents=fixture.GetProperty("parents").EnumerateObject().ToDictionary(x=>int.Parse(x.Name),x=>x.Value.GetInt32());
        int[] joints=fixture.GetProperty("skinJoints").EnumerateArray().Select(x=>x.GetInt32()).ToArray();
        Matrix4x4[] inverseBind=fixture.GetProperty("inverseBind").EnumerateArray().Select(ReadMatrix).ToArray();
        float scale=fixture.GetProperty("scale").GetSingle();
        float Height(Vector3 p)=>-.2f*MathF.Abs(p.X)+.15f*p.Z;
        Func<Vector3,GroundContact?> ground=p=>new GroundContact(new(p.X,Height(p),p.Z),Vector3.Normalize(new(p.X<0 ? -.2f : .2f,1,-.15f)));
        string body="MalePeasantFeet";
        var solver=ImportedSolver(fixture,names,body);
        float x=-.45f,worst=0,maxSlip=0,maxCorrectionJerk=0;
        int frame=0,checks=0,stableFrames=0;string previousClip="",worstSlip="",worstJerk="";
        Vector3[] previousAnkle=new Vector3[2],previousCorrection=new Vector3[2],previousDelta=new Vector3[2];bool[] previousStance=new bool[2],previousPreviousStance=new bool[2];
        foreach(var sample in fixture.GetProperty("motion").EnumerateArray())
        {
            bool reset=frame==250 || frame==160;
            if(frame==250)solver.Reset();
            if(frame==160){body="FemaleRangerFeet";solver=ImportedSolver(fixture,names,body);}
            string clipName=sample.GetProperty("clip").GetString()!;
            x+=clipName=="Walk" ? .014f : clipName=="Run" ? .032f : 0;
            float worldX=x+(frame>=250 ? 5 : 0),z=0;
            Vector3 location=new(worldX,0,z);location.Y=Height(location)+.003827193f;
            Matrix4x4 root=Matrix4x4.CreateScale(scale)*Matrix4x4.CreateRotationY(MathF.PI/2)*Matrix4x4.CreateTranslation(location);
            var pose=sample.GetProperty("pose").EnumerateArray().Select(ReadMatrix).ToArray();
            var overrides=new Dictionary<int,Matrix4x4>();foreach(var item in solver.Update(pose,root,1f/60,ground))overrides[item.Joint]=item.Transform;
            var globals=new Matrix4x4[pose.Length];var visited=new bool[pose.Length];
            Matrix4x4 Global(int node)
            {
                if(visited[node])return globals[node];visited[node]=true;
                if(overrides.TryGetValue(node,out var value))return globals[node]=value;
                if(!parents.TryGetValue(node,out int parent))return globals[node]=pose[node];
                Assert.True(Matrix4x4.Invert(pose[parent],out var inverse));return globals[node]=pose[node]*inverse*Global(parent);
            }
            string clip=sample.GetProperty("clip").GetString()!;
            stableFrames=reset || clip!=previousClip ? 0 : stableFrames+1;
            bool[] stance=new bool[2];
            for(int side=0;side<2;side++)
            {
                string suffix=side==0 ? "_l" : "_r";
                int hip=Array.IndexOf(names,"thigh"+suffix),knee=Array.IndexOf(names,"calf"+suffix),ankle=Array.IndexOf(names,"foot"+suffix);
                Vector3 original=(pose[ankle]*root).Translation,corrected=(Global(ankle)*root).Translation;
                float soleHeight=fixture.GetProperty("feet").EnumerateArray().First(part=>part.GetProperty("body").GetString()==body).GetProperty("profile").GetProperty(side==0 ? "leftSoleHeight" : "rightSoleHeight").GetSingle();
                stance[side]=original.Y-root.Translation.Y-soleHeight*scale<=.025f;
                foreach(var pair in new[]{(hip,knee),(knee,ankle)})
                    Assert.InRange(MathF.Abs(Vector3.Distance((Global(pair.Item1)*root).Translation,(Global(pair.Item2)*root).Translation)-Vector3.Distance((pose[pair.Item1]*root).Translation,(pose[pair.Item2]*root).Translation)),0,.0001f);
                Vector3 correction=corrected-original,delta=correction-previousCorrection[side];
                if(frame>2 && !reset && stance[side] && previousStance[side] && clip==previousClip)
                {
                    float slip=Vector3.Distance(corrected,previousAnkle[side]);
                    if(slip>maxSlip){maxSlip=slip;worstSlip=$"frame{frame} {clip} time{sample.GetProperty("time").GetSingle()} side{side}";}
                    if(stableFrames>=2 && previousPreviousStance[side])
                    {
                        float jerk=(delta-previousDelta[side]).Length();
                        if(jerk>maxCorrectionJerk){maxCorrectionJerk=jerk;worstJerk=$"frame{frame} {clip} side{side}";}
                    }
                }
                previousAnkle[side]=corrected;previousCorrection[side]=correction;previousDelta[side]=delta;previousPreviousStance[side]=previousStance[side];previousStance[side]=stance[side];
            }
            var feet=fixture.GetProperty("feet").EnumerateArray().Single(part=>part.GetProperty("body").GetString()==body);
            var positions=feet.GetProperty("positions").EnumerateArray().ToArray();var weights=feet.GetProperty("weights").EnumerateArray().ToArray();var indices=feet.GetProperty("joints").EnumerateArray().ToArray();
            for(int i=0;i<positions.Length;i++)
            {
                var values=positions[i].EnumerateArray().Select(v=>v.GetSingle()).ToArray();Vector3 position=new(values[0],values[1],values[2]);
                if(!stance[position.X>0 ? 0 : 1])continue;
                var weight=weights[i].EnumerateArray().Select(v=>v.GetSingle()).ToArray();var joint=indices[i].EnumerateArray().Select(v=>v.GetInt32()).ToArray();
                Vector3 skinned=Vector3.Zero;for(int k=0;k<4;k++)skinned+=Vector3.Transform(position,inverseBind[joint[k]]*Global(joints[joint[k]]))*weight[k];
                Vector3 world=Vector3.Transform(skinned,root);worst=MathF.Max(worst,Height(world)-world.Y);checks++;
            }
            previousClip=clip;frame++;
        }
        Console.WriteLine($"Dynamic foot IK: {frame} frames, {checks} shoe contacts; penetration {worst:F6}m; planted delta {maxSlip:F6}m ({worstSlip}); IK offset second difference {maxCorrectionJerk:F6}m ({worstJerk})");
        Assert.True(checks>1000);
        Assert.InRange(worst,0,.002f);
        Assert.InRange(maxSlip,0,.025f);
        Assert.InRange(maxCorrectionJerk,0,.05f);
    }
    [FootPlacementFixtureFact]
    public void ActualWeightedOnlyProfilesReuseCachesWithoutPerUpdateAllocations()
    {
        using var json=JsonDocument.Parse(File.ReadAllText(Environment.GetEnvironmentVariable("AETHER_FOOT_IK_FIXTURE")!));
        var fixture=json.RootElement;
        string[] names=fixture.GetProperty("names").EnumerateArray().Select(x=>x.GetString()!).ToArray();
        var pose=fixture.GetProperty("motion").EnumerateArray().First(x=>x.GetProperty("clip").GetString()=="Idle").GetProperty("pose").EnumerateArray().Select(ReadMatrix).ToArray();
        float scale=fixture.GetProperty("scale").GetSingle();var root=Matrix4x4.CreateScale(scale)*Matrix4x4.CreateTranslation(0,.003827193f,0);
        foreach(string body in new[]{"MalePeasantFeet","FemalePeasantFeet","MaleRangerFeetBoots","FemaleRangerFeet"})
        foreach(bool rigidSeed in new[]{true,false})
        {
            var solver=ImportedSolver(fixture,names,body,rigidSeed);int queries=0;
            Func<Vector3,GroundContact?> ground=p=>{queries++;return new GroundContact(new(p.X,.2f*p.X+.1f*p.Z,p.Z),Vector3.Normalize(new(-.2f,1,-.1f)));};
            for(int i=0;i<100;i++)solver.Update(pose,root,1f/60,ground);
            queries=0;long allocated=GC.GetAllocatedBytesForCurrentThread(),start=Stopwatch.GetTimestamp();
            for(int i=0;i<500;i++)solver.Update(pose,root,1f/60,ground);
            long end=Stopwatch.GetTimestamp();
            Assert.Equal(allocated,GC.GetAllocatedBytesForCurrentThread());
            Console.WriteLine($"IK cached {body} rigidSeed={rigidSeed}: {queries/500f:F0} surface queries/tick, {(end-start)*1_000_000.0/Stopwatch.Frequency/500:F2}us/tick (host .NET, not browser)");
        }
    }
    private static FootPlacement ImportedSolver(JsonElement fixture,string[] names,string? body=null,bool includeRigidSeed=false)
    {
        int Joint(string name)=>Array.IndexOf(names,name);
        var profile=fixture.GetProperty("feet").EnumerateArray().First(x=>body==null || x.GetProperty("body").GetString()==body).GetProperty("profile");
        Vector3 Point(JsonElement x){var v=x.EnumerateArray().Select(y=>y.GetSingle()).ToArray();return new(v[0],v[1],v[2]);}
        Vector3[] Supports(string side)=>profile.GetProperty(side).EnumerateArray().Select(Point).ToArray();
        FootPlacementSoleVertex[] Vertices(string side)=>profile.GetProperty(side+"Vertices").EnumerateArray().Select(x=>new FootPlacementSoleVertex(x.GetProperty("influences").EnumerateArray().Select(y=>new FootPlacementInfluence(Joint(y.GetProperty("joint").GetString()!),Point(y.GetProperty("position")),y.GetProperty("weight").GetSingle(),Joint(y.GetProperty("anchor").GetString()!))).ToArray())).ToArray();
        FootPlacementLeg Leg(string suffix,string side)
        {
            FootPlacementSoleVertex[] vertices=Vertices(side);
            return new(Joint("thigh_"+suffix),Joint("calf_"+suffix),Joint("foot_"+suffix),Joint("ball_"+suffix),profile.GetProperty(side+"SoleHeight").GetSingle())
            {SolePoints=includeRigidSeed || vertices.Length==0 ? Supports(side) : null,SoleVertices=vertices.Length>0 ? vertices : null};
        }
        return new FootPlacement(new FootPlacementRig(Joint("pelvis"),Leg("l","left"),Leg("r","right")));
    }
    [Fact]
    public void GroundNormalMagnitudeDoesNotChangeWalkabilityOrTheSolvedPose()
    {
        var pose=Pose();
        Matrix4x4[]? reference=null;
        foreach(float magnitude in new[]{1f,.01f,1e-20f,100f,1e20f})
        {
            var corrected=Settle(Create(),pose,Matrix4x4.Identity,p=>new GroundContact(new(p.X,.2f*p.X,p.Z),new Vector3(-.2f,1,0)*magnitude));
            if(reference==null){reference=corrected;continue;}
            for(int i=0;i<pose.Length;i++)Assert.InRange(Vector3.Distance(reference[i].Translation,corrected[i].Translation),0,.00001f);
        }
        foreach(float magnitude in new[]{.01f,1f,100f})
        {
            Assert.Empty(Create().Update(pose,Matrix4x4.Identity,1f/60,p=>new GroundContact(new(p.X,.1f,p.Z),new Vector3(10,1,0)*magnitude)).ToArray());
        }
    }
    [Theory]
    [InlineData(1)]
    [InlineData(2)]
    [InlineData(3)]
    public void SingularLegAnchorsPreserveTheBaselineAndResetContacts(int joint)
    {
        var solver=Create();var pose=Pose();Func<Vector3,GroundContact?> ground=p=>new GroundContact(new(p.X,.1f,p.Z),Vector3.UnitY);
        Settle(solver,pose,Matrix4x4.Identity,ground);
        var invalid=(Matrix4x4[])pose.Clone();
        invalid[joint]=Matrix4x4.CreateScale(0,1,1)*Matrix4x4.CreateTranslation(pose[joint].Translation);
        Assert.Empty(solver.Update(invalid,Matrix4x4.Identity,1f/60,ground).ToArray());
        Assert.Equal(7,solver.Update(pose,Matrix4x4.Identity,1f/60,ground).Length);
    }
    private static Matrix4x4 ReadMatrix(JsonElement values)
    {
        var m=values.EnumerateArray().Select(x=>x.GetSingle()).ToArray();
        return new(m[0],m[1],m[2],m[3],m[4],m[5],m[6],m[7],m[8],m[9],m[10],m[11],m[12],m[13],m[14],m[15]);
    }
}

public sealed class FootPlacementFixtureFactAttribute : FactAttribute
{
    public FootPlacementFixtureFactAttribute()
    {
        if(string.IsNullOrEmpty(Environment.GetEnvironmentVariable("AETHER_FOOT_IK_FIXTURE")))Skip="Requires an exported real-game FK/skin fixture through AETHER_FOOT_IK_FIXTURE";
    }
}
