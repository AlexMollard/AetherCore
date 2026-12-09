#include "ui/FontRegistry.hpp"

#include <array>
#include <cstring>
#include <limits>
#include <cmath>
#include <algorithm>

#include "io/FileSystem.hpp"
#include "utils/Utf8.hpp"
#include "utils/Logger.hpp"

namespace aether::ui
{
	namespace
	{
		// horizontal alignment once the line's total width is known.
		struct LineRange
		{
			std::size_t begin = 0;
			std::size_t end = 0;
			float width = 0.f;
		};

		// One decoder for shaping and measurement: malformed bytes and missing
		// glyphs must consume exactly the same space in both paths.
		bool NextCodepoint(std::string_view text, std::size_t& offset, std::uint32_t& codepoint)
		{
			while (offset < text.size())
			{
				const auto lead = static_cast<unsigned char>(text[offset]);
				const std::size_t length = lead < 0x80 ? 1 : lead >= 0xC2 && lead <= 0xDF ? 2 : lead >= 0xE0 && lead <= 0xEF ? 3 : lead >= 0xF0 && lead <= 0xF4 ? 4 : 0;
				if (length == 0 || length > text.size() - offset || !IsValidUtf8(text.data() + offset, length))
				{
					++offset;
					continue;
				}
				codepoint = lead & (length == 1 ? 0x7F : length == 2 ? 0x1F : length == 3 ? 0x0F : 0x07);
				for (std::size_t i = 1; i < length; ++i)
				{
					codepoint = (codepoint << 6) | (static_cast<unsigned char>(text[offset + i]) & 0x3F);
				}
				offset += length;
				return true;
			}
			return false;
		}
		// The glyph for the codepoint at `byteOffset`, from the last run covering it, else (or
		// when that run's font lacks it) from the base font. Shared by shaping and measurement.
		const GlyphCurve* FindRunGlyph(const FontAsset& font, std::span<const TextFontRun> runs, std::size_t byteOffset, std::uint32_t codepoint, const FontAsset*& glyphFont)
		{
			glyphFont = &font;
			for (const TextFontRun& run: runs)
			{
				if (run.font != nullptr && byteOffset >= run.begin && byteOffset < run.end)
				{
					glyphFont = run.font;
				}
			}
			if (const GlyphCurve* glyph = glyphFont->Find(codepoint))
			{
				return glyph;
			}
			glyphFont = &font;
			return font.Find(codepoint);
		}

		std::size_t EncodedLength(std::uint32_t codepoint)
		{
			// NextCodepoint only accepts shortest-form UTF-8, so the value gives its encoded length.
			return codepoint < 0x80 ? 1 : codepoint < 0x800 ? 2 : codepoint < 0x10000 ? 3 : 4;
		}

		// Index of the inline image `codepoint` draws as, or -1. Shared by shaping and measurement.
		std::int32_t FindInlineImage(std::span<const std::uint32_t> images, std::uint32_t codepoint)
		{
			const auto it = std::find(images.begin(), images.end(), codepoint);
			return it == images.end() ? -1 : static_cast<std::int32_t>(it - images.begin());
		}
	} // namespace

	float InlineImageSize(const FontAsset& font, float pixelSize, float lineHeight)
	{
		const float box = std::max((font.ascent + font.descent) * pixelSize, 0.f);
		return std::isfinite(lineHeight) && lineHeight > 0.f ? std::min(box, lineHeight) : box;
	}

	float MeasureTextWidth(const FontAsset& font, std::string_view text, float pixelSize, float letterSpacing, std::span<const TextFontRun> fontRuns, std::span<const std::uint32_t> inlineImages, float lineHeight)
	{
		if (!std::isfinite(pixelSize) || pixelSize <= 0.f)
		{
			return 0.f;
		}
		const float spacing = std::isfinite(letterSpacing) ? letterSpacing : 0.f;
		float line = 0.f, width = 0.f;
		std::size_t offset = 0;
		std::uint32_t codepoint = 0;
		while (NextCodepoint(text, offset, codepoint))
		{
			const FontAsset* glyphFont = nullptr;
			if (codepoint == '\n')
			{
				width = std::max(width, line);
				line = 0.f;
			}
			else if (FindInlineImage(inlineImages, codepoint) >= 0)
			{
				line += InlineImageSize(font, pixelSize, lineHeight) + spacing;
			}
			else if (const auto* glyph = FindRunGlyph(font, fontRuns, offset - EncodedLength(codepoint), codepoint, glyphFont))
			{
				line += glyph->advance * pixelSize + spacing;
			}
		}
		return std::max(width, line);
	}

	std::vector<ShapedGlyph> ShapeText(const FontAsset& font, std::string_view text, float pixelSize, glm::vec4 boxRect, bool wrap, int hAlign, int vAlign, float lineHeight, float letterSpacing, std::span<const TextFontRun> fontRuns, std::span<const std::uint32_t> inlineImages)
	{
		std::vector<ShapedGlyph> out;
		if (pixelSize <= 0.f || text.empty())
		{
			return out;
		}

		// Metrics are in em units, so the requested pixel size IS the scale. There is no bake
		// size to divide by, and nothing degrades when a label asks for a size no one baked.
		const float scale = pixelSize;
		const float spacing = std::isfinite(letterSpacing) ? letterSpacing : 0.f;
		const bool explicitLineHeight = std::isfinite(lineHeight) && lineHeight > 0.f;
		const float lineAdvance = explicitLineHeight ? lineHeight : font.lineHeight * scale;
		std::vector<LineRange> lines;

		glm::vec2 pen{boxRect.x, boxRect.y};
		int line = 0;
		std::size_t lineStart = 0;
		// Where the word being built started, so a wrap can carry the whole of it down
		// instead of guillotining it at whichever glyph happened to cross the edge.
		std::size_t wordStart = 0;
		float wordStartPen = boxRect.x;

		const auto endLineAt = [&](std::size_t endIndex, float penXAtEnd)
		{
			lines.push_back(LineRange{lineStart, endIndex, penXAtEnd - boxRect.x});
			lineStart = endIndex;
		};

		const auto newLine = [&]()
		{
			endLineAt(out.size(), pen.x);
			++line;
			pen.x = boxRect.x;
			wordStart = out.size();
			wordStartPen = pen.x;
		};

		// Move the partially-typed word at the end of the current line down onto the next
		// one. Text wraps between WORDS - breaking inside one is the difference between a
		// paragraph and a ransom note - and the glyphs are already placed, so carrying them
		// is a shift of both axes rather than a re-layout.
		const auto carryWordToNextLine = [&]()
		{
			const float dx = boxRect.x - wordStartPen;
			const float dy = lineAdvance;
			endLineAt(wordStart, wordStartPen);
			for (std::size_t i = wordStart; i < out.size(); ++i)
			{
				out[i].rect.x += dx;
				out[i].rect.y += dy;
			}
			++line;
			pen.x += dx;
			wordStartPen = boxRect.x;
		};

		std::size_t offset = 0;
		std::uint32_t codepoint = 0;
		while (NextCodepoint(text, offset, codepoint))
		{
			if (codepoint == '\n')
			{
				newLine();
				continue;
			}
			const std::size_t encodedLength = EncodedLength(codepoint);

			const FontAsset* glyphFont = nullptr;
			const std::int32_t image = FindInlineImage(inlineImages, codepoint);
			const GlyphCurve* glyph = image < 0 ? FindRunGlyph(font, fontRuns, offset - encodedLength, codepoint, glyphFont) : nullptr;
			if (image < 0 && glyph == nullptr)
			{
				continue;
			}

			const float imageSize = InlineImageSize(font, scale, lineHeight);
			const float advance = (image >= 0 ? imageSize : glyph->advance * scale) + spacing;

			// Wrap before placing a glyph that would overflow the box - but never on the
			// first glyph of a line, or a box narrower than one character would loop forever.
			if (wrap && pen.x > boxRect.x && pen.x + advance > boxRect.x + boxRect.z)
			{
				// Carry the word down whole when there is something before it on this line to
				// keep. A single word wider than the whole box has nowhere to go, so that one
				// still breaks where it overflows - which is the only case that should.
				if (wordStart > lineStart)
				{
					carryWordToNextLine();
				}
				else
				{
					newLine();
				}
			}

			const float baseline = boxRect.y + (explicitLineHeight ? font.ascent * scale + static_cast<float>(line) * lineAdvance
			        : (font.ascent + static_cast<float>(line) * font.lineHeight) * scale);

			// An inline image fills the glyph box, ascender top to descender bottom, so it never
			// reaches past the line the way a taller square would; a tighter line height shrinks
			// it, centred in the box, so it never overlaps the next line either.
			if (image >= 0)
			{
				ShapedGlyph shaped;
				const float top = baseline - font.ascent * scale + ((font.ascent + font.descent) * scale - imageSize) * 0.5f;
				shaped.rect = {pen.x, top, imageSize, imageSize};
				shaped.bands = glm::vec4(0.f);
				shaped.byteOffset = static_cast<std::uint32_t>(offset - encodedLength);
				shaped.image = image;
				out.push_back(shaped);
			}
			// A blank glyph (a space) has no outline: it advances the pen and emits nothing,
			// so no degenerate quad ever reaches the shader.
			else if (glyph->bandCountX > 0)
			{
				ShapedGlyph shaped;
				// The quad IS the outline box, which is what lets the shader read its own
				// interpolated local coordinate as a position in the glyph's curve space.
				shaped.rect = {
				        pen.x + glyph->bearingX * scale,
				        baseline - glyph->bearingY * scale,
				        (glyph->maxX - glyph->minX) * scale,
				        (glyph->maxY - glyph->minY) * scale};
				shaped.bands = {
				        static_cast<float>(glyph->bandTexel),
				        static_cast<float>(glyph->bandCountX),
				        static_cast<float>(glyph->bandCountY),
				        0.f};
				shaped.byteOffset = static_cast<std::uint32_t>(offset - encodedLength);
				shaped.font = glyphFont;
				out.push_back(shaped);
			}

			pen.x += advance;

			// A space ends the word: everything after it is the next candidate to carry.
			if (codepoint == ' ')
			{
				wordStart = out.size();
				wordStartPen = pen.x;
			}
		}
		// A trailing '\n' already closed the last real line inside the loop; closing again
		// here would append an empty LineRange and inflate the vertical-alignment block
		// height by a full lineHeight. An empty final segment (only spaces or missing
		// glyphs since the last newline) has nothing on it to align, so it is not a line.
		if (out.size() != lineStart)
		{
			endLineAt(out.size(), pen.x);
		}

		// Horizontal alignment: shift each line's glyphs by its own slack.
		if (hAlign != 0)
		{
			const float factor = hAlign == 1 ? 0.5f : 1.0f;
			for (const LineRange& lineRange: lines)
			{
				const float shift = (boxRect.z - lineRange.width) * factor;
				for (std::size_t i = lineRange.begin; i < lineRange.end; ++i)
				{
					out[i].rect.x += shift;
				}
			}
		}

		// Vertical alignment: shift the whole shaped block by the box's slack.
		if (vAlign != 0 && !lines.empty())
		{
			// Center/bottom-align the TIGHT glyph box (ascent + descent), not the full
			// line box: lineHeight carries trailing leading below the descent, and
			// including it pushes single-line text visibly high off the box centre.
			const float blockHeight = explicitLineHeight ? static_cast<float>(lines.size() - 1) * lineAdvance + (font.ascent + font.descent) * scale
			        : (static_cast<float>(lines.size() - 1) * font.lineHeight + font.ascent + font.descent) * scale;
			const float factor = vAlign == 1 ? 0.5f : 1.0f;
			const float shift = (boxRect.w - blockHeight) * factor;
			for (ShapedGlyph& shaped: out)
			{
				shaped.rect.y += shift;
			}
		}

		return out;
	}

	const FontAsset* FontRegistry::Load(std::string_view name)
	{
		if (const FontAsset* cached = Get(name))
		{
			return cached;
		}

		std::string curvePath;
		Expected<std::vector<std::byte>> bytesResult = Unexpected{AetherError::Asset("no font candidates tried")};
		if (name.starts_with("uid://") || name.starts_with("project://") || name.starts_with("engine://"))
		{
			const std::string source = io::FileSystem::ResolveAssetPath(name);
			if (source.empty())
			{
				AE_ERROR(LogCategory::UI, "FontRegistry: unresolved font identity '{}'", name);
				return nullptr;
			}
			const auto slash = source.find_last_of('/');
			const auto dot = source.find_last_of('.');
			curvePath = dot != std::string::npos && (slash == std::string::npos || dot > slash)
			        ? source.substr(0, dot) + ".fontcurves" : source + ".fontcurves";
			bytesResult = io::FileSystem::ReadFile(curvePath);
		}
		else
		{
			// Plain families keep the project-first, engine-fallback behavior.
			const std::array<std::string, 4> candidates{
			        "project://assets/fonts/" + std::string(name) + ".fontcurves",
			        "project://assets/fonts/" + std::string(name) + "-Regular.fontcurves",
			        "engine://fonts/" + std::string(name) + ".fontcurves",
			        "engine://fonts/" + std::string(name) + "-Regular.fontcurves",
			};
			for (const std::string& candidate: candidates)
			{
				bytesResult = io::FileSystem::ReadFile(candidate);
				if (bytesResult.has_value())
				{
					curvePath = candidate;
					break;
				}
			}
		}
		if (!bytesResult.has_value())
		{
			AE_ERROR(LogCategory::UI, "FontRegistry: no .fontcurves for font '{}' (bake the font or check the reference)", name);
			return nullptr;
		}

		auto asset = ParseBytes(curvePath, *bytesResult, {});
		if (!asset)
		{
			AE_ERROR(LogCategory::UI, "FontRegistry: {}", asset.error().ToString());
			return nullptr;
		}
		const auto key = name.starts_with("uid://") ? io::FileSystem::ResolveAssetPath(name) : std::string(name);
		const auto [it, inserted] = m_fonts.emplace(key, std::move(*asset));
		return &it->second;
	}

	Expected<FontAsset> FontRegistry::ParseBytes(std::string_view curvePath, std::span<const std::byte> bytes, const std::function<bool(std::size_t)>& reserve)
	{
		if (bytes.size() < sizeof(FontCurveHeader))
			AE_UNEXPECTED(AetherError::Asset("Font curve header is truncated."));

		FontCurveHeader header{};
		std::memcpy(&header, bytes.data(), sizeof(FontCurveHeader));

		if (header.magic != kFontCurveMagic)
		{
			AE_UNEXPECTED(AetherError::Asset("Font curve magic is invalid."));
		}
		if (header.version != kFontCurveVersion)
		{
			AE_UNEXPECTED(AetherError::Asset("Font curve version is unsupported."));
		}

		const std::size_t payloadBytes = bytes.size() - sizeof(FontCurveHeader);
		if (header.glyphCount > payloadBytes / sizeof(GlyphCurve))
			AE_UNEXPECTED(AetherError::Asset("Font curve size does not match its header."));
		const std::size_t glyphBytes = static_cast<std::size_t>(header.glyphCount) * sizeof(GlyphCurve);
		const std::size_t remainingBytes = payloadBytes - glyphBytes;
		if (header.texelCount != remainingBytes / sizeof(glm::vec4) || remainingBytes % sizeof(glm::vec4) != 0)
			AE_UNEXPECTED(AetherError::Asset("Font curve size does not match its header."));
		const std::size_t texelBytes = remainingBytes;
		if (static_cast<std::uint64_t>(header.textureWidth) * header.textureHeight != header.texelCount)
		{
			AE_UNEXPECTED(AetherError::Asset("Font curve texture dimensions are invalid."));
		}
		constexpr std::size_t glyphBudget = sizeof(GlyphCurve) + 5 * sizeof(void*);
		if (reserve && (header.glyphCount > (std::numeric_limits<std::size_t>::max() - texelBytes) / glyphBudget ||
		                !reserve(texelBytes + static_cast<std::size_t>(header.glyphCount) * glyphBudget)))
			AE_UNEXPECTED(AetherError::Asset("Font curves exceed streaming budget."));

		FontAsset asset;
		asset.curvePath = std::string(curvePath);
		asset.textureWidth = header.textureWidth;
		asset.textureHeight = header.textureHeight;
		asset.ascent = header.ascent;
		asset.descent = header.descent;
		asset.lineHeight = header.lineHeight;
		asset.glyphs.reserve(header.glyphCount);

		const std::byte* glyphBase = bytes.data() + sizeof(FontCurveHeader);
		for (std::uint32_t i = 0; i < header.glyphCount; ++i)
		{
			GlyphCurve glyph{};
			std::memcpy(&glyph, glyphBase + static_cast<std::size_t>(i) * sizeof(GlyphCurve), sizeof(GlyphCurve));
			asset.glyphs.emplace(glyph.codepoint, glyph);
		}

		asset.texels.resize(header.texelCount);
		if (header.texelCount > 0)
		{
			std::memcpy(asset.texels.data(), glyphBase + glyphBytes, texelBytes);
		}

		return asset;
	}

	bool FontRegistry::Publish(std::string name, FontAsset asset)
	{
		if (name.starts_with("uid://")) name = io::FileSystem::ResolveAssetPath(name);
		return m_fonts.emplace(std::move(name), std::move(asset)).second;
	}

	void FontRegistry::Invalidate(std::string_view name)
	{
		m_fonts.erase(name.starts_with("uid://") ? io::FileSystem::ResolveAssetPath(name) : std::string(name));
	}

	const FontAsset* FontRegistry::Get(std::string_view name) const
	{
		const auto key = name.starts_with("uid://") ? io::FileSystem::ResolveAssetPath(name) : std::string(name);
		const auto it = m_fonts.find(key);
		return it == m_fonts.end() ? nullptr : &it->second;
	}

	FontAsset* FontRegistry::GetMutable(std::string_view name)
	{
		const auto key = name.starts_with("uid://") ? io::FileSystem::ResolveAssetPath(name) : std::string(name);
		const auto it = m_fonts.find(key);
		return it == m_fonts.end() ? nullptr : &it->second;
	}

	void FontRegistry::InjectForTest(std::string name, FontAsset asset)
	{
		m_fonts.insert_or_assign(std::move(name), std::move(asset));
	}
} // namespace aether::ui
