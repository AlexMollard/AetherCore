#pragma once

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "debug/ReflectedComponentDrawer.hpp"
#include "scene/Components.hpp"
#include "scene/Entity.hpp"
#include "scene/reflection/Reflection.hpp"

// The Inspector draws one entity. These give the rest of the selection what an edit changed on it.
namespace aether::editor
{
	class UndoStack;

	// `theirs` with what changed between `was` and `now`. Vectors change per axis, so moving X
	// leaves everyone's Y alone; a colour is one value.
	[[nodiscard]] reflect::FieldValue MergeFieldEdit(const reflect::FieldValue& was, const reflect::FieldValue& now, const reflect::FieldValue& theirs);

	// Entities without the component are left alone. Transform moves by a difference in its own
	// drawer, and a name belongs to one entity, so neither is copied.
	void CopyFieldEdits(World& world, Entity source, std::span<const Entity> targets, ServiceContainer& services, const std::vector<ReflectedComponentFields>& before);

	// Removes from `targets` each reflected component that `source` lost since `before`.
	void CopyComponentRemovals(World& world, Entity source, std::span<const Entity> targets, ServiceContainer& services, const std::vector<ReflectedComponentFields>& before, UndoStack& undo);

	struct ScriptEditHooks
	{
		// The value a script has until someone sets one.
		std::function<std::optional<ScriptPropertyValue>(const std::string& type, const std::string& property)> defaultValue;
		// Called for each value set on a target, to reach its running script.
		std::function<void(Entity target, std::size_t scriptIndex, const std::string& property, const ScriptPropertyValue& value)> onSet;
	};

	void CopyScriptEdits(World& world, Entity source, std::span<const Entity> targets, const std::optional<std::vector<ScriptEntry>>& before, const ScriptEditHooks& hooks = {});
} // namespace aether::editor
