#pragma once

#include <algorithm>
#include <vector>
#include <cmath>

#include "scene/Components.hpp"
#include "scene/Entity.hpp"
#include "scene/World.hpp"

namespace aether::ecs
{
	// Lets a walk up the parents, done for every mesh, stop before it starts.
	template <typename T>
	bool AnyWith(const World& world)
	{
		const auto* storage = world.GetRegistry().template storage<T>();
		return storage != nullptr && !storage->empty();
	}

	// Evaluate per camera during game-thread extraction. Never toggle simulation
	// visibility: another camera can select a different representation this frame.
	inline bool LodIncludesEntity(const World& world, Entity entity, glm::vec3 eyeWorldPos)
	{
		if (!AnyWith<LodLevelComponent>(world))
		{
			return true;
		}
		Entity current = entity, slow = entity;
		bool advanceSlow = false;
		while (current.IsValid() && world.GetRegistry().valid(World::ToEntt(current)))
		{
			if (const auto* level = world.TryGet<LodLevelComponent>(current))
			{
				if (!std::isfinite(level->minDistance) || !std::isfinite(level->maxDistance) || level->minDistance < 0.0f
				        || (level->maxDistance != 0.0f && level->maxDistance <= level->minDistance))
				{
					return false;
				}
				const auto* transform = world.TryGet<TransformComponent>(current);
				const auto center = transform ? glm::vec3(transform->localToWorld * glm::vec4(level->centerOffset, 1.0f)) : level->centerOffset;
				const glm::dvec3 delta = glm::dvec3(center) - glm::dvec3(eyeWorldPos);
				const double distanceSquared = glm::dot(delta, delta);
				if (!std::isfinite(distanceSquared) || distanceSquared < double(level->minDistance) * level->minDistance
				        || (level->maxDistance > 0.0f && distanceSquared >= double(level->maxDistance) * level->maxDistance))
				{
					return false;
				}
			}
			const auto* parent = world.TryGet<HierarchyComponent>(current);
			current = parent ? parent->parent : Entity{};
			advanceSlow = !advanceSlow;
			if (!advanceSlow)
			{
				const auto* slowParent = world.TryGet<HierarchyComponent>(slow);
				slow = slowParent ? slowParent->parent : Entity{};
			}
			if (current.IsValid() && current == slow) { return false; }
		}
		return true;
	}

	// True when the entity or any ancestor carries component T (walks parent links).
	template <typename T>
	bool HasAncestorWith(const World& world, Entity entity)
	{
		if (!AnyWith<T>(world))
		{
			return false;
		}
		Entity cur = entity;
		while (cur.IsValid())
		{
			if (world.Has<T>(cur))
			{
				return true;
			}
			const auto* h = world.TryGet<HierarchyComponent>(cur);
			cur = h ? h->parent : Entity{};
		}
		return false;
	}

	inline bool HasSceneTransientAncestor(World& world, Entity entity)
	{
		return HasAncestorWith<SceneTransientComponent>(world, entity);
	}

	// True when the entity or any ancestor is DontDestroyOnLoad - i.e. it must
	// survive a gameplay scene switch. Use this (not SceneTransient) to decide what
	// to spare on Scene.Load; prefab-instance roots are SceneTransient but not
	// DontDestroyOnLoad, so they get torn down and re-expanded instead of leaking.
	inline bool HasDontDestroyOnLoadAncestor(World& world, Entity entity)
	{
		return HasAncestorWith<DontDestroyOnLoadComponent>(world, entity);
	}

	inline bool HasDisabledAncestor(const World& world, Entity entity)
	{
		return HasAncestorWith<DisabledComponent>(world, entity);
	}

	inline bool IsActiveInHierarchy(const World& world, Entity entity)
	{
		return !HasDisabledAncestor(world, entity);
	}

	// Editor scene visibility - the hierarchy's eye toggle. It hides an entity in the editor
	// viewport ONLY: HiddenTag is never serialized, and a shipped game never sets the flag
	// below, so hiding something to get it out of the way while authoring cannot follow the
	// scene into the build. Disabling an entity is the way to affect the game.
	//
	// The flag exists because the editor and Play share one World: without it, hiding an
	// entity would keep it hidden after pressing Play, which is not what an eye icon means.
	// The editor sets it every frame from its play state; nothing else touches it.
	inline bool& EditorSceneVisibilityRespected()
	{
		static bool respected = false;
		return respected;
	}

	// Hidden entities hide their children too, the same way disabling does.
	inline bool IsHiddenInEditor(const World& world, Entity entity)
	{
		return EditorSceneVisibilityRespected() && HasAncestorWith<HiddenTag>(world, entity);
	}

	inline bool IsAncestor(const World& world, Entity entity, Entity possibleAncestor)
	{
		Entity cur = entity;
		Entity slow = entity;
		bool advanceSlow = false;
		while (cur.IsValid() && world.GetRegistry().valid(World::ToEntt(cur)))
		{
			if (cur == possibleAncestor)
			{
				return true;
			}
			const auto* h = world.TryGet<HierarchyComponent>(cur);
			if (!h)
			{
				break;
			}
			cur = h->parent;
			advanceSlow = !advanceSlow;
			if (!advanceSlow)
			{
				const auto* parent = world.TryGet<HierarchyComponent>(slow);
				slow = parent ? parent->parent : Entity{};
			}
			if (cur.IsValid() && cur == slow) { return false; }
		}
		return false;
	}

	inline void DetachFromParent(World& world, Entity child)
	{
		if (!child.IsValid() || !world.GetRegistry().valid(World::ToEntt(child)))
		{
			return;
		}
		auto* ch = world.TryGet<HierarchyComponent>(child);
		if (!ch || !ch->parent.IsValid())
		{
			world.RegisterRoot(child);
			return;
		}
		if (auto* ph = world.TryGet<HierarchyComponent>(ch->parent))
		{
			auto& kids = ph->children;
			kids.erase(std::remove(kids.begin(), kids.end(), child), kids.end());
		}
		ch->parent = {};
		world.RegisterRoot(child);
	}

	inline bool InsertChildAt(World& world, Entity child, Entity parent, int index);

	// Reparent `child` under `parent`, appended to the end. A thin wrapper over
	// InsertChildAt(-1) so the detach/emplace/root bookkeeping lives in one place.
	inline bool SetParent(World& world, Entity child, Entity parent)
	{
		return InsertChildAt(world, child, parent, -1);
	}

	inline bool InsertChildAt(World& world, Entity child, Entity parent, int index)
	{
		if (!child.IsValid() || child == parent)
		{
			return false;
		}
		if (parent.IsValid() && IsAncestor(world, parent, child))
		{
			return false;
		}

		if (auto* old = world.TryGet<HierarchyComponent>(child); old != nullptr && old->parent.IsValid())
		{
			if (auto* ph = world.TryGet<HierarchyComponent>(old->parent))
			{
				auto& kids = ph->children;
				kids.erase(std::remove(kids.begin(), kids.end(), child), kids.end());
			}
		}
		else
		{
			world.UnregisterRoot(child);
		}

		auto* ch = world.TryGet<HierarchyComponent>(child);
		if (!ch)
		{
			ch = &world.Emplace<HierarchyComponent>(child);
		}
		ch->parent = parent;

		if (parent.IsValid())
		{
			world.UnregisterRoot(child);
			auto* ph = world.TryGet<HierarchyComponent>(parent);
			if (!ph)
			{
				ph = &world.Emplace<HierarchyComponent>(parent);
			}
			if (index >= 0 && static_cast<std::size_t>(index) < ph->children.size())
			{
				ph->children.insert(ph->children.begin() + index, child);
			}
			else
			{
				ph->children.push_back(child);
			}
		}
		else
		{
			world.InsertRootAt(child, index);
		}
		return true;
	}

	inline void DestroyHierarchy(World& world, Entity entity)
	{
		std::vector<Entity> kids;
		if (const auto* h = world.TryGet<HierarchyComponent>(entity))
		{
			kids = h->children;
		}
		for (const Entity c: kids)
		{
			DestroyHierarchy(world, c);
		}
		DetachFromParent(world, entity);
		world.Destroy(entity);
	}
} // namespace aether::ecs
