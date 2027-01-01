#include <doctest/doctest.h>

#include <glm/glm.hpp>
#include <limits>

#include "scene/Components.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/World.hpp"
#include "ui/UiComponents.hpp"
#include "ui/UiLayoutSystem.hpp"

using namespace aether::ui;

TEST_CASE("Reference canvas scales offsets once while keeping physical output rectangles")
{

	using namespace aether;
	World world;
	const Entity canvas = world.Create();
	auto& settings = world.Emplace<UICanvas>(canvas);
	settings.scaleMode = UICanvas::ScaleMode::ScaleWithReference;
	settings.referenceResolution = {1280, 720};
	world.Emplace<UIRect>(canvas);
	world.Emplace<HierarchyComponent>(canvas);
	const Entity panel = world.Create();
	auto& panelRect = world.Emplace<UIRect>(panel);
	panelRect.anchorMin = panelRect.anchorMax = {0, 0};
	panelRect.offsetMin = {10, 20}; panelRect.offsetMax = {110, 70};
	world.Emplace<HierarchyComponent>(panel);
	REQUIRE(ecs::SetParent(world, panel, canvas));
	const Entity child = world.Create();
	auto& childRect = world.Emplace<UIRect>(child);
	childRect.anchorMin = {0, 0}; childRect.anchorMax = {1, 1};
	childRect.offsetMin = {2, 3}; childRect.offsetMax = {-2, -3};
	world.Emplace<HierarchyComponent>(child);
	REQUIRE(ecs::SetParent(world, child, panel));

	ui::ResolveCanvases(world, {2560, 1440});
	CHECK(world.Get<UIRect>(canvas).resolvedRect == glm::vec4(0, 0, 2560, 1440));
	CHECK(world.Get<UIRect>(panel).resolvedRect == glm::vec4(20, 40, 200, 100));
	CHECK(world.Get<UIRect>(child).resolvedRect == glm::vec4(24, 46, 192, 88));
	CHECK(world.Get<UIRect>(panel).offsetMin == glm::vec2(10, 20));

	ui::ResolveCanvases(world, {1920, 1080});
	CHECK(world.Get<UIRect>(panel).resolvedRect == glm::vec4(15, 30, 150, 75));
	settings.scaleMode = UICanvas::ScaleMode::ConstantPixel;
	ui::ResolveCanvases(world, {2560, 1440});
	CHECK(world.Get<UIRect>(panel).resolvedRect == glm::vec4(10, 20, 100, 50));

	// A canvas added by hand has no rect, and still lays its children out.
	world.Remove<UIRect>(canvas);
	ui::ResolveCanvases(world, {1280, 720});
	CHECK(world.Get<UIRect>(panel).resolvedRect == glm::vec4(10, 20, 100, 50));
	CHECK(world.Get<UIRect>(child).resolvedRect == glm::vec4(12, 23, 96, 44));
}

TEST_CASE("Reference canvas validates scale and isolates nested full screen canvases")
{
	using namespace aether;
	UICanvas settings;
	settings.scaleMode = UICanvas::ScaleMode::ScaleWithReference;
	settings.referenceResolution = {1280, 720};
	CHECK(ResolveCanvasScale(settings, {3440, 1440}) == 2.f);
	CHECK(ResolveCanvasScale(settings, {640, 360}) == .5f);
	CHECK(ResolveCanvasScale(settings, {0, 0}) == 1.f);
	settings.referenceResolution.x = std::numeric_limits<float>::quiet_NaN();
	CHECK(ResolveCanvasScale(settings, {2560, 1440}) == 1.f);
	settings.referenceResolution = {0, 720};
	CHECK(ResolveCanvasScale(settings, {2560, 1440}) == 1.f);

	World world;
	const auto root = world.Create(), nested = world.Create(), child = world.Create();
	auto& outer = world.Emplace<UICanvas>(root);
	outer.scaleMode = UICanvas::ScaleMode::ScaleWithReference;
	outer.referenceResolution = {1280, 720};
	world.Emplace<UICanvas>(nested);
	for (const auto entity : {root, nested, child})
	{
		world.Emplace<UIRect>(entity);
		world.Emplace<HierarchyComponent>(entity);
	}
	REQUIRE(ecs::SetParent(world, nested, root));
	REQUIRE(ecs::SetParent(world, child, nested));
	ResolveCanvases(world, {2560, 1440});
	CHECK(world.Get<UIRect>(nested).resolvedRect == glm::vec4(0, 0, 2560, 1440));
	CHECK(world.Get<UIRect>(root).resolvedScale == 2.f);
	CHECK(world.Get<UIRect>(child).resolvedScale == 1.f);
	CHECK(FindOwningCanvas(world, child) == nested);
	CHECK_FALSE(FindOwningCanvas(world, {}).IsValid());
	ResolveCanvases(world, {1280, 720});
	CHECK(world.Get<UIRect>(root).resolvedScale == 1.f);
}

TEST_CASE("UI display scale uses effective backing ratios and finite identity fallback")
{
	CHECK(ResolveDisplayScale({1148, 646}, {574, 322.875}) == doctest::Approx(646.0 / 322.875));
	CHECK(ResolveDisplayScale({1280, 720}, {1280, 720}) == 1.f);
	CHECK(ResolveDisplayScale({2560, 1440}, {1280, 720}) == 2.f);
	CHECK(ResolveDisplayScale({4096, 2048}, {3000, 1500}) == doctest::Approx(4096.0 / 3000));
	CHECK(ResolveDisplayScale({2000, 1800}, {1000, 600}) == 3.f);
	CHECK(ResolveDisplayScale({640, 360}, {1280, 720}) == .5f);
	for (const double invalid : {0.0, -1.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()})
	{
		CHECK(ResolveDisplayScale({invalid, 720}, {1280, 720}) == 1.f);
		CHECK(ResolveDisplayScale({1280, 720}, {1280, invalid}) == 1.f);
	}
	CHECK(ResolveDisplayScale({std::numeric_limits<double>::max(), 720}, {1, 720}) == 1.f);
	CHECK(ResolveDisplayScale({1, 1}, {std::numeric_limits<double>::max(), std::numeric_limits<double>::max()}) == 1.f);
}

TEST_CASE("ResolveRect centers a fixed-anchor element")
{
	const glm::vec4 parent{0, 0, 1000, 800};
	UIRect r;
	r.anchorMin = r.anchorMax = {0.5f, 0.5f};
	r.offsetMin = {-50, -25};
	r.offsetMax = {50, 25};
	const glm::vec4 out = ResolveRect(parent, r);
	CHECK(out.z == doctest::Approx(100));
	CHECK(out.w == doctest::Approx(50));
	CHECK(out.x == doctest::Approx(450));
	CHECK(out.y == doctest::Approx(375));
}

TEST_CASE("ResolveRect stretches with split anchors")
{
	const glm::vec4 parent{0, 0, 1000, 800};
	UIRect r;
	r.anchorMin = {0.0f, 0.0f};
	r.anchorMax = {1.0f, 1.0f};
	r.offsetMin = {10, 20};
	r.offsetMax = {-10, -20};
	const glm::vec4 out = ResolveRect(parent, r);
	CHECK(out.x == doctest::Approx(10));
	CHECK(out.y == doctest::Approx(20));
	CHECK(out.z == doctest::Approx(980));
	CHECK(out.w == doctest::Approx(760));
}

TEST_CASE("ResolveRect clamps crossed offsets to non-negative size")
{
	UIRect r;
	r.anchorMin = r.anchorMax = {0.5f, 0.5f};
	r.offsetMin = {50.f, 40.f};
	r.offsetMax = {-50.f, -40.f};

	const glm::vec4 out = ResolveRect({0, 0, 200, 100}, r);
	CHECK(out.x == doctest::Approx(150.f));
	CHECK(out.y == doctest::Approx(90.f));
	CHECK(out.z == doctest::Approx(0.f));
	CHECK(out.w == doctest::Approx(0.f));
}

TEST_CASE("ResolveCanvases propagates resolved rects down a nested hierarchy")
{
	using namespace aether;
	World world;

	Entity canvas = world.Create();
	world.Emplace<ui::UICanvas>(canvas);
	world.Emplace<ui::UIRect>(canvas);
	world.Emplace<HierarchyComponent>(canvas);

	Entity child = world.Create();
	auto& cr = world.Emplace<ui::UIRect>(child);
	cr.anchorMin = cr.anchorMax = {0.5f, 0.5f};
	cr.offsetMin = {-100.f, -100.f};
	cr.offsetMax = {100.f, 100.f};
	world.Emplace<HierarchyComponent>(child);
	REQUIRE(ecs::SetParent(world, child, canvas));

	Entity grandchild = world.Create();
	auto& gr = world.Emplace<ui::UIRect>(grandchild);
	gr.anchorMin = gr.anchorMax = {0.f, 0.f};
	gr.offsetMin = {10.f, 10.f};
	gr.offsetMax = {60.f, 60.f};
	world.Emplace<HierarchyComponent>(grandchild);
	REQUIRE(ecs::SetParent(world, grandchild, child));

	ui::ResolveCanvases(world, {1000.f, 800.f});

	const auto& canvasRect = world.Get<ui::UIRect>(canvas).resolvedRect;
	CHECK(canvasRect.z == doctest::Approx(1000.f));
	CHECK(canvasRect.w == doctest::Approx(800.f));

	const auto& childRect = world.Get<ui::UIRect>(child).resolvedRect;
	CHECK(childRect.x == doctest::Approx(400.f));
	CHECK(childRect.y == doctest::Approx(300.f));
	CHECK(childRect.z == doctest::Approx(200.f));
	CHECK(childRect.w == doctest::Approx(200.f));

	const auto& gcRect = world.Get<ui::UIRect>(grandchild).resolvedRect;
	CHECK(gcRect.x == doctest::Approx(410.f));
	CHECK(gcRect.y == doctest::Approx(310.f));
	CHECK(gcRect.z == doctest::Approx(50.f));
	CHECK(gcRect.w == doctest::Approx(50.f));
}
