#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <glm/glm.hpp>

namespace aether::ui
{
	enum : std::uint32_t
	{
		kShapeRect = 0,
		kShapeCircle = 1,
		kShapeLine = 2,
		kShapeTexturedRect = 3,
		kShapeGlyph = 4,
		kShapeSdf = 5,
	};

	// ShapeSdf encoding (see EncodeShapeSdf in UiDrawBuilder.hpp, decoded by shaders/include/UiShading.slangh).
	// data0 = the element rect (x, y, w, h) px, never inflated; it is the hit and layout rect.
	// The shape kind, fill kind, stop count and shadow role live in flags bits 16..22.
	inline constexpr std::uint32_t kSdfShapeShift = 16u; // 3 bits: UiSdfShapeKind
	inline constexpr std::uint32_t kSdfFillShift = 19u;  // 2 bits: UiSdfFillKind
	inline constexpr std::uint32_t kSdfFlagThreeStops = 1u << 21;
	// The command is the outer shadow/glow pass of a shape; the vertex stage inflates its quad.
	inline constexpr std::uint32_t kSdfFlagShadow = 1u << 22;
	// Glyph drawn with an outline: data2.x = RGBA8 outline colour, data2.y = half2 (width px, 0).
	inline constexpr std::uint32_t kGlyphFlagOutline = 1u << 23;
	// Every type: data3.w = half2 (rotation rad, clip corner radius px). The vertex stage turns the
	// quad about its own centre (a circle's data0.xy), so the CPU moves that centre to where the
	// element's transform puts it first; lines are transformed on the CPU and ignore the angle.

	enum class UiSdfShapeKind : std::uint32_t
	{
		RoundedRect = 0, // data1 = per-corner radii px (top-left, top-right, bottom-right, bottom-left)
		Circle = 1,      // inscribed in the rect: radius = min(w, h) / 2
		Polygon = 2,     // regular n-gon in that circle; data1 = (sides, rotation rad, 0, 0)
		Ring = 3,        // ring or arc in that circle; data1 = (thickness px, start rad, sweep rad, 0)
	};

	enum class UiSdfFillKind : std::uint32_t
	{
		Solid = 0,
		Linear = 1,
		Radial = 2,
	};

	// UiDrawCommand::flags layout: bit 0 = pixel-art (nearest) sampling; bit 1 = exclude this command
	// from its owning element's material (build-time only, stripped before upload); bits 8..15 =
	// shaderId, a per-frame index into the material table (0 = default ui_shapes fragment). The id lets
	// the renderer split the one batch into runs drawn with different custom fragment shaders.
	inline constexpr std::uint32_t kFlagPixelArt = 1u;
	// A sub-shape a widget wants drawn on the default pipeline even when the element carries a material
	// (e.g. a toggle's knob, which must stay a crisp sliding dot instead of dissolving into the ink
	// fill). UiDrawBuilder honours this while tagging, then clears the bit so it never reaches the GPU.
	inline constexpr std::uint32_t kFlagNoMaterial = 1u << 1;
	// Clip rect in pixels, honoured only when this bit is set. A flag rather than a sentinel
	// so a zero-size clip legitimately hides content instead of reading as "unclipped".
	inline constexpr std::uint32_t kFlagClip = 1u << 2;
	// TexturedRect sampling a camera's linear HDR render texture: the fragment stage applies the
	// main view's exposure, grade and tonemap. data2.w = exposure (float bits), data3.x = half2
	// (contrast, saturation), data3.y = half2 (temperature, tint), data3.z = tonemap operator.
	inline constexpr std::uint32_t kFlagTonemap = 1u << 3;
	inline constexpr std::uint32_t kShaderIdShift = 8u;
	inline constexpr std::uint32_t kShaderIdMask = 0xFFu;

	inline std::uint32_t UiFlagsShaderId(std::uint32_t flags)
	{
		return (flags >> kShaderIdShift) & kShaderIdMask;
	}

	inline std::uint32_t UiFlagsWithShaderId(std::uint32_t flags, std::uint32_t shaderId)
	{
		return (flags & ~(kShaderIdMask << kShaderIdShift)) | ((shaderId & kShaderIdMask) << kShaderIdShift);
	}

	// One entry per material-tagged element this frame; index+1 is the command's shaderId.
	// Carries what the renderer needs to bind the custom pipeline and push its effect params.
	struct UiMaterialDraw
	{
		std::string shader;
		glm::vec4 params{0.f};
		glm::vec4 color0{0.f};
		glm::vec4 color1{0.f};
	};

	struct UiDrawCommand
	{
		glm::vec4 data0{0.f};
		glm::vec4 data1{0.f};
		glm::vec4 color{1.f};
		// (x, y, w, h) px. Read by the fragment stage only when kFlagClip is set; a fragment
		// whose SV_Position falls outside is discarded.
		glm::vec4 clipRect{0.f};
		// Field order below is load-bearing: it must stay byte-for-byte with DrawCommandData
		// in shaders/include/UIStructs.slangh (std430).
		std::uint32_t type = kShapeRect;
		std::int32_t layer = 0;
		std::uint32_t textureSlot = 0;
		std::uint32_t flags = 0;
		// Packed per-type extras, uint lanes because they carry RGBA8 colours and half pairs, which a
		// float lane could turn into NaN or flush as a denormal. TexturedRect: data2.x = corner radius
		// (float bits); data2.y = polygon clip sides (0 = none), data2.z = its rotation rad (float bits);
		// with kFlagTonemap, data2.w and data3.xyz carry the tonemap (see kFlagTonemap).
		// ShapeSdf: see EmitShapeSdf. data3.w is shared by every type (see above).
		glm::uvec4 data2{0u};
		glm::uvec4 data3{0u};
	};

	static_assert(sizeof(UiDrawCommand) == 112, "must match DrawCommandData std430 layout");
	static_assert(offsetof(UiDrawCommand, type) == 64 && offsetof(UiDrawCommand, data2) == 80 && offsetof(UiDrawCommand, data3) == 96,
	        "must match DrawCommandData std430 layout");
} // namespace aether::ui
