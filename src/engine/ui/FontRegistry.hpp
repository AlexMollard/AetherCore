#pragma once

#include <cstddef>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "ui/FontAsset.hpp"
#include "utils/Expected.hpp"

namespace aether::ui
{
	// letterSpacing is in the same pixels as pixelSize and follows every glyph, as CSS does.
	// A run's font supplies a glyph's advance and outline; a codepoint it lacks falls back to
	// `font`. Line metrics always come from `font`.
	// inlineImages lists codepoints that draw as an inline image instead of a glyph (checked
	// before any font): a square InlineImageSize wide and tall in the glyph box, which wraps and
	// aligns as one glyph. ShapeText emits it with ShapedGlyph::image set to its index in the
	// list. Measure with the label's lineHeight, which can shrink the square.
	[[nodiscard]] float MeasureTextWidth(const FontAsset& font, std::string_view text, float pixelSize, float letterSpacing = 0.f, std::span<const TextFontRun> fontRuns = {}, std::span<const std::uint32_t> inlineImages = {}, float lineHeight = 0.f);
	[[nodiscard]] std::vector<ShapedGlyph> ShapeText(const FontAsset& font, std::string_view text, float pixelSize, glm::vec4 boxRect, bool wrap, int hAlign, int vAlign, float lineHeight = 0.f, float letterSpacing = 0.f, std::span<const TextFontRun> fontRuns = {}, std::span<const std::uint32_t> inlineImages = {});
	// An inline image's side: the font's glyph box (ascent + descent) at this size, capped by an
	// explicit line height (0 = the font's own) so it never overlaps the next line. It depends
	// only on the label's font, size and line height, so a measuring label matches the drawing one.
	[[nodiscard]] float InlineImageSize(const FontAsset& font, float pixelSize, float lineHeight = 0.f);

	class FontRegistry
	{
	public:
		const FontAsset* Load(std::string_view name);
		[[nodiscard]] static Expected<FontAsset> ParseBytes(std::string_view path, std::span<const std::byte> bytes, const std::function<bool(std::size_t)>& reserve);
		[[nodiscard]] bool Publish(std::string name, FontAsset asset);
		void Invalidate(std::string_view name);

		[[nodiscard]] const FontAsset* Get(std::string_view name) const;
		[[nodiscard]] FontAsset* GetMutable(std::string_view name);

		void InjectForTest(std::string name, FontAsset asset);

	private:
		std::unordered_map<std::string, FontAsset> m_fonts;
	};
} // namespace aether::ui
