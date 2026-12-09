using System;
using System.Numerics;
using System.Text;

namespace AetherCore;

/// <summary>Horizontal text alignment.</summary>
public enum UiHAlign { Left = 0, Center = 1, Right = 2 }

/// <summary>Vertical text alignment.</summary>
public enum UiVAlign { Top = 0, Middle = 1, Bottom = 2 }

/// <summary>Characters a text box accepts. ANDed with its allowed-characters string.</summary>
public enum UiContentType { Any = 0, Integer = 1, Decimal = 2, Alphanumeric = 3, Host = 4 }

/// <summary>Whether authored canvas units are output pixels or scale uniformly with a reference resolution.</summary>
public enum UiScaleMode { ConstantPixel = 0, ScaleWithReference = 1 }

/// <summary>An image's fill: its colour, or a gradient tinted by its colour.</summary>
public enum UiGradient { None = 0, Linear = 1, Radial = 2 }

/// <summary>The outline an image is drawn in. See <see cref="Ui.SetImageShape"/>.</summary>
public enum UiImageShape { Rect = 0, Circle = 1, Polygon = 2, Ring = 3 }

/// <summary>One coloured range of a text label: UTF-8 byte start and length, and its colour.</summary>
[System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
public struct TextColorRun
{
    public int Start;
    public int Length;
    public Vector4 Color;

    public TextColorRun(int start, int length, Vector4 color)
    {
        Start = start;
        Length = length;
        Color = color;
    }
}

/// <summary>One range of a text label drawn in another font (a bold name inside a chat line):
/// UTF-8 byte start and length, and the font's baked name as <see cref="Ui.SetFont"/> takes it.</summary>
public readonly struct TextFontRun
{
    public readonly int Start;
    public readonly int Length;
    public readonly string Font;

    public TextFontRun(int start, int length, string font)
    {
        Start = start;
        Length = length;
        Font = font;
    }
}

[System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
internal struct TextFontRunAbi
{
    public int Start;
    public int Length;
    public int NameStart;
    public int NameLength;
}

/// <summary>An image a text label draws inline wherever <see cref="Codepoint"/> appears in its
/// text (an item icon in a sentence): a square the height of the font's glyph box (capped by the
/// label's line height) that wraps, measures and aligns as one glyph. Use private-use codepoints
/// (U+E000-U+F8FF) no font of the label needs; <see cref="Texture"/> is a texture path as
/// <see cref="Ui.SetImageTexture"/> takes it.</summary>
public readonly struct TextInlineImage
{
    public readonly int Codepoint;
    public readonly string Texture;
    public readonly bool PixelArt;

    public TextInlineImage(int codepoint, string texture, bool pixelArt = false)
    {
        Codepoint = codepoint;
        Texture = texture;
        PixelArt = pixelArt;
    }
}

[System.Runtime.InteropServices.StructLayout(System.Runtime.InteropServices.LayoutKind.Sequential)]
internal struct TextInlineImageAbi
{
    public int Codepoint;
    public int PathStart;
    public int PathLength;
    public int PixelArt;
}

/// <summary>
/// In-game UI (Canvas) control from scripts. UI is built as entities - a Canvas
/// with Image / Text children - laid out with anchors, offsets and a pivot (the
/// same RectTransform model Unity uses). The engine reads UI live each frame, so
/// anything set here shows on the next rendered frame.
/// </summary>
public static class Ui
{
    // ── Creation ────────────────────────────────────────────────────────────────

    /// <summary>Create a full-screen UI canvas entity.</summary>
    public static Entity CreateCanvas() => new(Native.aether_ui_create_canvas());

    /// <summary>Current physical backing pixels per display point (maximum axis ratio).
    /// Uses effective browser canvas/CSS dimensions, including backing-size limits;
    /// unavailable or invalid displays return one. Input and GetRect stay in physical pixels.</summary>
    public static float GetDisplayScale() => Native.aether_ui_get_display_scale();

    /// <summary>Configure a canvas using a finite positive reference resolution.
    /// Invalid entities, modes or references return false without changing the canvas.</summary>
    public static bool SetCanvasScaling(Entity canvas, UiScaleMode mode, Vector2 referenceResolution)
        => Native.aether_ui_set_canvas_scaling(canvas.Id, (int)mode, referenceResolution) != 0;

    /// <summary>Output pixels per authored unit, resolved from current settings and the latest viewport.
    /// Accepts a canvas or descendant; invalid/unlaid-out canvases return one.</summary>
    public static float GetCanvasScale(Entity canvasOrElement) => Native.aether_ui_get_canvas_scale(canvasOrElement.Id);

    /// <summary>Logical canvas size. GetRect continues returning physical output pixels.
    /// Invalid canvases return zero; the viewport becomes available after the first layout.</summary>
    public static Vector2 GetCanvasSize(Entity canvasOrElement) => Native.aether_ui_get_canvas_size(canvasOrElement.Id);

    /// <summary>Convert physical screen pixels to authored units in the nearest owning canvas.
    /// Invalid entities use identity conversion.</summary>
    public static Vector2 ScreenToCanvas(Entity canvasOrElement, Vector2 screenPoint)
        => Native.aether_ui_screen_to_canvas(canvasOrElement.Id, screenPoint);

    /// <summary>Convert authored units to physical screen pixels in the nearest owning canvas.</summary>
    public static Vector2 CanvasToScreen(Entity canvasOrElement, Vector2 canvasPoint)
        => Native.aether_ui_canvas_to_screen(canvasOrElement.Id, canvasPoint);

    /// <summary>Set this canvas's draw order. Higher values draw over lower values;
    /// equal values use entity ID order. Returns false if the entity has no canvas.</summary>
    public static bool SetCanvasSortBias(Entity canvas, int sortBias)
        => Native.aether_ui_set_canvas_sort_bias(canvas.Id, sortBias) != 0;

    /// <summary>Create an image (panel) under <paramref name="canvas"/>. Pass an
    /// invalid entity to attach to the first canvas (creating one if none exists).</summary>
    public static Entity CreateImage(Entity canvas = default) => new(Native.aether_ui_create_image(canvas.Id));

    /// <summary>Create a text element under <paramref name="canvas"/> with initial text.</summary>
    public static Entity CreateText(Entity canvas = default, string text = "")
    {
        Entity e = new(Native.aether_ui_create_text(canvas.Id));
        if (!string.IsNullOrEmpty(text))
        {
            SetText(e, text);
        }
        return e;
    }

    // ── Text content ────────────────────────────────────────────────────────────

    /// <summary>Set a UI Text element's string. No-op if the entity has no UI Text.</summary>
    public static void SetText(Entity entity, string text) => Native.aether_ui_set_text(entity.Id, text);

    /// <summary>Read a UI Text element's current string (empty if none).</summary>
    public static unsafe string GetText(Entity entity)
    {
        Span<byte> buffer = stackalloc byte[512];
        fixed (byte* ptr = buffer)
        {
            int written = Native.aether_ui_get_text(entity.Id, ptr, buffer.Length);
            return written > 0 ? Encoding.UTF8.GetString(ptr, written) : string.Empty;
        }
    }

    // ── Layout (RectTransform) ────────────────────────────────────────────────────

    /// <summary>Anchor corners in normalized (0..1) parent space; equal min/max = a point anchor.</summary>
    public static void SetAnchors(Entity e, Vector2 min, Vector2 max) => Native.aether_ui_set_anchors(e.Id, min, max);

    /// <summary>Authored canvas-unit offsets of the rect's corners from the anchors.</summary>
    public static void SetOffsets(Entity e, Vector2 min, Vector2 max) => Native.aether_ui_set_offsets(e.Id, min, max);

    /// <summary>The rect's pivot / origin in normalized (0..1) self space.</summary>
    public static void SetPivot(Entity e, Vector2 pivot) => Native.aether_ui_set_pivot(e.Id, pivot);

    /// <summary>Place a <paramref name="width"/> x <paramref name="height"/> box at
    /// anchored position (<paramref name="x"/>, <paramref name="y"/>), honouring the pivot.</summary>
    /// <remarks>
    /// Y is DOWN, at every layer - anchors (<see cref="SetAnchors"/>: anchor.y = 0 is the
    /// TOP of the parent, 1.0 is the BOTTOM) and this offset both. For the common
    /// <c>pivot = (_, 1.0)</c> (used by every title/button/label in this codebase's own
    /// screens), a MORE NEGATIVE <paramref name="y"/> renders HIGHER on screen - the
    /// offset is the box's bottom edge, extending upward by <paramref name="height"/>.
    /// Confirmed at the pixel (native ResolveRect's anchor math, plus
    /// ui_shapes.slang's vertex shader through an unflipped Vulkan viewport), not
    /// merely inferred from another screen's numbers - see UiLayoutSystem.hpp's own
    /// comment on <c>ResolveRect</c> for the full trace. This has already been
    /// re-derived from scratch three times by three different people in one session;
    /// read this before a fourth.
    /// </remarks>
    public static void SetRect(Entity e, float x, float y, float width, float height)
        => Native.aether_ui_set_rect(e.Id, x, y, width, height);

    // ── Text style ────────────────────────────────────────────────────────────────

    public static void SetTextColor(Entity e, Vector4 color) => Native.aether_ui_set_text_color(e.Id, color);

    /// <summary>Set the glyph size, in authored canvas units, of whichever text-bearing element this is:
    /// a text label, a text box, or a button's label.</summary>
    public static void SetFontSize(Entity e, float pixelSize) => Native.aether_ui_set_font_size(e.Id, pixelSize);

    /// <summary>
    /// The size an element's glyphs are drawn at, or zero if it draws none.
    /// </summary>
    /// <remarks>
    /// For a game that offers type size as a setting: to scale an authored label you have to
    /// know what it was authored at, and the alternative is keeping a second copy of every
    /// authored size in script - the same number written twice, in two places that drift.
    /// </remarks>
    public static float GetFontSize(Entity e) => Native.aether_ui_get_font_size(e.Id);

    /// <summary>Measure the widest explicit line using this element's authored font and size (and,
    /// for a text label, its letter spacing and font runs), independent of canvas/display scale. Missing glyphs match the renderer. Returns zero
    /// for empty text and -1 for unavailable fonts/services or invalid elements/font sizes.</summary>
    public static float MeasureTextWidth(Entity element, string text) => Native.aether_ui_measure_text_width(element.Id, text);

    /// <summary>Set a text label's line advance in authored canvas units; zero retains default
    /// font leading. Returns false for non-text entities, negative or nonfinite values.</summary>
    public static bool SetTextLineHeight(Entity text, float lineHeight) => Native.aether_ui_set_text_line_height(text.Id, lineHeight) != 0;

    /// <summary>Set the font by baked name (e.g. "IBMPlexMono-Italic", "PixelStorm"), on a
    /// text label, a text box, or a button's label.</summary>
    public static void SetFont(Entity e, string fontName) => Native.aether_ui_set_font(e.Id, fontName);

    /// <summary>Toggle word-wrap to the element's rect width (default on). Off = single line, for
    /// manually laid-out runs.</summary>
    public static void SetTextWrap(Entity e, bool wrap) => Native.aether_ui_set_text_wrap(e.Id, wrap ? 1 : 0);
    public static void SetTextAlign(Entity e, UiHAlign h, UiVAlign v) => Native.aether_ui_set_text_align(e.Id, (int)h, (int)v);

    /// <summary>Draw a drop shadow: the same glyphs again, offset (canvas units, y down) and
    /// recoloured, under the text. Alpha 0 removes it.</summary>
    public static void SetTextShadow(Entity e, Vector4 color, Vector2 offset) => Native.aether_ui_set_text_shadow(e.Id, color, offset);

    /// <summary>Outline the glyphs, <paramref name="width"/> canvas units wide, under the fill.
    /// Width 0 removes it.</summary>
    public static void SetTextOutline(Entity e, float width, Vector4 color) => Native.aether_ui_set_text_outline(e.Id, width, color);

    /// <summary>Colour byte ranges of a text label differently (coloured chat tags). Ranges are
    /// UTF-8 byte offsets into its text; later runs win where they overlap; text outside every run
    /// keeps the text colour. An empty span clears them. Layout is unaffected.</summary>
    public static unsafe void SetTextRunColors(Entity e, ReadOnlySpan<TextColorRun> runs)
    {
        fixed (TextColorRun* pointer = runs)
        {
            Native.aether_ui_set_text_run_colors(e.Id, pointer, runs.Length);
        }
    }

    /// <summary>Draw byte ranges of a text label in other fonts, e.g. a bold weight for a name.
    /// Ranges are UTF-8 byte offsets into its text; later runs win where they overlap. Unlike colour
    /// runs these change layout: each glyph advances by its own font, and <see cref="MeasureTextWidth"/>
    /// applies the same ranges to the string it measures. Line height stays with the label's font,
    /// and a codepoint the run's font lacks falls back to it. An empty span clears them. Returns
    /// false for a non-text entity.</summary>
    public static unsafe bool SetTextRunFonts(Entity e, ReadOnlySpan<TextFontRun> runs)
    {
        int nameBytes = 0;
        foreach (TextFontRun run in runs)
        {
            nameBytes += Encoding.UTF8.GetByteCount(run.Font ?? string.Empty);
        }
        byte[] names = new byte[nameBytes];
        TextFontRunAbi[] abi = new TextFontRunAbi[runs.Length];
        int cursor = 0;
        for (int i = 0; i < runs.Length; i++)
        {
            string font = runs[i].Font ?? string.Empty;
            int written = Encoding.UTF8.GetBytes(font, 0, font.Length, names, cursor);
            abi[i] = new TextFontRunAbi { Start = runs[i].Start, Length = runs[i].Length, NameStart = cursor, NameLength = written };
            cursor += written;
        }
        fixed (TextFontRunAbi* runPointer = abi)
        fixed (byte* namePointer = names)
        {
            return Native.aether_ui_set_text_run_fonts(e.Id, runPointer, abi.Length, namePointer, names.Length) != 0;
        }
    }

    /// <summary>Set a text label's tracking: canvas units added after every glyph, as CSS
    /// letter-spacing (negative tightens). Zero is the default. Measurement includes it. Returns
    /// false for non-text entities or nonfinite values.</summary>
    public static bool SetTextLetterSpacing(Entity text, float spacing)
        => Native.aether_ui_set_text_letter_spacing(text.Id, spacing) != 0;

    /// <summary>Replace a text label's inline image table: each listed codepoint in its text draws as
    /// that image instead of a glyph, anywhere it appears, so substrings, wrapped lines and pages keep
    /// their images. <see cref="MeasureTextWidth"/> on the label counts them. Re-applying the same
    /// table is free. An empty span clears it. Returns false for a non-text entity.</summary>
    public static unsafe bool SetTextInlineImages(Entity text, ReadOnlySpan<TextInlineImage> images)
    {
        int pathBytes = 0;
        foreach (TextInlineImage image in images)
        {
            pathBytes += Encoding.UTF8.GetByteCount(image.Texture ?? string.Empty);
        }
        byte[] paths = new byte[pathBytes];
        TextInlineImageAbi[] abi = new TextInlineImageAbi[images.Length];
        int cursor = 0;
        for (int i = 0; i < images.Length; i++)
        {
            string path = images[i].Texture ?? string.Empty;
            int written = Encoding.UTF8.GetBytes(path, 0, path.Length, paths, cursor);
            abi[i] = new TextInlineImageAbi { Codepoint = images[i].Codepoint, PathStart = cursor, PathLength = written, PixelArt = images[i].PixelArt ? 1 : 0 };
            cursor += written;
        }
        fixed (TextInlineImageAbi* imagePointer = abi)
        fixed (byte* pathPointer = paths)
        {
            return Native.aether_ui_set_text_inline_images(text.Id, imagePointer, abi.Length, pathPointer, paths.Length) != 0;
        }
    }

    /// <summary>The codepoint of the inline image (<see cref="SetTextInlineImages"/>) drawn under
    /// <paramref name="point"/> (screen px, as <see cref="Contains"/>), or 0 when there is none or the
    /// label is hidden. It follows the label's wrapping, alignment, rotation and clip, so a hover
    /// tooltip can name the image: <c>Ui.TextInlineImageAt(label, Input.MousePosition)</c>.</summary>
    public static int TextInlineImageAt(Entity text, Vector2 point) => (int)Native.aether_ui_text_inline_image_at(text.Id, point);

    // ── Image style ───────────────────────────────────────────────────────────────

    public static void SetImageColor(Entity e, Vector4 color) => Native.aether_ui_set_image_color(e.Id, color);
    public static void SetImageCornerRadius(Entity e, float radius) => Native.aether_ui_set_image_corner_radius(e.Id, radius);

    /// <summary>Show a texture (VFS path, e.g. "project://assets/icon.png") on a UI image;
    /// pass an empty string to clear back to a solid colour fill.</summary>
    public static void SetImageTexture(Entity e, string path) => Native.aether_ui_set_image_texture(e.Id, path);

    /// <summary>Show a camera's live render texture (<see cref="Camera.SetRenderTexture"/>) on a
    /// UI image, every frame while the camera's texture is active. The image draws nothing until
    /// the renderer has built the texture, a frame or two after it is requested. Pass
    /// <c>default</c> to go back to the image's own texture or fill.</summary>
    public static void SetImageCamera(Entity e, Entity camera = default) => Native.aether_ui_set_image_camera(e.Id, camera.Id);

    /// <summary>Sample this image's texture nearest-neighbour rather than linear. Pixel art
    /// scaled up under a linear sampler blurs; this keeps the texels square.</summary>
    public static void SetImagePixelArt(Entity e, bool enabled)
        => Native.aether_ui_set_image_pixel_art(e.Id, enabled ? 1 : 0);

    /// <summary>Fill the image with a two-stop gradient tinted by its colour (white draws the stops
    /// as given; fading the colour's alpha fades it). <paramref name="angleDegrees"/> follows CSS:
    /// 0 runs towards the top, 90 to the right, 180 (default) downwards; radial ignores it.
    /// <see cref="UiGradient.None"/> returns to the plain colour fill.</summary>
    public static void SetImageGradient(Entity e, UiGradient kind, Vector4 start, Vector4 end, float angleDegrees = 180f)
        => Native.aether_ui_set_image_gradient(e.Id, (int)kind, start, end, end, 2, 0.5f, angleDegrees);

    /// <summary>Three-stop gradient: <paramref name="middle"/> sits at <paramref name="middleStop"/> (0..1).</summary>
    public static void SetImageGradient(Entity e, UiGradient kind, Vector4 start, Vector4 middle, Vector4 end, float middleStop = 0.5f, float angleDegrees = 180f)
        => Native.aether_ui_set_image_gradient(e.Id, (int)kind, start, middle, end, 3, middleStop, angleDegrees);

    /// <summary>Stroke the image's edge, <paramref name="width"/> canvas units inside it. Width 0 removes it.</summary>
    public static void SetImageStroke(Entity e, float width, Vector4 color) => Native.aether_ui_set_image_stroke(e.Id, width, color);

    /// <summary>A soft shadow behind the image, or a glow (bright colour, zero offset). Offset, blur
    /// and spread are canvas units; alpha 0 removes it. With <paramref name="inset"/> it is an inner
    /// shadow instead (spread is ignored). The shadow never changes the element's hit area.</summary>
    public static void SetImageShadow(Entity e, Vector4 color, Vector2 offset, float blur, float spread = 0f, bool inset = false)
        => Native.aether_ui_set_image_shadow(e.Id, color, offset, blur, spread, inset ? 1 : 0);

    /// <summary>
    /// The image's outline. <paramref name="parameters"/> depends on the shape:
    /// <list type="bullet">
    /// <item><see cref="UiImageShape.Rect"/>: per-corner radii (top-left, top-right, bottom-right,
    /// bottom-left) in canvas units; a negative corner uses <see cref="SetImageCornerRadius"/>.</item>
    /// <item><see cref="UiImageShape.Circle"/>: unused; the circle fits the rect.</item>
    /// <item><see cref="UiImageShape.Polygon"/>: (sides, rotation degrees clockwise); 0 puts a flat edge at the bottom.</item>
    /// <item><see cref="UiImageShape.Ring"/>: (thickness, start degrees clockwise from 12 o'clock, sweep degrees); a 360 sweep is a full ring.</item>
    /// </list>
    /// Textured images (including a camera's render texture) clip to a rect, circle or polygon, e.g.
    /// (8, 0) for a flat-topped octagon portrait frame; a ring clips them to the rect.
    /// </summary>
    public static void SetImageShape(Entity e, UiImageShape shape, Vector4 parameters = default)
        => Native.aether_ui_set_image_shape(e.Id, (int)shape, parameters);

    /// <summary>Turn the element by <paramref name="degrees"/> clockwise about its pivot. Children turn
    /// with it, and clicks land on the turned shape. Clip regions stay screen-aligned.</summary>
    public static void SetRotation(Entity e, float degrees) => Native.aether_ui_set_rotation(e.Id, degrees);

    /// <summary>Round this element's clip (turning the clip on if <see cref="SetClip"/> has not);
    /// half the size or more makes a circle, e.g. a round minimap. Clipped-away corners are not
    /// clickable. Only the innermost mask's radius applies: an outer rounded mask clips by its
    /// rectangle beneath an inner mask.</summary>
    public static void SetClipRadius(Entity e, float radius) => Native.aether_ui_set_clip_radius(e.Id, radius);

    // ── Interactivity (poll these to make a button) ───────────────────────────────

    /// <summary>The element's resolved rect as (x, y, width, height) in screen px
    /// (valid after the first frame's layout pass).</summary>
    public static Vector4 GetRect(Entity e) => Native.aether_ui_get_rect(e.Id);

    /// <summary>True if <paramref name="point"/> (screen px) is inside the element's current rect.</summary>
    public static bool Contains(Entity e, Vector2 point) => Native.aether_ui_contains_point(e.Id, point) != 0;

    /// <summary>True while the cursor is over the element - independent of
    /// <see cref="IsFocused"/>/<see cref="HasFocus"/>. Resting the mouse over a
    /// selectable never moves the keyboard by itself (see <see cref="HasFocus"/>'s own
    /// remarks); this is the query a hover highlight styles from instead.</summary>
    public static bool IsHovered(Entity e) => Contains(e, Input.MousePosition);

    /// <summary>True while the element is hovered and the left mouse button is held.</summary>
    public static bool IsPressed(Entity e) => IsHovered(e) && Input.IsMouseDown(MouseButton.Left);

    /// <summary>True on the frame the element is clicked (hovered + left button pressed this frame).</summary>
    public static bool WasClicked(Entity e) => IsHovered(e) && Input.IsMousePressed(MouseButton.Left);

    // ── Selection / focus (driven by the engine's UiNavigationSystem) ─────────────
    // Give an element a UI Selectable component and the engine handles spatial keyboard
    // navigation and click across the active selectables (mouse hover styles only, via
    // IsHovered above - it never moves the keyboard). Screens just style by IsFocused
    // and act on WasActivated - no manual index/hover/click tracking.

    /// <summary>True while this selectable is the focused one.</summary>
    public static bool IsFocused(Entity e) => Native.aether_ui_is_focused(e.Id) != 0;

    /// <summary>True on the frame this selectable is activated (Enter/Space while focused, or a click).</summary>
    public static bool WasActivated(Entity e) => Native.aether_ui_was_activated(e.Id) != 0;

    /// <summary>The element currently holding the keyboard, or an invalid entity when
    /// nothing does.</summary>
    /// <remarks>
    /// Committed by the engine's navigation pass BEFORE the frame's first script runs, so
    /// every script that asks gets the same answer whatever order they update in. That is
    /// what makes <see cref="HasFocus"/> safe to gate gameplay on where a flag written by
    /// one script and read by another is not.
    /// </remarks>
    public static Entity FocusedElement => new(Native.aether_ui_focused_entity());

    /// <summary>
    /// True while the UI owns the keyboard - a menu item is highlighted, or a field is
    /// being typed into.
    /// </summary>
    /// <remarks>
    /// The gate a character controller wants: no focus means the player is playing, and
    /// focus means the letters they are typing (or the arrows they are navigating a menu
    /// with) belong to the interface and must not also be steering. The engine never
    /// focuses anything on its own - not even by resting the mouse over a selectable,
    /// which only ever styles as <see cref="IsHovered"/> until a click, a keyboard
    /// direction, Tab, a gamepad direction, or <see cref="SetFocus"/> actually claims it
    /// - so this is false for a screen the player has not reached for: a HUD does not
    /// silently disable the game by existing, and neither does the cursor merely
    /// drifting across one of its widgets.
    /// </remarks>
    public static bool HasFocus => Native.aether_ui_focused_entity() != 0;

    /// <summary>
    /// Make an element navigable - focusable by mouse, arrow keys, d-pad and stick, and
    /// activatable by click, Enter/Space or the gamepad's A button.
    /// </summary>
    /// <remarks>
    /// Scene-authored widgets already carry this. Call it for UI you build at runtime, or for
    /// elements assembled by hand out of images and text, so they join the same navigation
    /// every other screen uses instead of tracking a highlight index themselves.
    /// <para><see cref="SetFocus"/> only works on an element that is selectable, so call this
    /// first.</para>
    /// </remarks>
    public static void SetSelectable(Entity e, bool selectable = true) => Native.aether_ui_set_selectable(e.Id, selectable ? 1 : 0);

    /// <summary>Make this selectable the focused one.</summary>
    public static void SetFocus(Entity e) => Native.aether_ui_set_focus(e.Id);

    /// <summary>
    /// Leave nothing focused, handing Enter/Space back to the game.
    /// </summary>
    /// <remarks>
    /// The engine never focuses an element on its own, so this is a real resting state
    /// rather than a value the next frame overwrites. Call it when an in-game panel that
    /// took the keyboard - a chat box, a console - is done with it: a selectable that
    /// keeps focus is still activated by Enter <em>and Space</em>, which is how a HUD
    /// text field quietly turns the jump button into "start typing". A click that lands
    /// on nothing selectable already does this on its own - the engine's own way of a
    /// player clicking out of a field or a highlighted menu item - so most screens never
    /// need to call this explicitly at all.
    /// </remarks>
    public static void ClearFocus() => Native.aether_ui_clear_focus();

    /// <summary>Enable/disable navigation to this selectable (locked items set false).</summary>
    public static void SetInteractable(Entity e, bool interactable) => Native.aether_ui_set_interactable(e.Id, interactable ? 1 : 0);

    /// <summary>Clip this element's draws and its whole subtree to its own rect (Unity's
    /// RectMask2D) - the primitive a scrollable list needs. Combine with a "content"
    /// child positioned via <see cref="SetOffsets"/> and driven by
    /// <see cref="Input.ScrollDelta"/> to build an actual scroll view; nested clips
    /// intersect. <paramref name="padding"/> shrinks the clip inward on every side.
    /// Idempotent in both directions.</summary>
    public static void SetClip(Entity e, bool enabled, float padding = 0f) => Native.aether_ui_set_clip(e.Id, enabled ? 1 : 0, padding);

    // ── Widgets (engine-drawn UISlider / UIToggle / UIButton / UIProgressBar) ──────
    // These components render themselves and are driven by the engine's UiWidgetSystem
    // (keyboard adjust when focused, mouse drag, toggle flip). Scripts just read/seed the
    // value and poll WasChanged to persist.

    /// <summary>Create a slider under <paramref name="canvas"/>, driven by the engine's
    /// UiWidgetSystem (keyboard when focused, mouse drag). Defaults to range 0..1, step
    /// 0.05 - call <see cref="SetSliderRange"/> for anything else (volume, FOV, ...).</summary>
    public static Entity CreateSlider(Entity canvas = default) => new(Native.aether_ui_create_slider(canvas.Id));

    /// <summary>Set a slider's value range and step (0 = continuous). Clamps its current
    /// value into the new range.</summary>
    public static void SetSliderRange(Entity e, float minValue, float maxValue, float step = 0.05f)
        => Native.aether_ui_set_slider_range(e.Id, minValue, maxValue, step);

    /// <summary>Create a toggle under <paramref name="canvas"/>.</summary>
    public static Entity CreateToggle(Entity canvas = default) => new(Native.aether_ui_create_toggle(canvas.Id));

    /// <summary>Create a read-only progress bar under <paramref name="canvas"/>. No
    /// UISelectable, no focus, no WasChanged - script-driven only.</summary>
    public static Entity CreateProgressBar(Entity canvas = default) => new(Native.aether_ui_create_progress_bar(canvas.Id));

    /// <summary>Current slider value in its own units (min..max).</summary>
    public static float GetSliderValue(Entity e) => Native.aether_ui_get_slider_value(e.Id);

    /// <summary>Set a slider's value (clamped to its min..max).</summary>
    public static void SetSliderValue(Entity e, float value) => Native.aether_ui_set_slider_value(e.Id, value);

    /// <summary>Current toggle state.</summary>
    public static bool GetToggle(Entity e) => Native.aether_ui_get_toggle(e.Id) != 0;

    /// <summary>Set a toggle's state.</summary>
    public static void SetToggle(Entity e, bool on) => Native.aether_ui_set_toggle(e.Id, on ? 1 : 0);

    /// <summary>Current progress-bar fill (0..1).</summary>
    public static float GetProgress(Entity e) => Native.aether_ui_get_progress(e.Id);

    /// <summary>Set a progress-bar's fill (clamped 0..1).</summary>
    public static void SetProgress(Entity e, float value) => Native.aether_ui_set_progress(e.Id, value);

    /// <summary>A button's label text.</summary>
    public static unsafe string GetButtonLabel(Entity e)
    {
        Span<byte> buffer = stackalloc byte[256];
        fixed (byte* ptr = buffer)
        {
            int written = Native.aether_ui_get_button_label(e.Id, ptr, buffer.Length);
            return written > 0 ? Encoding.UTF8.GetString(ptr, written) : string.Empty;
        }
    }

    /// <summary>Set a button's label (ASCII only).</summary>
    public static void SetButtonLabel(Entity e, string label) => Native.aether_ui_set_button_label(e.Id, label);

    /// <summary>True on the frame a slider, toggle, or text box on this entity was changed by the
    /// user (keyboard/drag/activation/typing). Poll this to persist settings.</summary>
    public static bool WasChanged(Entity e) => Native.aether_ui_was_changed(e.Id) != 0;

    // ── Button ────────────────────────────────────────────────────────────────────

    /// <summary>Create a button under <paramref name="canvas"/>. Pass an invalid entity to
    /// attach to the first canvas (creating one if none exists). The returned entity carries
    /// a real <c>UIButton</c> (so <see cref="GetButtonLabel"/>/<see cref="SetButtonLabel"/> work
    /// on it) and is selectable, so <see cref="WasActivated"/> picks up a mouse click,
    /// Enter/Space, or gamepad A through the engine's navigation system.</summary>
    public static Entity CreateButton(Entity canvas = default) => new(Native.aether_ui_create_button(canvas.Id));

    // ── Text box ──────────────────────────────────────────────────────────────────
    // A single-line editable field. Editing is modal: the player clicks it (or presses
    // Enter while it is focused) to start, and Enter/Escape/Tab/clicking away ends it.
    // Poll WasSubmitted to act on a committed value.

    /// <summary>Create an editable text box under <paramref name="canvas"/>.</summary>
    public static Entity CreateTextBox(Entity canvas = default) => new(Native.aether_ui_create_text_box(canvas.Id));

    /// <summary>The text box's current string (empty if the entity has none).</summary>
    public static unsafe string GetTextBoxText(Entity e)
    {
        Span<byte> buffer = stackalloc byte[512];
        fixed (byte* ptr = buffer)
        {
            int written = Native.aether_ui_get_text_box_text(e.Id, ptr, buffer.Length);
            return written > 0 ? Encoding.UTF8.GetString(ptr, written) : string.Empty;
        }
    }

    /// <summary>Replace the text box's string; the caret moves to the end (ASCII only).</summary>
    public static void SetTextBoxText(Entity e, string text) => Native.aether_ui_set_text_box_text(e.Id, text);

    /// <summary>The greyed-out hint shown while the box is empty.</summary>
    public static void SetPlaceholder(Entity e, string text) => Native.aether_ui_set_text_box_placeholder(e.Id, text);

    /// <summary>Restrict which characters the box accepts.</summary>
    public static void SetContentType(Entity e, UiContentType type) => Native.aether_ui_set_text_box_content_type(e.Id, (int)type);

    /// <summary>Longest string the box will accept, in characters; 0 (or less) is unlimited.
    /// Enforced at the keystroke, so an over-long value is refused as it is typed rather than
    /// clipped later by whatever reads the field.</summary>
    public static void SetMaxLength(Entity e, int maxLength) => Native.aether_ui_set_text_box_max_length(e.Id, maxLength);

    /// <summary>True on the frame the player pressed Enter to commit the field.</summary>
    public static bool WasSubmitted(Entity e) => Native.aether_ui_was_submitted(e.Id) != 0;

    /// <summary>True on the frame the player pressed Escape, reverting to the value on entry.</summary>
    public static bool WasCancelled(Entity e) => Native.aether_ui_was_cancelled(e.Id) != 0;

    /// <summary>True while the box owns the keyboard.</summary>
    public static bool IsEditing(Entity e) => Native.aether_ui_is_editing(e.Id) != 0;

    /// <summary>Focus the box and start editing, as a click would.</summary>
    public static void BeginEdit(Entity e) => Native.aether_ui_begin_edit(e.Id);

    // ── Custom-shader effects ─────────────────────────────────────────────────────
    // A UI element rendered by its own shader ("shaders://&lt;shader&gt;.spv"), drawn on top of the
    // batched UI. The shader reads params + two colours as push constants; meaning is shader-defined
    // (e.g. "ui_ink": params = (coverage, time, noiseAmp, edgeWidth), color0 = ink, color1 = edge).

    /// <summary>Create a full-screen effect element driven by the named UI shader.</summary>
    public static Entity CreateEffect(Entity canvas, string shader) => new(Native.aether_ui_create_effect(canvas.Id, shader));

    /// <summary>Set the effect's shader params (meaning is shader-defined).</summary>
    public static void SetEffectParams(Entity e, Vector4 param) => Native.aether_ui_set_effect_params(e.Id, param);

    /// <summary>Set the effect's two shader colours.</summary>
    public static void SetEffectColors(Entity e, Vector4 color0, Vector4 color1) => Native.aether_ui_set_effect_colors(e.Id, color0, color1);

    /// <summary>Set the effect's draw order within its background/overlay group: higher = drawn later
    /// (on top). Use a high value for a screen-transition overlay so it sits above per-screen overlays.</summary>
    public static void SetEffectSortOrder(Entity e, int sortOrder) => Native.aether_ui_set_effect_sort_order(e.Id, sortOrder);

    // ── Per-element materials ────────────────────────────────────────────────────
    // A UIMaterial applies a custom fragment shader to the element's OWN draw commands (its text
    // glyphs / image / rect), masked to their shapes - not a separate quad. params.x is conventionally
    // time. Add it via the editor/scene or SetMaterial, then animate with SetMaterialParams.

    /// <summary>Apply (get-or-add) a custom fragment shader to this UI element's own draw.</summary>
    public static void SetMaterial(Entity e, string shader) => Native.aether_ui_set_material(e.Id, shader);

    /// <summary>Set the element material's shader params (meaning is shader-defined; x is usually time).</summary>
    public static void SetMaterialParams(Entity e, Vector4 param) => Native.aether_ui_set_material_params(e.Id, param);

    /// <summary>Set the element material's two shader colours.</summary>
    public static void SetMaterialColors(Entity e, Vector4 color0, Vector4 color1) => Native.aether_ui_set_material_colors(e.Id, color0, color1);
}
