#pragma once

#include <algorithm>
#include <vector>

namespace aether
{
	// What the window system should treat a point of an application-drawn title bar as.
	enum class TitleBarArea
	{
		None, // ordinary window content
		Drag,
		ResizeTop,
		Minimize,
		Maximize,
		Close,
	};

	// Where things sit in an application-drawn title bar, in pixels from the window's top left.
	struct TitleBarLayout
	{
		struct Rect
		{
			float minX = 0.0f;
			float minY = 0.0f;
			float maxX = 0.0f;
			float maxY = 0.0f;

			[[nodiscard]] bool Contains(const float x, const float y) const
			{
				return x >= minX && x < maxX && y >= minY && y < maxY;
			}
		};

		float height = 0.0f;
		Rect minimize;
		Rect maximize;
		Rect close;
		// Menus, buttons and boxes that take clicks themselves. The rest of the bar drags the window.
		std::vector<Rect> controls;
	};

	// `resizeEdge` is how much of the top takes hold of the window's edge; zero while maximised.
	[[nodiscard]] inline TitleBarArea HitTitleBar(const TitleBarLayout& layout, const float x, const float y, const float resizeEdge)
	{
		// Before the edge, so a pointer pushed into the corner always finds Close.
		if (layout.close.Contains(x, y))
		{
			return TitleBarArea::Close;
		}
		if (layout.maximize.Contains(x, y))
		{
			return TitleBarArea::Maximize;
		}
		if (layout.minimize.Contains(x, y))
		{
			return TitleBarArea::Minimize;
		}
		if (y < resizeEdge)
		{
			return TitleBarArea::ResizeTop;
		}
		if (y >= layout.height || std::ranges::any_of(layout.controls, [&](const TitleBarLayout::Rect& rect) { return rect.Contains(x, y); }))
		{
			return TitleBarArea::None;
		}
		return TitleBarArea::Drag;
	}
} // namespace aether
