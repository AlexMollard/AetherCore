using System;
using System.Numerics;
namespace AetherCore;

// Legless creatures rest their actual bottom contact points on the support
// surface. They use body tilt and clearance, rather than invented biped joints.
public sealed class SurfaceBodyPlacement
{
	private readonly Vector3[] contacts;
	private bool initialized;
	private Quaternion rotation=Quaternion.Identity;
	public Vector3 Position {get;private set;}
	public Vector3 EulerDegrees {get;private set;}
	public SurfaceBodyPlacement(params Vector3[] contacts)
	{
		ArgumentNullException.ThrowIfNull(contacts);
		if(contacts.Length is <1 or >96)throw new ArgumentOutOfRangeException(nameof(contacts));
		foreach(Vector3 point in contacts)
		{
			if(!float.IsFinite(point.X) || !float.IsFinite(point.Y) || !float.IsFinite(point.Z))throw new ArgumentException("Body contacts must be finite.",nameof(contacts));
		}
		this.contacts=(Vector3[])contacts.Clone();
	}
	public void Reset(){initialized=false;rotation=Quaternion.Identity;}
	public bool Step(Vector3 root,float deltaTime,Func<Vector3,GroundContact?> ground)
	{
		if(ground==null || !float.IsFinite(root.X+root.Y+root.Z) || !float.IsFinite(deltaTime) || deltaTime<=0)return false;
		GroundContact? center=ground(root);if(center==null)return false;
		Vector3 normal=center.Value.Normal;
		if(!float.IsFinite(normal.X+normal.Y+normal.Z) || !float.IsFinite(normal.LengthSquared()) || normal.LengthSquared()<.0001f || normal.Y<=0)return false;
		normal=Vector3.Normalize(normal);
		float maximumTilt=35*MathF.PI/180;
		float pitch=Math.Clamp(MathF.Atan2(normal.Z,normal.Y),-maximumTilt,maximumTilt);
		float roll=Math.Clamp(MathF.Asin(Math.Clamp(-normal.X,-1,1)),-maximumTilt,maximumTilt);
		Quaternion target=Quaternion.CreateFromYawPitchRoll(0,pitch,roll);
		rotation=initialized ? Quaternion.Slerp(rotation,target,1-MathF.Exp(-14*MathF.Min(deltaTime,.1f))) : target;
		initialized=true;
		float height=float.NegativeInfinity;
		foreach(Vector3 contact in contacts)
		{
			Vector3 offset=Vector3.Transform(contact,rotation);
			GroundContact? support=ground(new(root.X+offset.X,root.Y,root.Z+offset.Z));
			if(support is GroundContact hit && float.IsFinite(hit.Position.Y))height=MathF.Max(height,hit.Position.Y-offset.Y);
		}
		if(!float.IsFinite(height))return false;
		Position=new(root.X,height,root.Z);
		Vector3 up=Vector3.Transform(Vector3.UnitY,rotation);
		EulerDegrees=new(MathF.Atan2(up.Z,up.Y)*180/MathF.PI,0,MathF.Asin(Math.Clamp(-up.X,-1,1))*180/MathF.PI);
		return true;
	}
}
