#include "ui/UiLayoutSystem.hpp"

#include <algorithm>
#include <cmath>

#include "scene/Components.hpp"
#include "scene/Entity.hpp"
#include "scene/World.hpp"

namespace aether::ui
{
	float ResolveDisplayScale(glm::dvec2 backingExtent, glm::dvec2 displayExtent)
	{
		if (!std::isfinite(backingExtent.x) || !std::isfinite(backingExtent.y)
		        || !std::isfinite(displayExtent.x) || !std::isfinite(displayExtent.y)
		        || backingExtent.x <= 0 || backingExtent.y <= 0 || displayExtent.x <= 0 || displayExtent.y <= 0)
		{
			return 1.f;
		}
		const float scale = static_cast<float>(std::max(backingExtent.x / displayExtent.x, backingExtent.y / displayExtent.y));
		return std::isfinite(scale) && scale > 0.f ? scale : 1.f;
	}

	float ResolveCanvasScale(const UICanvas& canvas, glm::vec2 outputExtent)
	{
		if (canvas.scaleMode != UICanvas::ScaleMode::ScaleWithReference
		        || !std::isfinite(canvas.referenceResolution.x) || !std::isfinite(canvas.referenceResolution.y)
		        || canvas.referenceResolution.x <= 0.f || canvas.referenceResolution.y <= 0.f
		        || !std::isfinite(outputExtent.x) || !std::isfinite(outputExtent.y)
		        || outputExtent.x <= 0.f || outputExtent.y <= 0.f)
		{
			return 1.f;
		}
		const float scale = std::min(outputExtent.x / canvas.referenceResolution.x, outputExtent.y / canvas.referenceResolution.y);
		return std::isfinite(scale) && scale > 0.f ? scale : 1.f;
	}

	Entity FindOwningCanvas(const World& world, Entity entity)
	{
		Entity current = entity, slow = entity;
		bool advanceSlow = false;
		while (current.IsValid() && world.GetRegistry().valid(World::ToEntt(current)))
		{
			if (world.Has<UICanvas>(current))
			{
				return current;
			}
			const auto* hierarchy = world.TryGet<HierarchyComponent>(current);
			current = hierarchy ? hierarchy->parent : Entity{};
			advanceSlow = !advanceSlow;
			if (!advanceSlow)
			{
				const auto* parent = world.TryGet<HierarchyComponent>(slow);
				slow = parent ? parent->parent : Entity{};
			}
			if (current.IsValid() && current == slow)
			{
				return {};
			}
		}
		return {};
	}

	glm::vec4 ResolveRect(const glm::vec4& parentRect, const UIRect& rect, float scale)
	{
		const glm::vec2 parentMin{parentRect.x, parentRect.y};
		const glm::vec2 parentSize{parentRect.z, parentRect.w};

		const glm::vec2 anchorMinPx = parentMin + rect.anchorMin * parentSize;
		const glm::vec2 anchorMaxPx = parentMin + rect.anchorMax * parentSize;

		const glm::vec2 rectMin = anchorMinPx + rect.offsetMin * scale;
		const glm::vec2 rectMax = anchorMaxPx + rect.offsetMax * scale;
		const glm::vec2 size = glm::max(rectMax - rectMin, glm::vec2(0.f));

		return {rectMin.x, rectMin.y, size.x, size.y};
	}

	glm::vec4 IntersectUiRects(const glm::vec4& a, const glm::vec4& b)
	{
		const float x0 = std::max(a.x, b.x);
		const float y0 = std::max(a.y, b.y);
		const float x1 = std::min(a.x + a.z, b.x + b.z);
		const float y1 = std::min(a.y + a.w, b.y + b.w);
		return {x0, y0, std::max(x1 - x0, 0.f), std::max(y1 - y0, 0.f)};
	}

	UiClipState NarrowClip(const UiClipState& clip, const UIMask& mask, const UIRect& rect)
	{
		if (!mask.enabled)
		{
			return clip;
		}
		const glm::vec4 r = rect.resolvedRect;
		const float p = mask.padding * rect.resolvedScale;
		const glm::vec4 padded{r.x + p, r.y + p, std::max(r.z - 2.f * p, 0.f), std::max(r.w - 2.f * p, 0.f)};
		// shortcut: one radius per clip, so the innermost mask's shape wins and outer rounded masks
		// clip by rectangle below it. Exact for the common case (a rounded mask whose subtree has no
		// further masks); a second rect+radius per command would be needed for true nesting.
		return {clip.active ? IntersectUiRects(clip.rect, padded) : padded, std::max(mask.cornerRadius * rect.resolvedScale - p, 0.f), true};
	}

	float UiClipDistance(const glm::vec4& rect, float radius, glm::vec2 point)
	{
		// Mirrors UiClipDistance in shaders/include/UiVertexOut.slangh.
		const glm::vec2 halfSize{rect.z * 0.5f, rect.w * 0.5f};
		const float r = std::clamp(radius, 0.f, std::min(halfSize.x, halfSize.y));
		const glm::vec2 q = glm::abs(point - (glm::vec2(rect.x, rect.y) + halfSize)) - (halfSize - r);
		return glm::length(glm::max(q, 0.f)) + std::min(std::max(q.x, q.y), 0.f) - r;
	}

	glm::vec2 UiScreenToLocal(const UIRect& rect, glm::vec2 point)
	{
		if (rect.resolvedRotation == 0.f)
		{
			return point;
		}
		const glm::vec4 r = rect.resolvedRect;
		const glm::vec2 centre{r.x + r.z * 0.5f, r.y + r.w * 0.5f};
		const float c = std::cos(rect.resolvedRotation);
		const float s = std::sin(rect.resolvedRotation);
		const glm::vec2 d = point - centre;
		return centre + glm::vec2(c * d.x + s * d.y, c * d.y - s * d.x); // inverse of the clockwise turn
	}

	bool UiHitTest(const UIRect& rect, glm::vec2 point)
	{
		if (rect.resolvedClipped && UiClipDistance(rect.resolvedClip, rect.resolvedClipRadius, point) > 0.f)
		{
			return false;
		}
		const glm::vec2 p = UiScreenToLocal(rect, point);
		const glm::vec4 r = rect.resolvedRect;
		return p.x >= r.x && p.x <= r.x + r.z && p.y >= r.y && p.y <= r.y + r.w;
	}

	namespace
	{
		// Rigid 2D transform: p -> R(angle) p + offset, clockwise on screen (y down).
		struct UiTransform
		{
			float angle = 0.f;
			glm::vec2 offset{0.f};

			[[nodiscard]] glm::vec2 Apply(glm::vec2 p) const
			{
				const float c = std::cos(angle);
				const float s = std::sin(angle);
				return glm::vec2(c * p.x - s * p.y, s * p.x + c * p.y) + offset;
			}

			// This transform after a turn of `turn` radians about `pivot`.
			[[nodiscard]] UiTransform Then(float turn, glm::vec2 pivot) const
			{
				const float c = std::cos(turn);
				const float s = std::sin(turn);
				const glm::vec2 turned{c * pivot.x - s * pivot.y, s * pivot.x + c * pivot.y};
				return {angle + turn, Apply(pivot - turned)};
			}
		};

		float WrapAngle(float radians)
		{
			constexpr float kTwoPi = 6.28318530718f;
			return radians - kTwoPi * std::floor((radians + 3.14159265359f) / kTwoPi);
		}

		void StoreClip(UIRect& rect, const UiClipState& clip)
		{
			rect.resolvedClip = clip.rect;
			rect.resolvedClipRadius = clip.radius;
			rect.resolvedClipped = clip.active;
		}
	} // namespace

	static void ResolveSubtree(World& world, Entity entity, const glm::vec4& parentRect, float scale, const UiTransform& parentTransform, UiClipState clip)
	{
		// A nested canvas is another full-screen root, resolved by ResolveCanvases.
		if (world.Has<UICanvas>(entity))
		{
			return;
		}
		// Children lay out in this element's unrotated frame; the transform carries the rotation.
		glm::vec4 selfRect = parentRect;
		UiTransform transform = parentTransform;
		if (auto* rect = world.TryGet<UIRect>(entity))
		{
			selfRect = ResolveRect(parentRect, *rect, scale);
			const glm::vec2 size{selfRect.z, selfRect.w};
			const glm::vec2 pivot = glm::vec2(selfRect.x, selfRect.y) + rect->pivot * size;
			transform = parentTransform.Then(glm::radians(rect->rotation), pivot);
			rect->resolvedScale = scale;
			rect->resolvedRect = selfRect; // exact, untouched by float round trips, when nothing turns
			if (transform.angle != 0.f || transform.offset != glm::vec2(0.f))
			{
				const glm::vec2 centre = transform.Apply(glm::vec2(selfRect.x, selfRect.y) + size * 0.5f);
				rect->resolvedRect = {centre.x - size.x * 0.5f, centre.y - size.y * 0.5f, size.x, size.y};
			}
			rect->resolvedRotation = WrapAngle(transform.angle);
			if (const auto* mask = world.TryGet<UIMask>(entity))
			{
				clip = NarrowClip(clip, *mask, *rect);
			}
			StoreClip(*rect, clip);
		}

		if (const auto* hierarchy = world.TryGet<HierarchyComponent>(entity))
		{
			for (const Entity child: hierarchy->children)
			{
				ResolveSubtree(world, child, selfRect, scale, transform, clip);
			}
		}
	}

	void ResolveCanvases(World& world, glm::vec2 outputExtent)
	{
		const glm::vec4 screenRect{0.f, 0.f, outputExtent.x, outputExtent.y};
		world.View<UICanvas>().each(
		        [&](entt::entity canvasEntity, UICanvas& canvas)
		        {
			        const Entity entity = World::FromEntt(canvasEntity);
			        const float scale = ResolveCanvasScale(canvas, outputExtent);
			        UiClipState clip;
			        // A canvas fills the screen with or without a rect of its own.
			        if (auto* rect = world.TryGet<UIRect>(entity))
			        {
				        rect->resolvedRect = screenRect;
				        rect->resolvedScale = scale;
				        rect->resolvedRotation = 0.f;
				        if (const auto* mask = world.TryGet<UIMask>(entity))
				        {
					        clip = NarrowClip(clip, *mask, *rect);
				        }
				        StoreClip(*rect, clip);
			        }
			        if (const auto* hierarchy = world.TryGet<HierarchyComponent>(entity))
			        {
				        for (const Entity child: hierarchy->children)
				        {
					        ResolveSubtree(world, child, screenRect, scale, UiTransform{}, clip);
				        }
			        }
		        });
	}
} // namespace aether::ui
