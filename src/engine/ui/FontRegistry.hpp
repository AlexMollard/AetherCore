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
	[[nodiscard]] float MeasureTextWidth(const FontAsset& font, std::string_view text, float pixelSize, float letterSpacing = 0.f, std::span<const TextFontRun> fontRuns = {});
	[[nodiscard]] std::vector<ShapedGlyph> ShapeText(const FontAsset& font, std::string_view text, float pixelSize, glm::vec4 boxRect, bool wrap, int hAlign, int vAlign, float lineHeight = 0.f, float letterSpacing = 0.f, std::span<const TextFontRun> fontRuns = {});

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
