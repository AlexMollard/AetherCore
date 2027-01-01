#include "ui/UiDrawBuilder.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

#include <glm/gtc/packing.hpp>

#include "scene/CameraComponents.hpp"
#include "scene/Components.hpp"
#include "scene/Entity.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/World.hpp"
#include "material/TextureRegistry.hpp"
#include "ui/FontRegistry.hpp"
#include "ui/UiComponents.hpp"
#include "ui/UiLayoutSystem.hpp"
#include "ui/UiTextEdit.hpp"
#include "ui/UiWidgetSystem.hpp"

namespace aether::ui
{
	static bool IsPlainStyle(const UIImageStyle& s)
	{
		return s.shape == UIImageStyle::Shape::Rect && glm::all(glm::lessThan(s.cornerRadii, glm::vec4(0.f))) && s.fill == UIImageStyle::Fill::Solid
		        && s.strokeWidth <= 0.f && s.shadowColor.a <= 0.f && s.innerShadowColor.a <= 0.f;
	}

	// The image's style as the SDF shape it draws: lengths to output px, degrees to the shader's
	// radians (0 = +x), gradient stops tinted by the image colour.
	static UiSdfShape StyledShape(const UIRect& rect, const UIImage& img, const UIImageStyle& s)
	{
		const float scale = rect.resolvedScale;
		UiSdfShape shape;
		shape.rect = rect.resolvedRect;
		shape.shape = static_cast<UiSdfShapeKind>(s.shape);
		for (int i = 0; i < 4; ++i)
		{
			shape.cornerRadii[i] = (s.cornerRadii[i] < 0.f ? img.cornerRadius : s.cornerRadii[i]) * scale;
		}
		shape.sides = s.sides;
		shape.rotation = glm::radians(s.shapeRotation);
		shape.thickness = s.ringThickness * scale;
		shape.startAngle = glm::radians(s.arcStart - 90.f); // authored from 12 o'clock
		shape.sweepAngle = glm::radians(s.arcSweep);
		shape.fill = static_cast<UiSdfFillKind>(s.fill);
		if (s.fill == UIImageStyle::Fill::Solid)
		{
			shape.stops[0] = img.color;
		}
		else
		{
			const bool three = s.gradientStops >= 3;
			shape.stops[0] = s.gradientStart * img.color;
			shape.stops[1] = (three ? s.gradientMiddle : s.gradientEnd) * img.color;
			shape.stops[2] = s.gradientEnd * img.color;
			shape.stopCount = three ? 3 : 2;
			shape.middleStop = s.gradientMiddleStop;
			shape.gradientAngle = glm::radians(s.gradientAngle - 90.f); // CSS: 0 = towards the top
		}
		shape.strokeWidth = s.strokeWidth * scale;
		shape.strokeColor = s.strokeColor;
		shape.shadowColor = s.shadowColor;
		shape.shadowOffset = s.shadowOffset * scale;
		shape.shadowBlur = s.shadowBlur * scale;
		shape.shadowSpread = s.shadowSpread * scale;
		shape.innerShadowColor = s.innerShadowColor;
		shape.innerShadowOffset = s.innerShadowOffset * scale;
		shape.innerShadowBlur = s.innerShadowBlur * scale;
		return shape;
	}

	// cameraTarget: the live render texture a camera image shows, or null for an ordinary image.
	static void EmitImage(const UIRect& rect, const UIImage& img, const UIImageStyle* style, const TextureRegistry* textures, const CameraRenderTextureComponent* cameraTarget, int& layer, std::vector<UiDrawCommand>& out)
	{
		const bool styled = style != nullptr && !IsPlainStyle(*style);
		const bool textured = img.texture.IsValid() || cameraTarget != nullptr;
		if (styled && !textured)
		{
			EmitShapeSdf(StyledShape(rect, img, *style), layer, out);
			return;
		}

		UiSdfShape shape;
		if (styled)
		{
			// A textured image: its shadow under the texture, its stroke and inner shadow over it.
			shape = StyledShape(rect, img, *style);
			UiSdfShape under = shape;
			under.stops[0] = under.stops[1] = under.stops[2] = glm::vec4(0.f);
			under.strokeWidth = 0.f;
			under.innerShadowColor = glm::vec4(0.f);
			EmitShapeSdf(under, layer, out);
		}

		UiDrawCommand cmd;
		cmd.data0 = rect.resolvedRect;
		cmd.color = img.color;
		cmd.layer = layer++;
		if (textured)
		{
			cmd.type = kShapeTexturedRect;
			cmd.data1 = {0.f, 0.f, 1.f, 1.f};
			cmd.flags = img.pixelArt ? 1u : 0u;
			if (cameraTarget != nullptr)
			{
				// The texture is linear HDR: shade it with the main view's look (see kFlagTonemap).
				cmd.textureSlot = cameraTarget->textureSlot;
				cmd.flags |= kFlagTonemap;
				cmd.data2.w = std::bit_cast<std::uint32_t>(cameraTarget->exposure);
				cmd.data3.x = glm::packHalf2x16({cameraTarget->grade.x, cameraTarget->grade.y});
				cmd.data3.y = glm::packHalf2x16({cameraTarget->grade.z, cameraTarget->grade.w});
				cmd.data3.z = cameraTarget->tonemapMode;
			}
			else
			{
				cmd.textureSlot = textures != nullptr ? textures->ResolveSlot(img.texture) : 0xFFFFFFFFu;
			}
			// Images round their corners too (radius 0 leaves them square, as before). A textured
			// image takes one radius: a circle shape is a full one, other shapes keep cornerRadius;
			// a polygon clips to the same regular n-gon its shadow and stroke use.
			float radius = img.cornerRadius * rect.resolvedScale;
			if (styled && style->shape == UIImageStyle::Shape::Circle)
			{
				radius = 0.5f * std::min(rect.resolvedRect.z, rect.resolvedRect.w);
			}
			cmd.data2.x = std::bit_cast<std::uint32_t>(radius);
			if (styled && style->shape == UIImageStyle::Shape::Polygon)
			{
				cmd.data2.y = static_cast<std::uint32_t>(std::clamp(std::round(shape.sides), 3.f, 64.f));
				cmd.data2.z = std::bit_cast<std::uint32_t>(shape.rotation);
			}
		}
		else
		{
			cmd.type = kShapeRect;
			cmd.data1.x = img.cornerRadius * rect.resolvedScale;
		}
		out.push_back(cmd);

		if (styled)
		{
			UiSdfShape over = shape;
			over.stops[0] = over.stops[1] = over.stops[2] = glm::vec4(0.f);
			over.shadowColor = glm::vec4(0.f);
			EmitShapeSdf(over, layer, out);
		}
	}

	// How one inline image draws: its bindless slot (0xFFFFFFFF while not resident) and sampling.
	struct InlineImageDraw
	{
		std::uint32_t slot = 0xFFFFFFFFu;
		bool pixelArt = false;
	};

	// Optional extras for a run of glyphs; the default draws plain text.
	struct TextRunStyle
	{
		glm::vec4 shadowColor{0.f};
		glm::vec2 shadowOffset{0.f}; // px
		float outlineWidth = 0.f;    // px
		glm::vec4 outlineColor{0.f};
		const std::vector<UITextRunColor>* runs = nullptr;
		float letterSpacing = 0.f; // px
		std::span<const TextFontRun> fontRuns;
		std::span<const std::uint32_t> inlineImages; // codepoints, parallel to imageDraws
		std::span<const InlineImageDraw> imageDraws;
	};

	static void EmitTextRun(const glm::vec4& rect, const std::string& text, const std::string& fontName, float pixelSize, const glm::vec4& color, UIText::HAlign hAlign, UIText::VAlign vAlign, bool wrap, FontRegistry& fonts, int& layer, std::vector<UiDrawCommand>& out, float lineHeight = 0.f, const TextRunStyle& style = {})
	{
		const FontAsset* font = fonts.Load(fontName);
		if (font == nullptr || font->curveBindlessSlot == 0xFFFFFFFFu)
		{
			return;
		}

		// Shaped once: the shadow is the same glyphs again, offset and recoloured, drawn first.
		const std::vector<ShapedGlyph> glyphs = ShapeText(*font, text, pixelSize, rect, wrap, static_cast<int>(hAlign), static_cast<int>(vAlign), lineHeight, style.letterSpacing, style.fontRuns, style.inlineImages);
		// An inline image keeps its own colours and fades with the text. It skips the shadow and
		// outline passes and colour runs, which would tint the whole picture, not its silhouette. One
		// not resident yet keeps its space and draws once it is.
		const auto emitImage = [&](const ShapedGlyph& glyph)
		{
			const InlineImageDraw draw = static_cast<std::size_t>(glyph.image) < style.imageDraws.size() ? style.imageDraws[static_cast<std::size_t>(glyph.image)] : InlineImageDraw{};
			if (draw.slot == 0xFFFFFFFFu)
			{
				return;
			}
			UiDrawCommand cmd;
			cmd.type = kShapeTexturedRect;
			cmd.data0 = glyph.rect;
			cmd.data1 = {0.f, 0.f, 1.f, 1.f};
			cmd.color = {1.f, 1.f, 1.f, color.a};
			cmd.flags = draw.pixelArt ? 1u : 0u;
			cmd.textureSlot = draw.slot;
			cmd.layer = layer++;
			out.push_back(cmd);
		};
		const auto emit = [&](const ShapedGlyph& glyph, glm::vec2 offset, const glm::vec4& glyphColor, bool outline)
		{
			UiDrawCommand cmd;
			cmd.data0 = glyph.rect + glm::vec4(offset, 0.f, 0.f);
			cmd.data1 = glyph.bands;
			cmd.color = glyphColor;
			cmd.type = kShapeGlyph;
			cmd.layer = layer++;
			cmd.textureSlot = glyph.font != nullptr ? glyph.font->curveBindlessSlot : font->curveBindlessSlot;
			if (outline)
			{
				cmd.flags |= kGlyphFlagOutline;
				cmd.data2.x = glm::packUnorm4x8(style.outlineColor);
				cmd.data2.y = glm::packHalf2x16({style.outlineWidth, 0.f});
			}
			out.push_back(cmd);
		};
		if (style.shadowColor.a > 0.f)
		{
			for (const ShapedGlyph& glyph: glyphs)
			{
				if (glyph.image < 0)
				{
					emit(glyph, style.shadowOffset, style.shadowColor, false);
				}
			}
		}
		const bool outline = style.outlineWidth > 0.f && style.outlineColor.a > 0.f;
		for (const ShapedGlyph& glyph: glyphs)
		{
			if (glyph.image >= 0)
			{
				emitImage(glyph);
				continue;
			}
			glm::vec4 glyphColor = color;
			if (style.runs != nullptr)
			{
				for (const UITextRunColor& run: *style.runs)
				{
					if (glyph.byteOffset >= run.begin && glyph.byteOffset < run.end)
					{
						glyphColor = run.color; // later runs win
					}
				}
			}
			emit(glyph, glm::vec2(0.f), glyphColor, outline);
		}
	}

	// A label's run fonts that are resident (one that is not yet draws in the label's font until it
	// is) and its inline image codepoints. Shared by drawing and the inline image hit test.
	static void CollectTextRuns(const UIText& text, const FontRegistry& fonts, std::vector<TextFontRun>& fontRuns, std::vector<std::uint32_t>& images)
	{
		for (const UITextRunFont& run: text.runFonts)
		{
			const FontAsset* runFont = fonts.Get(run.fontName);
			if (runFont != nullptr && runFont->curveBindlessSlot != 0xFFFFFFFFu)
			{
				fontRuns.push_back({run.begin, run.end, runFont});
			}
		}
		for (const UITextInlineImage& image: text.inlineImages)
		{
			images.push_back(image.codepoint);
		}
	}

	// The label holds one registry ref per distinct inline image path: keep the refs its table
	// still names, acquire new paths, and hand back the rest.
	static void ResolveInlineImages(UIText& text, TextureRegistry& textures)
	{
		std::vector<std::pair<std::string, TextureHandle>> kept;
		for (const UITextInlineImage& image: text.inlineImages)
		{
			if (image.texturePath.empty() || std::ranges::any_of(kept, [&](const auto& held) { return held.first == image.texturePath; }))
			{
				continue;
			}
			const auto it = std::ranges::find_if(text.inlineTextures, [&](const auto& held) { return held.first == image.texturePath && held.second.IsValid(); });
			if (it != text.inlineTextures.end())
			{
				kept.emplace_back(image.texturePath, it->second);
				it->second = TextureHandle{};
			}
			else
			{
				kept.emplace_back(image.texturePath, textures.Acquire(image.texturePath));
			}
		}
		for (const auto& [path, handle]: text.inlineTextures)
		{
			if (handle.IsValid())
			{
				textures.Release(handle);
			}
		}
		text.inlineTextures = std::move(kept);
		text.inlineImagesDirty = false;
	}

	static void EmitText(const UIRect& rect, const UIText& text, FontRegistry& fonts, const TextureRegistry* textures, int& layer, std::vector<UiDrawCommand>& out)
	{
		const float scale = rect.resolvedScale;
		TextRunStyle style;
		style.shadowColor = text.shadowColor;
		style.shadowOffset = text.shadowOffset * scale;
		style.outlineWidth = text.outlineWidth * scale;
		style.outlineColor = text.outlineColor;
		style.runs = &text.runColors;
		style.letterSpacing = text.letterSpacing * scale;
		std::vector<TextFontRun> fontRuns;
		std::vector<std::uint32_t> images;
		CollectTextRuns(text, fonts, fontRuns, images);
		std::vector<InlineImageDraw> imageDraws;
		for (const UITextInlineImage& image: text.inlineImages)
		{
			InlineImageDraw draw{.pixelArt = image.pixelArt};
			const auto it = std::ranges::find_if(text.inlineTextures, [&](const auto& held) { return held.first == image.texturePath; });
			if (textures != nullptr && it != text.inlineTextures.end() && it->second.IsValid())
			{
				draw.slot = textures->ResolveSlot(it->second);
			}
			imageDraws.push_back(draw);
		}
		style.fontRuns = fontRuns;
		style.inlineImages = images;
		style.imageDraws = imageDraws;
		EmitTextRun(rect.resolvedRect, text.text, text.fontName, text.pixelSize * scale, text.color, text.hAlign, text.vAlign, text.wrap, fonts, layer, out, text.lineHeight * scale, style);
	}

	std::uint32_t TextInlineImageAt(const UIRect& rect, const UIText& text, FontRegistry& fonts, glm::vec2 point)
	{
		if (text.inlineImages.empty() || !UiHitTest(rect, point))
		{
			return 0;
		}
		const FontAsset* font = fonts.Load(text.fontName);
		if (font == nullptr)
		{
			return 0;
		}
		// Into the label's unturned frame: shaping places glyphs before RotateCommands turns them.
		point = UiScreenToLocal(rect, point);
		const float scale = rect.resolvedScale;
		std::vector<TextFontRun> fontRuns;
		std::vector<std::uint32_t> images;
		CollectTextRuns(text, fonts, fontRuns, images);
		const std::vector<ShapedGlyph> glyphs = ShapeText(*font, text.text, text.pixelSize * scale, rect.resolvedRect, text.wrap, static_cast<int>(text.hAlign), static_cast<int>(text.vAlign),
		        text.lineHeight * scale, text.letterSpacing * scale, fontRuns, images);
		for (const ShapedGlyph& glyph: glyphs)
		{
			if (glyph.image >= 0 && point.x >= glyph.rect.x && point.x < glyph.rect.x + glyph.rect.z && point.y >= glyph.rect.y && point.y < glyph.rect.y + glyph.rect.w)
			{
				return images[static_cast<std::size_t>(glyph.image)];
			}
		}
		return 0;
	}

	static bool WidgetFocused(World& world, Entity e)
	{
		const auto* sel = world.TryGet<UISelectable>(e);
		return sel != nullptr && sel->focused;
	}

	static void EmitSlider(World& world, Entity e, const UIRect& rect, const UISlider& s, int& layer, std::vector<UiDrawCommand>& out)
	{
		const glm::vec4 r = rect.resolvedRect;
		const float t = SliderNormalized(s.value, s.minValue, s.maxValue);
		const float pad = 2.f * rect.resolvedScale;
		const float innerX = r.x + pad, innerY = r.y + pad;
		const float innerW = std::max(r.z - 2.f * pad, 0.f), innerH = std::max(r.w - 2.f * pad, 0.f);
		const float fillW = innerW * t;

		UiDrawCommand track;
		track.type = kShapeRect;
		track.data0 = r;
		track.data1.x = s.cornerRadius * rect.resolvedScale;
		track.color = s.trackColor;
		track.layer = layer++;
		out.push_back(track);

		UiDrawCommand fill;
		fill.type = kShapeRect;
		fill.data0 = {innerX, innerY, std::max(fillW, rect.resolvedScale), innerH};
		fill.data1.x = std::max(s.cornerRadius * rect.resolvedScale - pad, 0.f);
		fill.color = s.fillColor;
		fill.layer = layer++;
		out.push_back(fill);

		const bool focused = WidgetFocused(world, e);
		UiDrawCommand handle;
		handle.type = kShapeCircle;
		handle.data0 = {innerX + fillW, r.y + r.w * 0.5f, (s.handleRadius + (focused ? 2.f : 0.f)) * rect.resolvedScale, 0.f};
		handle.color = s.handleColor;
		handle.color.a *= s.pulse;
		handle.layer = layer++;
		out.push_back(handle);
	}

	static void EmitToggle(World& world, Entity e, const UIRect& rect, const UIToggle& tg, int& layer, std::vector<UiDrawCommand>& out)
	{
		const glm::vec4 r = rect.resolvedRect;

		const float t = std::clamp(tg.knobT, 0.f, 1.f); // animated 0=off .. 1=on

		UiDrawCommand track;
		track.type = kShapeRect;
		track.data0 = r;
		track.data1.x = std::min(tg.cornerRadius * rect.resolvedScale, r.w * 0.5f);
		track.color = glm::mix(tg.trackColor, tg.onColor, t); // cross-fade instead of snap
		track.layer = layer++;
		out.push_back(track);

		const float pad = 2.f * rect.resolvedScale;
		const float leftX = r.x + pad + tg.knobRadius * rect.resolvedScale;
		const float rightX = r.x + r.z - pad - tg.knobRadius * rect.resolvedScale;
		const bool focused = WidgetFocused(world, e);
		UiDrawCommand knob;
		knob.type = kShapeCircle;
		knob.data0 = {glm::mix(leftX, rightX, t), r.y + r.w * 0.5f, (tg.knobRadius + (focused ? 1.f : 0.f)) * rect.resolvedScale, 0.f};
		knob.color = tg.knobColor;
		knob.color.a *= tg.pulse;
		knob.layer = layer++;
		// Keep the knob on the default pipeline: if the toggle carries the ink material, the track picks
		// it up but the knob stays a crisp, bright sliding dot instead of a muddy pixel-snapped blob.
		knob.flags |= kFlagNoMaterial;
		out.push_back(knob);
	}

	static void EmitProgressBar(const UIRect& rect, const UIProgressBar& p, int& layer, std::vector<UiDrawCommand>& out)
	{
		const glm::vec4 r = rect.resolvedRect;

		UiDrawCommand track;
		track.type = kShapeRect;
		track.data0 = r;
		track.data1.x = p.cornerRadius * rect.resolvedScale;
		track.color = p.trackColor;
		track.layer = layer++;
		out.push_back(track);

		const float pad = 2.f * rect.resolvedScale;
		const float innerW = std::max(r.z - 2.f * pad, 0.f);
		const float t = std::clamp(p.value, 0.f, 1.f);
		UiDrawCommand fill;
		fill.type = kShapeRect;
		fill.data0 = {r.x + pad, r.y + pad, std::max(innerW * t, rect.resolvedScale), std::max(r.w - 2.f * pad, 0.f)};
		fill.data1.x = std::max(p.cornerRadius * rect.resolvedScale - pad, 0.f);
		fill.color = p.fillColor;
		fill.layer = layer++;
		out.push_back(fill);
	}

	static void EmitButton(World& world, Entity e, const UIRect& rect, const UIButton& b, FontRegistry* fonts, int& layer, std::vector<UiDrawCommand>& out)
	{
		const bool focused = WidgetFocused(world, e);
		UiDrawCommand bg;
		bg.type = kShapeRect;
		bg.data0 = rect.resolvedRect;
		bg.data1.x = b.cornerRadius * rect.resolvedScale;
		bg.color = focused ? b.bgColorFocused : b.bgColor;
		bg.layer = layer++;
		out.push_back(bg);
		if (fonts != nullptr)
		{
			EmitTextRun(rect.resolvedRect, b.label, b.fontName, b.pixelSize * rect.resolvedScale, focused ? b.textColorFocused : b.textColor, b.hAlign, b.vAlign, false, *fonts, layer, out);
		}
	}

	static void EmitTextBox(World& world, Entity e, const UIRect& rect, const UITextBox& box, FontRegistry& fonts, int& layer, std::vector<UiDrawCommand>& out)
	{
		const glm::vec4 r = rect.resolvedRect;
		const float scale = rect.resolvedScale;
		const float pixelSize = box.pixelSize * scale;
		const float padding = box.padding * scale;
		const bool focused = WidgetFocused(world, e);

		UiDrawCommand bg;
		bg.type = kShapeRect;
		bg.data0 = r;
		bg.data1.x = box.cornerRadius * scale;
		bg.color = (focused || box.editing) ? box.bgColorFocused : box.bgColor;
		bg.layer = layer++;
		out.push_back(bg);

		// Padding insets the text from the border on all sides for LAYOUT (the line is centred in
		// this rect, and scrolling measures against its width).
		const glm::vec4 inner{r.x + padding, r.y + padding, std::max(r.z - 2.f * padding, 0.f), std::max(r.w - 2.f * padding, 0.f)};

		// ...but the CLIP is horizontal-only, spanning the box's full height. A single-line field
		// scrolls sideways, so the horizontal clip is what the feature needs; clipping vertically
		// to the padded rect just decapitates the glyphs whenever the font is taller than
		// (height - 2*padding), which is easy to hit at default sizes. Ascenders and descenders
		// now run to the box edge instead of being chopped top and bottom.
		const glm::vec4 clipRect{inner.x, r.y, inner.z, r.w};

		const FontAsset* font = fonts.Load(box.fontName);
		if (font == nullptr)
		{
			return;
		}

		const bool showPlaceholder = box.text.empty();
		const std::string display = showPlaceholder ? box.placeholder : DisplayText(box.text, box.password);
		// The placeholder always sits at the left edge. scrollX belongs to the real text, and a box
		// cleared from a script (or authored empty with a stale scroll) would otherwise draw its hint
		// shifted off-screen - ScrollToCaret only zeroes scrollX on frames the box is being edited.
		const float originX = showPlaceholder ? inner.x : inner.x - box.scrollX * scale;

		// Everything past the background is clipped, so long text scrolls under the edges instead
		// of spilling out of the field. The builder's clip stack intersects rather than
		// overwrites, so an ancestor UIMask still applies.
		const std::size_t clipBegin = out.size();

		// The line is laid out and centred in the FULL field height, not the padded rect: padding
		// is a horizontal inset from the border, and letting it squeeze the line vertically is
		// what made default-sized boxes centre their text in a 12px band. Caret and selection
		// span the same band (inset 2px) so they read as field-height, not as a stub.
		const glm::vec4 lineRect{inner.x, r.y, inner.z, r.w};
		const float markY = r.y + 2.f * scale;
		const float markH = std::max(r.w - 4.f * scale, scale);

		// Editing-only, alongside the caret below: a selection is a live editing affordance, and an
		// idle unfocused field showing a highlight bar just reads as broken. UiTextBoxSystem also
		// collapses the selection on the way out, so neither end relies on the other.
		if (box.editing && !showPlaceholder && box.selectionAnchor != box.caret)
		{
			const int begin = std::min(box.caret, box.selectionAnchor);
			const int end = std::max(box.caret, box.selectionAnchor);
			const float x0 = originX + CaretToPixelX(*font, display, pixelSize, begin);
			const float x1 = originX + CaretToPixelX(*font, display, pixelSize, end);

			UiDrawCommand sel;
			sel.type = kShapeRect;
			sel.data0 = {x0, markY, std::max(x1 - x0, scale), markH};
			sel.color = box.selectionColor;
			sel.layer = layer++;
			out.push_back(sel);
		}

		// Left-aligned, vertically centred, never wrapped: the run box starts at the scrolled
		// origin and is exactly as wide as the text, so ShapeText lays it out in one line.
		const glm::vec4 runRect{originX, lineRect.y, TextWidth(*font, display, pixelSize), lineRect.w};
		EmitTextRun(runRect, display, box.fontName, pixelSize, showPlaceholder ? box.placeholderColor : box.textColor, UIText::HAlign::Left, UIText::VAlign::Middle, false, fonts, layer, out);

		// Caret: on for the first half of each second, so it blinks without a timer service.
		if (box.editing && std::fmod(box.caretTimer, 1.f) < 0.5f)
		{
			UiDrawCommand caret;
			caret.type = kShapeRect;
			caret.data0 = {originX + CaretToPixelX(*font, display, pixelSize, box.caret), markY, 2.f * scale, markH};
			caret.color = box.caretColor;
			caret.layer = layer++;
			out.push_back(caret);
		}

		for (std::size_t i = clipBegin; i < out.size(); ++i)
		{
			out[i].clipRect = clipRect;
			out[i].flags |= kFlagClip;
		}
	}

	// data3.w = half2 (rotation rad, clip corner radius px) on every command.
	static void SetRotationWord(UiDrawCommand& cmd, float radians)
	{
		cmd.data3.w = (cmd.data3.w & 0xFFFF0000u) | (glm::packHalf2x16({radians, 0.f}) & 0xFFFFu);
	}

	static void SetClipRadiusWord(UiDrawCommand& cmd, float radius)
	{
		cmd.data3.w = (cmd.data3.w & 0xFFFFu) | (glm::packHalf2x16({0.f, radius}) & 0xFFFF0000u);
	}

	// Turns an element's commands by `radians` about `pivot` (its resolvedRect centre). Each quad's
	// centre moves on the CPU and the vertex stage turns the quad about that centre, which together
	// are the element's rigid transform; line endpoints are simply transformed here.
	static void RotateCommands(std::vector<UiDrawCommand>& out, std::size_t begin, std::size_t end, glm::vec2 pivot, float radians)
	{
		const float c = std::cos(radians);
		const float s = std::sin(radians);
		const auto turn = [&](glm::vec2 p)
		{
			const glm::vec2 d = p - pivot;
			return pivot + glm::vec2(c * d.x - s * d.y, s * d.x + c * d.y);
		};
		for (std::size_t i = begin; i < end; ++i)
		{
			UiDrawCommand& cmd = out[i];
			if (cmd.type == kShapeLine)
			{
				const glm::vec2 a = turn({cmd.data0.x, cmd.data0.y});
				const glm::vec2 b = turn({cmd.data0.z, cmd.data0.w});
				cmd.data0 = {a.x, a.y, b.x, b.y};
				continue;
			}
			if (cmd.type == kShapeCircle)
			{
				const glm::vec2 centre = turn({cmd.data0.x, cmd.data0.y});
				cmd.data0.x = centre.x;
				cmd.data0.y = centre.y;
			}
			else
			{
				const glm::vec2 half{cmd.data0.z * 0.5f, cmd.data0.w * 0.5f};
				const glm::vec2 centre = turn(glm::vec2(cmd.data0.x, cmd.data0.y) + half);
				cmd.data0.x = centre.x - half.x;
				cmd.data0.y = centre.y - half.y;
			}
			SetRotationWord(cmd, radians);
		}
	}

	// shared across the whole canvas, so it must be threaded through by reference.
	static void Walk(World& world, Entity entity, FontRegistry* fonts, TextureRegistry* textures, int& layer, std::vector<UiDrawCommand>& out, std::vector<UiMaterialDraw>& materials, UiClipState clip, const bool includeDisabled)
	{
		// walk simply stops recursing, so its children never emit either.
		if (!includeDisabled && world.Has<DisabledComponent>(entity))
		{
			return;
		}

		// A mask narrows the clip for this element's own draws AND everything below it. NarrowClip
		// is the same rule UiLayoutSystem stores for pointer hits.
		if (const auto* mask = world.TryGet<UIMask>(entity); mask != nullptr && mask->enabled)
		{
			if (const auto* maskRect = world.TryGet<UIRect>(entity))
			{
				clip = NarrowClip(clip, *mask, *maskRect);
			}
		}

		const std::size_t emitBegin = out.size();
		if (const auto* rect = world.TryGet<UIRect>(entity))
		{
			if (auto* img = world.TryGet<UIImage>(entity))
			{
				// Lazily resolve an authored texturePath to a handle (set via reflection/MCP,
				// serde, or the native setter). Done here because this is where a mutable
				// TextureRegistry meets the component each frame.
				if (img->textureDirty && textures != nullptr)
				{
					if (img->texture.IsValid())
					{
						textures->Release(img->texture);
					}
					img->texture = img->texturePath.empty() ? TextureHandle{} : textures->Acquire(img->texturePath);
					img->textureDirty = false;
				}
				// A camera image draws nothing until its view has a texture: a solid fill would
				// flash the image colour for the frame or two the renderer needs to build it.
				const CameraRenderTextureComponent* cameraTarget = nullptr;
				if (img->camera.IsValid())
				{
					cameraTarget = ecs::ActiveCameraRenderTexture(world, img->camera);
					if (cameraTarget != nullptr && cameraTarget->textureSlot == CameraRenderTextureComponent::kNoSlot)
					{
						cameraTarget = nullptr;
					}
				}
				if (!img->camera.IsValid() || cameraTarget != nullptr)
				{
					EmitImage(*rect, *img, world.TryGet<UIImageStyle>(entity), textures, cameraTarget, layer, out);
				}
			}
			if (fonts != nullptr)
			{
				if (auto* text = world.TryGet<UIText>(entity))
				{
					if (text->inlineImagesDirty && textures != nullptr)
					{
						ResolveInlineImages(*text, *textures);
					}
					EmitText(*rect, *text, *fonts, textures, layer, out);
				}
			}
			if (const auto* slider = world.TryGet<UISlider>(entity))
			{
				EmitSlider(world, entity, *rect, *slider, layer, out);
			}
			if (const auto* toggle = world.TryGet<UIToggle>(entity))
			{
				EmitToggle(world, entity, *rect, *toggle, layer, out);
			}
			if (const auto* bar = world.TryGet<UIProgressBar>(entity))
			{
				EmitProgressBar(*rect, *bar, layer, out);
			}
			if (fonts != nullptr)
			{
				if (const auto* button = world.TryGet<UIButton>(entity))
				{
					EmitButton(world, entity, *rect, *button, fonts, layer, out);
				}
				if (const auto* textBox = world.TryGet<UITextBox>(entity))
				{
					EmitTextBox(world, entity, *rect, *textBox, *fonts, layer, out);
				}
			}
			if (rect->resolvedRotation != 0.f)
			{
				const glm::vec4 r = rect->resolvedRect;
				RotateCommands(out, emitBegin, out.size(), {r.x + r.z * 0.5f, r.y + r.w * 0.5f}, rect->resolvedRotation);
			}
		}

		// If this element carries a custom material, tag the commands it just emitted (its glyphs /
		// image / rect - not its children) with a per-frame shaderId so the renderer draws them with
		// the material's fragment shader. Children keep the default pipeline unless they carry their own.
		// A command may opt out via kFlagNoMaterial (e.g. a toggle's knob): it keeps the default
		// pipeline. The bit is build-time only, so it is stripped here before the command reaches the GPU.
		const std::size_t emitEnd = out.size();
		std::uint32_t shaderId = 0;
		if (const auto* mat = world.TryGet<UIMaterial>(entity))
		{
			if (!mat->shader.empty() && emitEnd > emitBegin && materials.size() < kShaderIdMask)
			{
				shaderId = static_cast<std::uint32_t>(materials.size()) + 1u;
				materials.push_back(UiMaterialDraw{mat->shader, mat->params, mat->color0, mat->color1});
			}
		}
		for (std::size_t i = emitBegin; i < emitEnd; ++i)
		{
			// An element may have clipped its own sub-shapes already (a text box clips its text
			// to its padded inner rect). Compose rather than overwrite, so a self-clip nested in
			// an ancestor mask ends up with the intersection of both.
			if (clip.active)
			{
				if ((out[i].flags & kFlagClip) != 0u)
				{
					// The self-clip is the innermost one, and it is square (see NarrowClip).
					out[i].clipRect = IntersectUiRects(out[i].clipRect, clip.rect);
				}
				else
				{
					out[i].clipRect = clip.rect;
					out[i].flags |= kFlagClip;
					SetClipRadiusWord(out[i], clip.radius);
				}
			}
			// A shadow/glow pass covers its inflated quad; a material's fragment would fill all of it.
			const bool shadowPass = out[i].type == kShapeSdf && (out[i].flags & kSdfFlagShadow) != 0u;
			if ((out[i].flags & kFlagNoMaterial) != 0u || shadowPass)
			{
				out[i].flags &= ~kFlagNoMaterial; // consumed; never uploaded
				continue;                         // this sub-shape stays on the default pipeline
			}
			if (shaderId != 0u)
			{
				out[i].flags = UiFlagsWithShaderId(out[i].flags, shaderId);
			}
		}

		if (const auto* hierarchy = world.TryGet<HierarchyComponent>(entity))
		{
			for (const Entity child: hierarchy->children)
			{
				if (!world.Has<UICanvas>(child))
				{
					Walk(world, child, fonts, textures, layer, out, materials, clip, includeDisabled);
				}
			}
		}
	}

	static std::uint32_t PackRgba8(const glm::vec4& color)
	{
		return glm::packUnorm4x8(color);
	}

	static std::uint32_t PackHalf2(float x, float y)
	{
		return glm::packHalf2x16({x, y});
	}

	void EmitShapeSdf(const UiSdfShape& shape, int& layer, std::vector<UiDrawCommand>& out)
	{
		UiDrawCommand base;
		base.type = kShapeSdf;
		base.data0 = shape.rect;
		switch (shape.shape)
		{
		case UiSdfShapeKind::RoundedRect:
			base.data1 = shape.cornerRadii;
			break;
		case UiSdfShapeKind::Circle:
			break;
		case UiSdfShapeKind::Polygon:
			base.data1 = {shape.sides, shape.rotation, 0.f, 0.f};
			break;
		case UiSdfShapeKind::Ring:
			base.data1 = {shape.thickness, shape.startAngle, shape.sweepAngle, 0.f};
			break;
		}
		base.flags = (static_cast<std::uint32_t>(shape.shape) << kSdfShapeShift) | (static_cast<std::uint32_t>(shape.fill) << kSdfFillShift);
		if (shape.fill != UiSdfFillKind::Solid && shape.stopCount >= 3)
		{
			base.flags |= kSdfFlagThreeStops;
		}

		if (shape.shadowColor.a > 0.f)
		{
			UiDrawCommand shadow = base;
			shadow.flags |= kSdfFlagShadow;
			shadow.color = shape.shadowColor;
			shadow.data3.x = PackHalf2(shape.shadowOffset.x, shape.shadowOffset.y);
			shadow.data3.y = PackHalf2(std::max(shape.shadowBlur, 0.f), std::max(shape.shadowSpread, 0.f));
			shadow.layer = layer++;
			out.push_back(shadow);
		}

		// Nothing would survive the fragment stage (a shadow under a texture): skip the fill pass.
		const int stops = shape.fill == UiSdfFillKind::Solid ? 1 : (shape.stopCount >= 3 ? 3 : 2);
		bool visible = (shape.strokeWidth > 0.f && shape.strokeColor.a > 0.f) || shape.innerShadowColor.a > 0.f;
		for (int i = 0; i < stops; ++i)
		{
			visible = visible || shape.stops[i].a > 0.f;
		}
		if (!visible)
		{
			return;
		}

		UiDrawCommand fill = base;
		fill.color = shape.stops[0];
		fill.data2 = {PackRgba8(shape.stops[1]), PackRgba8(shape.stops[2]), PackRgba8(shape.strokeColor), PackRgba8(shape.innerShadowColor)};
		fill.data3 = {PackHalf2(shape.gradientAngle, shape.middleStop),
		        PackHalf2(std::max(shape.strokeWidth, 0.f), std::max(shape.innerShadowBlur, 0.f)),
		        PackHalf2(shape.innerShadowOffset.x, shape.innerShadowOffset.y), 0u};
		fill.layer = layer++;
		out.push_back(fill);
	}

	glm::vec4 ShapeSdfDrawQuad(const UiDrawCommand& cmd)
	{
		// Mirrors the kShapeSdf branch of UiShapeVertex in shaders/include/UiShading.slangh.
		glm::vec2 min{cmd.data0.x, cmd.data0.y};
		glm::vec2 size{cmd.data0.z, cmd.data0.w};
		if ((cmd.flags & kSdfFlagShadow) != 0u)
		{
			const glm::vec2 blurSpread = glm::unpackHalf2x16(cmd.data3.y);
			const float grow = std::max(blurSpread.x, 0.f) + std::max(blurSpread.y, 0.f) + 1.f;
			min += glm::unpackHalf2x16(cmd.data3.x) - grow;
			size += 2.f * grow;
		}
		const float rotation = glm::unpackHalf2x16(cmd.data3.w).x;
		if (rotation == 0.f)
		{
			return {min.x, min.y, size.x, size.y};
		}
		// Turned about the command rect's centre: the bounds of the four turned corners.
		const glm::vec2 pivot{cmd.data0.x + cmd.data0.z * 0.5f, cmd.data0.y + cmd.data0.w * 0.5f};
		const float c = std::cos(rotation);
		const float s = std::sin(rotation);
		glm::vec2 lo{1e30f}, hi{-1e30f};
		for (const glm::vec2 corner: {min, min + glm::vec2(size.x, 0.f), min + glm::vec2(0.f, size.y), min + size})
		{
			const glm::vec2 d = corner - pivot;
			const glm::vec2 p = pivot + glm::vec2(c * d.x - s * d.y, s * d.x + c * d.y);
			lo = glm::min(lo, p);
			hi = glm::max(hi, p);
		}
		return {lo.x, lo.y, hi.x - lo.x, hi.y - lo.y};
	}

	void BuildDrawCommands(World& world, std::vector<UiDrawCommand>& out, std::vector<UiMaterialDraw>& materials, FontRegistry* fonts, TextureRegistry* textures, const bool includeDisabled)
	{
		out.clear();
		materials.clear();

		// Canvas order decides what draws over what, and ECS iteration order is unspecified: entt is
		// free to reshuffle a view whenever components are created or destroyed. Walking canvases in
		// whatever order the view happened to hand back meant the compositing order could change from
		// frame to frame - a dialogue typing itself out, or a pause menu opening, was enough to swap the
		// HUD in front of or behind the screen it shares with, one frame at a time. That reads as the
		// top-left UI flickering and the ink well flashing, and no amount of looking at the ink well
		// explains it, because the ink well was never the thing changing.
		//
		// So state the order instead of inheriting it: sortBias first - the field exists for exactly
		// this and was being ignored - then entity id, so canvases at equal bias keep a fixed order
		// rather than trading places when a neighbour appears. (The effects list above already learned
		// this lesson; the batched shapes never did.)
		// Local on purpose: a function-local static would be one process-wide buffer shared
		// by every World building UI draw commands (editor preview world alongside the game
		// world), and concurrent BuildDrawCommands calls would race on it - the deterministic
		// order below is worth one small allocation per frame.
		std::vector<std::pair<int, Entity>> canvases;
		world.View<UICanvas>().each([&](entt::entity canvasEntity, UICanvas& canvas)
		        { canvases.emplace_back(canvas.sortBias, World::FromEntt(canvasEntity)); });
		std::sort(canvases.begin(), canvases.end(),
		        [](const std::pair<int, Entity>& a, const std::pair<int, Entity>& b)
		        { return a.first != b.first ? a.first < b.first : a.second.id < b.second.id; });

		int layer = 0;
		for (const auto& [bias, canvas]: canvases)
		{
			if (!includeDisabled && ecs::HasDisabledAncestor(world, canvas))
			{
				continue;
			}
			Walk(world, canvas, fonts, textures, layer, out, materials, UiClipState{}, includeDisabled);
		}
	}
} // namespace aether::ui
