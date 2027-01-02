#include "editor/TimelineEditing.hpp"

#include <algorithm>
#include <iterator>
#include <memory>
#include <utility>

#include <nlohmann/json.hpp>

#include "debug/EditorCommand.hpp"
#include "editor/UndoStack.hpp"
#include "scene/Components.hpp"
#include "scene/SceneSerializer.hpp"
#include "scene/TransformEdit.hpp"
#include "scene/TransformUtils.hpp"
#include "scene/World.hpp"
#include "utils/ServiceContainer.hpp"

namespace aether::editor
{
	using app::scene::TimelineTarget;

	namespace
	{
		[[nodiscard]] bool Alive(const World& world, const Entity entity)
		{
			return entity.IsValid() && world.GetRegistry().valid(World::ToEntt(entity));
		}
	} // namespace

	bool AssignTimeline(ServiceContainer& services, World& world, const Entity entity, const std::string& path)
	{
		auto* undo = services.TryGet<UndoStack>();
		const UndoStack::ScopedGroup group(undo, "Assign timeline");
		if (!world.Has<TimelineComponent>(entity))
		{
			if (!AddComponentTo(world, entity, "Timeline", services))
			{
				return false;
			}
			if (undo != nullptr)
			{
				undo->Record(std::make_unique<AddComponentCommand>(entity.id, "Timeline"));
			}
		}
		std::string before = std::exchange(world.Get<TimelineComponent>(entity).path, path);
		if (undo != nullptr && before != path)
		{
			undo->Record(std::make_unique<SetComponentCommand>(entity.id, "Timeline", nlohmann::json{{"timeline", std::move(before)}}, nlohmann::json{{"timeline", path}}, true));
		}
		return true;
	}

	bool SetAnimationEvents(ServiceContainer& services, World& world, const Entity entity, std::vector<AnimationEvent> events)
	{
		auto* undo = services.TryGet<UndoStack>();
		const UndoStack::ScopedGroup group(undo, "Animation events");
		if (!world.Has<AnimationEventsComponent>(entity))
		{
			if (!AddComponentTo(world, entity, "Animation Events", services))
			{
				return false;
			}
			if (undo != nullptr)
			{
				undo->Record(std::make_unique<AddComponentCommand>(entity.id, "Animation Events"));
			}
		}
		const auto toJson = [](const std::vector<AnimationEvent>& list)
		{
			nlohmann::json rows = nlohmann::json::array();
			for (const AnimationEvent& event: list)
			{
				rows.push_back({{"clip", event.clip}, {"time", event.time}, {"name", event.name}});
			}
			return nlohmann::json{{"events", std::move(rows)}};
		};
		auto& current = world.Get<AnimationEventsComponent>(entity).events;
		nlohmann::json after = toJson(events);
		const std::vector<AnimationEvent> before = std::exchange(current, std::move(events));
		if (undo != nullptr)
		{
			undo->Record(std::make_unique<SetComponentCommand>(entity.id, "Animation Events", toJson(before), std::move(after), true));
		}
		return true;
	}

	void TimelinePreview::Values::Take(World& world, const Entity root)
	{
		placements.clear();
		fields.clear();
		std::vector<Entity> entities{root};
		for (std::size_t index = 0; index < entities.size(); ++index)
		{
			const Entity entity = entities[index];
			const auto* hierarchy = world.TryGet<HierarchyComponent>(entity);
			if (hierarchy != nullptr)
			{
				entities.insert(entities.end(), hierarchy->children.begin(), hierarchy->children.end());
			}
			if (const auto* transform = world.TryGet<TransformComponent>(entity))
			{
				Placement& placement = placements.emplace_back(Placement{.entity = entity, .world = transform->localToWorld, .local = ecs::GetLocalTransform(world, entity)});
				if (hierarchy != nullptr)
				{
					placement.cachedLocal = hierarchy->cachedLocal;
					placement.cachedParentWorld = hierarchy->cachedParentWorld;
					placement.cachedWorld = hierarchy->cachedWorld;
				}
			}
			for (const reflect::ComponentType& component: reflect::ComponentTypes())
			{
				if (component.name == "Transform" || !component.has || !component.has(world, entity))
				{
					continue;
				}
				const void* raw = component.tryGetRawConst(world, entity);
				for (const reflect::FieldDesc& field: component.fields)
				{
					if (raw != nullptr && app::scene::TimelineChannels(component, field) > 0)
					{
						fields.push_back({.target = {.entity = entity, .component = &component, .field = &field}, .value = field.get(raw)});
					}
				}
			}
		}
	}

	void TimelinePreview::Values::Put(World& world) const
	{
		// Parents first, which takes along children that were added since; then each exactly.
		for (const Placement& placement: placements)
		{
			if (Alive(world, placement.entity))
			{
				if (const auto* transform = world.TryGet<TransformComponent>(placement.entity); transform != nullptr && transform->localToWorld != placement.world)
				{
					ecs::SetWorldTransform(world, placement.entity, placement.world);
				}
			}
		}
		for (const Placement& placement: placements)
		{
			auto* transform = Alive(world, placement.entity) ? world.TryGet<TransformComponent>(placement.entity) : nullptr;
			if (transform == nullptr)
			{
				continue;
			}
			transform->localToWorld = placement.world;
			if (auto* hierarchy = world.TryGet<HierarchyComponent>(placement.entity))
			{
				hierarchy->cachedLocal = placement.cachedLocal;
				hierarchy->cachedParentWorld = placement.cachedParentWorld;
				hierarchy->cachedWorld = placement.cachedWorld;
			}
		}
		std::vector<std::pair<Entity, const reflect::ComponentType*>> changed;
		for (const Field& field: fields)
		{
			const TimelineTarget& target = field.target;
			void* raw = Alive(world, target.entity) && target.component->has(world, target.entity) ? target.component->tryGetRaw(world, target.entity) : nullptr;
			if (raw == nullptr || app::scene::SameTimelineValue(target.field->get(raw), field.value))
			{
				continue;
			}
			target.field->set(raw, field.value);
			if (target.component->postSet && !std::ranges::contains(changed, std::pair(target.entity, target.component)))
			{
				changed.emplace_back(target.entity, target.component);
			}
		}
		for (const auto& [entity, component]: changed)
		{
			component->postSet(world, entity);
		}
	}

	void TimelinePreview::Show(World& world, const Entity root, const Timeline& timeline, const float time)
	{
		Restore(world);
		if (!Alive(world, root))
		{
			return;
		}
		m_root = root;
		m_scene.Take(world, root);
		app::scene::TimelineWriter writer;
		writer.Bind(world, root, timeline);
		writer.Write(world, timeline, time);
		app::scene::PoseTimelineClips(world, root, timeline, time);
		m_shown.Take(world, root);
		world.GetRegistry().ctx().insert_or_assign(app::scene::ShownOverScene{
		        .swap = [this, &world, shown = Values{}](const bool capturing) mutable
		        {
			        if (capturing)
			        {
				        shown.Take(world, m_root);
				        m_scene.Put(world);
			        }
			        else
			        {
				        shown.Put(world);
			        }
		        },
		});
	}

	void TimelinePreview::Restore(World& world)
	{
		if (Shown())
		{
			m_scene.Put(world);
			app::scene::ClearTimelineClips(world);
			m_root = {};
			world.GetRegistry().ctx().erase<app::scene::ShownOverScene>();
		}
	}

	std::vector<TimelinePreview::Change> TimelinePreview::Changes(World& world) const
	{
		std::vector<Change> changes;
		for (const Placement& placement: m_shown.placements)
		{
			if (!Alive(world, placement.entity) || !world.Has<TransformComponent>(placement.entity))
			{
				continue;
			}
			const glm::mat4 local = ecs::GetLocalTransform(world, placement.entity);
			if (local == placement.local)
			{
				continue;
			}
			glm::vec3 before[3];
			glm::vec3 after[3];
			DecomposeMirroredTRS(placement.local, before[0], before[1], before[2]);
			DecomposeMirroredTRS(local, after[0], after[1], after[2]);
			const auto* component = reflect::FindComponentType("Transform");
			constexpr std::string_view kFields[] = {"position", "euler", "scale"};
			for (std::size_t part = 0; part < std::size(kFields); ++part)
			{
				// Taking a matrix apart is not exact, so the parts left alone differ a little too.
				const glm::vec3 room = glm::max(glm::abs(before[part]), glm::vec3(1.0f)) * 1e-4f;
				if (glm::any(glm::greaterThan(glm::abs(after[part] - before[part]), room)))
				{
					changes.push_back({.target = {.entity = placement.entity, .component = component, .field = component->FindField(kFields[part])}, .before = glm::vec4(before[part], 0.0f), .after = glm::vec4(after[part], 0.0f)});
				}
			}
		}
		for (const Field& field: m_shown.fields)
		{
			const TimelineTarget& target = field.target;
			const void* raw = Alive(world, target.entity) && target.component->has(world, target.entity) ? target.component->tryGetRawConst(world, target.entity) : nullptr;
			if (raw == nullptr)
			{
				continue;
			}
			if (const reflect::FieldValue now = target.field->get(raw); !app::scene::SameTimelineValue(now, field.value))
			{
				changes.push_back({.target = target, .before = app::scene::TimelineValue(field.value), .after = app::scene::TimelineValue(now)});
			}
		}
		return changes;
	}

	bool TimelinePreview::Covers(const std::uint32_t entityId, const std::string_view component, const std::string_view field) const
	{
		if (component == "Transform")
		{
			return std::ranges::contains(m_shown.placements, Entity{entityId}, &Placement::entity);
		}
		return std::ranges::any_of(m_shown.fields, [&](const Field& shown) { return shown.target.entity.id == entityId && shown.target.component->name == component && shown.target.field->name == field; });
	}

	bool RecordKey(Timeline& timeline, const World& world, const Entity root, const float time, const TimelinePreview::Change& change)
	{
		const auto child = app::scene::TimelineChildPath(world, root, change.target.entity);
		if (!child)
		{
			return false;
		}
		const std::string& component = change.target.component->name;
		const std::string& field = change.target.field->name;
		std::int32_t index = timeline.FindTrack(*child, component, field);
		const bool added = index < 0;
		if (added)
		{
			index = static_cast<std::int32_t>(timeline.tracks.size());
			timeline.tracks.push_back({.child = *child, .component = component, .field = field, .channels = app::scene::TimelineChannels(*change.target.component, *change.target.field)});
		}
		Timeline::Track& track = timeline.tracks[static_cast<std::size_t>(index)];
		glm::vec4 value = change.after;
		if (component == "Transform" && field == "euler")
		{
			value = glm::vec4(NearestEuler(value, added ? change.before : track.Sample(time)), 0.0f);
		}
		// What it was until now is where the movement starts.
		if (added && time > Timeline::kSameTime)
		{
			track.SetKey(0.0f, change.before);
		}
		track.SetKey(time, value);
		return true;
	}

	glm::vec3 NearestEuler(const glm::vec3 euler, const glm::vec3 reference)
	{
		const auto unwind = [&](const glm::vec3 angles) { return angles + glm::round((reference - angles) / 360.0f) * 360.0f; };
		// Tipping over backwards and turning round is the other way to write the same rotation.
		const glm::vec3 first = unwind(euler);
		const glm::vec3 second = unwind({180.0f - euler.x, euler.y + 180.0f, euler.z + 180.0f});
		const auto distance = [&](const glm::vec3 angles) { return glm::dot(glm::abs(angles - reference), glm::vec3(1.0f)); };
		return distance(second) + 1e-3f < distance(first) ? second : first;
	}
} // namespace aether::editor
