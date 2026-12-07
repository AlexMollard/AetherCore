using System.Numerics;
using AetherCore;

namespace AetherGame;

/// <summary>
/// Live 3D portrait of its own entity: a second camera renders only this entity into a
/// render texture that a UI image shows, clipped to a flat-topped octagon. The camera sits close
/// so the spinning entity overflows the frame and the clip shows. P pauses and resumes the portrait.
/// </summary>
public sealed class PortraitDemo : EntityScript
{
	public int Size = 256;
	public float DegreesPerSecond = 60.0f;

	private Entity _camera, _canvas;
	private bool _active = true;

	public override void OnAttach()
	{
		_camera = Camera.CreateFree(Self.Position + new Vector3(0.0f, 0.3f, 1.8f), 40.0f);
		_camera.MarkTransient();
		Camera.SetRenderRoot(_camera, Self);
		Camera.SetRenderTexture(_camera, Size, Size);

		_canvas = Ui.CreateCanvas();
		_canvas.MarkTransient();
		Entity frame = Ui.CreateImage(_canvas);
		Ui.SetAnchors(frame, Vector2.Zero, Vector2.Zero);
		Ui.SetPivot(frame, Vector2.Zero);
		Ui.SetRect(frame, 24, 24, Size + 16, Size + 16);
		Ui.SetImageColor(frame, new Vector4(0.08f, 0.09f, 0.12f, 0.85f));
		Vector4 octagon = new(8.0f, 0.0f, 0.0f, 0.0f); // 8 sides, rotation 0 = flat top and bottom
		Ui.SetImageShape(frame, UiImageShape.Polygon, octagon);
		Entity portrait = Ui.CreateImage(_canvas);
		Ui.SetAnchors(portrait, Vector2.Zero, Vector2.Zero);
		Ui.SetPivot(portrait, Vector2.Zero);
		Ui.SetRect(portrait, 32, 32, Size, Size);
		Ui.SetImageColor(portrait, Vector4.One); // CreateImage tints red by default.
		Ui.SetImageShape(portrait, UiImageShape.Polygon, octagon);
		Ui.SetImageStroke(portrait, 3.0f, new Vector4(0.85f, 0.65f, 0.3f, 1.0f));
		Ui.SetImageCamera(portrait, _camera);
	}

	public override void OnUpdate(float deltaTime)
	{
		Vector3 euler = Self.EulerDegrees;
		euler.Y = (euler.Y + DegreesPerSecond * deltaTime) % 360.0f;
		euler.X = 20.0f;
		Self.EulerDegrees = euler;
		if (Input.IsKeyPressed(Key.P))
		{
			_active = !_active;
			Camera.SetRenderTextureActive(_camera, _active);
		}
	}

	public override void OnDetach()
	{
		Camera.ClearRenderTexture(_camera);
		_camera.Destroy();
		_canvas.Destroy();
	}
}
