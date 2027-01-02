#pragma once

#include <glm/glm.hpp>

#include "scene/Components.hpp"
#include "scene/Entity.hpp"
#include "scene/World.hpp"

namespace aether::ecs
{
	namespace detail
	{
		// Moves `entity`'s children with it from oldWorld to newWorld. Each child is recomposed as
		// newWorld * its local transform rather than multiplied by newWorld * inverse(oldWorld):
		// the delta form feeds that product's float error back into the child every call, and a
		// parent a script sets every tick walked its mesh children over a metre off it in two
		// hours of Play (Crash's model swung round his collider as he turned). The local
		// transform is re-derived only when the parent or the child was changed by anything else.
		inline void MoveChildren(World& world, Entity entity, const glm::mat4& oldWorld, const glm::mat4& newWorld)
		{
			const auto* h = world.TryGet<HierarchyComponent>(entity);
			if (h == nullptr)
			{
				return;
			}
			for (const Entity child: h->children)
			{
				auto* tc = world.TryGet<TransformComponent>(child);
				if (tc == nullptr)
				{
					// A transformless link passes its parent's move straight through.
					MoveChildren(world, child, oldWorld, newWorld);
					continue;
				}
				const glm::mat4 oldChild = tc->localToWorld;
				if (auto* ch = world.TryGet<HierarchyComponent>(child))
				{
					if (ch->cachedParentWorld != oldWorld || ch->cachedWorld != oldChild)
					{
						ch->cachedLocal = glm::inverse(oldWorld) * oldChild;
					}
					tc->localToWorld = newWorld * ch->cachedLocal;
					ch->cachedParentWorld = newWorld;
					ch->cachedWorld = tc->localToWorld;
				}
				MoveChildren(world, child, oldChild, tc->localToWorld);
			}
		}
	} // namespace detail

	inline void SetWorldTransform(World& world, Entity entity, const glm::mat4& localToWorld)
	{
		auto* tc = world.TryGet<TransformComponent>(entity);
		if (tc == nullptr)
		{
			return;
		}
		const glm::mat4 oldWorld = tc->localToWorld;
		tc->localToWorld = localToWorld;
		detail::MoveChildren(world, entity, oldWorld, localToWorld);
	}

	// The transform that `entity` moves along with: its nearest ancestor's that has one, or none.
	inline const glm::mat4* ParentWorldTransform(const World& world, Entity entity)
	{
		const auto* h = world.TryGet<HierarchyComponent>(entity);
		while (h != nullptr && h->parent.IsValid())
		{
			if (const auto* tc = world.TryGet<TransformComponent>(h->parent))
			{
				return &tc->localToWorld;
			}
			h = world.TryGet<HierarchyComponent>(h->parent);
		}
		return nullptr;
	}

	// Relative to the parent; the entity must have a transform. Reading back what
	// SetLocalTransform wrote is exact, however often the parent has moved since.
	inline glm::mat4 GetLocalTransform(const World& world, Entity entity)
	{
		const glm::mat4& own = world.Get<TransformComponent>(entity).localToWorld;
		const glm::mat4* parent = ParentWorldTransform(world, entity);
		if (parent == nullptr)
		{
			return own;
		}
		const auto& h = world.Get<HierarchyComponent>(entity);
		const bool cached = h.cachedParentWorld == *parent && h.cachedWorld == own;
		// A parent scaled to nothing cannot be undone, so its last known answer has to do.
		return cached || glm::determinant(*parent) == 0.0f ? h.cachedLocal : glm::inverse(*parent) * own;
	}

	inline void SetLocalTransform(World& world, Entity entity, const glm::mat4& local)
	{
		const glm::mat4* parent = ParentWorldTransform(world, entity);
		if (parent == nullptr)
		{
			SetWorldTransform(world, entity, local);
			return;
		}
		const glm::mat4 parentWorld = *parent;
		const glm::mat4 own = parentWorld * local;
		SetWorldTransform(world, entity, own);
		auto& h = world.Get<HierarchyComponent>(entity);
		h.cachedLocal = local;
		h.cachedParentWorld = parentWorld;
		h.cachedWorld = own;
	}
} // namespace aether::ecs
