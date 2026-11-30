using System;
using System.Numerics;

public static class VillageMath
{
	public static bool TryGround(Vector2 pointer, Vector2 origin, Vector2 unitX, Vector2 unitZ, out Vector2 ground)
	{
		Vector2 x = unitX - origin, z = unitZ - origin, p = pointer - origin;
		float determinant = x.X * z.Y - z.X * x.Y;
		ground = default;
		if (!float.IsFinite(determinant) || MathF.Abs(determinant) < 0.0001f) return false;
		ground = new((p.X * z.Y - z.X * p.Y) / determinant, (x.X * p.Y - p.X * x.Y) / determinant);
		return float.IsFinite(ground.X) && float.IsFinite(ground.Y);
	}

	public static bool HitCircle(Vector2 point, Vector2 center, float radius)
		=> Vector2.DistanceSquared(point, center) <= radius * radius;
}
