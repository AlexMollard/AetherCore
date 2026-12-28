using AetherCore;
using System;
using System.Numerics;

namespace AetherGame;

public sealed class SliceMarker : EntityScript
{
	private Entity _vita;
	private float _elapsed;

	public override void OnUpdate(float deltaTime)
	{
		if (!_vita.IsValid)
		{
			_vita = Scene.Find("Vita Hero");
		}
		if (!_vita.IsValid)
		{
			return;
		}

		SetOffset("J_Bip_C_Hips", 0.0f, -1.0f, 0.5f);
		SetOffset("J_Bip_C_UpperChest", 0.0f, 2.0f, -0.5f);
		SetOffset("J_Bip_C_Neck", 0.0f, -1.0f, 0.5f);
		SetOffset("J_Bip_C_Head", 1.0f, -3.0f, 1.5f);
		SetOffset("J_Bip_L_UpperArm", 0.0f, 0.0f, 12.0f);
		SetOffset("J_Bip_L_LowerArm", 0.0f, -2.0f, -4.0f);
		SetOffset("J_Bip_R_UpperArm", 0.0f, 0.0f, -10.0f);
		SetOffset("J_Bip_R_LowerArm", 0.0f, 2.0f, 3.0f);

		_elapsed += deltaTime;
		const float cycle = 4.8f;
		float phase = _elapsed % cycle;
		float blink = phase < 0.12f ? MathF.Sin(phase / 0.12f * MathF.PI) : 0.0f;
		Animation.SetMorphWeight(_vita, "joy", 0.12f);
		Animation.SetMorphWeight(_vita, "blink", blink);
	}

	private void SetOffset(string joint, float pitch, float yaw, float roll)
	{
		const float radians = MathF.PI / 180.0f;
		Animation.SetJointOffset(
			_vita,
			joint,
			Quaternion.CreateFromYawPitchRoll(yaw * radians, pitch * radians, roll * radians));
	}
}
