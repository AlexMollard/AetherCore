#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>
#include <vector>

#include "scene/CameraComponents.hpp"
#include "scene/Components.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/World.hpp"
#include "ui/FontRegistry.hpp"
#include "ui/UiComponents.hpp"
#include "ui/UiDrawBuilder.hpp"
#include "ui/UiLayoutSystem.hpp"
#include "ui/UiTextBoxSystem.hpp"
#include "material/TextureHandle.hpp"
#include "material/TextureRegistry.hpp"
#include "ui/UiImageSystem.hpp"
#include "platform/Input.hpp"
#include "../material/FakeTextureSink.hpp"

using namespace aether;

// The atlas-era fixture described this mono font in pixels at a bake size of 48.
// FontAsset carries no bake size any more - metrics are em units and the requested
// pixel size is the whole scale - so the same font is those pixel numbers divided
// through by that em. Every expected value below is unchanged as a result.
static constexpr float kFixtureEm = 48.f;

static ui::GlyphCurve MonoGlyph(std::uint32_t cp, std::uint32_t bandTexel)
{
	ui::GlyphCurve g{};
	g.codepoint = cp;
	g.minX = 0.f;
	g.minY = 0.f;
	g.maxX = 20.f / kFixtureEm;
	g.maxY = 30.f / kFixtureEm;
	g.advance = 24.f / kFixtureEm;
	g.bearingX = 0.f;
	g.bearingY = 30.f / kFixtureEm;
	g.bandTexel = bandTexel;
	// A non-zero band count is what makes ShapeText emit a quad at all, so every glyph
	// here is visible - matching the atlas fixture, where all of them had extent.
	g.bandCountX = 1u;
	g.bandCountY = 1u;
	return g;
}

static ui::FontAsset MakeMonoFont()
{
	ui::FontAsset f;
	f.curveBindlessSlot = 42;
	f.textureWidth = f.textureHeight = 128;
	f.ascent = 40.f / kFixtureEm;
	f.descent = 10.f / kFixtureEm;
	f.lineHeight = 50.f / kFixtureEm;
	// Distinct band texels so a test can tell whether the builder forwarded THIS
	// glyph's curve data rather than some other glyph's.
	f.glyphs['A'] = MonoGlyph('A', 7u);
	f.glyphs['B'] = MonoGlyph('B', 11u);
	return f;
}

TEST_CASE("Reference canvas draw metrics and nested clipping scale with real glyph geometry")
{
	World world;
	ui::FontRegistry fonts;
	fonts.InjectForTest("Roboto", MakeMonoFont());
	const Entity canvas = world.Create();
	auto& settings = world.Emplace<ui::UICanvas>(canvas);
	settings.scaleMode = ui::UICanvas::ScaleMode::ScaleWithReference;
	settings.referenceResolution = {1280, 720};
	world.Emplace<ui::UIRect>(canvas);
	world.Emplace<HierarchyComponent>(canvas);
	const auto child = [&](Entity parent, glm::vec4 bounds)
	{
		Entity entity = world.Create();
		auto& rect = world.Emplace<ui::UIRect>(entity);
		rect.anchorMin = rect.anchorMax = {0, 0};
		rect.offsetMin = {bounds.x, bounds.y};
		rect.offsetMax = rect.offsetMin + glm::vec2(bounds.z, bounds.w);
		world.Emplace<HierarchyComponent>(entity);
		REQUIRE(ecs::SetParent(world, entity, parent));
		return entity;
	};
	const auto panel = child(canvas, {10, 20, 300, 400});
	world.Emplace<ui::UIImage>(panel).cornerRadius = 6;
	world.Emplace<ui::UIMask>(panel).padding = 3;
	const auto field = child(panel, {4, 8, 130, 60});
	auto& box = world.Emplace<ui::UITextBox>(field);
	box.text = "ABABABAB"; box.pixelSize = 48; box.padding = 8;
	box.editing = true; box.caret = 5; box.selectionAnchor = 2; box.scrollX = 20;
	world.Emplace<ui::UISelectable>(field).focused = true;
	const auto text = child(panel, {0, 70, 30, 120});
	auto& label = world.Emplace<ui::UIText>(text);
	label.text = "ABAB"; label.pixelSize = 48;
	label.lineHeight = 60;
	world.Emplace<ui::UIButton>(child(panel, {0, 195, 130, 60})).label = "AB";
	world.Emplace<ui::UISlider>(child(panel, {0, 260, 130, 30})).value = .5f;
	world.Emplace<ui::UIToggle>(child(panel, {0, 300, 60, 30})).knobT = .5f;
	world.Emplace<ui::UIProgressBar>(child(panel, {0, 340, 130, 25})).value = .5f;
	ui::ResolveCanvases(world, {1280, 720});
	std::vector<ui::UiDrawCommand> baseline, scaled;
	ui::BuildDrawCommands(world, baseline, &fonts);
	REQUIRE(baseline.size() > 20);
	for (float scale : {1.5f, 2.f})
	{
		ui::ResolveCanvases(world, glm::vec2(1280, 720) * scale);
		ui::BuildDrawCommands(world, scaled, &fonts);
		REQUIRE(scaled.size() == baseline.size());
		for (std::size_t index = 0; index < baseline.size(); ++index)
		{
			CAPTURE(index);
			CAPTURE(scale);
			const auto& a = baseline[index]; const auto& b = scaled[index];
			CHECK(a.type == b.type); CHECK(a.flags == b.flags);
			for (int axis = 0; axis < 4; ++axis)
			{
				CHECK(b.data0[axis] == doctest::Approx(a.data0[axis] * scale));
				CHECK(b.clipRect[axis] == doctest::Approx(a.clipRect[axis] * scale));
			}
			if (a.type == ui::kShapeRect)
			{
				CHECK(b.data1.x == doctest::Approx(a.data1.x * scale));
			}
			if (a.type == ui::kShapeGlyph)
			{
				CHECK(b.data1 == a.data1);
			}
		}
	}
	CHECK(box.pixelSize == 48.f); CHECK(box.padding == 8.f); CHECK(box.scrollX == 20.f);
}

TEST_CASE("Reference canvas textbox physical clicks select the same glyph and preserve logical scrolling")
{
	for (const float scale : {1.f, 1.5f, 2.f})
	{
		World world;
		ui::FontRegistry fonts;
		fonts.InjectForTest("Roboto", MakeMonoFont());
		const Entity field = world.Create();
		auto& rect = world.Emplace<ui::UIRect>(field);
		rect.resolvedRect = glm::vec4(10, 20, 100, 60) * scale;
		rect.resolvedScale = scale;
		auto& box = world.Emplace<ui::UITextBox>(field);
		box.text = "ABABABAB"; box.pixelSize = 48; box.padding = 8;
		box.editing = true; box.caret = box.selectionAnchor = 0;
		world.Emplace<ui::UISelectable>(field).focused = true;
		Input click;
		click.SetSyntheticMousePos(glm::vec2(18 + 48, 40) * scale);
		click.SetSyntheticMouseButton(0, true);
		click.Update();
		ui::UiTextBoxSystem::Update(world, click, &fonts, 1.f);
		CHECK(box.caret == 2);
		CHECK(box.scrollX == 0.f);
		click.SetSyntheticMousePos(glm::vec2(18 + 72, 40) * scale);
		click.Update();
		ui::UiTextBoxSystem::Update(world, click, &fonts, 1.05f);
		CHECK(box.caret == 3);
		CHECK(box.selectionAnchor == 2);
		box.caret = box.selectionAnchor = 8;
		Input idle;
		ui::UiTextBoxSystem::Update(world, idle, &fonts, 1.1f);
		CHECK(box.scrollX == doctest::Approx(108.f)); // 192 total - 84 logical inner width
		// Resize the same live field: scroll is stored in authored units, not output pixels.
		rect.resolvedScale = scale * 1.25f;
		rect.resolvedRect *= 1.25f;
		ui::UiTextBoxSystem::Update(world, idle, &fonts, 1.2f);
		CHECK(box.scrollX == doctest::Approx(108.f));
	}
}

TEST_CASE("Reference canvas nested roots draw once with their own scale and clip")
{
	World world;
	const Entity outer = world.Create(), nested = world.Create(), image = world.Create();
	auto& outerSettings = world.Emplace<ui::UICanvas>(outer);
	outerSettings.scaleMode = ui::UICanvas::ScaleMode::ScaleWithReference;
	outerSettings.referenceResolution = {1280, 720};
	world.Emplace<ui::UICanvas>(nested);
	world.Emplace<ui::UIMask>(outer).padding = 200;
	for (const auto entity : {outer, nested, image})
	{
		world.Emplace<ui::UIRect>(entity);
		world.Emplace<HierarchyComponent>(entity);
	}
	REQUIRE(ecs::SetParent(world, nested, outer));
	REQUIRE(ecs::SetParent(world, image, nested));
	world.Emplace<ui::UIImage>(image).cornerRadius = 7;
	ui::ResolveCanvases(world, {2560, 1440});
	std::vector<ui::UiDrawCommand> commands;
	ui::BuildDrawCommands(world, commands);
	REQUIRE(commands.size() == 1);
	CHECK(commands[0].data0.z == 100.f);
	CHECK(commands[0].data1.x == 7.f);
	CHECK((commands[0].flags & ui::kFlagClip) == 0);
}

TEST_CASE("Reference canvas nested roots respect disabled ancestors and recover once")
{
	for (const auto mode : {ui::UICanvas::ScaleMode::ConstantPixel, ui::UICanvas::ScaleMode::ScaleWithReference})
	{
		World world;
		const Entity ancestor = world.Create(), outer = world.Create(), nested = world.Create(), image = world.Create();
		world.Emplace<ui::UICanvas>(outer);
		auto& settings = world.Emplace<ui::UICanvas>(nested);
		settings.scaleMode = mode;
		settings.referenceResolution = {1280, 720};
		for (const auto entity : {ancestor, outer, nested, image})
		{
			world.Emplace<ui::UIRect>(entity);
			world.Emplace<HierarchyComponent>(entity);
		}
		REQUIRE(ecs::SetParent(world, outer, ancestor));
		REQUIRE(ecs::SetParent(world, nested, outer));
		REQUIRE(ecs::SetParent(world, image, nested));
		world.Emplace<ui::UIImage>(image);
		ui::ResolveCanvases(world, {2560, 1440});
		std::vector<ui::UiDrawCommand> commands;
		world.Emplace<DisabledComponent>(ancestor);
		ui::BuildDrawCommands(world, commands);
		CHECK(commands.empty());
		world.Remove<DisabledComponent>(ancestor);
		ui::BuildDrawCommands(world, commands);
		REQUIRE(commands.size() == 1);
		CHECK(commands[0].data0.z == (mode == ui::UICanvas::ScaleMode::ConstantPixel ? 100.f : 200.f));
	}
}

TEST_CASE("Builder emits a rect command for a UIImage child, none for the canvas")
{
	World w;

	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	Entity panel = w.Create();
	auto& pr = w.Emplace<ui::UIRect>(panel);
	pr.resolvedRect = {100, 100, 200, 50};
	auto& pi = w.Emplace<ui::UIImage>(panel);
	pi.color = {1, 0, 0, 1};
	w.Emplace<HierarchyComponent>(panel);
	ecs::SetParent(w, panel, canvas);

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(w, cmds);

	REQUIRE(cmds.size() == 1);
	CHECK(cmds[0].type == ui::kShapeRect);
	CHECK(cmds[0].data0.x == doctest::Approx(100));
	CHECK(cmds[0].data0.z == doctest::Approx(200));
	CHECK(cmds[0].color.r == doctest::Approx(1));
	CHECK(cmds[0].layer == 0);
}

TEST_CASE("A camera image draws the camera's published render texture and nothing until it is ready")
{
	World w;
	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	w.Emplace<ui::UIRect>(canvas).resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);
	Entity portrait = w.Create();
	w.Emplace<ui::UIRect>(portrait).resolvedRect = {10, 20, 128, 128};
	w.Emplace<HierarchyComponent>(portrait);
	ecs::SetParent(w, portrait, canvas);
	const Entity camera = w.Create();
	w.Emplace<CameraComponent>(camera);
	w.Emplace<ui::UIImage>(portrait).camera = camera;
	std::vector<ui::UiDrawCommand> cmds;

	ui::BuildDrawCommands(w, cmds);
	CHECK(cmds.empty()); // No render texture requested.

	auto& target = w.Emplace<CameraRenderTextureComponent>(camera);
	target.width = target.height = 256;
	ui::BuildDrawCommands(w, cmds);
	CHECK(cmds.empty()); // Requested, but the renderer has not published a slot yet.

	target.textureSlot = 9u;
	target.tonemapMode = 2u;
	target.exposure = 0.9f;
	target.grade = {1.05f, 0.95f, 0.02f, 0.f};
	ui::BuildDrawCommands(w, cmds);
	REQUIRE(cmds.size() == 1);
	CHECK(cmds[0].type == ui::kShapeTexturedRect);
	CHECK(cmds[0].textureSlot == 9u);
	CHECK(cmds[0].data0.x == doctest::Approx(10));
	// Shaded with the main view's look, published on the camera by the renderer.
	CHECK((cmds[0].flags & ui::kFlagTonemap) != 0u);
	CHECK(std::bit_cast<float>(cmds[0].data2.w) == doctest::Approx(0.9f));
	CHECK(glm::unpackHalf2x16(cmds[0].data3.x).x == doctest::Approx(1.05f).epsilon(0.001));
	CHECK(glm::unpackHalf2x16(cmds[0].data3.x).y == doctest::Approx(0.95f).epsilon(0.001));
	CHECK(glm::unpackHalf2x16(cmds[0].data3.y).x == doctest::Approx(0.02f).epsilon(0.01));
	CHECK(cmds[0].data3.z == 2u);

	w.Get<CameraRenderTextureComponent>(camera).active = false;
	ui::BuildDrawCommands(w, cmds);
	CHECK(cmds.empty());

	w.Get<CameraRenderTextureComponent>(camera).active = true;
	w.Destroy(camera);
	ui::BuildDrawCommands(w, cmds);
	CHECK(cmds.empty());
}

TEST_CASE("A polygon-shaped textured image clips its texture to that regular polygon")
{
	World w;
	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	w.Emplace<ui::UIRect>(canvas).resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);
	Entity portrait = w.Create();
	w.Emplace<ui::UIRect>(portrait).resolvedRect = {10, 20, 128, 128};
	w.Emplace<HierarchyComponent>(portrait);
	ecs::SetParent(w, portrait, canvas);
	const Entity camera = w.Create();
	w.Emplace<CameraComponent>(camera);
	auto& target = w.Emplace<CameraRenderTextureComponent>(camera);
	target.width = target.height = 256;
	target.textureSlot = 9u;
	w.Emplace<ui::UIImage>(portrait).camera = camera;
	std::vector<ui::UiDrawCommand> cmds;
	const auto textured = [&]() -> const ui::UiDrawCommand*
	{
		const auto it = std::ranges::find(cmds, ui::kShapeTexturedRect, &ui::UiDrawCommand::type);
		return it == cmds.end() ? nullptr : &*it;
	};

	ui::BuildDrawCommands(w, cmds);
	REQUIRE(textured() != nullptr);
	CHECK(textured()->data2.y == 0u); // Unstyled: no polygon clip, as before.

	auto& style = w.Emplace<ui::UIImageStyle>(portrait);
	style.shape = ui::UIImageStyle::Shape::Polygon;
	style.sides = 8.f;
	style.shapeRotation = 22.5f;
	ui::BuildDrawCommands(w, cmds);
	REQUIRE(textured() != nullptr);
	CHECK(textured()->textureSlot == 9u);
	CHECK(textured()->data2.y == 8u);
	CHECK(std::bit_cast<float>(textured()->data2.z) == doctest::Approx(glm::radians(22.5f)));

	style.sides = 200.f; // Clamped to the scripting API's 3..64 range.
	ui::BuildDrawCommands(w, cmds);
	REQUIRE(textured() != nullptr);
	CHECK(textured()->data2.y == 64u);

	style.shape = ui::UIImageStyle::Shape::Circle;
	ui::BuildDrawCommands(w, cmds);
	REQUIRE(textured() != nullptr);
	CHECK(textured()->data2.y == 0u);
	CHECK(std::bit_cast<float>(textured()->data2.x) == doctest::Approx(64.f));
}

TEST_CASE("Builder emits glyph commands for UIText")
{
	World w;

	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	Entity label = w.Create();
	auto& lr = w.Emplace<ui::UIRect>(label);
	lr.resolvedRect = {0, 0, 500, 100};
	auto& lt = w.Emplace<ui::UIText>(label);
	lt.text = "AB";
	lt.fontName = "mono";
	lt.pixelSize = 48.f;
	lt.color = {0.25f, 0.5f, 0.75f, 1.f};
	w.Emplace<HierarchyComponent>(label);
	ecs::SetParent(w, label, canvas);

	ui::FontRegistry fonts;
	fonts.InjectForTest("mono", MakeMonoFont());

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(w, cmds, &fonts);

	REQUIRE(cmds.size() == 2);
	CHECK(cmds[0].type == ui::kShapeGlyph);
	CHECK(cmds[0].data0.x == doctest::Approx(0.f));
	CHECK(cmds[0].data0.y == doctest::Approx(10.f));
	// data1 carries the glyph's band table now that text is drawn from outlines
	// rather than an atlas; x is the texel the curve data starts at.
	CHECK(cmds[0].data1.x == doctest::Approx(7.f));
	CHECK(cmds[0].color.g == doctest::Approx(0.5f));
	CHECK(cmds[0].textureSlot == 42);
	CHECK(cmds[0].layer == 0);
	CHECK(cmds[1].type == ui::kShapeGlyph);
	CHECK(cmds[1].data0.x == doctest::Approx(24.f));
	CHECK(cmds[1].textureSlot == 42);
	CHECK(cmds[1].layer == 1);
}

TEST_CASE("Builder emits image before glyphs on the same entity")
{
	World w;

	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	Entity label = w.Create();
	auto& lr = w.Emplace<ui::UIRect>(label);
	lr.resolvedRect = {0, 0, 500, 100};
	w.Emplace<ui::UIImage>(label);
	auto& lt = w.Emplace<ui::UIText>(label);
	lt.text = "A";
	lt.fontName = "mono";
	lt.pixelSize = 48.f;
	w.Emplace<HierarchyComponent>(label);
	ecs::SetParent(w, label, canvas);

	ui::FontRegistry fonts;
	fonts.InjectForTest("mono", MakeMonoFont());

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(w, cmds, &fonts);

	REQUIRE(cmds.size() == 2);
	CHECK(cmds[0].type == ui::kShapeRect);
	CHECK(cmds[0].layer == 0);
	CHECK(cmds[1].type == ui::kShapeGlyph);
	CHECK(cmds[1].layer == 1);
}

TEST_CASE("Builder emits track, fill, and handle for a UISlider")
{
	World w;
	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	Entity s = w.Create();
	auto& sr = w.Emplace<ui::UIRect>(s);
	sr.resolvedRect = {100, 100, 200, 20};
	auto& slider = w.Emplace<ui::UISlider>(s);
	slider.minValue = 0.f;
	slider.maxValue = 1.f;
	slider.value = 0.5f;
	slider.handleRadius = 10.f;
	w.Emplace<HierarchyComponent>(s);
	ecs::SetParent(w, s, canvas);

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(w, cmds);

	REQUIRE(cmds.size() == 3);
	CHECK(cmds[0].type == ui::kShapeRect);   // track
	CHECK(cmds[1].type == ui::kShapeRect);   // fill
	CHECK(cmds[2].type == ui::kShapeCircle); // handle
	// inner track x0 = 102, inner width = 196, fill = 98 -> handle centre x = 200
	CHECK(cmds[2].data0.x == doctest::Approx(200.f));
	CHECK(cmds[2].data0.z == doctest::Approx(10.f)); // radius (unfocused)
}

TEST_CASE("Builder emits track and fill for a UIProgressBar")
{
	World w;
	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	Entity p = w.Create();
	auto& pr = w.Emplace<ui::UIRect>(p);
	pr.resolvedRect = {0, 0, 200, 16};
	auto& bar = w.Emplace<ui::UIProgressBar>(p);
	bar.value = 0.25f;
	w.Emplace<HierarchyComponent>(p);
	ecs::SetParent(w, p, canvas);

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(w, cmds);

	REQUIRE(cmds.size() == 2);
	CHECK(cmds[0].type == ui::kShapeRect);
	CHECK(cmds[1].type == ui::kShapeRect);
	// inner width 196 * 0.25 = 49
	CHECK(cmds[1].data0.z == doctest::Approx(49.f));
}

TEST_CASE("Builder emits parent image before child image")
{
	World w;

	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	Entity parent = w.Create();
	auto& parentRect = w.Emplace<ui::UIRect>(parent);
	parentRect.resolvedRect = {0, 0, 300, 300};
	auto& parentImage = w.Emplace<ui::UIImage>(parent);
	parentImage.color = {1, 0, 0, 1};
	w.Emplace<HierarchyComponent>(parent);
	ecs::SetParent(w, parent, canvas);

	Entity child = w.Create();
	auto& childRect = w.Emplace<ui::UIRect>(child);
	childRect.resolvedRect = {25, 25, 100, 100};
	auto& childImage = w.Emplace<ui::UIImage>(child);
	childImage.color = {0, 1, 0, 1};
	w.Emplace<HierarchyComponent>(child);
	ecs::SetParent(w, child, parent);

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(w, cmds);

	REQUIRE(cmds.size() == 2);
	CHECK(cmds[0].color.r == doctest::Approx(1.f));
	CHECK(cmds[0].color.g == doctest::Approx(0.f));
	CHECK(cmds[0].layer == 0);
	CHECK(cmds[1].color.r == doctest::Approx(0.f));
	CHECK(cmds[1].color.g == doctest::Approx(1.f));
	CHECK(cmds[1].layer == 1);
}

TEST_CASE("Draw commands are unclipped by default")
{
	static_assert(sizeof(ui::UiDrawCommand) == 112, "must match DrawCommandData std430 layout");

	const ui::UiDrawCommand cmd;
	CHECK((cmd.flags & ui::kFlagClip) == 0u);
	CHECK(cmd.clipRect.x == doctest::Approx(0.f));
	CHECK(cmd.clipRect.z == doctest::Approx(0.f));
}

TEST_CASE("UIMask clips its subtree to its own rect")
{
	World w;

	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	Entity mask = w.Create();
	auto& mr = w.Emplace<ui::UIRect>(mask);
	mr.resolvedRect = {100, 100, 200, 50};
	w.Emplace<ui::UIMask>(mask);
	w.Emplace<HierarchyComponent>(mask);
	ecs::SetParent(w, mask, canvas);

	Entity child = w.Create();
	auto& chr = w.Emplace<ui::UIRect>(child);
	chr.resolvedRect = {0, 0, 1000, 800}; // deliberately overflows the mask
	w.Emplace<ui::UIImage>(child);
	w.Emplace<HierarchyComponent>(child);
	ecs::SetParent(w, child, mask);

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(w, cmds);

	REQUIRE(cmds.size() == 1);
	CHECK((cmds[0].flags & ui::kFlagClip) != 0u);
	CHECK(cmds[0].clipRect.x == doctest::Approx(100));
	CHECK(cmds[0].clipRect.y == doctest::Approx(100));
	CHECK(cmds[0].clipRect.z == doctest::Approx(200));
	CHECK(cmds[0].clipRect.w == doctest::Approx(50));
}

TEST_CASE("Nested UIMasks intersect, and padding shrinks the clip")
{
	World w;

	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	Entity outer = w.Create();
	auto& our = w.Emplace<ui::UIRect>(outer);
	our.resolvedRect = {0, 0, 300, 300};
	w.Emplace<ui::UIMask>(outer);
	w.Emplace<HierarchyComponent>(outer);
	ecs::SetParent(w, outer, canvas);

	Entity inner = w.Create();
	auto& inr = w.Emplace<ui::UIRect>(inner);
	inr.resolvedRect = {100, 100, 400, 400}; // overhangs `outer` to the right and bottom
	auto& innerMask = w.Emplace<ui::UIMask>(inner);
	innerMask.padding = 10.f;
	w.Emplace<ui::UIImage>(inner);
	w.Emplace<HierarchyComponent>(inner);
	ecs::SetParent(w, inner, outer);

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(w, cmds);

	REQUIRE(cmds.size() == 1);
	CHECK((cmds[0].flags & ui::kFlagClip) != 0u);
	CHECK(cmds[0].clipRect.x == doctest::Approx(110)); // 100 + 10 padding
	CHECK(cmds[0].clipRect.y == doctest::Approx(110));
	CHECK(cmds[0].clipRect.z == doctest::Approx(190)); // clipped by outer's right edge at 300
	CHECK(cmds[0].clipRect.w == doctest::Approx(190));
}

TEST_CASE("A disabled UIMask does not clip")
{
	World w;

	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	Entity mask = w.Create();
	auto& mr = w.Emplace<ui::UIRect>(mask);
	mr.resolvedRect = {100, 100, 200, 50};
	auto& m = w.Emplace<ui::UIMask>(mask);
	m.enabled = false;
	w.Emplace<ui::UIImage>(mask);
	w.Emplace<HierarchyComponent>(mask);
	ecs::SetParent(w, mask, canvas);

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(w, cmds);

	REQUIRE(cmds.size() == 1);
	CHECK((cmds[0].flags & ui::kFlagClip) == 0u);
}

TEST_CASE("Text box emits a background and clips its glyphs to the padded inner rect")
{
	World w;
	ui::FontRegistry fonts;
	fonts.InjectForTest("Roboto", MakeMonoFont());

	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	Entity field = w.Create();
	auto& fr = w.Emplace<ui::UIRect>(field);
	fr.resolvedRect = {100, 100, 200, 40};
	auto& box = w.Emplace<ui::UITextBox>(field);
	box.text = "AB";
	box.pixelSize = 48.f;
	box.padding = 8.f;
	w.Emplace<HierarchyComponent>(field);
	ecs::SetParent(w, field, canvas);

	std::vector<ui::UiDrawCommand> cmds;
	std::vector<ui::UiMaterialDraw> materials;
	ui::BuildDrawCommands(w, cmds, materials, &fonts, nullptr);

	REQUIRE(cmds.size() == 3); // background + two glyphs

	CHECK(cmds[0].type == ui::kShapeRect);
	CHECK((cmds[0].flags & ui::kFlagClip) == 0u); // the box IS the boundary; it is not clipped
	CHECK(cmds[0].data0.z == doctest::Approx(200));

	for (std::size_t i = 1; i < cmds.size(); ++i)
	{
		CHECK(cmds[i].type == ui::kShapeGlyph);
		CHECK((cmds[i].flags & ui::kFlagClip) != 0u);
		CHECK(cmds[i].clipRect.x == doctest::Approx(108)); // 100 + 8 padding
		CHECK(cmds[i].clipRect.z == doctest::Approx(184)); // 200 - 2 * 8
		// Horizontal-only: padding must NOT clip vertically, or a font taller than
		// (height - 2 * padding) gets its ascenders and descenders chopped off.
		CHECK(cmds[i].clipRect.y == doctest::Approx(100)); // the box's own top edge
		CHECK(cmds[i].clipRect.w == doctest::Approx(40));  // the box's full height
	}
}

TEST_CASE("Text box clip intersects an ancestor UIMask instead of replacing it")
{
	World w;
	ui::FontRegistry fonts;
	fonts.InjectForTest("Roboto", MakeMonoFont());

	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	// A mask whose right edge cuts through the middle of the field.
	Entity mask = w.Create();
	auto& mr = w.Emplace<ui::UIRect>(mask);
	mr.resolvedRect = {0, 0, 150, 800};
	w.Emplace<ui::UIMask>(mask);
	w.Emplace<HierarchyComponent>(mask);
	ecs::SetParent(w, mask, canvas);

	Entity field = w.Create();
	auto& fr = w.Emplace<ui::UIRect>(field);
	fr.resolvedRect = {100, 100, 200, 40};
	auto& box = w.Emplace<ui::UITextBox>(field);
	box.text = "AB";
	box.pixelSize = 48.f;
	box.padding = 8.f;
	w.Emplace<HierarchyComponent>(field);
	ecs::SetParent(w, field, mask);

	std::vector<ui::UiDrawCommand> cmds;
	std::vector<ui::UiMaterialDraw> materials;
	ui::BuildDrawCommands(w, cmds, materials, &fonts, nullptr);

	REQUIRE(cmds.size() == 3); // background + two glyphs
	for (std::size_t i = 1; i < cmds.size(); ++i)
	{
		CHECK((cmds[i].flags & ui::kFlagClip) != 0u);
		// The glyphs already carry the box's own self-clip. Composing must INTERSECT it with the
		// mask, not overwrite it: an overwrite would hand back the mask's full 150px width and let
		// the text spill over the field's padding.
		CHECK(cmds[i].clipRect.x == doctest::Approx(108)); // 100 + 8 padding, kept from the self-clip
		CHECK(cmds[i].clipRect.z == doctest::Approx(42));  // 108 -> the mask's right edge at 150
	}
}

TEST_CASE("Text box draws no selection highlight while it is not editing")
{
	World w;
	ui::FontRegistry fonts;
	fonts.InjectForTest("Roboto", MakeMonoFont());

	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	Entity field = w.Create();
	auto& fr = w.Emplace<ui::UIRect>(field);
	fr.resolvedRect = {100, 100, 200, 40};
	auto& box = w.Emplace<ui::UITextBox>(field);
	box.text = "AB";
	box.pixelSize = 48.f;
	// The selection an entry SelectAll left behind. Nothing clears it on a plain commit, so an
	// idle unfocused field would otherwise sit there with a full-width highlight bar forever.
	box.selectionAnchor = 0;
	box.caret = 2;
	w.Emplace<HierarchyComponent>(field);
	ecs::SetParent(w, field, canvas);

	std::vector<ui::UiDrawCommand> cmds;
	std::vector<ui::UiMaterialDraw> materials;
	ui::BuildDrawCommands(w, cmds, materials, &fonts, nullptr);

	CHECK(cmds.size() == 3); // background + two glyphs: no selection rect, no caret

	box.editing = true;
	std::vector<ui::UiDrawCommand> editing;
	ui::BuildDrawCommands(w, editing, materials, &fonts, nullptr);
	CHECK(editing.size() > cmds.size()); // ...but editing still highlights
}

TEST_CASE("Text box does not chop a font taller than its padded height")
{
	World w;
	ui::FontRegistry fonts;
	fonts.InjectForTest("Roboto", MakeMonoFont());

	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	Entity field = w.Create();
	auto& fr = w.Emplace<ui::UIRect>(field);
	fr.resolvedRect = {100, 100, 200, 28}; // the default widget height
	auto& box = w.Emplace<ui::UITextBox>(field);
	box.text = "AB";
	box.pixelSize = 28.f; // taller than 28 - 2 * 8 padding, the case that used to clip
	box.padding = 8.f;
	w.Emplace<HierarchyComponent>(field);
	ecs::SetParent(w, field, canvas);

	std::vector<ui::UiDrawCommand> cmds;
	std::vector<ui::UiMaterialDraw> materials;
	ui::BuildDrawCommands(w, cmds, materials, &fonts, nullptr);

	REQUIRE(cmds.size() == 3);
	for (std::size_t i = 1; i < cmds.size(); ++i)
	{
		// The glyph band must fit inside the clip, not overflow it top or bottom.
		CHECK(cmds[i].clipRect.y <= cmds[i].data0.y + 0.001f);
		CHECK(cmds[i].clipRect.y + cmds[i].clipRect.w >= cmds[i].data0.y + cmds[i].data0.w - 0.001f);
	}
}

TEST_CASE("Text box emits a caret only while editing")
{
	World w;
	ui::FontRegistry fonts;
	fonts.InjectForTest("Roboto", MakeMonoFont());

	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	Entity field = w.Create();
	auto& fr = w.Emplace<ui::UIRect>(field);
	fr.resolvedRect = {100, 100, 200, 40};
	auto& box = w.Emplace<ui::UITextBox>(field);
	box.text = "AB";
	box.pixelSize = 48.f;
	box.caret = 2;
	box.selectionAnchor = 2; // no selection either way, so the delta below is the caret alone
	w.Emplace<HierarchyComponent>(field);
	ecs::SetParent(w, field, canvas);

	std::vector<ui::UiDrawCommand> notEditing;
	std::vector<ui::UiMaterialDraw> materials;
	ui::BuildDrawCommands(w, notEditing, materials, &fonts, nullptr);
	const std::size_t idleCount = notEditing.size();

	box.editing = true;
	box.caretTimer = 0.f; // blink's visible half
	std::vector<ui::UiDrawCommand> editing;
	ui::BuildDrawCommands(w, editing, materials, &fonts, nullptr);

	CHECK(editing.size() == idleCount + 1);
	CHECK(editing.back().type == ui::kShapeRect);
	CHECK(editing.back().data0.x == doctest::Approx(156)); // 108 inner + 2 glyphs * 24 px
}

TEST_CASE("Text box shows the placeholder when empty")
{
	World w;
	ui::FontRegistry fonts;
	fonts.InjectForTest("Roboto", MakeMonoFont());

	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	auto& cr = w.Emplace<ui::UIRect>(canvas);
	cr.resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);

	Entity field = w.Create();
	auto& fr = w.Emplace<ui::UIRect>(field);
	fr.resolvedRect = {100, 100, 200, 40};
	auto& box = w.Emplace<ui::UITextBox>(field);
	box.text = "";
	box.placeholder = "AB";
	box.pixelSize = 48.f;
	box.placeholderColor = {0.5f, 0.5f, 0.5f, 1.f};
	// Stale state a script can leave behind by clearing text outside the editing update:
	// neither should reach the placeholder.
	box.scrollX = 90.f;
	box.selectionAnchor = 0;
	box.caret = 2;
	w.Emplace<HierarchyComponent>(field);
	ecs::SetParent(w, field, canvas);

	std::vector<ui::UiDrawCommand> cmds;
	std::vector<ui::UiMaterialDraw> materials;
	ui::BuildDrawCommands(w, cmds, materials, &fonts, nullptr);

	REQUIRE(cmds.size() == 3); // background + two glyphs: no selection rect for a placeholder
	CHECK(cmds[1].color.r == doctest::Approx(0.5f)); // drawn in the placeholder colour
	CHECK(cmds[1].data0.x == doctest::Approx(108));  // at the left edge, not shifted by scrollX
}

// --- ShapeSdf and the 112-byte command ------------------------------------------------------

TEST_CASE("Draw command layout matches DrawCommandData in UIStructs.slangh")
{
	CHECK(sizeof(ui::UiDrawCommand) == 112);
	CHECK(offsetof(ui::UiDrawCommand, data0) == 0);
	CHECK(offsetof(ui::UiDrawCommand, data1) == 16);
	CHECK(offsetof(ui::UiDrawCommand, color) == 32);
	CHECK(offsetof(ui::UiDrawCommand, clipRect) == 48);
	CHECK(offsetof(ui::UiDrawCommand, type) == 64);
	CHECK(offsetof(ui::UiDrawCommand, layer) == 68);
	CHECK(offsetof(ui::UiDrawCommand, textureSlot) == 72);
	CHECK(offsetof(ui::UiDrawCommand, flags) == 76);
	CHECK(offsetof(ui::UiDrawCommand, data2) == 80);
	CHECK(offsetof(ui::UiDrawCommand, data3) == 96);
	// ShapeSdf flag bits stay clear of pixel-art/no-material/clip (0..2) and the shaderId (8..15).
	CHECK((ui::kSdfFlagShadow & (ui::kShaderIdMask << ui::kShaderIdShift)) == 0u);
	CHECK(((7u << ui::kSdfShapeShift) & (ui::kShaderIdMask << ui::kShaderIdShift)) == 0u);
}

TEST_CASE("Existing shapes leave the new command words zero; textured images carry their radius")
{
	World w;
	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	w.Emplace<ui::UIRect>(canvas).resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);
	const auto image = [&](float radius, bool textured)
	{
		Entity e = w.Create();
		auto& r = w.Emplace<ui::UIRect>(e);
		r.resolvedRect = {10, 10, 100, 50};
		r.resolvedScale = 2.f;
		auto& img = w.Emplace<ui::UIImage>(e);
		img.cornerRadius = radius;
		if (textured)
		{
			img.texture = TextureHandle{.index = 3u, .generation = 1u};
		}
		w.Emplace<HierarchyComponent>(e);
		REQUIRE(ecs::SetParent(w, e, canvas));
	};
	image(6.f, false);
	image(6.f, true);
	image(0.f, true);

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(w, cmds);
	REQUIRE(cmds.size() == 3);
	CHECK(cmds[0].type == ui::kShapeRect);
	CHECK(cmds[0].data1.x == doctest::Approx(12.f));
	CHECK(cmds[0].data2 == glm::uvec4(0u));
	CHECK(cmds[0].data3 == glm::uvec4(0u));
	CHECK(cmds[1].type == ui::kShapeTexturedRect);
	CHECK(std::bit_cast<float>(cmds[1].data2.x) == doctest::Approx(12.f)); // scaled like the rect radius
	CHECK(cmds[1].data3 == glm::uvec4(0u));
	CHECK((cmds[1].flags & ui::kFlagTonemap) == 0u); // An ordinary texture is already display-referred.
	CHECK(cmds[2].data2 == glm::uvec4(0u)); // radius 0: the same command bytes as before
}

static glm::vec2 Half2(std::uint32_t v)
{
	return glm::unpackHalf2x16(v);
}

static std::uint32_t ShapeOf(const ui::UiDrawCommand& c)
{
	return (c.flags >> ui::kSdfShapeShift) & 7u;
}

static std::uint32_t FillOf(const ui::UiDrawCommand& c)
{
	return (c.flags >> ui::kSdfFillShift) & 3u;
}

TEST_CASE("ShapeSdf encodes each shape kind")
{
	std::vector<ui::UiDrawCommand> out;
	int layer = 0;

	ui::UiSdfShape rect;
	rect.rect = {10, 20, 200, 80};
	rect.cornerRadii = {1, 2, 3, 4};
	ui::EmitShapeSdf(rect, layer, out);

	ui::UiSdfShape circle;
	circle.rect = {0, 0, 32, 32};
	circle.shape = ui::UiSdfShapeKind::Circle;
	ui::EmitShapeSdf(circle, layer, out);

	ui::UiSdfShape octagon;
	octagon.rect = {0, 0, 64, 64};
	octagon.shape = ui::UiSdfShapeKind::Polygon;
	octagon.sides = 8.f;
	octagon.rotation = 0.25f;
	ui::EmitShapeSdf(octagon, layer, out);

	ui::UiSdfShape arc;
	arc.rect = {0, 0, 64, 64};
	arc.shape = ui::UiSdfShapeKind::Ring;
	arc.thickness = 6.f;
	arc.startAngle = -1.5f;
	arc.sweepAngle = 2.f;
	ui::EmitShapeSdf(arc, layer, out);

	REQUIRE(out.size() == 4); // no shadow requested: one fill pass each
	for (int i = 0; i < 4; ++i)
	{
		CHECK(out[i].type == ui::kShapeSdf);
		CHECK(out[i].layer == i);
		CHECK((out[i].flags & (ui::kSdfFlagShadow | ui::kFlagClip | ui::kFlagPixelArt)) == 0u);
		CHECK(FillOf(out[i]) == 0u);
	}
	CHECK(out[0].data0 == glm::vec4(10, 20, 200, 80));
	CHECK(ShapeOf(out[0]) == static_cast<std::uint32_t>(ui::UiSdfShapeKind::RoundedRect));
	CHECK(out[0].data1 == glm::vec4(1, 2, 3, 4));
	CHECK(ShapeOf(out[1]) == static_cast<std::uint32_t>(ui::UiSdfShapeKind::Circle));
	CHECK(ShapeOf(out[2]) == static_cast<std::uint32_t>(ui::UiSdfShapeKind::Polygon));
	CHECK(out[2].data1 == glm::vec4(8.f, 0.25f, 0.f, 0.f));
	CHECK(ShapeOf(out[3]) == static_cast<std::uint32_t>(ui::UiSdfShapeKind::Ring));
	CHECK(out[3].data1 == glm::vec4(6.f, -1.5f, 2.f, 0.f));
}

TEST_CASE("ShapeSdf encodes solid, linear and radial fills")
{
	std::vector<ui::UiDrawCommand> out;
	int layer = 0;

	ui::UiSdfShape solid;
	solid.stops[0] = {0.25f, 0.5f, 0.75f, 1.f};
	ui::EmitShapeSdf(solid, layer, out);

	ui::UiSdfShape linear;
	linear.fill = ui::UiSdfFillKind::Linear;
	linear.stops[0] = {1, 0, 0, 1};
	linear.stops[1] = {0, 0, 1, 0.5f};
	linear.gradientAngle = 1.5f;
	ui::EmitShapeSdf(linear, layer, out);

	ui::UiSdfShape radial;
	radial.fill = ui::UiSdfFillKind::Radial;
	radial.stopCount = 3;
	radial.stops[1] = {0, 1, 0, 1};
	radial.stops[2] = {0, 0, 0, 0};
	radial.middleStop = 0.25f;
	ui::EmitShapeSdf(radial, layer, out);

	REQUIRE(out.size() == 3);
	CHECK(FillOf(out[0]) == 0u);
	CHECK(out[0].color == glm::vec4(0.25f, 0.5f, 0.75f, 1.f)); // stop 0 keeps full float precision

	CHECK(FillOf(out[1]) == static_cast<std::uint32_t>(ui::UiSdfFillKind::Linear));
	CHECK((out[1].flags & ui::kSdfFlagThreeStops) == 0u);
	CHECK(out[1].color == glm::vec4(1, 0, 0, 1));
	CHECK(out[1].data2.x == 0x80FF0000u); // RGBA8, red in the low byte
	CHECK(Half2(out[1].data3.x).x == doctest::Approx(1.5f).epsilon(0.001));

	CHECK(FillOf(out[2]) == static_cast<std::uint32_t>(ui::UiSdfFillKind::Radial));
	CHECK((out[2].flags & ui::kSdfFlagThreeStops) != 0u);
	CHECK(out[2].data2.x == 0xFF00FF00u);
	CHECK(out[2].data2.y == 0u);
	CHECK(Half2(out[2].data3.x).y == doctest::Approx(0.25f));
}

TEST_CASE("ShapeSdf encodes stroke and inner shadow on the fill pass")
{
	ui::UiSdfShape s;
	s.rect = {0, 0, 100, 40};
	s.strokeWidth = 2.5f;
	s.strokeColor = {1, 1, 1, 1};
	s.innerShadowColor = {0, 0, 0, 0.5f};
	s.innerShadowOffset = {0.f, 3.f};
	s.innerShadowBlur = 4.f;

	std::vector<ui::UiDrawCommand> out;
	int layer = 7;
	ui::EmitShapeSdf(s, layer, out);

	REQUIRE(out.size() == 1);
	CHECK(layer == 8);
	CHECK(out[0].data2.z == 0xFFFFFFFFu);
	CHECK(out[0].data2.w == 0x80000000u);
	CHECK(Half2(out[0].data3.y) == glm::vec2(2.5f, 4.f));
	CHECK(Half2(out[0].data3.z) == glm::vec2(0.f, 3.f));
	CHECK(ui::ShapeSdfDrawQuad(out[0]) == s.rect); // inside stroke and inner shadow never grow the quad
}

TEST_CASE("ShapeSdf outer shadow is its own pass whose quad alone inflates")
{
	ui::UiSdfShape s;
	s.rect = {100, 50, 80, 40};
	s.cornerRadii = glm::vec4(8.f);
	s.stops[0] = {0.2f, 0.2f, 0.2f, 1.f};
	s.shadowColor = {1.f, 0.5f, 0.f, 0.75f};
	s.shadowOffset = {4.f, -2.f};
	s.shadowBlur = 10.f;
	s.shadowSpread = 3.f;

	std::vector<ui::UiDrawCommand> out;
	int layer = 0;
	ui::EmitShapeSdf(s, layer, out);

	REQUIRE(out.size() == 2);
	const ui::UiDrawCommand& shadow = out[0];
	const ui::UiDrawCommand& fill = out[1];
	CHECK(shadow.layer == 0); // painted under the fill
	CHECK(fill.layer == 1);
	CHECK((shadow.flags & ui::kSdfFlagShadow) != 0u);
	CHECK((fill.flags & ui::kSdfFlagShadow) == 0u);
	CHECK(ShapeOf(shadow) == ShapeOf(fill));
	CHECK(shadow.data1 == fill.data1); // the same shape, so the shadow follows its corners
	CHECK(shadow.color == s.shadowColor);
	CHECK(Half2(shadow.data3.x) == glm::vec2(4.f, -2.f));
	CHECK(Half2(shadow.data3.y) == glm::vec2(10.f, 3.f));

	// The hit/layout rect (data0) and the clip are untouched on both passes...
	CHECK(shadow.data0 == s.rect);
	CHECK(fill.data0 == s.rect);
	CHECK(shadow.clipRect == glm::vec4(0.f));
	CHECK((shadow.flags & ui::kFlagClip) == 0u);

	// ...while the shadow's drawn quad grows by blur + spread + 1 px and follows the offset.
	const float grow = 10.f + 3.f + 1.f;
	CHECK(ui::ShapeSdfDrawQuad(shadow) == glm::vec4(100 + 4 - grow, 50 - 2 - grow, 80 + 2 * grow, 40 + 2 * grow));
	CHECK(ui::ShapeSdfDrawQuad(fill) == s.rect);
	CHECK(ui::UiFlagsShaderId(shadow.flags) == 0u); // SDF bits never read as a material id
}

// --- Rotation, rounded clips, text effects, image styles ------------------------------------

namespace
{
	// A ConstantPixel canvas over an 800x600 output, with helpers placing children by pixel rect.
	struct UiScene
	{
		World world;
		Entity canvas;

		UiScene()
		{
			canvas = world.Create();
			world.Emplace<ui::UICanvas>(canvas);
			world.Emplace<ui::UIRect>(canvas);
			world.Emplace<HierarchyComponent>(canvas);
		}

		Entity Child(Entity parent, glm::vec4 bounds)
		{
			const Entity e = world.Create();
			auto& rect = world.Emplace<ui::UIRect>(e);
			rect.anchorMin = rect.anchorMax = {0.f, 0.f};
			rect.offsetMin = {bounds.x, bounds.y};
			rect.offsetMax = rect.offsetMin + glm::vec2(bounds.z, bounds.w);
			world.Emplace<HierarchyComponent>(e);
			REQUIRE(ecs::SetParent(world, e, parent));
			return e;
		}

		void Layout()
		{
			ui::ResolveCanvases(world, {800.f, 600.f});
		}
	};

	float RotationOf(const ui::UiDrawCommand& c)
	{
		return glm::unpackHalf2x16(c.data3.w).x;
	}

	float ClipRadiusOf(const ui::UiDrawCommand& c)
	{
		return glm::unpackHalf2x16(c.data3.w).y;
	}

	bool NearRect(const glm::vec4& a, const glm::vec4& b)
	{
		return glm::all(glm::lessThan(glm::abs(a - b), glm::vec4(1e-3f)));
	}
} // namespace

TEST_CASE("Rotation turns an element about its pivot, children inherit it, and hits follow the turn")
{
	UiScene s;
	// Parents lay out relative to their parent's rect, so the child's bounds are local to `panel`.
	const Entity panel = s.Child(s.canvas, {100, 100, 200, 100});
	const Entity child = s.Child(panel, {0, 0, 20, 20});
	s.world.Emplace<ui::UIImage>(panel);
	s.world.Emplace<ui::UIImage>(child);
	s.world.Get<ui::UIRect>(panel).rotation = 90.f;
	s.Layout();

	const auto& panelRect = s.world.Get<ui::UIRect>(panel);
	const auto& childRect = s.world.Get<ui::UIRect>(child);
	CHECK(NearRect(panelRect.resolvedRect, {100, 100, 200, 100})); // turned about its own centre
	CHECK(panelRect.resolvedRotation == doctest::Approx(1.5707963f));
	// The child's centre (110,110) turns 90 degrees clockwise about the panel centre (200,150).
	CHECK(childRect.resolvedRect.x == doctest::Approx(230.f));
	CHECK(childRect.resolvedRect.y == doctest::Approx(50.f));
	CHECK(childRect.resolvedRotation == doctest::Approx(1.5707963f));

	CHECK(ui::UiHitTest(childRect, {240.f, 60.f}));
	CHECK_FALSE(ui::UiHitTest(childRect, {110.f, 110.f})); // where it would be unturned
	CHECK(ui::UiHitTest(panelRect, {200.f, 60.f}));          // inside the turned panel only
	CHECK_FALSE(ui::UiHitTest(panelRect, {110.f, 150.f}));   // inside the unturned panel only

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(s.world, cmds);
	REQUIRE(cmds.size() == 2);
	CHECK(NearRect(cmds[0].data0, {100, 100, 200, 100}));
	CHECK(RotationOf(cmds[0]) == doctest::Approx(1.5707963f).epsilon(0.001));
	CHECK(cmds[1].data0.x == doctest::Approx(230.f));
	CHECK(RotationOf(cmds[1]) == doctest::Approx(1.5707963f).epsilon(0.001));
}

TEST_CASE("Unrotated layout and commands are untouched by the rotation path")
{
	UiScene s;
	const Entity panel = s.Child(s.canvas, {10.5f, 20.25f, 33.3f, 44.4f});
	s.world.Emplace<ui::UIImage>(panel);
	s.Layout();
	const auto& rect = s.world.Get<ui::UIRect>(panel);
	CHECK(rect.resolvedRect == ui::ResolveRect({0.f, 0.f, 800.f, 600.f}, rect)); // bit-identical to plain layout
	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(s.world, cmds);
	REQUIRE(cmds.size() == 1);
	CHECK(cmds[0].data3 == glm::uvec4(0u));
}

TEST_CASE("ShapeSdfDrawQuad bounds a rotated quad")
{
	ui::UiSdfShape shape;
	shape.rect = {0, 0, 100, 20};
	std::vector<ui::UiDrawCommand> out;
	int layer = 0;
	ui::EmitShapeSdf(shape, layer, out);
	REQUIRE(out.size() == 1);
	out[0].data3.w = glm::packHalf2x16({1.5707963f, 0.f});
	const glm::vec4 quad = ui::ShapeSdfDrawQuad(out[0]);
	CHECK(quad.x == doctest::Approx(40.f).epsilon(0.01));
	CHECK(quad.y == doctest::Approx(-40.f).epsilon(0.01));
	CHECK(quad.z == doctest::Approx(20.f).epsilon(0.01));
	CHECK(quad.w == doctest::Approx(100.f).epsilon(0.01));
}

TEST_CASE("A round mask clips draws and pointer hits to its circle; the innermost mask decides the radius")
{
	UiScene s;
	const Entity disc = s.Child(s.canvas, {300, 300, 100, 100});
	s.world.Emplace<ui::UIMask>(disc).cornerRadius = 1000.f; // clamped to a circle
	const Entity marker = s.Child(disc, {0, 0, 100, 100});
	s.world.Emplace<ui::UIImage>(marker);
	const Entity inner = s.Child(disc, {40, 40, 80, 80}); // a square mask, partly outside the disc rect
	s.world.Emplace<ui::UIMask>(inner);
	const Entity innerChild = s.Child(inner, {0, 0, 10, 10});
	s.world.Emplace<ui::UIImage>(innerChild);
	s.Layout();

	const auto& markerRect = s.world.Get<ui::UIRect>(marker);
	CHECK(markerRect.resolvedClipped);
	CHECK(ui::UiHitTest(markerRect, {350.f, 350.f}));
	CHECK_FALSE(ui::UiHitTest(markerRect, {305.f, 305.f})); // in the rect, outside the circle
	CHECK(ui::UiClipDistance({0, 0, 100, 100}, 50.f, {50.f, 0.f}) == doctest::Approx(0.f));

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(s.world, cmds);
	REQUIRE(cmds.size() == 2);
	CHECK((cmds[0].flags & ui::kFlagClip) != 0u);
	CHECK(cmds[0].clipRect == glm::vec4(300, 300, 100, 100));
	CHECK(ClipRadiusOf(cmds[0]) > 50.f); // the shader clamps it to half the size
	// The inner square mask wins: its rect intersected with the disc's, and no rounding.
	CHECK(cmds[1].clipRect == glm::vec4(340, 340, 60, 60));
	CHECK(ClipRadiusOf(cmds[1]) == 0.f);
	CHECK(s.world.Get<ui::UIRect>(innerChild).resolvedClip == glm::vec4(340, 340, 60, 60));
}

TEST_CASE("Text shadow duplicates the run first; outline and run colours mark the main glyphs")
{
	World w;
	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	w.Emplace<ui::UIRect>(canvas).resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);
	Entity label = w.Create();
	auto& lr = w.Emplace<ui::UIRect>(label);
	lr.resolvedRect = {0, 0, 500, 100};
	lr.resolvedScale = 2.f;
	auto& text = w.Emplace<ui::UIText>(label);
	text.text = "AB";
	text.fontName = "mono";
	text.pixelSize = 24.f;
	text.color = {1, 1, 1, 1};
	text.shadowColor = {0, 0, 0, 0.5f};
	text.shadowOffset = {1.f, 2.f};
	text.outlineWidth = 1.f;
	text.outlineColor = {0, 0, 1, 1};
	text.runColors = {{1, 2, {1, 0, 0, 1}}}; // byte 1 is 'B'
	w.Emplace<HierarchyComponent>(label);
	ecs::SetParent(w, label, canvas);
	ui::FontRegistry fonts;
	fonts.InjectForTest("mono", MakeMonoFont());

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(w, cmds, &fonts);
	REQUIRE(cmds.size() == 4);
	// Shadow pass: same glyphs, offset by 2x the authored offset (scale 2), no outline.
	CHECK(cmds[0].data0.x == doctest::Approx(cmds[2].data0.x + 2.f));
	CHECK(cmds[0].data0.y == doctest::Approx(cmds[2].data0.y + 4.f));
	CHECK(cmds[0].color == glm::vec4(0, 0, 0, 0.5f));
	CHECK((cmds[0].flags & ui::kGlyphFlagOutline) == 0u);
	CHECK(cmds[0].layer < cmds[2].layer);
	// Main pass: outline flagged with its colour and scaled width; 'B' takes the run colour.
	CHECK((cmds[2].flags & ui::kGlyphFlagOutline) != 0u);
	CHECK(cmds[2].data2.x == 0xFFFF0000u);
	CHECK(glm::unpackHalf2x16(cmds[2].data2.y).x == doctest::Approx(2.f));
	CHECK(cmds[2].color == glm::vec4(1, 1, 1, 1));
	CHECK(cmds[3].color == glm::vec4(1, 0, 0, 1));
}

TEST_CASE("Font runs draw their glyphs from the run's font and letter spacing scales with the canvas")
{
	World w;
	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	w.Emplace<ui::UIRect>(canvas).resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);
	Entity label = w.Create();
	auto& lr = w.Emplace<ui::UIRect>(label);
	lr.resolvedRect = {0, 0, 500, 100};
	lr.resolvedScale = 2.f;
	auto& text = w.Emplace<ui::UIText>(label);
	text.text = "AB";
	text.fontName = "mono";
	text.pixelSize = 24.f;
	text.letterSpacing = 3.f;
	text.runFonts = {{1, 2, "bold"}, {0, 1, "missing"}}; // 'B' bold; an unloaded run falls back
	w.Emplace<HierarchyComponent>(label);
	ecs::SetParent(w, label, canvas);
	ui::FontRegistry fonts;
	fonts.InjectForTest("mono", MakeMonoFont());
	ui::FontAsset bold = MakeMonoFont();
	bold.curveBindlessSlot = 77;
	bold.glyphs['B'] = MonoGlyph('B', 19u);
	bold.glyphs['B'].advance *= 2.f;
	fonts.InjectForTest("bold", bold);

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(w, cmds, &fonts);
	REQUIRE(cmds.size() == 2);
	CHECK(cmds[0].textureSlot == 42u);
	CHECK(cmds[1].textureSlot == 77u);
	CHECK(cmds[1].data1.x == doctest::Approx(19.f));
	// 'A' advances by its own width at 48px plus 3 units of tracking at scale 2.
	CHECK(cmds[1].data0.x - cmds[0].data0.x == doctest::Approx(MakeMonoFont().glyphs.at('A').advance * 48.f + 6.f));
}

TEST_CASE("Inline text images draw in place without the shadow pass, hit-test and release their textures")
{
	World w;
	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	w.Emplace<ui::UIRect>(canvas).resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);
	Entity label = w.Create();
	auto& lr = w.Emplace<ui::UIRect>(label);
	lr.resolvedRect = {10, 20, 500, 100};
	auto& text = w.Emplace<ui::UIText>(label);
	text.text = "A\xef\x84\x80"
	            "B";
	text.fontName = "mono";
	text.pixelSize = 48.f;
	text.color = {1.f, 0.f, 0.f, 0.5f};
	text.shadowColor = {0.f, 0.f, 0.f, 1.f};
	text.shadowOffset = {2.f, 2.f};
	text.runColors = {{0, 4, {0.f, 1.f, 0.f, 1.f}}}; // colour runs never tint a picture
	// Two codepoints on one path hold one reference between them.
	text.inlineImages = {{0xF100, "icon.png", true}, {0xF101, "icon.png", false}};
	text.inlineImagesDirty = true;
	w.Emplace<HierarchyComponent>(label);
	ecs::SetParent(w, label, canvas);
	ui::FontRegistry fonts;
	fonts.InjectForTest("mono", MakeMonoFont());
	FakeTextureSink sink;
	TextureRegistry textures(sink);
	UiImageSystem::ConnectLifecycle(w, textures);

	std::vector<ui::UiDrawCommand> cmds;
	ui::BuildDrawCommands(w, cmds, &fonts, &textures);
	// Shadows of A and B, then A, the image and B in text order.
	REQUIRE(cmds.size() == 5);
	CHECK(cmds[0].type == ui::kShapeGlyph);
	CHECK(cmds[1].type == ui::kShapeGlyph);
	CHECK(cmds[1].data0.x == doctest::Approx(86.f));
	CHECK(cmds[3].type == ui::kShapeTexturedRect);
	CHECK(cmds[3].data0.x == doctest::Approx(34.f));
	CHECK(cmds[3].data0.y == doctest::Approx(20.f));
	CHECK(cmds[3].data0.z == doctest::Approx(50.f));
	CHECK(cmds[3].data0.w == doctest::Approx(50.f));
	CHECK(cmds[3].color == glm::vec4(1.f, 1.f, 1.f, 0.5f)); // fades with the text, keeps its colours
	CHECK(cmds[3].flags == 1u);                             // pixel-art sampling
	REQUIRE(text.inlineTextures.size() == 1);
	CHECK(cmds[3].textureSlot == textures.ResolveSlot(text.inlineTextures[0].second));
	CHECK(sink.loadCount == 1);
	CHECK(cmds[4].data0.x == doctest::Approx(84.f));

	CHECK(ui::TextInlineImageAt(lr, text, fonts, {40.f, 40.f}) == 0xF100u);
	CHECK(ui::TextInlineImageAt(lr, text, fonts, {15.f, 40.f}) == 0u); // over the A
	CHECK(ui::TextInlineImageAt(lr, text, fonts, {40.f, 90.f}) == 0u); // under the line

	// A new table releases the path it no longer names; destroying the label releases the rest.
	const TextureHandle first = text.inlineTextures[0].second;
	text.inlineImages = {{0xF100, "other.png", false}};
	text.inlineImagesDirty = true;
	ui::BuildDrawCommands(w, cmds, &fonts, &textures);
	std::string path;
	CHECK_FALSE(textures.TryGetPath(first, path));
	REQUIRE(text.inlineTextures.size() == 1);
	const TextureHandle second = text.inlineTextures[0].second;
	CHECK(textures.TryGetPath(second, path));
	w.Destroy(label);
	CHECK_FALSE(textures.TryGetPath(second, path));
	UiImageSystem::DisconnectLifecycle(w);
}

TEST_CASE("Image styles draw through ShapeSdf; a default style draws exactly as before")
{
	World w;
	Entity canvas = w.Create();
	w.Emplace<ui::UICanvas>(canvas);
	w.Emplace<ui::UIRect>(canvas).resolvedRect = {0, 0, 1000, 800};
	w.Emplace<HierarchyComponent>(canvas);
	const auto image = [&](bool textured) -> std::pair<Entity, ui::UIImageStyle*>
	{
		Entity e = w.Create();
		w.Emplace<ui::UIRect>(e).resolvedRect = {10, 10, 100, 50};
		auto& img = w.Emplace<ui::UIImage>(e);
		img.color = {1, 1, 1, 0.5f};
		img.cornerRadius = 4.f;
		if (textured)
		{
			img.texture = TextureHandle{.index = 3u, .generation = 1u};
		}
		auto* style = &w.Emplace<ui::UIImageStyle>(e);
		w.Emplace<HierarchyComponent>(e);
		REQUIRE(ecs::SetParent(w, e, canvas));
		return {e, style};
	};
	image(false); // default style: the old rounded rect command
	auto [gradientEntity, gradient] = image(false);
	gradient->fill = ui::UIImageStyle::Fill::Linear;
	gradient->gradientStart = {1, 0, 0, 1};
	gradient->gradientEnd = {0, 0, 1, 1};
	auto [texturedEntity, textured] = image(true);
	textured->shadowColor = {0, 0, 0, 1};
	textured->shadowBlur = 6.f;
	textured->strokeWidth = 2.f;
	textured->strokeColor = {1, 1, 1, 1};
	w.Emplace<ui::UIMaterial>(texturedEntity).shader = "ink";

	std::vector<ui::UiDrawCommand> cmds;
	std::vector<ui::UiMaterialDraw> materials;
	ui::BuildDrawCommands(w, cmds, materials);
	REQUIRE(cmds.size() == 5);
	CHECK(cmds[0].type == ui::kShapeRect);
	CHECK(cmds[0].data1.x == doctest::Approx(4.f));

	CHECK(cmds[1].type == ui::kShapeSdf);
	CHECK(cmds[1].data1 == glm::vec4(4.f)); // negative style radii fall back to the image radius
	CHECK(cmds[1].color == glm::vec4(1, 0, 0, 0.5f)); // stops tinted by the image colour
	CHECK(cmds[1].data2.x == glm::packUnorm4x8(glm::vec4(0, 0, 1, 0.5f)));

	// Textured: shadow pass under the texture, stroke overlay over it; the shadow skips the material.
	CHECK(cmds[2].type == ui::kShapeSdf);
	CHECK((cmds[2].flags & ui::kSdfFlagShadow) != 0u);
	CHECK(ui::UiFlagsShaderId(cmds[2].flags) == 0u);
	CHECK(cmds[3].type == ui::kShapeTexturedRect);
	CHECK(ui::UiFlagsShaderId(cmds[3].flags) != 0u);
	CHECK(cmds[4].type == ui::kShapeSdf);
	CHECK(cmds[4].color.a == 0.f); // transparent fill: only the stroke shows
	CHECK(glm::unpackHalf2x16(cmds[4].data3.y).x == doctest::Approx(2.f));
}
