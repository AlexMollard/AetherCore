#include <doctest/doctest.h>

#include <array>

#include <glm/glm.hpp>

#include "camera/Camera.hpp"
#include "debug/ViewportLayout.hpp"

using namespace aether;
using namespace aether::editor;

TEST_CASE("Viewport panes cover the area without overlapping")
{
	const ViewRect area{{100.0f, 50.0f}, {1003.0f, 603.0f}};
	constexpr float kGap = 3.0f;
	for (const ViewportLayout layout: {ViewportLayout::One, ViewportLayout::SideBySide, ViewportLayout::Stacked, ViewportLayout::Three, ViewportLayout::Four})
	{
		const auto panes = LayoutPanes(layout, area, {0.6f, 0.4f}, kGap);
		const std::size_t count = PaneCount(layout);
		CAPTURE(static_cast<int>(layout));
		for (std::size_t i = 0; i < count; ++i)
		{
			CHECK(panes[i].min.x >= area.min.x);
			CHECK(panes[i].min.y >= area.min.y);
			CHECK(panes[i].Max().x <= area.Max().x);
			CHECK(panes[i].Max().y <= area.Max().y);
			for (std::size_t j = i + 1; j < count; ++j)
			{
				const glm::vec2 overlap = glm::min(panes[i].Max(), panes[j].Max()) - glm::max(panes[i].min, panes[j].min);
				CHECK((overlap.x <= 0.0f || overlap.y <= 0.0f));
			}
		}
		CHECK(panes[count - 1].Max() == area.Max());
	}
}

TEST_CASE("A divider cannot squeeze a pane away")
{
	const auto panes = LayoutPanes(ViewportLayout::SideBySide, {{0.0f, 0.0f}, {1000.0f, 500.0f}}, {1.0f, 0.0f}, 0.0f);
	CHECK(panes[1].size.x == doctest::Approx(150.0f));
}

TEST_CASE("The game camera gets the full renderer, and keeps it while playing")
{
	const std::array both{PaneSource{PaneView::Editor}, PaneSource{PaneView::Game}};
	CHECK(MainPane(both, false) == 1);
	CHECK(MainPane(both, true) == 1);

	const std::array editorOnly{PaneSource{PaneView::Top}, PaneSource{PaneView::Editor}};
	CHECK(MainPane(editorOnly, false) == 1);
	CHECK(MainPane(editorOnly, true) == kNoPane);

	// A wireframe or flat view is never the main picture.
	const std::array special{PaneSource{PaneView::Editor, false}, PaneSource{PaneView::Front}};
	CHECK(MainPane(special, false) == kNoPane);
}

TEST_CASE("The game picture keeps its shape inside the pane")
{
	CHECK(GameTargetSize(GameSize::Fill, {700.0f, 900.0f}, {}) == glm::uvec2{700u, 900u});
	CHECK(GameTargetSize(GameSize::Wide16x9, {1600.0f, 1600.0f}, {}) == glm::uvec2{1600u, 900u});
	CHECK(GameTargetSize(GameSize::Phone9x16, {1600.0f, 1600.0f}, {}) == glm::uvec2{900u, 1600u});
	CHECK(GameTargetSize(GameSize::Custom, {700.0f, 900.0f}, {1u, 99999u}) == glm::uvec2{64u, 8192u});

	const ViewRect fitted = FitPicture({{0.0f, 0.0f}, {1000.0f, 1000.0f}}, {320.0f, 180.0f}, true);
	CHECK(fitted.size == glm::vec2{960.0f, 540.0f});
	// Too big for whole steps: shrink instead of cutting it off.
	CHECK(FitPicture({{0.0f, 0.0f}, {960.0f, 540.0f}}, {1920.0f, 1080.0f}, true).size == glm::vec2{960.0f, 540.0f});
}

TEST_CASE("A camera can look straight down with the scene the right way round")
{
	Camera camera;
	camera.SetMode(CameraMode::Manual);
	camera.SetPosition({0.0f, 100.0f, 0.0f});
	const glm::vec2 look = FlatYawPitch(PaneView::Top);
	camera.SetYawPitch(look.x, look.y);
	const glm::mat4 view = camera.GetViewMatrix();

	const glm::vec3 right = glm::vec3(view * glm::vec4{5.0f, 0.0f, 0.0f, 1.0f});
	CHECK(right.x == doctest::Approx(5.0f));
	CHECK(right.z == doctest::Approx(-100.0f));
	const glm::vec3 away = glm::vec3(view * glm::vec4{0.0f, 0.0f, -5.0f, 1.0f});
	CHECK(away.y == doctest::Approx(5.0f));
}

TEST_CASE("Flying moves along the view and leaves its speed settable")
{
	Camera camera;
	camera.SetMode(CameraMode::Free);
	camera.SetPosition(glm::vec3{0.0f});
	camera.SetYawPitch(90.0f, 0.0f);
	camera.SetMoveSpeed(4.0f);
	camera.FreeLook({.look = true, .move = {0.0f, 0.0f, 1.0f}}, 0.5f);
	CHECK(camera.GetPosition().x == doctest::Approx(-2.0f));
	camera.SetMoveSpeed(1000.0f);
	CHECK(camera.GetMoveSpeed() == Camera::kMaxMoveSpeed);
}
