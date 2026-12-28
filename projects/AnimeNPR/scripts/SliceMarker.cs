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

		_elapsed += deltaTime;

		float breath = MathF.Sin(_elapsed * 1.25f);
		float sway = MathF.Sin(_elapsed * 0.71f);
		float glanceYaw = 4.5f * MathF.Sin(_elapsed * 0.43f) + 2.0f * MathF.Sin(_elapsed * 0.19f + 1.3f);
		float glancePitch = 1.4f * MathF.Sin(_elapsed * 0.57f + 0.7f);
		float curiosity = MathF.Pow(MathF.Max(0.0f, MathF.Sin(_elapsed * 0.31f - 0.8f)), 4.0f);
		float attentionYaw = 6.0f * curiosity * (MathF.Sin(_elapsed * 0.17f) >= 0.0f ? 1.0f : -1.0f);

		SetOffset("J_Bip_C_Hips", 0.0f, -1.0f + sway * 0.45f, 0.5f - sway * 0.25f);
		SetOffset("J_Bip_C_UpperChest", breath * 0.45f, 2.0f + sway * 0.7f, -0.5f + sway * 0.35f);
		SetOffset("J_Bip_C_Neck", glancePitch * 0.45f, -1.0f + glanceYaw * 0.3f, 0.5f + sway * 0.4f);
		SetOffset("J_Bip_C_Head", 1.0f + glancePitch, -3.0f + glanceYaw + attentionYaw, 1.5f - sway * 0.6f);
		SetOffset("J_Adj_L_FaceEye", glancePitch * 0.55f, glanceYaw + attentionYaw * 0.7f, 0.0f);
		SetOffset("J_Adj_R_FaceEye", glancePitch * 0.55f, glanceYaw + attentionYaw * 0.7f, 0.0f);
		SetOffset("J_Bip_L_UpperArm", breath * 0.2f, 3.0f + sway * 0.5f, 48.0f + sway * 0.5f);
		SetOffset("J_Bip_L_LowerArm", 0.0f, -5.0f - sway * 0.3f, -12.0f);
		SetOffset("J_Bip_R_UpperArm", breath * 0.2f, -3.0f - sway * 0.5f, -48.0f - sway * 0.45f);
		SetOffset("J_Bip_R_LowerArm", 0.0f, 5.0f + sway * 0.3f, 12.0f);

		float blinkPhase = _elapsed % 5.6f;
		float blink = BlinkPulse(blinkPhase, 0.55f, 0.13f);
		if ((int)(_elapsed / 5.6f) % 3 == 1)
		{
			blink = MathF.Max(blink, BlinkPulse(blinkPhase, 0.78f, 0.11f));
		}
		float smile = 0.16f + 0.035f * MathF.Sin(_elapsed * 0.37f) + curiosity * 0.035f;

		Animation.SetMorphWeight(_vita, "joy", smile);
		Animation.SetMorphWeight(_vita, "fun", 0.025f + curiosity * 0.055f);
		Animation.SetMorphWeight(_vita, "surprised", curiosity * 0.018f);
		Animation.SetMorphWeight(_vita, "a", 0.025f + MathF.Max(0.0f, breath) * 0.018f);
		Animation.SetMorphWeight(_vita, "blink", blink);
	}

	private static float BlinkPulse(float time, float start, float duration)
	{
		float local = (time - start) / duration;
		return local is >= 0.0f and <= 1.0f ? MathF.Sin(local * MathF.PI) : 0.0f;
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
