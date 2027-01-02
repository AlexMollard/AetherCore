#include "editor/TimelineEditing.hpp"

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <utility>

#include <nlohmann/json.hpp>

#include "animation/AnimationDatabase.hpp"
#include "animation/AnimationSystem.hpp"
#include "animation/LimbIk.hpp"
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
		app::scene::PoseTimelineCharacters(world, root, timeline, time);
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
			app::scene::ClearTimelineCharacters(world);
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

	Entity CharacterOf(World& world, const Entity root, const Entity entity)
	{
		const auto* part = world.TryGet<SkinnedMeshComponent>(entity);
		const auto* hierarchy = world.TryGet<HierarchyComponent>(entity);
		if (entity == root || part == nullptr || hierarchy == nullptr || !Alive(world, hierarchy->parent))
		{
			return entity;
		}
		// The parts of one model stand on the same spot; two characters in a room do not.
		const auto& place = world.Get<TransformComponent>(entity).localToWorld;
		const auto parts = AnimatorsOf(world, hierarchy->parent);
		const bool whole = std::ranges::all_of(parts, [&](const Animator& other) { return other.smc->animDb == part->animDb && world.Get<TransformComponent>(other.entity).localToWorld == place; });
		return whole ? hierarchy->parent : entity;
	}

	std::vector<BonePosing::Bone> BonesOf(const std::span<const std::string> names, const std::span<const std::int32_t> parents, const std::span<const std::uint32_t> joints, const std::span<const glm::mat4> nodeWorld, const glm::mat4& toWorld)
	{
		const std::size_t count = std::min({names.size(), parents.size(), nodeWorld.size()});
		std::vector<std::int32_t> boneOf(count, -1);
		std::vector<std::size_t> nodes;
		for (const std::uint32_t joint: joints)
		{
			if (joint < count && boneOf[joint] < 0 && !names[joint].empty())
			{
				boneOf[joint] = static_cast<std::int32_t>(nodes.size());
				nodes.push_back(joint);
			}
		}
		std::vector<BonePosing::Bone> bones;
		for (const std::size_t node: nodes)
		{
			std::int32_t parent = parents[node];
			while (parent >= 0 && static_cast<std::size_t>(parent) < count && boneOf[static_cast<std::size_t>(parent)] < 0)
			{
				parent = parents[static_cast<std::size_t>(parent)];
			}
			bones.push_back({.name = names[node], .parent = parent >= 0 && static_cast<std::size_t>(parent) < count ? boneOf[static_cast<std::size_t>(parent)] : -1, .world = toWorld * nodeWorld[node]});
		}
		return bones;
	}

	void TurnBone(Timeline& timeline, const std::string& child, const std::string& bone, const float time, const glm::quat& turn)
	{
		std::int32_t index = timeline.FindTrack(child, Timeline::kBone, bone);
		if (index < 0)
		{
			index = static_cast<std::int32_t>(timeline.tracks.size());
			timeline.tracks.push_back({.child = child, .component = std::string(Timeline::kBone), .field = bone, .channels = 3});
			// Where the animation has it is where the movement starts.
			timeline.tracks.back().SetKey(0.0f, glm::vec4(0.0f));
		}
		Timeline::Track& track = timeline.tracks[static_cast<std::size_t>(index)];
		const glm::vec3 before(track.Sample(time));
		glm::vec3 position;
		glm::vec3 euler;
		glm::vec3 scale;
		DecomposeTRS(ComposeTransform({}, before, glm::vec3(1.0f)) * glm::mat4_cast(glm::normalize(turn)), position, euler, scale);
		track.SetKey(time, glm::vec4(NearestEuler(euler, before), 0.0f));
	}

	std::vector<BonePosing::Bone> SkeletonOf(World& world, const Entity character)
	{
		const auto animators = AnimatorsOf(world, character);
		const AnimationDatabase* db = animators.empty() ? nullptr : animators.front().smc->animDb;
		if (db == nullptr || !db->IsAlive())
		{
			return {};
		}
		const auto pose = db->SampleNodeWorld(*animators.front().smc);
		return pose ? BonesOf(db->GetNodeNames(), db->GetNodeParents(), db->GetSkinJoints(), *pose, world.Get<TransformComponent>(animators.front().entity).localToWorld) : std::vector<BonePosing::Bone>{};
	}

	namespace
	{
		[[nodiscard]] bool Names(const std::string_view name, const std::initializer_list<std::string_view> words)
		{
			return std::ranges::any_of(words, [&](const std::string_view word) { return !std::ranges::search(name, word, [](const unsigned char a, const unsigned char b) { return std::tolower(a) == b; }).empty(); });
		}

		// An arm or leg, as places among the bones.
		struct Limb
		{
			std::int32_t upper = -1;
			std::int32_t middle = -1;
			std::int32_t end = -1;
			bool leg = false;
		};

		// The arm or leg that ends in this bone. A foot that hangs from the root instead of its leg, as
		// on rigs exported with their controls, has none.
		[[nodiscard]] std::optional<Limb> LimbEndingIn(const std::vector<BonePosing::Bone>& bones, const std::int32_t end)
		{
			const auto at = [&](const std::int32_t index) -> const BonePosing::Bone& { return bones[static_cast<std::size_t>(index)]; };
			const auto ends = [&](const std::int32_t index) { return Names(at(index).name, {"hand", "palm", "wrist", "foot", "ankle", "paw", "hoof"}); };
			const auto above = [&](std::int32_t index)
			{
				index = at(index).parent;
				while (index >= 0 && Names(at(index).name, {"twist", "roll"}))
				{
					index = at(index).parent;
				}
				return index;
			};
			// Fingers often have "hand" in their names too, and hang from one.
			if (!ends(end) || at(end).parent < 0 || ends(at(end).parent))
			{
				return std::nullopt;
			}
			const std::int32_t middle = above(end);
			const std::int32_t upper = middle >= 0 ? above(middle) : -1;
			if (upper < 0 || at(upper).parent < 0)
			{
				return std::nullopt;
			}
			return Limb{.upper = upper, .middle = middle, .end = end, .leg = Names(at(end).name, {"foot", "ankle", "paw", "hoof"})};
		}

		// The arm or leg whose end or middle this bone is.
		[[nodiscard]] std::optional<Limb> LimbOf(const std::vector<BonePosing::Bone>& bones, const std::string& bone)
		{
			for (std::size_t index = 0; index < bones.size(); ++index)
			{
				const auto limb = LimbEndingIn(bones, static_cast<std::int32_t>(index));
				if (limb && (bones[index].name == bone || bones[static_cast<std::size_t>(limb->middle)].name == bone))
				{
					return limb;
				}
			}
			return std::nullopt;
		}
	} // namespace

	bool CanMoveBone(const std::vector<BonePosing::Bone>& bones, const std::string& bone)
	{
		return LimbOf(bones, bone).has_value();
	}

	std::vector<BonePosing::Turn> MoveBone(const std::vector<BonePosing::Bone>& bones, const std::string& bone, const glm::vec3& target, const glm::vec3& facing)
	{
		const auto limb = LimbOf(bones, bone);
		if (!limb)
		{
			return {};
		}
		// Some models look the other way along their axis; their toes tell.
		float sense = 0.0f;
		for (const BonePosing::Bone& toe: bones)
		{
			if (toe.parent >= 0 && Names(toe.name, {"toe", "ball"}) && Names(bones[static_cast<std::size_t>(toe.parent)].name, {"foot", "ankle"}))
			{
				sense += glm::dot(glm::vec3(toe.world[3] - bones[static_cast<std::size_t>(toe.parent)].world[3]), facing);
			}
		}
		const glm::vec3 forward = sense < 0.0f ? -facing : facing;

		const BonePosing::Bone& upper = bones[static_cast<std::size_t>(limb->upper)];
		const BonePosing::Bone& middle = bones[static_cast<std::size_t>(limb->middle)];
		const BonePosing::Bone& end = bones[static_cast<std::size_t>(limb->end)];
		const bool swing = bone == middle.name;
		const glm::vec3 root(upper.world[3]);
		const glm::vec3 joint(middle.world[3]);
		const glm::vec3 tip(end.world[3]);
		const LimbTurn turn = swing ? SwingLimb(root, joint, tip, target) : ReachLimb(root, joint, tip, target, limb->leg ? forward : -forward);

		// A turn in the world, made one in the bone's own axes once what it hangs from has turned.
		const auto own = [](const BonePosing::Bone& turned, const glm::quat& above, const glm::quat& whole)
		{
			const glm::mat3 axes(glm::normalize(glm::vec3(turned.world[0])), glm::normalize(glm::vec3(turned.world[1])), glm::normalize(glm::vec3(turned.world[2])));
			return BonePosing::Turn{.bone = turned.name, .turn = glm::normalize(glm::quat_cast(glm::inverse(glm::mat3_cast(above) * axes) * (glm::mat3_cast(whole) * axes)))};
		};
		const glm::quat none(1.0f, 0.0f, 0.0f, 0.0f);
		std::vector<BonePosing::Turn> turns{own(upper, none, turn.upper), own(middle, turn.upper, turn.lower)};
		if (limb->leg || swing)
		{
			turns.push_back(own(end, turn.lower, none));
		}
		return turns;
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
