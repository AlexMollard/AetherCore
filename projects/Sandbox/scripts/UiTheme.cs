using System.Numerics;
using AetherCore;

namespace AetherGame;

/// <summary>
/// Shared visual language for every screen this project builds from script - Main Menu,
/// Pause Menu, Settings, the spawn catalogue, the HUD. One file so a later palette change
/// is a single edit instead of a grep across five screens that each invented their own
/// Vector4 literals, which is exactly the "per-screen invention" the UI/UX design called
/// out as the thing to avoid.
///
/// Constants only, deliberately: this is not a theming SYSTEM (no runtime palette swap,
/// no per-element override table) because nothing asked for one - just the numbers every
/// other Ui*.cs file in this project should read instead of picking its own.
/// </summary>
public static class UiTheme
{
    /// <summary>A runtime-only canvas that scales with the window, so text stays readable at 1440p and 4K.</summary>
    public static Entity CreateCanvas()
    {
        Entity canvas = Ui.CreateCanvas();
        Ui.SetCanvasScaling(canvas, UiScaleMode.ScaleWithReference, new Vector2(1600.0f, 900.0f));
        canvas.MarkTransient();
        return canvas;
    }

    /// <summary>Distance from the left edge to the menus' content.</summary>
    public const float MenuLeft = 110.0f;

    /// <summary>The menus' left-hand shade and title, drawn over the live backdrop.</summary>
    public static void CreateMenuHeading(Entity canvas, string title)
    {
        Entity shade = Ui.CreateImage(canvas);
        Ui.SetAnchors(shade, Vector2.Zero, new Vector2(0.62f, 1.0f));
        Ui.SetOffsets(shade, Vector2.Zero, Vector2.Zero);
        Ui.SetImageColor(shade, Vector4.One);
        Ui.SetImageGradient(shade, UiGradient.Linear, new Vector4(0.03f, 0.03f, 0.04f, 0.94f), new Vector4(0.03f, 0.03f, 0.04f, 0.0f), 90.0f);

        CreateHeadingText(canvas, "AETHERCORE", -300.0f, 22.0f, Accent, 8.0f);
        CreateHeadingText(canvas, title, -270.0f, 84.0f, TextColor, -1.0f);
    }

    private static void CreateHeadingText(Entity canvas, string text, float y, float size, Vector4 color, float spacing)
    {
        Entity label = Ui.CreateText(canvas, text);
        Ui.SetAnchors(label, new Vector2(0.0f, 0.5f), new Vector2(0.0f, 0.5f));
        Ui.SetPivot(label, Vector2.Zero);
        Ui.SetRect(label, MenuLeft, y, 800.0f, size * 1.25f);
        Ui.SetTextAlign(label, UiHAlign.Left, UiVAlign.Middle);
        Ui.SetFontSize(label, size);
        Ui.SetTextColor(label, color);
        Ui.SetTextLetterSpacing(label, spacing);
    }

    // ── Panel ─────────────────────────────────────────────────────────────────────
    public static readonly Vector4 PanelBackground = new(0.05f, 0.05f, 0.07f, 0.92f);
    public const float PanelCornerRadius = 8.0f;

    // ── Text ──────────────────────────────────────────────────────────────────────
    public static readonly Vector4 TextColor = new(0.95f, 0.95f, 0.97f, 1.0f);
    public static readonly Vector4 TextMuted = new(0.62f, 0.62f, 0.68f, 1.0f);
    public const float FontSizeHeader = 28.0f;
    public const float FontSizeBody = 18.0f;
    public const float FontSizeHint = 16.0f;

    // ── Accent ────────────────────────────────────────────────────────────────────
    // One accent colour, used for anything that wants to read as "the interactive one" -
    // a focused/selected tile border, a value fill bar. Chosen close to PhysicsGun's own
    // HeldEmissiveTint hue so the HUD's held-prop tint and every menu's accent agree.
    public static readonly Vector4 Accent = new(0.93f, 0.47f, 0.30f, 1.0f);

    // ── Crosshair (HUD) ───────────────────────────────────────────────────────────
    public static readonly Vector4 CrosshairIdle = new(1.0f, 1.0f, 1.0f, 0.85f);
    public static readonly Vector4 CrosshairHolding = new(0.35f, 0.75f, 1.0f, 0.9f);
    public static readonly Vector4 CrosshairRotating = new(1.0f, 0.75f, 0.3f, 0.9f);

    // ── Layout rhythm ─────────────────────────────────────────────────────────────
    public const float Spacing = 8.0f;
    public const float SpacingLarge = 16.0f;

    // ── Button rows ───────────────────────────────────────────────────────────────
    public const float ButtonWidth = 260.0f;
    public const float ButtonHeight = 44.0f;
}
