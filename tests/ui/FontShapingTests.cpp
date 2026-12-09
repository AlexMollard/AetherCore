#include <doctest/doctest.h>

#include <cstdint>
#include <cstring>
#include <limits>

#include "ui/FontRegistry.hpp"

using namespace aether::ui;

// The atlas-era fixture described this mono font in pixels at a bake size of 48.
// FontAsset carries no bake size any more - metrics are em units and the requested
// pixel size is the whole scale - so the same font is those pixel numbers divided
// through by that em. Every expected value below is unchanged as a result.
static constexpr float kFixtureEm = 48.f;

static GlyphCurve MonoGlyph(std::uint32_t cp, bool visible)
{
	GlyphCurve g{};
	g.codepoint = cp;
	g.minX = 0.f;
	g.minY = 0.f;
	g.maxX = visible ? 20.f / kFixtureEm : 0.f;
	g.maxY = visible ? 30.f / kFixtureEm : 0.f;
	g.advance = 24.f / kFixtureEm;
	g.bearingX = 0.f;
	g.bearingY = visible ? 30.f / kFixtureEm : 0.f;
	g.bandTexel = 0u;
	// No bands means no outline: ShapeText advances the pen and emits nothing, which
	// is how a blank is expressed now that there is no zero-sized atlas rect.
	g.bandCountX = visible ? std::uint16_t{1} : std::uint16_t{0};
	g.bandCountY = visible ? std::uint16_t{1} : std::uint16_t{0};
	return g;
}

static FontAsset MakeMonoFont() {
    FontAsset f;
    f.ascent = 40.f / kFixtureEm;
    f.descent = 10.f / kFixtureEm;
    f.lineHeight = 50.f / kFixtureEm;
    for (std::uint32_t c = 'A'; c <= 'Z'; ++c) {
        f.glyphs[c] = MonoGlyph(c, true);
    }
    f.glyphs[' '] = MonoGlyph(' ', false);
    return f;
}

TEST_CASE("Measured text widths share renderer UTF8 advances and explicit line semantics")
{
	auto font = MakeMonoFont();
	font.glyphs['W'] = MonoGlyph('W', true); font.glyphs['W'].advance = 1.f;
	font.glyphs['i'] = MonoGlyph('i', true); font.glyphs['i'].advance = .2f;
	font.glyphs[0xE9] = MonoGlyph(0xE9, true); font.glyphs[0xE9].advance = .6f;
	CHECK(MeasureTextWidth(font, "iii", 10) == doctest::Approx(6));
	CHECK(MeasureTextWidth(font, "WWW", 10) == doctest::Approx(30));
	CHECK(MeasureTextWidth(font, "Wi\xc3\xa9", 10) == doctest::Approx(18));
	CHECK(MeasureTextWidth(font, "WW\nWi\xc3\xa9", 10) == doctest::Approx(20));
	CHECK(MeasureTextWidth(font, "\xce\xa9\xff", 10) == 0);
	CHECK(MeasureTextWidth(font, "", 10) == 0);
	const auto shaped = ShapeText(font, "W\xc3\xa9" "i", 10, {0, 0, 100, 100}, false, 0, 0);
	REQUIRE(shaped.size() == 3);
	CHECK(shaped[2].rect.x == doctest::Approx(16));
	CHECK(MeasureTextWidth(font, "W\xc3\xa9", 10) == doctest::Approx(shaped[2].rect.x));
}

TEST_CASE("ShapeText explicit line height controls carry and vertical alignment with legacy default")
{
	const auto font = MakeMonoFont();
	const auto legacy = ShapeText(font, "A\nB", 16, {0, 0, 200, 100}, false, 0, 1);
	const auto zero = ShapeText(font, "A\nB", 16, {0, 0, 200, 100}, false, 0, 1, 0);
	REQUIRE(legacy.size() == zero.size());
	for (std::size_t i = 0; i < legacy.size(); ++i) { CHECK(legacy[i].rect == zero[i].rect); }
	for (const float scale : {1.f, 1.5f, 2.f})
	{
		const auto lines = ShapeText(font, "A\nB", 16 * scale, glm::vec4(0, 0, 200, 100) * scale, false, 0, 1, 20 * scale);
		REQUIRE(lines.size() == 2);
		CHECK(lines[1].rect.y - lines[0].rect.y == doctest::Approx(20 * scale));
		const float blockHeight = 20 + (font.ascent + font.descent) * 16;
		CHECK(lines[0].rect.y == doctest::Approx(((font.ascent - font.glyphs.at('A').bearingY) * 16 + (100 - blockHeight) / 2) * scale));
		const auto carried = ShapeText(font, "A AA", 16 * scale, glm::vec4(0, 0, 25, 100) * scale, true, 0, 0, 20 * scale);
		REQUIRE(carried.size() == 3);
		CHECK(carried[1].rect.y - carried[0].rect.y == doctest::Approx(20 * scale));
	}
}

TEST_CASE("ShapeText advances left-to-right at the glyph advance") {
    const auto f = MakeMonoFont();
    const auto g = ShapeText(f, "AB", 48.f, {0, 0, 1000, 100}, false, 0, 0);
    REQUIRE(g.size() == 2);
    CHECK(g[0].rect.x == doctest::Approx(0.f));
    CHECK(g[0].rect.y == doctest::Approx(10.f));
    CHECK(g[0].rect.z == doctest::Approx(20.f));
    CHECK(g[1].rect.x - g[0].rect.x == doctest::Approx(24.f));
}

TEST_CASE("ShapeText scales by the requested pixel size") {
    const auto f = MakeMonoFont();
    const auto g = ShapeText(f, "AB", 24.f, {0, 0, 1000, 100}, false, 0, 0);
    CHECK(g[1].rect.x - g[0].rect.x == doctest::Approx(12.f));
    CHECK(g[0].rect.z == doctest::Approx(10.f));
}

TEST_CASE("ShapeText wraps at the box width") {
    const auto f = MakeMonoFont();
    const auto g = ShapeText(f, "AAAAA", 48.f, {0, 0, 50, 200}, true, 0, 0);
    REQUIRE(g.size() == 5);
    CHECK(g.back().rect.y > g.front().rect.y);
}

TEST_CASE("ShapeText center-aligns a line") {
    const auto f = MakeMonoFont();
    const auto g = ShapeText(f, "AB", 48.f, {0, 0, 1000, 100}, false, 1, 0);
    CHECK(g[0].rect.x == doctest::Approx(476.f));
}

TEST_CASE("ShapeText middle-valigns a single line") {
    const auto f = MakeMonoFont();
    const auto g = ShapeText(f, "A", 48.f, {0, 0, 100, 100}, false, 0, 1);
    CHECK(g[0].rect.y == doctest::Approx(35.f));
}

TEST_CASE("ShapeText trailing newline does not add a phantom line") {
    const auto f = MakeMonoFont();
    const auto plain = ShapeText(f, "A", 48.f, {0, 0, 100, 100}, false, 0, 1);
    const auto trailing = ShapeText(f, "A\n", 48.f, {0, 0, 100, 100}, false, 0, 1);
    REQUIRE(plain.size() == 1);
    REQUIRE(trailing.size() == 1);
    // A phantom empty line would inflate the middle-aligned block height by a full
    // lineHeight (50) and push the visible glyph down by half of that.
    CHECK(trailing[0].rect.y == doctest::Approx(plain[0].rect.y));
    CHECK(trailing[0].rect.y == doctest::Approx(35.f));
}

TEST_CASE("ShapeText decodes UTF-8 glyphs and skips missing or malformed characters") {
    auto f = MakeMonoFont();
    f.glyphs[0xE9] = MonoGlyph(0xE9, true);
    f.glyphs[0xF004] = MonoGlyph(0xF004, true);
    const auto glyphs = ShapeText(f, "A\xc3\xa9\xef\x80\x84\xce\xa9\xff" "B", 48.f, {0, 0, 1000, 100}, false, 0, 0);
    REQUIRE(glyphs.size() == 4);
    for (std::size_t i = 0; i < glyphs.size(); ++i)
        CHECK(glyphs[i].rect.x == doctest::Approx(24.f * static_cast<float>(i)));
}

TEST_CASE("Letter spacing and font runs move shaping and measurement together")
{
	const auto font = MakeMonoFont();
	auto bold = MakeMonoFont();
	bold.glyphs.erase('C'); // a codepoint the run font lacks falls back to the base font
	for (auto& [cp, glyph]: bold.glyphs) { glyph.advance = 1.f; }

	// Mono advance is 24px at 48px: tracking adds 2px after every glyph, the trailing one too.
	CHECK(MeasureTextWidth(font, "AB", 48.f, 2.f) == doctest::Approx(52.f));
	const auto spaced = ShapeText(font, "AB", 48.f, {0, 0, 1000, 100}, false, 0, 0, 0.f, 2.f);
	REQUIRE(spaced.size() == 2);
	CHECK(spaced[1].rect.x == doctest::Approx(26.f));
	// Right alignment takes the trailing tracking as part of the line, as CSS does.
	const auto right = ShapeText(font, "AB", 48.f, {0, 0, 100, 100}, false, 2, 0, 0.f, 2.f);
	CHECK(right[0].rect.x == doctest::Approx(48.f));

	const TextFontRun runs[] = {{1, 3, &bold}};
	CHECK(MeasureTextWidth(font, "ABCA", 48.f, 0.f, runs) == doctest::Approx(24.f + 48.f + 24.f + 24.f));
	const auto mixed = ShapeText(font, "ABCA", 48.f, {0, 0, 1000, 100}, false, 0, 0, 0.f, 0.f, runs);
	REQUIRE(mixed.size() == 4);
	CHECK(mixed[0].font == &font);
	CHECK(mixed[1].font == &bold);
	CHECK(mixed[2].font == &font);
	CHECK(mixed[3].font == &font);
	CHECK(mixed[2].rect.x == doctest::Approx(72.f));
	CHECK(mixed[3].rect.x == doctest::Approx(96.f));
	// Wrapping uses the run's wider advance: "A AB" fits 100px in mono, but a bold B carries "AB" down.
	const TextFontRun boldB[] = {{3, 4, &bold}};
	CHECK(ShapeText(font, "A AB", 48.f, {0, 0, 100, 200}, true, 0, 0)[1].rect.x == doctest::Approx(48.f));
	const auto wrapped = ShapeText(font, "A AB", 48.f, {0, 0, 100, 200}, true, 0, 0, 0.f, 0.f, boldB);
	REQUIRE(wrapped.size() == 3);
	CHECK(wrapped[1].rect.x == doctest::Approx(0.f));
	CHECK(wrapped[1].rect.y > wrapped[0].rect.y);
}

TEST_CASE("Inline images shape and measure as one glyph-box square that wraps with its word")
{
	const auto font = MakeMonoFont();
	// U+F100 is in no font: listed, it draws as image 0 instead of being skipped.
	const std::uint32_t images[] = {0xF100};
	const char* text = "A\xef\x84\x80"
	                   "B";
	CHECK(MeasureTextWidth(font, text, 48.f) == doctest::Approx(48.f));
	// At 48px the glyph box is 40 + 10: the image is 50px square from the ascender top.
	CHECK(MeasureTextWidth(font, text, 48.f, 0.f, {}, images) == doctest::Approx(24.f + 50.f + 24.f));
	const auto shaped = ShapeText(font, text, 48.f, {0, 0, 1000, 100}, false, 0, 0, 0.f, 0.f, {}, images);
	REQUIRE(shaped.size() == 3);
	CHECK(shaped[0].image == -1);
	CHECK(shaped[1].image == 0);
	CHECK(shaped[1].byteOffset == 1u);
	const auto sameRect = [](glm::vec4 a, glm::vec4 b) { return glm::all(glm::lessThan(glm::abs(a - b), glm::vec4(1e-3f))); };
	CHECK(sameRect(shaped[1].rect, {24.f, 0.f, 50.f, 50.f}));
	CHECK(shaped[2].rect.x == doctest::Approx(74.f));

	// A tighter explicit line height shrinks the square, centred in the glyph box, and
	// measurement given the same line height agrees.
	CHECK(MeasureTextWidth(font, text, 48.f, 0.f, {}, images, 30.f) == doctest::Approx(24.f + 30.f + 24.f));
	const auto tight = ShapeText(font, text, 48.f, {0, 0, 1000, 100}, false, 0, 0, 30.f, 0.f, {}, images);
	CHECK(sameRect(tight[1].rect, {24.f, 10.f, 30.f, 30.f}));
	CHECK(tight[2].rect.x == doctest::Approx(54.f));

	// "AB <image>C" in 100px: the image would cross the edge, so its word moves down whole.
	const auto wrapped = ShapeText(font, "AB \xef\x84\x80"
	                                     "C",
	        48.f, {0, 0, 100, 200}, true, 0, 0, 0.f, 0.f, {}, images);
	REQUIRE(wrapped.size() == 4);
	CHECK(wrapped[2].image == 0);
	CHECK(wrapped[2].rect.x == doctest::Approx(0.f));
	CHECK(wrapped[2].rect.y == doctest::Approx(50.f));
	CHECK(wrapped[3].rect.x == doctest::Approx(50.f));
	// Centred lines count the image's width.
	const auto centred = ShapeText(font, "\xef\x84\x80", 48.f, {0, 0, 150, 100}, false, 1, 0, 0.f, 0.f, {}, images);
	REQUIRE(centred.size() == 1);
	CHECK(centred[0].rect.x == doctest::Approx(50.f));
}

TEST_CASE("Font curve parser rejects truncated and overflowing headers") {
    FontCurveHeader header{};
    header.magic = kFontCurveMagic;
    header.version = kFontCurveVersion;
    header.glyphCount = std::numeric_limits<std::uint32_t>::max();
    std::vector<std::byte> bytes(sizeof(header));
    std::memcpy(bytes.data(), &header, sizeof(header));
    CHECK_FALSE(FontRegistry::ParseBytes("test.fontcurves", bytes, {}));
    header.glyphCount = 0;
    header.texelCount = 1;
    header.textureWidth = 1;
    header.textureHeight = 1;
    std::memcpy(bytes.data(), &header, sizeof(header));
    CHECK_FALSE(FontRegistry::ParseBytes("test.fontcurves", bytes, {}));
}
