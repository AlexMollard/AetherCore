#include "scene/TimelineTargets.hpp"

#include <algorithm>
#include <cmath>
#include <ranges>

#include <glm/gtc/quaternion.hpp>

#include "animation/ClipCatalog.hpp"
#include "scene/Components.hpp"
#include "scene/TransformEdit.hpp"
#include "scene/TransformUtils.hpp"
#include "scene/World.hpp"

namespace aether::app::scene
{
	namespace
	{
		using reflect::FieldType;

		[[nodiscard]] bool IsTransform(const reflect::ComponentType& component)
		{
			return component.name == "Transform";
		}

		[[nodiscard]] bool Alive(const World& world, Entity entity)
		{
			return entity.IsValid() && world.GetRegistry().valid(World::ToEntt(entity));
		}

		[[nodiscard]] Entity FindChild(const World& world, Entity root, std::string_view path)
		{
			Entity entity = root;
			for (const auto part: path | std::views::split('/'))
			{
				const std::string_view name(part.begin(), part.end());
				const auto* hierarchy = world.TryGet<HierarchyComponent>(entity);
				if (hierarchy == nullptr)
				{
					return {};
				}
				const auto found = std::ranges::find_if(hierarchy->children,
				        [&](const Entity child)
				        {
					        const auto* component = world.TryGet<NameComponent>(child);
					        return component != nullptr && component->name == name;
				        });
				if (found == hierarchy->children.end())
				{
					return {};
				}
				entity = *found;
			}
			return entity;
		}
	} // namespace

	std::int32_t TimelineChannels(const reflect::ComponentType& component, const reflect::FieldDesc& field)
	{
		// A timeline that animated its own component would be moving its own clock.
		if ((!field.meta.serialize && !IsTransform(component)) || component.name == "Timeline")
		{
			return 0;
		}
		switch (field.type)
		{
			case FieldType::Float:
			case FieldType::Int:
			case FieldType::UInt:
			case FieldType::Bool:
			case FieldType::Enum:
				return 1;
			case FieldType::Vec2:
				return 2;
			case FieldType::Vec3:
			case FieldType::Color3:
				return 3;
			case FieldType::Vec4:
			case FieldType::Color4:
				return 4;
			case FieldType::String:
			case FieldType::EntityRef:
			case FieldType::List:
				return 0;
		}
		return 0;
	}

	bool TimelineSteps(const reflect::FieldDesc& field)
	{
		return field.type == FieldType::Bool || field.type == FieldType::Enum;
	}

	TimelineTarget FindTimelineTarget(const World& world, Entity root, const Timeline::Track& track)
	{
		const Entity entity = FindTimelineChild(world, root, track.child);
		const auto* component = reflect::FindComponentType(track.component);
		if (!entity.IsValid() || component == nullptr || !component->has(world, entity))
		{
			return {};
		}
		const auto* field = component->FindField(track.field);
		if (field == nullptr || TimelineChannels(*component, *field) != track.channels)
		{
			return {};
		}
		return {.entity = entity, .component = component, .field = field};
	}

	std::optional<std::string> TimelineChildPath(const World& world, Entity root, Entity entity)
	{
		std::string path;
		for (Entity current = entity; current != root;)
		{
			const auto* hierarchy = world.TryGet<HierarchyComponent>(current);
			const auto* name = world.TryGet<NameComponent>(current);
			if (hierarchy == nullptr || name == nullptr || !hierarchy->parent.IsValid())
			{
				return std::nullopt;
			}
			path = path.empty() ? name->name : name->name + '/' + path;
			current = hierarchy->parent;
		}
		if (entity != root && FindChild(world, root, path) != entity)
		{
			return std::nullopt;
		}
		return path;
	}

	glm::vec4 ReadTimelineValue(World& world, const TimelineTarget& target)
	{
		if (IsTransform(*target.component))
		{
			glm::vec3 position, euler, scale;
			DecomposeMirroredTRS(ecs::GetLocalTransform(world, target.entity), position, euler, scale);
			return glm::vec4(target.field->name == "position" ? position : target.field->name == "euler" ? euler : scale, 0.0f);
		}
		return TimelineValue(target.field->get(target.component->tryGetRawConst(world, target.entity)));
	}

	glm::vec4 TimelineValue(const reflect::FieldValue& value)
	{
		switch (value.type)
		{
			case FieldType::Float:
			case FieldType::Int:
			case FieldType::UInt:
				return {static_cast<float>(value.num), 0.0f, 0.0f, 0.0f};
			case FieldType::Bool:
				return {value.boolean ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f};
			case FieldType::Enum:
				return {static_cast<float>(value.enumValue), 0.0f, 0.0f, 0.0f};
			case FieldType::Vec2:
			case FieldType::Vec3:
			case FieldType::Vec4:
			case FieldType::Color3:
			case FieldType::Color4:
				return value.vec;
			case FieldType::String:
			case FieldType::EntityRef:
			case FieldType::List:
				break;
		}
		return glm::vec4(0.0f);
	}

	bool SameTimelineValue(const reflect::FieldValue& a, const reflect::FieldValue& b)
	{
		return a.num == b.num && a.boolean == b.boolean && a.enumValue == b.enumValue && a.vec == b.vec;
	}

	Entity FindTimelineChild(const World& world, Entity root, std::string_view child)
	{
		const Entity entity = child.empty() ? root : FindChild(world, root, child);
		return Alive(world, entity) ? entity : Entity{};
	}

	std::vector<Animator> TimelineAnimators(World& world, Entity root, std::string_view child)
	{
		const Entity entity = FindTimelineChild(world, root, child);
		return entity.IsValid() ? AnimatorsOf(world, entity) : std::vector<Animator>{};
	}

	bool HasTimelineBone(World& world, Entity root, const Timeline::Track& track, const ClipCatalog* catalog)
	{
		return track.IsBone() && std::ranges::any_of(TimelineAnimators(world, root, track.child), [&](const Animator& animator) { return ClipSource(*animator.smc, animator.entity, catalog).FindNode(track.field).has_value(); });
	}

	void PoseTimelineCharacters(World& world, Entity root, const Timeline& timeline, float time, float moved, float dt, const ClipCatalog* catalog)
	{
		for (const Timeline::ClipTrack& track: timeline.clipTracks)
		{
			const auto poses = track.Sample(time);
			if (poses.empty())
			{
				continue;
			}
			for (const Animator& animator: TimelineAnimators(world, root, track.child))
			{
				const ClipSource source(*animator.smc, animator.entity, catalog);
				for (const Timeline::ClipTrack::Pose& pose: poses)
				{
					const Timeline::Clip& clip = track.clips[pose.clip];
					const std::uint32_t index = source.FindClip(clip.name);
					if (index == ClipSource::kNoClip)
					{
						continue;
					}
					// AnimationSystem moves the clock on, so it starts where the last frame left it.
					// shortcut: a clip's last part of a frame is skipped, matters once an event sits right at its end
					const float step = (time - std::clamp(time - moved, clip.time, clip.End())) * clip.speed;
					const float duration = source.Duration(index);
					const bool repeats = duration > 0.0f && clip.from + clip.seconds * clip.speed > duration + Timeline::kSameTime;
					const float start = pose.time - step;
					animator.smc->blends.push_back({.clipIndex = index,
					        .time = repeats ? std::fmod(start, duration) : start,
					        .weight = pose.weight,
					        .targetWeight = pose.weight,
					        .speed = dt > 0.0f ? step / dt : 0.0f,
					        .layer = AnimationBlend::kTimeline,
					        .looping = repeats});
				}
			}
		}
		for (const Timeline::Track& track: timeline.tracks)
		{
			if (!track.IsBone())
			{
				continue;
			}
			const glm::quat turn = glm::quat_cast(ComposeTransform({}, glm::vec3(track.Sample(time)), glm::vec3(1.0f)));
			// shortcut: bones are found by name every frame, keep their numbers once crowds are posed like this
			for (const Animator& animator: TimelineAnimators(world, root, track.child))
			{
				if (const auto node = ClipSource(*animator.smc, animator.entity, catalog).FindNode(track.field))
				{
					animator.smc->timelineOffsets.push_back({.node = *node, .rotation = turn});
				}
			}
		}
	}

	void ClearTimelineCharacters(World& world)
	{
		for (const auto entity: world.View<SkinnedMeshComponent>())
		{
			auto& smc = world.Get<SkinnedMeshComponent>(World::FromEntt(entity));
			std::erase_if(smc.blends, [](const AnimationBlend& blend) { return blend.layer == AnimationBlend::kTimeline; });
			smc.timelineOffsets.clear();
		}
	}

	void TimelineWriter::Bind(const World& world, Entity root, const Timeline& timeline)
	{
		m_targets.clear();
		m_poses.clear();
		for (const Timeline::Track& track: timeline.tracks)
		{
			const TimelineTarget& target = m_targets.emplace_back(FindTimelineTarget(world, root, track));
			if (target.component != nullptr && IsTransform(*target.component) && !std::ranges::contains(m_poses, target.entity, &Pose::entity))
			{
				m_poses.push_back({.entity = target.entity});
			}
		}
	}

	void TimelineWriter::Write(World& world, const Timeline& timeline, float time)
	{
		const auto usable = [&](const TimelineTarget& target) { return target.component != nullptr && Alive(world, target.entity) && target.component->has(world, target.entity); };
		for (Pose& pose: m_poses)
		{
			if (!Alive(world, pose.entity) || !world.Has<TransformComponent>(pose.entity))
			{
				continue;
			}
			if (const glm::mat4 local = ecs::GetLocalTransform(world, pose.entity); local != pose.local)
			{
				DecomposeMirroredTRS(local, pose.position, pose.euler, pose.scale);
			}
			for (std::size_t index = 0; index < m_targets.size(); ++index)
			{
				const TimelineTarget& target = m_targets[index];
				if (target.entity == pose.entity && target.component != nullptr && IsTransform(*target.component))
				{
					(target.field->name == "position" ? pose.position : target.field->name == "euler" ? pose.euler : pose.scale) = glm::vec3(timeline.tracks[index].Sample(time));
				}
			}
			pose.local = ComposeTransform(pose.position, pose.euler, pose.scale);
			ecs::SetLocalTransform(world, pose.entity, pose.local);
		}
		for (std::size_t index = 0; index < m_targets.size(); ++index)
		{
			const TimelineTarget& target = m_targets[index];
			if (!usable(target) || IsTransform(*target.component))
			{
				continue;
			}
			void* component = target.component->tryGetRaw(world, target.entity);
			const glm::vec4 sample = timeline.tracks[index].Sample(time, TimelineSteps(*target.field));
			reflect::FieldValue value = target.field->get(component);
			switch (value.type)
			{
				case FieldType::Float:
					value.num = sample.x;
					break;
				case FieldType::Int:
					value.num = std::round(sample.x);
					break;
				case FieldType::UInt:
					value.num = std::max(0.0f, std::round(sample.x));
					break;
				case FieldType::Bool:
					value.boolean = sample.x != 0.0f;
					break;
				case FieldType::Enum:
					value.enumValue = static_cast<int>(sample.x);
					break;
				case FieldType::Vec2:
				case FieldType::Vec3:
				case FieldType::Vec4:
				case FieldType::Color3:
				case FieldType::Color4:
					value.vec = sample;
					break;
				case FieldType::String:
				case FieldType::EntityRef:
				case FieldType::List:
					continue;
			}
			// Setting may cost a rebuild of a physics body, so not while a key holds.
			if (!SameTimelineValue(value, target.field->get(component)))
			{
				target.field->set(component, value);
				if (target.component->postSet && !std::ranges::contains(m_changed, std::pair(target.entity, target.component)))
				{
					m_changed.emplace_back(target.entity, target.component);
				}
			}
		}
		for (const auto& [entity, component]: m_changed)
		{
			component->postSet(world, entity);
		}
		m_changed.clear();
	}
} // namespace aether::app::scene
