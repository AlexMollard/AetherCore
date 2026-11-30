#include <doctest/doctest.h>

#include <glm/glm.hpp>
#include <vector>

#include "scene/Components.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/World.hpp"
#include "ui/FontRegistry.hpp"
#include "ui/UiComponents.hpp"
#include "ui/UiDrawBuilder.hpp"
#include "ui/UiLayoutSystem.hpp"
#include "ui/UiTextBoxSystem.hpp"
#include "platform/Input.hpp"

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
	static_assert(sizeof(ui::UiDrawCommand) == 80, "must match DrawCommandData std430 layout");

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
