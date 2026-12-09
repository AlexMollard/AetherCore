#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#include <glm/glm.hpp>

#include "material/TextureHandle.hpp"
#include "scene/Entity.hpp"
#include "ui/UiTextEdit.hpp"

namespace aether::ui
{
	// Roots a UI subtree for layout resolution. UiLayoutSystem::ResolveCanvases
	struct UICanvas
	{
		enum class ScaleMode : std::uint8_t
		{
			ConstantPixel,
			ScaleWithReference
		};

		ScaleMode scaleMode = ScaleMode::ConstantPixel;
		glm::vec2 referenceResolution{1920.f, 1080.f};
		int sortBias = 0;
	};

	struct UIRect
	{
		glm::vec2 anchorMin{0.5f, 0.5f};
		glm::vec2 anchorMax{0.5f, 0.5f};
		glm::vec2 offsetMin{-50.f, -50.f};
		glm::vec2 offsetMax{50.f, 50.f};
		glm::vec2 pivot{0.5f, 0.5f};
		// (x, y, w, h) output px; runtime only, never serialized. Under rotation this is the rect at
		// its transformed centre with its own size - the drawn element is it turned by
		// resolvedRotation about its centre (see UiHitTest).
		glm::vec4 resolvedRect{0.f};
		float resolvedScale = 1.f; // authored canvas units to output px; runtime only
		// Authored, declared after the runtime pair above to keep existing positional initialisers valid.
		// Degrees, clockwise on screen, about the pivot. Children inherit it: they lay out in this
		// rect's unrotated frame and turn with it.
		float rotation = 0.f;
		float resolvedRotation = 0.f; // radians, clockwise, accumulated over ancestors; runtime only
		// The clip that applies to this element's own draws and pointer hits (ancestor and own
		// UIMasks; see NarrowClip). Runtime only.
		glm::vec4 resolvedClip{0.f};
		float resolvedClipRadius = 0.f;
		bool resolvedClipped = false;
	};

	struct UIImage
	{
		glm::vec4 color{1.f};
		float cornerRadius = 0.f;
		TextureHandle texture{};
		// Authored texture path; resolved to `texture` lazily by the draw builder when
		// `textureDirty` is set. Every other texture-bearing component stores the path
		// (SpriteRenderer, TileMap); this brings UIImage in line so reflection/MCP can set it.
		std::string texturePath;
		bool textureDirty = false;
		// Pixel-art sampling: the UI shader snaps UVs to texel centres.
		bool pixelArt = false;
		// Shows this camera's render texture (CameraRenderTextureComponent) instead of `texture`.
		// Runtime only; draws nothing until the renderer has published the texture.
		Entity camera{};
	};

	// Optional SDF styling for the UIImage on the same entity (shape, gradient, stroke, shadows).
	// Lengths are authored canvas units, angles degrees. Gradient stops are tinted by UIImage::color,
	// so fading an image's colour alpha still fades it. Without it, or with every option at its
	// default, the image draws exactly as before.
	struct UIImageStyle
	{
		enum class Shape : std::uint8_t
		{
			Rect,    // rounded by cornerRadii, or UIImage::cornerRadius where a corner is negative
			Circle,  // inscribed in the rect
			Polygon, // regular, inscribed in that circle; rotation 0 = flat edge at the bottom
			Ring,    // ring or arc in that circle
		};

		enum class Fill : std::uint8_t
		{
			Solid,
			Linear,
			Radial,
		};

		Shape shape = Shape::Rect;
		glm::vec4 cornerRadii{-1.f}; // top-left, top-right, bottom-right, bottom-left
		float sides = 6.f;
		float shapeRotation = 0.f; // Polygon, degrees clockwise
		float ringThickness = 4.f;
		float arcStart = 0.f;      // Ring, degrees clockwise from 12 o'clock
		float arcSweep = 360.f;    // Ring, degrees; 360 = full ring

		Fill fill = Fill::Solid;
		glm::vec4 gradientStart{1.f};
		glm::vec4 gradientMiddle{1.f};
		glm::vec4 gradientEnd{1.f};
		int gradientStops = 2;          // 2 or 3
		float gradientMiddleStop = 0.5f; // where the middle stop sits, 0..1
		float gradientAngle = 180.f;     // CSS convention: 0 = towards the top, 90 = right, 180 = down

		float strokeWidth = 0.f; // inside the shape's edge
		glm::vec4 strokeColor{0.f};

		glm::vec4 shadowColor{0.f}; // alpha 0 = none; a bright colour with no offset is a glow
		glm::vec2 shadowOffset{0.f};
		float shadowBlur = 0.f;
		float shadowSpread = 0.f;

		glm::vec4 innerShadowColor{0.f}; // alpha 0 = none
		glm::vec2 innerShadowOffset{0.f};
		float innerShadowBlur = 0.f;
	};

	// Marks a UI element as focusable/clickable. UiNavigationSystem tracks focus across the
	// active selectables (spatial keyboard nav + mouse hover/click) and sets `focused` /
	// `activated` for scripts. `group`/`interactable` are authored; the rest is runtime.
	struct UISelectable
	{
		std::string group;         // optional: arrow-key navigation stays within a group (empty = whole screen)
		bool interactable = true;  // false = skipped by navigation (locked/redacted items)
		bool focused = false;      // runtime: the currently focused selectable
		bool activated = false;    // runtime: true for the one frame it is activated
	};

	// One coloured range of a UIText: UTF-8 byte offsets into its text, end exclusive.
	struct UITextRunColor
	{
		std::uint32_t begin = 0;
		std::uint32_t end = 0;
		glm::vec4 color{1.f};
	};

	// One range of a UIText drawn in another font (a bold name inside a chat line): UTF-8 byte
	// offsets into its text, end exclusive. Line metrics stay with the text's own font.
	struct UITextRunFont
	{
		std::uint32_t begin = 0;
		std::uint32_t end = 0;
		std::string fontName;
	};

	// An image drawn inline in a UIText wherever `codepoint` appears in its text (an item icon in a
	// sentence): a square the height of the glyph box that wraps, measures and aligns as one glyph.
	// The codepoint lives in the text itself, so substrings, pages and truncation keep their icons.
	// Pick private-use codepoints; the table wins over the font.
	struct UITextInlineImage
	{
		std::uint32_t codepoint = 0;
		std::string texturePath;
		bool pixelArt = false; // snap UVs to texel centres, as UIImage::pixelArt

		bool operator==(const UITextInlineImage&) const = default;
	};

	struct UIText
	{
		enum class HAlign : std::uint8_t
		{
			Left,
			Center,
			Right
		};

		enum class VAlign : std::uint8_t
		{
			Top,
			Middle,
			Bottom
		};

		std::string text;
		std::string fontName = "Roboto";
		float pixelSize = 24.f;
		glm::vec4 color{1.f};
		HAlign hAlign = HAlign::Left;
		VAlign vAlign = VAlign::Top;
		bool wrap = true;
		float lineHeight = 0.f; // authored canvas units; zero keeps the font's legacy leading
		// Tracking: canvas units added after every glyph, as CSS letter-spacing (negative tightens).
		float letterSpacing = 0.f;
		// Drop shadow: the same glyphs again, offset (canvas units) and recoloured, drawn first.
		glm::vec4 shadowColor{0.f}; // alpha 0 = none
		glm::vec2 shadowOffset{1.f, 1.f};
		float outlineWidth = 0.f; // canvas units; 0 = none
		glm::vec4 outlineColor{0.f, 0.f, 0.f, 1.f};
		// Per-range colours over `color` (coloured chat tags). Later runs win where they overlap.
		// Shaping and measurement ignore them.
		std::vector<UITextRunColor> runColors;
		// Per-range fonts over `fontName` (a weight change mid-line). Later runs win where they
		// overlap; shaping and measurement use each glyph's own font.
		std::vector<UITextRunFont> runFonts;
		// Codepoints that draw as images instead of glyphs. Set inlineImagesDirty after changing
		// it; the draw builder then re-resolves inlineTextures.
		std::vector<UITextInlineImage> inlineImages;
		// Runtime: one registry ref per distinct inline image path, released on destroy.
		std::vector<std::pair<std::string, TextureHandle>> inlineTextures;
		bool inlineImagesDirty = false;
	};

	// Interactive horizontal slider. One entity; the draw builder renders track+fill+handle
	// and UiWidgetSystem drives value from keyboard (when focused) and mouse drag. Composes a
	// UISelectable for focus (added by the reflection PostSet hook).
	struct UISlider
	{
		float minValue = 0.f;
		float maxValue = 1.f;
		float step = 0.05f; // 0 = continuous
		float value = 0.5f; // real units, clamped to [min,max]
		glm::vec4 trackColor{0.10f, 0.11f, 0.14f, 1.f};
		glm::vec4 fillColor{0.30f, 0.85f, 1.f, 1.f};
		glm::vec4 handleColor{0.30f, 0.85f, 1.f, 1.f};
		float handleRadius = 10.f;
		float cornerRadius = 4.f;
		bool changed = false;  // runtime: user moved value this frame
		bool dragging = false; // runtime: mouse drag in progress
		float pulse = 1.f;     // runtime: focus alpha multiplier for the handle
	};

	struct UIToggle
	{
		bool on = false;
		glm::vec4 trackColor{0.15f, 0.17f, 0.22f, 1.f}; // track when off
		glm::vec4 onColor{0.30f, 0.85f, 1.f, 1.f};      // track when on
		glm::vec4 knobColor{0.90f, 0.95f, 1.f, 1.f};
		float knobRadius = 9.f;
		float cornerRadius = 12.f; // pill
		bool changed = false;      // runtime
		float pulse = 1.f;         // runtime
		// Animated knob position 0 (off/left) .. 1 (on/right). Eased toward `on` each frame so the
		// knob slides and the track cross-fades instead of snapping. Seeded to `on` on a programmatic
		// SetToggle so opening a screen doesn't animate; a user flip animates from the current value.
		float knobT = -1.f; // <0 = uninitialised: first update snaps to `on`
	};

	struct UIButton
	{
		std::string label;
		std::string fontName = "Roboto";
		float pixelSize = 24.f;
		UIText::HAlign hAlign = UIText::HAlign::Center;
		UIText::VAlign vAlign = UIText::VAlign::Middle;
		// Confirmed live against Sandbox's MainMenu: at the old {0.07,0.08,0.10} this was
		// only ~0.02-0.03 per channel off a typical dark panel background - imperceptible,
		// so every runtime-created button (no scene-authored override) read as bare
		// floating text with no button "chrome" at all, focused or not. Raised both tiers
		// together, same neutral hue, so unfocused still reads as "a raised, clickable
		// chip" and focused reads as clearly brighter than that baseline rather than only
		// marginally so. Scene-authored buttons elsewhere (Hollowtide/INKBOUND/Whisper)
		// bake their own explicit bg_color/bg_color_focused and are unaffected - see
		// bgColorFocused's own note below for why that is safe to confirm, not assume.
		glm::vec4 bgColor{0.13f, 0.14f, 0.18f, 1.f};
		glm::vec4 textColor{0.70f, 0.75f, 0.85f, 1.f};
		// Was identical to bgColor - a focused button had zero background/border
		// differentiation anywhere in the engine, only textColorFocused's cyan. Lightened
		// (not re-hued) so a script that never touches these fields still shows a visible
		// selection at a glance without reading as a different widget. Any scene-authored
		// button already has an explicit bg_color_focused baked in its .scene.toml (see
		// Hollowtide/INKBOUND/Whisper) and is unaffected - this only reaches runtime-created
		// buttons (Ui.CreateButton, which has no color override at all) and future
		// Inspector-added buttons left at default.
		glm::vec4 bgColorFocused{0.24f, 0.28f, 0.36f, 1.f};
		glm::vec4 textColorFocused{0.30f, 0.85f, 1.f, 1.f};
		float cornerRadius = 4.f;
	};

	// Read-only meter. No interaction, no UISelectable.
	struct UIProgressBar
	{
		float value = 0.f; // normalized 0..1
		glm::vec4 trackColor{0.10f, 0.11f, 0.14f, 1.f};
		glm::vec4 fillColor{0.30f, 0.85f, 1.f, 1.f};
		float cornerRadius = 4.f;
	};

	// Clips this element's own draws and its whole subtree to its UIRect (Unity's RectMask2D).
	// Nested masks intersect. The clip is a screen-space pixel rect tested per fragment, so it
	// costs nothing extra in the batch - masked and unmasked commands share one draw.
	struct UIMask
	{
		bool enabled = true;
		float padding = 0.f; // shrink the clip inwards on every side
		// Rounds the clip; half the size or more makes a circle (a round minimap). Nested masks: the
		// innermost mask's rect, intersected with its ancestors' rects, takes the innermost mask's
		// radius - outer masks then clip by rectangle only (see NarrowClip).
		float cornerRadius = 0.f;
	};

	// While the focused element carries this, UiNavigationSystem yields its keys: arrows, Enter
	// and Space reach the element instead of moving or activating focus. Tab still navigates, so
	// there is always a keyboard way out. A marker rather than a flag on UITextBox, so a future
	// dropdown or spinner claims the keyboard the same way without nav learning new types.
	struct UIKeyboardCapture
	{
	};

	// Interactive single-line text field. One entity: the draw builder renders background, text,
	// selection and caret, and UiTextBoxSystem drives editing. Composes a UISelectable for focus
	// (added by the reflection PostSet hook). Editing logic lives in UiTextEdit as pure functions.
	struct UITextBox
	{
		std::string text;
		std::string placeholder;
		std::string fontName = "Roboto";
		std::string allowedChars; // non-empty = whitelist, ANDed with contentType
		TextContentType contentType = TextContentType::Any;
		int maxLength = 0;   // 0 = unlimited
		bool password = false;
		float pixelSize = 20.f;
		float cornerRadius = 4.f;
		float padding = 8.f;
		glm::vec4 bgColor{0.07f, 0.08f, 0.10f, 1.f};
		glm::vec4 bgColorFocused{0.10f, 0.12f, 0.16f, 1.f};
		glm::vec4 textColor{0.90f, 0.94f, 1.f, 1.f};
		glm::vec4 placeholderColor{0.45f, 0.48f, 0.55f, 1.f};
		glm::vec4 caretColor{0.30f, 0.85f, 1.f, 1.f};
		glm::vec4 selectionColor{0.20f, 0.45f, 0.70f, 1.f};

		// runtime, never authored
		bool editing = false;
		bool changed = false;   // text changed this frame
		bool submitted = false; // Enter committed this frame
		bool cancelled = false; // Escape reverted this frame
		bool dragging = false;  // mouse selection drag in progress
		// Script-driven begin-edit request, consumed by UiTextBoxSystem. A script's write to
		// UISelectable::activated cannot survive to the frame UiTextBoxSystem observes it:
		// UiNavigationSystem::Update runs first next frame and unconditionally re-stamps
		// `activated` from live mouse/Enter/Space input, clobbering whatever the script set. This
		// flag is a one-shot channel that bypasses that race, so Ui.BeginEdit has a way in.
		bool pendingEdit = false;
		int caret = 0;
		int selectionAnchor = 0;
		float scrollX = 0.f;
		float caretTimer = 0.f;
		float repeatTimer = 0.f;
		int repeatKey = 0;              // GLFW code of the key currently repeating (0 = none)
		std::string committedText;      // snapshot taken on edit entry, restored by Escape
		double lastClickTime = -1.0;    // for double-click word select (-1 = no click to pair with)
		glm::vec2 lastClickPos{0.f};    // ...which also has to be near the previous click, not just soon after
	};

	// A UI element drawn by its OWN shader pipeline ("shaders://<shader>.spv"), on top of the
	// batched UI shapes. The element's UIRect gives the quad; params/colors are handed to the
	// shader as push constants (shader-defined meaning). Used for full-screen effects like the
	// ink transition; created at runtime and never serialized. The batched shape builder ignores
	// entities that carry this, so an effect element emits nothing into ui_shapes.
	struct UIEffect
	{
		std::string shader;      // e.g. "ui_ink" -> shaders://ui_ink.spv
		glm::vec4 params{0.f};   // shader-defined (ink: coverage, time, noiseAmp, edgeWidth)
		glm::vec4 color0{0.f};   // shader-defined (ink: ink body colour)
		glm::vec4 color1{0.f};   // shader-defined (ink: edge/rim colour)
		bool background = false; // true = drawn BEHIND the batched UI (menu backdrops); false = on top (overlays)
		int sortOrder = 0;       // draw order within the background/overlay group: higher = later = on top
		                         // (e.g. a screen-transition overlay sits above per-screen overlays like ink drips)
	};

	// A custom fragment shader applied to THIS element's own draw commands (its text glyphs, image,
	// or rect) - not a separate quad like UIEffect. The element still uses the shared UI vertex
	// shader, so the custom fragment receives the real glyph/quad geometry + font atlas and the
	// effect is masked to the actual letter shapes. shader "ui_glitch_text" -> shaders://ui_glitch_text.spv.
	struct UIMaterial
	{
		std::string shader;    // fragment shader name (project shader stem)
		glm::vec4 params{0.f}; // shader-defined (x is conventionally time, driven from a script)
		glm::vec4 color0{0.f}; // shader-defined
		glm::vec4 color1{0.f}; // shader-defined
	};
} // namespace aether::ui
