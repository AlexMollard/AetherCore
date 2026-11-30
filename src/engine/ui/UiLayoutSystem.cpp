#include "ui/UiLayoutSystem.hpp"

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

	static void ResolveSubtree(World& world, Entity entity, const glm::vec4& parentRect, float scale)
	{
		// A nested canvas is another full-screen root, resolved by ResolveCanvases.
		if (world.Has<UICanvas>(entity))
		{
			return;
		}
		glm::vec4 selfRect = parentRect;
		if (auto* rect = world.TryGet<UIRect>(entity))
		{
			rect->resolvedScale = scale;
			rect->resolvedRect = ResolveRect(parentRect, *rect, scale);
			selfRect = rect->resolvedRect;
		}

		if (const auto* hierarchy = world.TryGet<HierarchyComponent>(entity))
		{
			for (const Entity child: hierarchy->children)
			{
				ResolveSubtree(world, child, selfRect, scale);
			}
		}
	}

	void ResolveCanvases(World& world, glm::vec2 outputExtent)
	{
		const glm::vec4 screenRect{0.f, 0.f, outputExtent.x, outputExtent.y};
		world.View<UICanvas, UIRect>().each(
		        [&](entt::entity canvasEntity, UICanvas& canvas, UIRect& rect)
		        {
			        rect.resolvedRect = screenRect;
			        rect.resolvedScale = ResolveCanvasScale(canvas, outputExtent);

			        const Entity entity = World::FromEntt(canvasEntity);
			        if (const auto* hierarchy = world.TryGet<HierarchyComponent>(entity))
			        {
				        for (const Entity child: hierarchy->children)
				        {
					        ResolveSubtree(world, child, screenRect, rect.resolvedScale);
				        }
			        }
		        });
	}
} // namespace aether::ui
