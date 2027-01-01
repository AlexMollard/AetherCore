#include <doctest/doctest.h>

#include "platform/TitleBar.hpp"

using aether::HitTitleBar;
using aether::TitleBarArea;
using aether::TitleBarLayout;

namespace
{
	TitleBarLayout Bar()
	{
		return {.height = 34.0f,
		        .minimize = {862.0f, 0.0f, 908.0f, 34.0f},
		        .maximize = {908.0f, 0.0f, 954.0f, 34.0f},
		        .close = {954.0f, 0.0f, 1000.0f, 34.0f},
		        .controls = {{40.0f, 0.0f, 300.0f, 34.0f}, {400.0f, 5.0f, 600.0f, 29.0f}}};
	}
} // namespace

TEST_CASE("Empty parts of the title bar drag the window and its controls do not")
{
	const TitleBarLayout bar = Bar();
	CHECK(HitTitleBar(bar, 350.0f, 17.0f, 4.0f) == TitleBarArea::Drag);
	CHECK(HitTitleBar(bar, 100.0f, 17.0f, 4.0f) == TitleBarArea::None);
	CHECK(HitTitleBar(bar, 500.0f, 17.0f, 4.0f) == TitleBarArea::None);
	// Above a control that does not fill the bar.
	CHECK(HitTitleBar(bar, 500.0f, 31.0f, 4.0f) == TitleBarArea::Drag);
	CHECK(HitTitleBar(bar, 350.0f, 34.0f, 4.0f) == TitleBarArea::None);
}

TEST_CASE("Window buttons reach the corner and the top edge resizes elsewhere")
{
	const TitleBarLayout bar = Bar();
	CHECK(HitTitleBar(bar, 999.0f, 0.0f, 4.0f) == TitleBarArea::Close);
	CHECK(HitTitleBar(bar, 908.0f, 17.0f, 4.0f) == TitleBarArea::Maximize);
	CHECK(HitTitleBar(bar, 907.0f, 17.0f, 4.0f) == TitleBarArea::Minimize);
	CHECK(HitTitleBar(bar, 350.0f, 3.0f, 4.0f) == TitleBarArea::ResizeTop);
	CHECK(HitTitleBar(bar, 100.0f, 3.0f, 4.0f) == TitleBarArea::ResizeTop);
	// Maximised: there is no edge to take hold of.
	CHECK(HitTitleBar(bar, 350.0f, 0.0f, 0.0f) == TitleBarArea::Drag);
}

TEST_CASE("A title bar nobody has laid out yet leaves every click to the window")
{
	CHECK(HitTitleBar({}, 10.0f, 10.0f, 4.0f) == TitleBarArea::None);
}
