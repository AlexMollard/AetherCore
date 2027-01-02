#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "animation/Timeline.hpp"
#include "editor/BonePosing.hpp"
#include "scene/Components.hpp"
#include "scene/Entity.hpp"
#include "scene/TimelineTargets.hpp"
#include "scene/reflection/Reflection.hpp"

namespace aether
{
	class ServiceContainer;
	class World;
} // namespace aether

namespace aether::editor
{
	// Gives `entity` the timeline, with a Timeline component if it has none, as one undo step.
	// False when it cannot have one.
	bool AssignTimeline(ServiceContainer& services, World& world, Entity entity, const std::string& path);
	// The same for the events of its animations, in its Animation Events component.
	bool SetAnimationEvents(ServiceContainer& services, World& world, Entity entity, std::vector<AnimationEvent> events);

	// Shows a moment of a timeline in the edited scene without it becoming part of the scene: what
	// was there comes back with Restore, and scene captures see that meanwhile.
	class TimelinePreview
	{
	public:
		struct Change
		{
			app::scene::TimelineTarget target;
			glm::vec4 before{0.0f};
			glm::vec4 after{0.0f};
		};

		void Show(World& world, Entity root, const Timeline& timeline, float time);
		void Restore(World& world);

		[[nodiscard]] bool Shown() const
		{
			return m_root.IsValid();
		}

		// What was edited on the root and its children since Show.
		[[nodiscard]] std::vector<Change> Changes(World& world) const;
		// Whether an edit of this field would be among the changes.
		[[nodiscard]] bool Covers(std::uint32_t entityId, std::string_view component, std::string_view field) const;

	private:
		struct Field
		{
			app::scene::TimelineTarget target;
			reflect::FieldValue value;
		};
		struct Placement
		{
			Entity entity{};
			glm::mat4 world{1.0f};
			glm::mat4 local{1.0f};
			glm::mat4 cachedLocal{1.0f};
			glm::mat4 cachedParentWorld{0.0f};
			glm::mat4 cachedWorld{0.0f};
		};
		// Everything that can have keys on an entity and its children, parents first.
		struct Values
		{
			std::vector<Placement> placements;
			std::vector<Field> fields;

			void Take(World& world, Entity root);
			void Put(World& world) const;
		};

		Entity m_root{};
		Values m_scene;
		Values m_shown;
	};

	// Makes the change a key at `time`, on a new track if need be. False when no track can name the
	// entity, because another one is found first under the same name.
	bool RecordKey(Timeline& timeline, const World& world, Entity root, float time, const TimelinePreview::Change& change);

	// The entity whose tracks reach the whole character: an imported model's parts are children of
	// one entity, and clicking the character selects a part.
	[[nodiscard]] Entity CharacterOf(World& world, Entity root, Entity entity);
	// The nodes that bend a skin. `joints` may name one more than once.
	[[nodiscard]] std::vector<BonePosing::Bone> BonesOf(std::span<const std::string> names, std::span<const std::int32_t> parents, std::span<const std::uint32_t> joints, std::span<const glm::mat4> nodeWorld, const glm::mat4& toWorld);
	// The character's bones as it stands now, in the world; empty for anything without a skeleton.
	[[nodiscard]] std::vector<BonePosing::Bone> SkeletonOf(World& world, Entity character);
	// Turns a bone further, in its own axes, as a key at `time`, on a new track if need be.
	void TurnBone(Timeline& timeline, const std::string& child, const std::string& bone, float time, const glm::quat& turn);

	// Whether MoveBone can: hands, feet, elbows and knees, told by the names of hands and feet.
	[[nodiscard]] bool CanMoveBone(const std::vector<BonePosing::Bone>& bones, const std::string& bone);
	// The turns that bring a hand or foot to `target`, as far as its arm or leg reaches, or that swing
	// an elbow or knee towards it while the hand or foot stays. Empty for any other bone. A foot keeps
	// its angle to the ground and a hand follows its forearm. `facing` is where the character looks,
	// for a limb that is straight and so shows no way to bend.
	[[nodiscard]] std::vector<BonePosing::Turn> MoveBone(const std::vector<BonePosing::Bone>& bones, const std::string& bone, const glm::vec3& target, const glm::vec3& facing);

	// The same rotation as `euler` in the numbers closest to `reference`, so that turning on past
	// 180 degrees does not come out as turning back.
	[[nodiscard]] glm::vec3 NearestEuler(glm::vec3 euler, glm::vec3 reference);
} // namespace aether::editor
