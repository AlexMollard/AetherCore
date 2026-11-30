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
