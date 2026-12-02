#pragma once

#include <glm/glm.hpp>

#include "ui/UiComponents.hpp"

namespace aether
{
	class World;
	struct Entity;
}

namespace aether::ui
{
	// UI layout is Y-DOWN at every layer: anchor.y = 0 is the TOP of the parent, 1.0 is
	// the BOTTOM (UiLayoutSystem.cpp's ResolveRect: anchorMinPx = parentMin + anchorMin *
	// parentSize, and the root canvas's parentMin is {0,0}); offsetY follows the same
	// convention, so for pivot.y = 1.0 a MORE NEGATIVE offsetY renders HIGHER on screen.
	// Confirmed at the pixel, not just inferred from other screens: ui_shapes.slang's
	// vertex shader computes ndcY = (sp.y / screenSize.y) * 2.0 - 1.0 through a plain,
	// unflipped Vulkan viewport (RenderGraph.cpp's per-pass viewport has no negative
	// height), so sp.y = 0 is the top row and sp.y = screenSize.y is the bottom row.
	// This has been independently re-derived three times in one session (from a working
	// screen's offsets, from a different screen's comments, and from this trace) - read
	// this comment before deriving a fourth.
	[[nodiscard]] glm::vec4 ResolveRect(const glm::vec4& parentRect, const UIRect& rect, float scale = 1.f);
	[[nodiscard]] float ResolveCanvasScale(const UICanvas& canvas, glm::vec2 outputExtent);
	// Backing pixels per display point. Invalid/hidden surfaces use identity scale.
	[[nodiscard]] float ResolveDisplayScale(glm::dvec2 backingExtent, glm::dvec2 displayExtent);
	[[nodiscard]] Entity FindOwningCanvas(const World& world, Entity entity);

	// layout).
	void ResolveCanvases(World& world, glm::vec2 outputExtent);

	// The clip in force while walking a UI subtree: (x, y, w, h) px plus a corner radius.
	struct UiClipState
	{
		glm::vec4 rect{0.f};
		float radius = 0.f;
		bool active = false;
	};

	// Narrows `clip` by `mask` on an element whose layout is resolved. The rect intersects; the
	// radius becomes this (innermost) mask's own, so an outer rounded mask clips by rectangle only
	// below an inner mask. Shared by the draw builder and pointer hit-testing so they never disagree.
	[[nodiscard]] UiClipState NarrowClip(const UiClipState& clip, const UIMask& mask, const UIRect& rect);
	[[nodiscard]] glm::vec4 IntersectUiRects(const glm::vec4& a, const glm::vec4& b);
	// Signed distance (px, negative inside) from `point` to a clip rect with rounded corners.
	[[nodiscard]] float UiClipDistance(const glm::vec4& rect, float radius, glm::vec2 point);

	// `point` (output px) in the element's unrotated frame - the frame resolvedRect is drawn in.
	[[nodiscard]] glm::vec2 UiScreenToLocal(const UIRect& rect, glm::vec2 point);
	// True when `point` lands on the element as drawn: inside its rotated rect and inside its clip
	// (so a child cut off by a round mask's corner is not hit). Edges count as inside.
	[[nodiscard]] bool UiHitTest(const UIRect& rect, glm::vec2 point);
} // namespace aether::ui
