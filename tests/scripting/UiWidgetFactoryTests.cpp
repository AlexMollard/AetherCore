// Regression coverage for the missing Ui.CreateSlider/CreateToggle/CreateProgressBar
// factory gap: UISlider/UIToggle/UIProgressBar (and their value/range accessors) were
// already fully implemented at the engine level - CreateSliderEntity/CreateToggleEntity/
// CreateProgressBarEntity existed in ui/UiEntities.cpp - but there was no way to actually
// spawn one from a script: no native export, no managed wrapper. These tests call the
// exported C-ABI functions directly (extern "C", so no CoreCLR host is needed), exactly
// like PhysicsExportsTests.cpp/CharacterExportsTests.cpp already do.
#include <doctest/doctest.h>
#include <limits>
#include "platform/PlatformSubsystem.hpp"
#include "utils/ServiceContainer.hpp"

#include "scene/CameraComponents.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"
#include "scripting/SceneContext.hpp"
#include "scripting/interop/InteropCommon.hpp"
#include "ui/UiComponents.hpp"
#include "ui/UiDrawBuilder.hpp"
#include "ui/UiLayoutSystem.hpp"
#include "ui/FontRegistry.hpp"

extern "C" std::uint32_t aether_ui_create_canvas();
using aether::app::scripting::interop::Vec2;
using aether::app::scripting::interop::Vec4;
extern "C" std::int32_t aether_ui_set_canvas_scaling(std::uint32_t, std::int32_t, Vec2);
extern "C" float aether_ui_get_canvas_scale(std::uint32_t);
extern "C" float aether_ui_get_display_scale();
extern "C" float aether_ui_measure_text_width(std::uint32_t, const char*);
extern "C" std::int32_t aether_ui_set_text_line_height(std::uint32_t, float);
extern "C" std::int32_t aether_ui_set_text_letter_spacing(std::uint32_t, float);
// Mirrors UiTextFontRunAbi in UiExports.cpp: byte start/length, then the name's range in the buffer.
struct UiTextFontRunAbiTest
{
	std::int32_t start, length, nameStart, nameLength;
};
extern "C" std::int32_t aether_ui_set_text_run_fonts(std::uint32_t, const UiTextFontRunAbiTest*, std::int32_t, const char*, std::int32_t);
// Mirrors UiTextInlineImageAbi in UiExports.cpp: the codepoint, its path's range in the buffer, pixel art.
struct UiTextInlineImageAbiTest
{
	std::int32_t codepoint, pathStart, pathLength, pixelArt;
};
extern "C" std::int32_t aether_ui_set_text_inline_images(std::uint32_t, const UiTextInlineImageAbiTest*, std::int32_t, const char*, std::int32_t);
extern "C" std::uint32_t aether_ui_text_inline_image_at(std::uint32_t, Vec2);
extern "C" Vec2 aether_ui_get_canvas_size(std::uint32_t);
extern "C" Vec2 aether_ui_screen_to_canvas(std::uint32_t, Vec2);
extern "C" Vec2 aether_ui_canvas_to_screen(std::uint32_t, Vec2);
extern "C" Vec4 aether_ui_get_rect(std::uint32_t);
extern "C" std::int32_t aether_ui_contains_point(std::uint32_t, Vec2);
extern "C" std::int32_t aether_ui_set_canvas_sort_bias(std::uint32_t id, std::int32_t sortBias);
extern "C" std::uint32_t aether_ui_create_image(std::uint32_t canvasId);
extern "C" void aether_ui_set_clip(std::uint32_t id, std::int32_t enabled, float padding);
extern "C" std::uint32_t aether_ui_create_slider(std::uint32_t canvasId);
extern "C" void aether_ui_set_slider_range(std::uint32_t id, float minValue, float maxValue, float step);
extern "C" float aether_ui_get_slider_value(std::uint32_t id);
extern "C" void aether_ui_set_slider_value(std::uint32_t id, float value);
extern "C" std::uint32_t aether_ui_create_toggle(std::uint32_t canvasId);
extern "C" std::int32_t aether_ui_get_toggle(std::uint32_t id);
extern "C" void aether_ui_set_toggle(std::uint32_t id, std::int32_t on);
extern "C" std::uint32_t aether_ui_create_progress_bar(std::uint32_t canvasId);
extern "C" void aether_ui_set_progress(std::uint32_t id, float value);
extern "C" float aether_ui_get_progress(std::uint32_t id);
extern "C" void aether_ui_set_image_camera(std::uint32_t id, std::uint32_t camera);
extern "C" std::int32_t aether_camera_set_render_texture(std::uint32_t id, std::int32_t width, std::int32_t height);
extern "C" void aether_camera_set_render_texture_active(std::uint32_t id, std::int32_t active);
extern "C" std::int32_t aether_camera_is_render_texture_ready(std::uint32_t id);

namespace
{
	struct UiFactoryFixture
	{
		aether::World world;
		aether::app::scripting::SceneContext ctx;
		aether::app::scripting::ActiveContextScope scope;

		UiFactoryFixture()
		      : scope(ctx)
		{
			ctx.world = &world;
		}
	};
} // namespace

TEST_CASE("Ui canvas scaling exposes immediate logical conversion without changing physical rectangles")
{
	UiFactoryFixture fx;
	const auto canvas = aether_ui_create_canvas();
	const auto child = aether_ui_create_image(canvas);
	aether::ui::ResolveCanvases(fx.world, {2560, 1440});
	REQUIRE(aether_ui_set_canvas_scaling(canvas, 1, {1280, 720}) == 1);
	CHECK(aether_ui_get_canvas_scale(child) == 2.f);
	CHECK(aether_ui_get_canvas_size(child).x == 1280.f);
	CHECK(aether_ui_get_canvas_size(child).y == 720.f);
	const Vec2 logical = aether_ui_screen_to_canvas(child, {240, 180});
	CHECK(logical.x == 120.f); CHECK(logical.y == 90.f);
	const Vec2 physical = aether_ui_canvas_to_screen(child, logical);
	CHECK(physical.x == 240.f); CHECK(physical.y == 180.f);
	aether::ui::ResolveCanvases(fx.world, {2560, 1440});
	CHECK(fx.world.Get<aether::ui::UIRect>(aether::Entity{canvas}).resolvedRect.z == 2560.f);
	CHECK(fx.world.Get<aether::ui::UIRect>(aether::Entity{child}).resolvedScale == 2.f);
	CHECK(aether_ui_get_rect(child).x == 1080.f);
	CHECK(aether_ui_get_rect(child).z == 400.f);
	CHECK(aether_ui_contains_point(child, {1300, 720}) == 1);
	CHECK(aether_ui_contains_point(child, {640, 360}) == 0);
	CHECK(aether_ui_set_canvas_scaling(canvas, 2, {1280, 720}) == 0);
	CHECK(aether_ui_set_canvas_scaling(canvas, 1, {0, 720}) == 0);
	CHECK(aether_ui_set_canvas_scaling(canvas, 1, {std::numeric_limits<float>::quiet_NaN(), 720}) == 0);
	CHECK(aether_ui_set_canvas_scaling(child, 0, {1280, 720}) == 0);
	CHECK(aether_ui_get_canvas_scale(child) == 2.f);
	CHECK(aether_ui_set_canvas_scaling(canvas, 0, {1280, 720}) == 1);
	CHECK(aether_ui_get_canvas_scale(child) == 1.f);
	CHECK(aether_ui_get_canvas_size(child).x == 2560.f);
	CHECK(aether_ui_get_canvas_scale(0) == 1.f);
	CHECK(aether_ui_get_canvas_size(0).x == 0.f);
	CHECK(aether_ui_screen_to_canvas(0, {23, 47}).x == 23.f);
	CHECK(aether_ui_canvas_to_screen(0, {23, 47}).y == 47.f);
}

TEST_CASE("Ui.GetDisplayScale safely falls back without a platform service")
{
	UiFactoryFixture fx;
	CHECK(aether_ui_get_display_scale() == 1.f);
	aether::ServiceContainer services;
	fx.ctx.services = &services;
	CHECK(aether_ui_get_display_scale() == 1.f);
	aether::PlatformSubsystem uninitialized;
	services.Register(uninitialized);
	CHECK(uninitialized.TryGetWindow() == nullptr);
	CHECK(aether_ui_get_display_scale() == 1.f);
	// This display query also has an identity answer outside a script callback.
	aether::app::scripting::g_activeContext = nullptr;
	CHECK(aether_ui_get_display_scale() == 1.f);
}

TEST_CASE("Ui text metrics use the owning font in authored units with explicit unavailable results")
{
	UiFactoryFixture fx;
	const auto entity = fx.world.Create();
	auto& text = fx.world.Emplace<aether::ui::UIText>(entity);
	text.fontName = "Measured"; text.pixelSize = 10;
	CHECK(aether_ui_measure_text_width(entity.id, "W") == -1.f);
	aether::ServiceContainer services;
	fx.ctx.services = &services;
	CHECK(aether_ui_measure_text_width(entity.id, "W") == -1.f);
	aether::ui::FontRegistry registry;
	aether::ui::FontAsset font;
	aether::ui::GlyphCurve glyph{};
	glyph.advance = 1.f;
	font.glyphs['W'] = glyph;
	glyph.advance = .5f;
	font.glyphs[0xE9] = glyph;
	registry.InjectForTest("Measured", font);
	services.Register(registry);
	CHECK(aether_ui_measure_text_width(entity.id, "W\xc3\xa9") == 15.f);
	CHECK(aether_ui_measure_text_width(entity.id, "W\nWW") == 20.f);
	CHECK(aether_ui_measure_text_width(entity.id, "") == 0.f);
	CHECK(aether_ui_measure_text_width(0, "") == -1.f);
	// A canvas scale never changes measurements of authored layout units.
	fx.world.Emplace<aether::ui::UIRect>(entity).resolvedScale = 2.f;
	CHECK(aether_ui_measure_text_width(entity.id, "W") == 10.f);
	auto& box = fx.world.Emplace<aether::ui::UITextBox>(entity);
	box.fontName = "Measured"; box.pixelSize = 20;
	auto& button = fx.world.Emplace<aether::ui::UIButton>(entity);
	button.fontName = "Measured"; button.pixelSize = 30;
	CHECK(aether_ui_measure_text_width(entity.id, "W") == 10.f);
	fx.world.Remove<aether::ui::UIText>(entity);
	CHECK(aether_ui_measure_text_width(entity.id, "W") == 20.f);
	fx.world.Remove<aether::ui::UITextBox>(entity);
	CHECK(aether_ui_measure_text_width(entity.id, "W") == 30.f);
	button.fontName = "MissingMeasuredFont";
	CHECK(aether_ui_measure_text_width(entity.id, "W") == -1.f);
	button.fontName = "Measured";
	button.pixelSize = std::numeric_limits<float>::quiet_NaN();
	CHECK(aether_ui_measure_text_width(entity.id, "W") == -1.f);
	button.pixelSize = -1;
	CHECK(aether_ui_measure_text_width(entity.id, "W") == -1.f);
	CHECK(aether_ui_set_text_line_height(entity.id, 20) == 0);
	auto& restored = fx.world.Emplace<aether::ui::UIText>(entity);
	CHECK(restored.lineHeight == 0.f);
	CHECK(aether_ui_set_text_line_height(entity.id, 20) == 1);
	CHECK(restored.lineHeight == 20.f);
	CHECK(aether_ui_set_text_line_height(entity.id, -1) == 0);
	CHECK(aether_ui_set_text_line_height(entity.id, std::numeric_limits<float>::infinity()) == 0);
	CHECK(aether_ui_set_text_line_height(entity.id, std::numeric_limits<float>::quiet_NaN()) == 0);
	CHECK(restored.lineHeight == 20.f);
	CHECK(aether_ui_set_text_line_height(entity.id, 0) == 1);
	CHECK(restored.lineHeight == 0.f);
	CHECK(aether_ui_set_text_line_height(0, 20) == 0);
}

TEST_CASE("Ui text letter spacing and font runs validate input and feed measurement")
{
	UiFactoryFixture fx;
	const auto entity = fx.world.Create();
	CHECK(aether_ui_set_text_letter_spacing(entity.id, 2) == 0);
	const UiTextFontRunAbiTest none[] = {{0, 1, 0, 4}};
	CHECK(aether_ui_set_text_run_fonts(entity.id, none, 1, "Bold", 4) == 0);
	auto& text = fx.world.Emplace<aether::ui::UIText>(entity);
	text.fontName = "Measured"; text.pixelSize = 10;
	CHECK(aether_ui_set_text_letter_spacing(entity.id, std::numeric_limits<float>::quiet_NaN()) == 0);
	CHECK(aether_ui_set_text_letter_spacing(entity.id, -0.5f) == 1);
	CHECK(text.letterSpacing == -0.5f);
	CHECK(aether_ui_set_text_letter_spacing(entity.id, 2) == 1);

	// Names are byte ranges of one buffer; empty ranges, out-of-buffer and NUL names are dropped.
	const char names[] = "BoldX\0Y";
	const UiTextFontRunAbiTest runs[] = {{1, 1, 0, 4}, {0, 0, 0, 4}, {0, 1, 4, 9}, {0, 1, 4, 3}, {-1, 1, 0, 4}};
	CHECK(aether_ui_set_text_run_fonts(entity.id, runs, 5, names, 7) == 1);
	REQUIRE(text.runFonts.size() == 1);
	CHECK(text.runFonts[0].begin == 1u);
	CHECK(text.runFonts[0].end == 2u);
	CHECK(text.runFonts[0].fontName == "Bold");
	CHECK(aether_ui_set_text_run_fonts(entity.id, nullptr, 1, names, 7) == 0);
	CHECK(text.runFonts.size() == 1);

	aether::ServiceContainer services;
	fx.ctx.services = &services;
	aether::ui::FontRegistry registry;
	aether::ui::FontAsset font, bold;
	aether::ui::GlyphCurve glyph{};
	glyph.advance = 1.f;
	font.glyphs['W'] = glyph;
	glyph.advance = 2.f;
	bold.glyphs['W'] = glyph;
	registry.InjectForTest("Measured", font);
	registry.InjectForTest("Bold", bold);
	services.Register(registry);
	// "WW": 10px + 20px bold for byte 1, plus 2 units of tracking after each glyph.
	CHECK(aether_ui_measure_text_width(entity.id, "WW") == 34.f);
	CHECK(aether_ui_set_text_run_fonts(entity.id, nullptr, 0, nullptr, 0) == 1);
	CHECK(text.runFonts.empty());
	CHECK(aether_ui_measure_text_width(entity.id, "WW") == 24.f);
}

TEST_CASE("Ui text inline images validate their table and feed measurement and hit tests")
{
	UiFactoryFixture fx;
	const auto entity = fx.world.Create();
	const char paths[] = "a.pngb.png\0x";
	const UiTextInlineImageAbiTest one[] = {{0xF100, 0, 5, 1}};
	CHECK(aether_ui_set_text_inline_images(entity.id, one, 1, paths, 12) == 0); // not a label
	auto& text = fx.world.Emplace<aether::ui::UIText>(entity);
	text.fontName = "Measured";
	text.pixelSize = 10;

	// Control, surrogate and out-of-range codepoints, empty, out-of-buffer and NUL paths are
	// dropped; a later entry for the same codepoint wins.
	const UiTextInlineImageAbiTest table[] = {{0xF100, 0, 5, 1}, {'\n', 0, 5, 0}, {0xD800, 0, 5, 0}, {0x110000, 0, 5, 0}, {0xF101, 0, 0, 0}, {0xF101, 8, 9, 0},
	        {0xF101, 9, 3, 0}, {0xF100, 5, 5, 0}};
	CHECK(aether_ui_set_text_inline_images(entity.id, table, 8, paths, 12) == 1);
	REQUIRE(text.inlineImages.size() == 1);
	CHECK(text.inlineImages[0].codepoint == 0xF100u);
	CHECK(text.inlineImages[0].texturePath == "b.png");
	CHECK_FALSE(text.inlineImages[0].pixelArt);
	CHECK(text.inlineImagesDirty);
	// Re-applying the same table leaves the resolved textures alone.
	text.inlineImagesDirty = false;
	const UiTextInlineImageAbiTest same[] = {{0xF100, 5, 5, 0}};
	CHECK(aether_ui_set_text_inline_images(entity.id, same, 1, paths, 12) == 1);
	CHECK_FALSE(text.inlineImagesDirty);
	CHECK(aether_ui_set_text_inline_images(entity.id, nullptr, 1, paths, 12) == 0);
	CHECK(aether_ui_set_text_inline_images(entity.id, same, 1, nullptr, 12) == 0);

	aether::ServiceContainer services;
	fx.ctx.services = &services;
	aether::ui::FontRegistry registry;
	aether::ui::FontAsset font;
	font.ascent = 0.8f;
	font.descent = 0.2f;
	font.lineHeight = 1.f;
	aether::ui::GlyphCurve glyph{};
	glyph.advance = 1.f;
	font.glyphs['W'] = glyph;
	registry.InjectForTest("Measured", font);
	services.Register(registry);
	// "W<icon>W" at 10px: the icon is the 10px glyph box; an explicit 6px line height shrinks it.
	CHECK(aether_ui_measure_text_width(entity.id, "W\xef\x84\x80W") == doctest::Approx(30.f));
	text.lineHeight = 6.f;
	CHECK(aether_ui_measure_text_width(entity.id, "W\xef\x84\x80W") == doctest::Approx(26.f));
	text.lineHeight = 0.f;

	auto& rect = fx.world.Emplace<aether::ui::UIRect>(entity);
	rect.resolvedRect = {100, 50, 200, 40};
	text.text = "W\xef\x84\x80W";
	CHECK(aether_ui_text_inline_image_at(entity.id, {115, 55}) == 0xF100u);
	CHECK(aether_ui_text_inline_image_at(entity.id, {105, 55}) == 0u);
	fx.world.Emplace<aether::DisabledComponent>(entity);
	CHECK(aether_ui_text_inline_image_at(entity.id, {115, 55}) == 0u); // hidden labels hold no icons
	fx.world.Remove<aether::DisabledComponent>(entity);
	CHECK(aether_ui_text_inline_image_at(entity.id, {115, 55}) == 0xF100u);
	CHECK(aether_ui_set_text_inline_images(entity.id, nullptr, 0, nullptr, 0) == 1);
	CHECK(text.inlineImages.empty());
	CHECK(aether_ui_text_inline_image_at(entity.id, {115, 55}) == 0u);
	CHECK(aether_ui_measure_text_width(entity.id, "W\xef\x84\x80W") == doctest::Approx(20.f));
}

TEST_CASE("Ui.SetCanvasSortBias orders existing canvases independently of creation order")
{
	UiFactoryFixture fx;
	const std::uint32_t appearance = aether_ui_create_canvas();
	const std::uint32_t hud = aether_ui_create_canvas();
	const std::uint32_t tooltip = aether_ui_create_canvas();
	const auto image = [&](std::uint32_t canvas, float marker)
	{
		const aether::Entity entity{aether_ui_create_image(canvas)};
		fx.world.Get<aether::ui::UIRect>(entity).resolvedRect = {marker, 0.f, 10.f, 10.f};
		return entity;
	};
	image(appearance, 20.f);
	image(hud, 0.f);
	const aether::Entity tooltipImage = image(tooltip, 10.f);
	REQUIRE(aether_ui_set_canvas_sort_bias(appearance, 20) == 1);
	REQUIRE(aether_ui_set_canvas_sort_bias(hud, 0) == 1);
	REQUIRE(aether_ui_set_canvas_sort_bias(tooltip, 10) == 1);

	std::vector<aether::ui::UiDrawCommand> commands;
	aether::ui::BuildDrawCommands(fx.world, commands);
	REQUIRE(commands.size() == 3);
	CHECK(commands[0].data0.x == 0.f);
	CHECK(commands[1].data0.x == 10.f);
	CHECK(commands[2].data0.x == 20.f);

	// A live change reorders the same entities, without rebuilding their widgets.
	REQUIRE(aether_ui_set_canvas_sort_bias(hud, 30) == 1);
	aether::ui::BuildDrawCommands(fx.world, commands);
	REQUIRE(commands.size() == 3);
	CHECK(commands[0].data0.x == 10.f);
	CHECK(commands[1].data0.x == 20.f);
	CHECK(commands[2].data0.x == 0.f);

	CHECK(aether_ui_set_canvas_sort_bias(0, 100) == 0);
	CHECK(aether_ui_set_canvas_sort_bias(tooltipImage.id, 100) == 0);
	CHECK_FALSE(fx.world.Has<aether::ui::UICanvas>(tooltipImage));
	CHECK(fx.world.Get<aether::ui::UICanvas>(aether::Entity{tooltip}).sortBias == 10);
}

TEST_CASE("Ui.CreateSlider spawns an entity carrying UISlider, usable through the existing value/range accessors")
{
	UiFactoryFixture fx;
	const std::uint32_t canvas = aether_ui_create_canvas();
	const std::uint32_t slider = aether_ui_create_slider(canvas);

	REQUIRE(slider != 0);
	REQUIRE(fx.world.TryGet<aether::ui::UISlider>(aether::Entity{slider}) != nullptr);
	// Composes UISelectable for focus, per UISlider's own doc comment.
	CHECK(fx.world.TryGet<aether::ui::UISelectable>(aether::Entity{slider}) != nullptr);

	aether_ui_set_slider_range(slider, 0.0f, 100.0f, 1.0f);
	aether_ui_set_slider_value(slider, 40.0f);
	CHECK(aether_ui_get_slider_value(slider) == doctest::Approx(40.0f));

	// Range change clamps the CURRENT value too, not just future writes.
	aether_ui_set_slider_range(slider, 0.0f, 10.0f, 1.0f);
	CHECK(aether_ui_get_slider_value(slider) <= 10.0f);
}

TEST_CASE("Ui.CreateToggle spawns an entity carrying UIToggle, usable through the existing get/set accessors")
{
	UiFactoryFixture fx;
	const std::uint32_t canvas = aether_ui_create_canvas();
	const std::uint32_t toggle = aether_ui_create_toggle(canvas);

	REQUIRE(toggle != 0);
	REQUIRE(fx.world.TryGet<aether::ui::UIToggle>(aether::Entity{toggle}) != nullptr);

	CHECK(aether_ui_get_toggle(toggle) == 0);
	aether_ui_set_toggle(toggle, 1);
	CHECK(aether_ui_get_toggle(toggle) != 0);
}

TEST_CASE("Ui.CreateProgressBar spawns an entity carrying UIProgressBar, with no UISelectable - it is read-only")
{
	UiFactoryFixture fx;
	const std::uint32_t canvas = aether_ui_create_canvas();
	const std::uint32_t bar = aether_ui_create_progress_bar(canvas);

	REQUIRE(bar != 0);
	REQUIRE(fx.world.TryGet<aether::ui::UIProgressBar>(aether::Entity{bar}) != nullptr);
	CHECK(fx.world.TryGet<aether::ui::UISelectable>(aether::Entity{bar}) == nullptr);

	aether_ui_set_progress(bar, 0.75f);
	CHECK(aether_ui_get_progress(bar) == doctest::Approx(0.75f));
}

TEST_CASE("Ui.SetClip attaches and detaches UIMask on an element that already has a UIRect")
{
	// UIMask was fully implemented and consumed by UiDrawBuilder already - clipping a
	// scrollable list's overflow - but had no script entry point at all, the same
	// "feature with no entry point" shape as Slider/Toggle/ProgressBar's missing
	// create functions.
	UiFactoryFixture fx;
	const std::uint32_t canvas = aether_ui_create_canvas();
	const std::uint32_t image = aether_ui_create_image(canvas);
	REQUIRE(fx.world.TryGet<aether::ui::UIRect>(aether::Entity{image}) != nullptr);
	REQUIRE(fx.world.TryGet<aether::ui::UIMask>(aether::Entity{image}) == nullptr);

	aether_ui_set_clip(image, 1, 4.0f);
	const auto* mask = fx.world.TryGet<aether::ui::UIMask>(aether::Entity{image});
	REQUIRE(mask != nullptr);
	CHECK(mask->padding == doctest::Approx(4.0f));

	aether_ui_set_clip(image, 0, 0.0f);
	CHECK(fx.world.TryGet<aether::ui::UIMask>(aether::Entity{image}) == nullptr);
}

TEST_CASE("Ui.SetClip is a no-op on an entity with no UIRect - never clips against nothing")
{
	UiFactoryFixture fx;
	const aether::Entity bare = fx.world.Create();
	REQUIRE(fx.world.TryGet<aether::ui::UIRect>(bare) == nullptr);

	aether_ui_set_clip(bare.id, 1, 0.0f);
	CHECK(fx.world.TryGet<aether::ui::UIMask>(bare) == nullptr);
}

TEST_CASE("Camera render textures are requested, paused and freed through the camera, and shown by an image")
{
	UiFactoryFixture fx;
	const aether::Entity camera = fx.world.Create();
	fx.world.Emplace<aether::CameraComponent>(camera);
	const aether::Entity bare = fx.world.Create();
	CHECK(aether_camera_set_render_texture(bare.id, 64, 64) == 0);
	CHECK(fx.world.TryGet<aether::CameraRenderTextureComponent>(bare) == nullptr);
	CHECK(aether_camera_set_render_texture(camera.id, 0, 64) == 0);
	CHECK(aether_camera_set_render_texture(camera.id, 4097, 64) == 0);
	CHECK(aether_camera_set_render_texture(camera.id, -1, 64) == 0);
	CHECK(fx.world.TryGet<aether::CameraRenderTextureComponent>(camera) == nullptr);

	REQUIRE(aether_camera_set_render_texture(camera.id, 256, 128) == 1);
	auto* target = fx.world.TryGet<aether::CameraRenderTextureComponent>(camera);
	REQUIRE(target != nullptr);
	CHECK(target->width == 256u);
	CHECK(target->height == 128u);
	CHECK(target->active);
	CHECK(aether_camera_is_render_texture_ready(camera.id) == 0);
	target->textureSlot = 5u; // What the renderer publishes once the target is built.
	CHECK(aether_camera_is_render_texture_ready(camera.id) == 1);
	aether_camera_set_render_texture_active(camera.id, 0);
	CHECK_FALSE(fx.world.Get<aether::CameraRenderTextureComponent>(camera).active);
	CHECK(aether_camera_is_render_texture_ready(camera.id) == 0);
	aether_camera_set_render_texture_active(camera.id, 1);
	CHECK(aether_camera_is_render_texture_ready(camera.id) == 1);

	const std::uint32_t canvas = aether_ui_create_canvas();
	const std::uint32_t image = aether_ui_create_image(canvas);
	aether_ui_set_image_camera(image, camera.id);
	CHECK(fx.world.Get<aether::ui::UIImage>(aether::Entity{image}).camera == camera);
	aether_ui_set_image_camera(image, 999999u); // Dead entity: ignored.
	CHECK(fx.world.Get<aether::ui::UIImage>(aether::Entity{image}).camera == camera);
	aether_ui_set_image_camera(image, 0);
	CHECK_FALSE(fx.world.Get<aether::ui::UIImage>(aether::Entity{image}).camera.IsValid());

	CHECK(aether_camera_set_render_texture(camera.id, 0, 0) == 1);
	CHECK(fx.world.TryGet<aether::CameraRenderTextureComponent>(camera) == nullptr);
	CHECK(aether_camera_is_render_texture_ready(camera.id) == 0);
}
