#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include <glm/glm.hpp>

namespace aether::editor
{
	// The arithmetic behind the split viewport, kept free of ImGui so it can be tested.

	enum class ViewportLayout : std::uint8_t
	{
		One,
		SideBySide,
		Stacked,
		Three, // one tall view on the left, two on the right
		Four,
		Count,
	};

	inline constexpr std::size_t kMaxViewportPanes = 4;

	struct ViewRect
	{
		glm::vec2 min{0.0f};
		glm::vec2 size{0.0f};

		[[nodiscard]] glm::vec2 Max() const
		{
			return min + size;
		}

		[[nodiscard]] bool Contains(glm::vec2 point) const
		{
			return point.x >= min.x && point.y >= min.y && point.x < min.x + size.x && point.y < min.y + size.y;
		}
	};

	[[nodiscard]] constexpr std::size_t PaneCount(ViewportLayout layout)
	{
		switch (layout)
		{
			case ViewportLayout::SideBySide:
			case ViewportLayout::Stacked:
				return 2;
			case ViewportLayout::Three:
				return 3;
			case ViewportLayout::Four:
				return 4;
			default:
				return 1;
		}
	}

	// Where each pane goes. `split` is where the upright and the level divider sit, 0..1.
	[[nodiscard]] inline std::array<ViewRect, kMaxViewportPanes> LayoutPanes(ViewportLayout layout, const ViewRect& area, glm::vec2 split, float gap)
	{
		const glm::vec2 room = glm::max(area.size - glm::vec2{gap}, glm::vec2{2.0f});
		const glm::vec2 first = glm::floor(room * glm::clamp(split, glm::vec2{0.15f}, glm::vec2{0.85f}));
		const glm::vec2 second = room - first;
		const glm::vec2 next = area.min + first + gap;
		const auto rect = [&](bool right, bool bottom, bool wide, bool tall)
		{
			return ViewRect{{right ? next.x : area.min.x, bottom ? next.y : area.min.y},
			        {wide ? area.size.x : right ? second.x : first.x, tall ? area.size.y : bottom ? second.y : first.y}};
		};
		switch (layout)
		{
			case ViewportLayout::SideBySide:
				return {rect(false, false, false, true), rect(true, false, false, true)};
			case ViewportLayout::Stacked:
				return {rect(false, false, true, false), rect(false, true, true, false)};
			case ViewportLayout::Three:
				return {rect(false, false, false, true), rect(true, false, false, false), rect(true, true, false, false)};
			case ViewportLayout::Four:
				return {rect(false, false, false, false), rect(true, false, false, false), rect(false, true, false, false), rect(true, true, false, false)};
			default:
				return {area};
		}
	}

	// What a pane looks through.
	enum class PaneView : std::uint8_t
	{
		Editor,
		Game,
		Top,
		Front,
		Side,
		SceneCamera,
		Count,
	};

	[[nodiscard]] constexpr bool IsFlat(PaneView view)
	{
		return view == PaneView::Top || view == PaneView::Front || view == PaneView::Side;
	}

	// Yaw and pitch, in degrees. Top and front share +X to the right.
	[[nodiscard]] constexpr glm::vec2 FlatYawPitch(PaneView view)
	{
		switch (view)
		{
			case PaneView::Top:
				return {0.0f, -90.0f};
			case PaneView::Side:
				return {90.0f, 0.0f};
			default:
				return {0.0f, 0.0f};
		}
	}

	struct PaneSource
	{
		PaneView view = PaneView::Editor;
		// Lit, with effects and fog: a picture the main renderer can make.
		bool plain = true;
	};

	inline constexpr int kNoPane = -1;

	// Which pane shows the main renderer's picture, the one with every effect and the game UI.
	// The game camera always gets it. While playing nobody else may, because the main camera is
	// the game's then. The other panes are drawn as extra views.
	[[nodiscard]] inline int MainPane(std::span<const PaneSource> panes, bool playing)
	{
		int candidate = kNoPane;
		for (std::size_t i = 0; i < panes.size(); ++i)
		{
			if (panes[i].view == PaneView::Game)
			{
				return static_cast<int>(i);
			}
			if (candidate == kNoPane && !playing && panes[i].plain && !IsFlat(panes[i].view))
			{
				candidate = static_cast<int>(i);
			}
		}
		return candidate;
	}

	enum class GameSize : std::uint8_t
	{
		Fill,
		Wide16x9,
		Tall4x3,
		Phone9x16,
		Full1080,
		Hd720,
		Custom,
		Count,
	};

	// The size the game is drawn at inside a pane of `pane` pixels.
	[[nodiscard]] inline glm::uvec2 GameTargetSize(GameSize size, glm::vec2 pane, glm::uvec2 custom)
	{
		const auto fit = [pane](float aspect)
		{
			return pane.x > pane.y * aspect ? glm::vec2{pane.y * aspect, pane.y} : glm::vec2{pane.x, pane.x / aspect};
		};
		glm::vec2 target = pane;
		switch (size)
		{
			case GameSize::Wide16x9:
				target = fit(16.0f / 9.0f);
				break;
			case GameSize::Tall4x3:
				target = fit(4.0f / 3.0f);
				break;
			case GameSize::Phone9x16:
				target = fit(9.0f / 16.0f);
				break;
			case GameSize::Full1080:
				return {1920u, 1080u};
			case GameSize::Hd720:
				return {1280u, 720u};
			case GameSize::Custom:
				return glm::clamp(custom, glm::uvec2{64u}, glm::uvec2{8192u});
			default:
				break;
		}
		return glm::uvec2{glm::clamp(glm::round(target), glm::vec2{64.0f}, glm::vec2{8192.0f})};
	}

	// A picture of `extent` centred in the pane, as large as fits. Whole pixels keeps pixel art
	// square by only scaling up in whole steps.
	[[nodiscard]] inline ViewRect FitPicture(const ViewRect& pane, glm::vec2 extent, bool wholePixels)
	{
		float scale = std::min(pane.size.x / std::max(extent.x, 1.0f), pane.size.y / std::max(extent.y, 1.0f));
		if (wholePixels && scale >= 1.0f)
		{
			scale = std::floor(scale);
		}
		const glm::vec2 size = extent * scale;
		return {glm::floor(pane.min + (pane.size - size) * 0.5f), size};
	}
} // namespace aether::editor
