#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "animation/AnimationSystem.hpp"
#include "animation/Timeline.hpp"
#include "scene/Entity.hpp"
#include "scene/reflection/Reflection.hpp"

namespace aether
{
	class ClipCatalog;
	class World;
}

namespace aether::app::scene
{
	// The field a timeline's track sets.
	struct TimelineTarget
	{
		Entity entity{};
		const reflect::ComponentType* component = nullptr; // null when the track finds nothing
		const reflect::FieldDesc* field = nullptr;

		[[nodiscard]] bool operator==(const TimelineTarget&) const = default;
	};

	// How many numbers a key of this field has, or 0 if it cannot have keys.
	[[nodiscard]] std::int32_t TimelineChannels(const reflect::ComponentType& component, const reflect::FieldDesc& field);
	// On or off, or one of a list: nothing lies between two keys.
	[[nodiscard]] bool TimelineSteps(const reflect::FieldDesc& field);

	[[nodiscard]] TimelineTarget FindTimelineTarget(const World& world, Entity root, const Timeline::Track& track);
	// How a track names `entity`. None if it is not below `root`, or another one is found first
	// under the same name.
	[[nodiscard]] std::optional<std::string> TimelineChildPath(const World& world, Entity root, Entity entity);

	// Transforms are read and written relative to the parent.
	[[nodiscard]] glm::vec4 ReadTimelineValue(World& world, const TimelineTarget& target);

	[[nodiscard]] glm::vec4 TimelineValue(const reflect::FieldValue& value);
	// For fields that can have keys; others hold more than this compares.
	[[nodiscard]] bool SameTimelineValue(const reflect::FieldValue& a, const reflect::FieldValue& b);

	// The entity a track names, which is `root` for no name. Invalid when there is none.
	[[nodiscard]] Entity FindTimelineChild(const World& world, Entity root, std::string_view child);
	// The skinned meshes of the character a clip or bone track names. Empty when it finds none.
	[[nodiscard]] std::vector<Animator> TimelineAnimators(World& world, Entity root, std::string_view child);
	// Whether the character of a bone track has that bone.
	[[nodiscard]] bool HasTimelineBone(World& world, Entity root, const Timeline::Track& track, const ClipCatalog* catalog = nullptr);
	// Lays the clips and turned bones at `time` over whatever the characters below `root` are
	// doing. The timeline moved by `moved` in the last `dt` seconds, which clip events and root
	// motion go by.
	void PoseTimelineCharacters(World& world, Entity root, const Timeline& timeline, float time, float moved = 0.0f, float dt = 0.0f, const ClipCatalog* catalog = nullptr);
	// Takes the clips and turned bones of every timeline off again.
	void ClearTimelineCharacters(World& world);

	// Writes a timeline's values onto the entities below `root`.
	class TimelineWriter
	{
	public:
		void Bind(const World& world, Entity root, const Timeline& timeline);
		void Write(World& world, const Timeline& timeline, float time);

		// One per track of the timeline it was bound to.
		[[nodiscard]] const std::vector<TimelineTarget>& Targets() const
		{
			return m_targets;
		}

	private:
		// A transform taken apart once and then kept: taking it apart again on every write would
		// let it drift, and lose the rotation whenever the scale passes through zero.
		struct Pose
		{
			Entity entity{};
			glm::mat4 local{0.0f};
			glm::vec3 position{0.0f};
			glm::vec3 euler{0.0f};
			glm::vec3 scale{1.0f};
		};

		std::vector<TimelineTarget> m_targets;
		std::vector<Pose> m_poses;
		std::vector<std::pair<Entity, const reflect::ComponentType*>> m_changed; // during Write
	};
} // namespace aether::app::scene
