using AetherCore;
using System;
using System.Numerics;

namespace AetherGame;

public sealed class SliceMarker : EntityScript
{
	private Entity _vita;
	private Entity _camera;
	private HumanoidPerformance? _performance;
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

		_performance ??= CreatePerformance();
		_performance?.Update(deltaTime);
		if (_performance is null)
		{
			return;
		}

		_performance.SetLocomotion(1.0f);

		_elapsed += deltaTime;
		const float omega = MathF.PI * 2.0f / 26.0f;
		float phase = _elapsed * omega;
		var target = new Vector3(
			-5.4f + MathF.Sin(phase) * 4.2f,
			0.08f,
			-21.3f + MathF.Cos(phase) * 3.0f);
		var direction = Vector3.Normalize(new Vector3(
			MathF.Cos(phase) * 4.2f,
			0.0f,
			-MathF.Sin(phase) * 3.0f));
		_vita.Position = target;
		_vita.EulerDegrees = new Vector3(0.0f, RadiansToDegrees(MathF.Atan2(-direction.X, -direction.Z)), 0.0f);

		if (!_camera.IsValid)
		{
			_camera = Camera.Main;
		}
		if (_camera.IsValid)
		{
			Vector3 focus = target + Vector3.UnitY * 1.08f;
			Vector3 cameraRight = new Vector3(-direction.Z, 0.0f, direction.X);
			Vector3 cameraPosition = focus
				+ direction * 4.5f
				+ cameraRight * 1.35f
				+ Vector3.UnitY * 1.25f;
			Camera.SetPosition(_camera, cameraPosition);
			Vector3 viewDirection = Vector3.Normalize(focus - cameraPosition);
			Camera.SetYawPitch(
				_camera,
				RadiansToDegrees(MathF.Atan2(-viewDirection.X, -viewDirection.Z)),
				RadiansToDegrees(MathF.Asin(viewDirection.Y)));
		}
	}

	private HumanoidPerformance CreatePerformance()
	{
		return new HumanoidPerformance(_vita);
	}

	private static float RadiansToDegrees(float radians) => radians * (180.0f / MathF.PI);
}
