#pragma once

#include <vector>

#include "ui/UiDrawCommand.hpp"

namespace aether
{
	class TextureRegistry;
	class World;
} // namespace aether

namespace aether::ui
{
	class FontRegistry;

	// UIRect::resolvedRect, does not resolve layout itself. `materials` is filled with one entry
	// per UIMaterial-tagged element encountered (index+1 == the commands' shaderId); pass an unused
	// vector if custom UI materials are not needed. `includeDisabled` draws disabled elements too, for the editor.
	void BuildDrawCommands(World& world, std::vector<UiDrawCommand>& out, std::vector<UiMaterialDraw>& materials, FontRegistry* fonts = nullptr, TextureRegistry* textures = nullptr, bool includeDisabled = false);

	// One SDF shape as the fragment stage draws it (shaders/include/UiShading.slangh). Colours are
	// display-encoded RGBA like every other UI colour; the gradient stops, stroke and both shadows are
	// quantised to RGBA8 and their lengths/angles to half floats on the way to the GPU.
	struct UiSdfShape
	{
		glm::vec4 rect{0.f}; // x, y, w, h px; the element rect, never inflated
		UiSdfShapeKind shape = UiSdfShapeKind::RoundedRect;
		glm::vec4 cornerRadii{0.f}; // RoundedRect: top-left, top-right, bottom-right, bottom-left px
		float sides = 6.f;          // Polygon
		float rotation = 0.f;       // Polygon, rad clockwise; 0 = flat edge at the bottom
		float thickness = 0.f;      // Ring px
		float startAngle = 0.f;     // Ring rad, 0 = +x, clockwise on screen
		float sweepAngle = 6.2831853f; // Ring rad; >= 2 pi is a full ring

		UiSdfFillKind fill = UiSdfFillKind::Solid;
		glm::vec4 stops[3]{glm::vec4{1.f}, glm::vec4{1.f}, glm::vec4{1.f}}; // stops[0] is the solid colour
		int stopCount = 2;          // gradients: 2 or 3 stops, at 0, (middleStop,) 1
		float middleStop = 0.5f;
		float gradientAngle = 0.f;  // Linear, rad: 0 = left to right, pi/2 = top to bottom

		float strokeWidth = 0.f;    // inside stroke px; 0 = none
		glm::vec4 strokeColor{0.f};

		glm::vec4 shadowColor{0.f}; // outer shadow or glow; alpha 0 = none
		glm::vec2 shadowOffset{0.f};
		float shadowBlur = 0.f;
		float shadowSpread = 0.f;

		glm::vec4 innerShadowColor{0.f}; // alpha 0 = none
		glm::vec2 innerShadowOffset{0.f};
		float innerShadowBlur = 0.f;
	};

	// Appends the shape's commands: an outer-shadow pass first when shadowColor.a > 0, then the fill
	// pass. Each takes the next layer. Both keep data0 == shape.rect; only the GPU grows the shadow quad.
	void EmitShapeSdf(const UiSdfShape& shape, int& layer, std::vector<UiDrawCommand>& out);

	// The screen quad (x, y, w, h) px the vertex stage draws for a ShapeSdf command - the CPU mirror
	// of UiShapeVertex, for tests and for anything that must know a glow's painted extent.
	glm::vec4 ShapeSdfDrawQuad(const UiDrawCommand& cmd);

	struct UIRect;
	struct UIText;

	// The codepoint of the inline image (UIText::inlineImages) drawn under `point` (output px, the
	// space of UIRect::resolvedRect), or 0 when none is. Shapes the label exactly as the draw
	// builder does, so it follows wrapping, alignment, rotation and clipping.
	std::uint32_t TextInlineImageAt(const UIRect& rect, const UIText& text, FontRegistry& fonts, glm::vec2 point);

	// Convenience overload for callers that don't need the per-element material table.
	inline void BuildDrawCommands(World& world, std::vector<UiDrawCommand>& out, FontRegistry* fonts = nullptr, TextureRegistry* textures = nullptr)
	{
		std::vector<UiMaterialDraw> ignored;
		BuildDrawCommands(world, out, ignored, fonts, textures);
	}
} // namespace aether::ui
