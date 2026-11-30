using System;
using System.Numerics;
using AetherCore;
using Xunit;

namespace AetherCore.Tests;

public sealed class SurfaceBodyPlacementTests
{
    [Fact]
    public void RejectsInvalidOrUnboundedAuthoredContactSets()
    {
        Assert.Throws<ArgumentNullException>(()=>new SurfaceBodyPlacement(null!));
        Assert.Throws<ArgumentOutOfRangeException>(()=>new SurfaceBodyPlacement());
        Assert.Throws<ArgumentOutOfRangeException>(()=>new SurfaceBodyPlacement(new Vector3[97]));
        Assert.Throws<ArgumentException>(()=>new SurfaceBodyPlacement(new Vector3(float.NaN,0,0)));
    }

    [Fact]
    public void KeepsEveryContactAboveTheSameSlopedSurface()
    {
        Vector3[] points={new(-.5f,.01f,0),new(.5f,.01f,0),new(0,.01f,-.4f)};
        var body=new SurfaceBodyPlacement(points);
        Func<Vector3,GroundContact?> surface=p=>new GroundContact(new(p.X,2+.3f*p.X-.2f*p.Z,p.Z),Vector3.Normalize(new(-.3f,1,.2f)));
        for(int frame=0;frame<60;frame++)Assert.True(body.Step(new(3,0,4),1f/60,surface));
        Vector3 radians=body.EulerDegrees*(MathF.PI/180);
        Quaternion rotation=Quaternion.CreateFromYawPitchRoll(radians.Y,radians.X,radians.Z);
        foreach(Vector3 point in points)
        {
            Vector3 world=Vector3.Transform(point,rotation)+body.Position;
            Assert.InRange(world.Y-surface(world)!.Value.Position.Y,-.00001f,.0001f);
        }
    }

    [Fact]
    public void HandlesMissingSurfacesAndReusesItsBuffers()
    {
        var body=new SurfaceBodyPlacement(Vector3.Zero);
        Assert.False(body.Step(Vector3.Zero,.016f,null!));
        Assert.False(body.Step(Vector3.Zero,.016f,_=>null));
        Func<Vector3,GroundContact?> surface=p=>new GroundContact(new(p.X,0,p.Z),Vector3.UnitY);
        for(int frame=0;frame<100;frame++)body.Step(Vector3.Zero,.016f,surface);
        long before=GC.GetAllocatedBytesForCurrentThread();
        for(int frame=0;frame<100;frame++)body.Step(Vector3.Zero,.016f,surface);
        Assert.Equal(before,GC.GetAllocatedBytesForCurrentThread());
    }
}
