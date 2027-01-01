#include "editor/SelectionEdits.hpp"

#include <algorithm>
#include <memory>
#include <utility>

#include <nlohmann/json.hpp>

#include "debug/EditorCommand.hpp"
#include "editor/ComponentFields.hpp"
#include "editor/ReflectionJson.hpp"
#include "editor/UndoStack.hpp"
#include "scene/World.hpp"
#include "utils/ServiceContainer.hpp"

namespace aether::editor
{
	namespace
	{
		bool Exists(const World& world, const Entity entity)
		{
			return entity.IsValid() && world.GetRegistry().valid(World::ToEntt(entity));
		}

		void CopyReflected(World& world, const Entity source, const std::span<const Entity> targets, const reflect::ComponentType& type, const nlohmann::json& before)
		{
			const void* component = type.tryGetRawConst(world, source);
			if (component == nullptr)
			{
				return;
			}
			struct Edit
			{
				const reflect::FieldDesc* field;
				reflect::FieldValue was;
				reflect::FieldValue now;
			};
			std::vector<Edit> edits;
			for (const reflect::FieldDesc& field: type.fields)
			{
				const auto it = before.find(field.name);
				reflect::FieldValue now = field.get(component);
				if (it != before.end() && *it != FieldValueToJson(now, &field))
				{
					edits.push_back({&field, JsonToFieldValue(*it, field), std::move(now)});
				}
			}
			if (edits.empty())
			{
				return;
			}
			for (const Entity target: targets)
			{
				void* theirs = target != source && Exists(world, target) ? type.tryGetRaw(world, target) : nullptr;
				if (theirs == nullptr)
				{
					continue;
				}
				bool changed = false;
				for (const Edit& edit: edits)
				{
					// Nothing can point at itself, such as a joint joined to its own body.
					if (edit.field->type == reflect::FieldType::EntityRef && edit.now.entity == target.id)
					{
						continue;
					}
					const reflect::FieldValue current = edit.field->get(theirs);
					const reflect::FieldValue merged = MergeFieldEdit(edit.was, edit.now, current);
					if (FieldValueToJson(merged, edit.field) != FieldValueToJson(current, edit.field))
					{
						edit.field->set(theirs, merged);
						changed = true;
					}
				}
				if (changed && type.postSet)
				{
					type.postSet(world, target);
				}
			}
		}

		void CopyFieldSet(World& world, const Entity source, const std::span<const Entity> targets, ServiceContainer& services, const ComponentFieldSet& set, const nlohmann::json& before)
		{
			nlohmann::json now = nlohmann::json::object();
			if (!set.read(world, source, services, now))
			{
				return;
			}
			nlohmann::json changes = nlohmann::json::object();
			for (const auto& [key, value]: now.items())
			{
				const auto it = before.find(key);
				if (it != before.end() && *it != value)
				{
					changes[key] = value;
				}
			}
			if (changes.empty())
			{
				return;
			}
			for (const Entity target: targets)
			{
				nlohmann::json theirs = nlohmann::json::object();
				if (target == source || !Exists(world, target) || !set.read(world, target, services, theirs))
				{
					continue;
				}
				// Writing gives an entity its own copy of a shared material, so not without a reason.
				if (std::ranges::any_of(changes.items(), [&](const auto& change) { return theirs[change.key()] != change.value(); }))
				{
					(void) set.write(world, target, changes, services);
				}
			}
		}

		const ScriptEntry* FindScript(const std::vector<ScriptEntry>& scripts, const std::string& type)
		{
			const auto it = std::ranges::find(scripts, type, &ScriptEntry::path);
			return it != scripts.end() ? &*it : nullptr;
		}

		ScriptPropertyValue MergeScriptValue(const std::optional<ScriptPropertyValue>& was, const ScriptPropertyValue& now, std::optional<ScriptPropertyValue> theirs)
		{
			if (now.type != ScriptPropertyValue::Type::Vector3 || !was.has_value() || !theirs.has_value())
			{
				return now;
			}
			theirs->type = now.type;
			for (int axis = 0; axis < 3; ++axis)
			{
				if (was->f4[axis] != now.f4[axis])
				{
					theirs->f4[axis] = now.f4[axis];
				}
			}
			return *theirs;
		}
	} // namespace

	reflect::FieldValue MergeFieldEdit(const reflect::FieldValue& was, const reflect::FieldValue& now, const reflect::FieldValue& theirs)
	{
		using reflect::FieldType;
		if (now.type != FieldType::Vec2 && now.type != FieldType::Vec3 && now.type != FieldType::Vec4)
		{
			return now;
		}
		reflect::FieldValue merged = theirs;
		for (int axis = 0; axis < 4; ++axis)
		{
			if (was.vec[axis] != now.vec[axis])
			{
				merged.vec[axis] = now.vec[axis];
			}
		}
		return merged;
	}

	void CopyFieldEdits(World& world, const Entity source, const std::span<const Entity> targets, ServiceContainer& services, const std::vector<ReflectedComponentFields>& before)
	{
		for (const ReflectedComponentFields& entry: before)
		{
			if (entry.name == "Transform" || entry.name == "Name")
			{
				continue;
			}
			if (entry.isReflected)
			{
				if (const reflect::ComponentType* type = reflect::FindComponentType(entry.name))
				{
					CopyReflected(world, source, targets, *type, entry.fields);
				}
			}
			else if (const ComponentFieldSet* set = FindComponentFields(entry.name))
			{
				CopyFieldSet(world, source, targets, services, *set, entry.fields);
			}
		}
	}

	void CopyComponentRemovals(World& world, const Entity source, const std::span<const Entity> targets, ServiceContainer& services, const std::vector<ReflectedComponentFields>& before, UndoStack& undo)
	{
		for (const ReflectedComponentFields& entry: before)
		{
			const reflect::ComponentType* type = entry.isReflected ? reflect::FindComponentType(entry.name) : nullptr;
			if (type == nullptr || type->has(world, source))
			{
				continue;
			}
			for (const Entity target: targets)
			{
				nlohmann::json snapshot;
				bool isReflected = false;
				if (target == source || !Exists(world, target) || !type->has(world, target) || !CaptureComponentFields(world, target, entry.name, services, snapshot, isReflected))
				{
					continue;
				}
				auto command = std::make_unique<RemoveComponentCommand>(target.id, entry.name, std::move(snapshot), isReflected);
				command->Redo(world, services);
				undo.Record(std::move(command));
			}
		}
	}

	void CopyScriptEdits(World& world, const Entity source, const std::span<const Entity> targets, const std::optional<std::vector<ScriptEntry>>& before, const ScriptEditHooks& hooks)
	{
		static const std::vector<ScriptEntry> kNone;
		const std::vector<ScriptEntry>& was = before.has_value() ? *before : kNone;
		// Copied: adding the component to a target can move the source's.
		const auto* component = world.TryGet<ScriptComponent>(source);
		const std::vector<ScriptEntry> now = component != nullptr ? component->scripts : kNone;
		if (before.has_value() == (component != nullptr) && ScriptListsEqual(was, now))
		{
			return;
		}
		const auto valueOf = [&](const ScriptEntry& script, const std::string& property) -> std::optional<ScriptPropertyValue>
		{
			if (const auto it = script.properties.find(property); it != script.properties.end())
			{
				return it->second;
			}
			return hooks.defaultValue ? hooks.defaultValue(script.path, property) : std::nullopt;
		};

		for (const Entity target: targets)
		{
			if (target == source || !Exists(world, target))
			{
				continue;
			}
			for (const ScriptEntry& script: was)
			{
				auto* theirs = world.TryGet<ScriptComponent>(target);
				if (theirs != nullptr && !script.path.empty() && FindScript(now, script.path) == nullptr)
				{
					std::erase_if(theirs->scripts, [&](const ScriptEntry& entry) { return entry.path == script.path; });
					if (theirs->scripts.empty())
					{
						world.Remove<ScriptComponent>(target);
					}
				}
			}
			for (const ScriptEntry& script: now)
			{
				if (script.path.empty())
				{
					continue; // a slot with no script chosen yet
				}
				const ScriptEntry* old = FindScript(was, script.path);
				auto* theirs = world.TryGet<ScriptComponent>(target);
				if (old == nullptr)
				{
					if (theirs == nullptr)
					{
						theirs = &world.Emplace<ScriptComponent>(target);
					}
					if (FindScript(theirs->scripts, script.path) == nullptr)
					{
						// Add Component leaves an empty slot on every target, waiting for this.
						const auto slot = std::ranges::find(theirs->scripts, std::string{}, &ScriptEntry::path);
						ScriptEntry& added = slot != theirs->scripts.end() ? *slot : theirs->scripts.emplace_back();
						added = script;
						added.attached = false;
					}
					continue;
				}
				if (theirs == nullptr)
				{
					continue;
				}
				for (std::size_t index = 0; index < theirs->scripts.size(); ++index)
				{
					ScriptEntry& entry = theirs->scripts[index];
					if (entry.path != script.path)
					{
						continue;
					}
					for (const auto& [property, value]: script.properties)
					{
						const auto it = old->properties.find(property);
						if (it != old->properties.end() && ScriptPropertiesEqual(it->second, value))
						{
							continue;
						}
						const ScriptPropertyValue merged = MergeScriptValue(valueOf(*old, property), value, valueOf(entry, property));
						entry.properties[property] = merged;
						if (hooks.onSet)
						{
							hooks.onSet(target, index, property, merged);
						}
					}
				}
			}
		}
	}
} // namespace aether::editor
