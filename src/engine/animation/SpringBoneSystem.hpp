#pragma once

#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "assets/GltfAsset.hpp"
#include "scene/Components.hpp"
#include "scene/System.hpp"
#include "utils/FrameWorkers.hpp"

namespace aether
{
	struct SpringBoneState
	{
		// One per SpringRig bone, world space, as of the last simulated step and the one before.
		std::vector<glm::vec3> tails;
		std::vector<glm::vec3> previousTails;
		std::vector<glm::quat> turns;
		std::vector<glm::quat> previousTurns;
		std::vector<glm::mat4> centers; // as of the last step; unused without a center

		std::vector<glm::mat4> pose; // the clip's, world space, last frame
		glm::vec3 origin{0.0f};
		float pending = 0.0f; // time not simulated yet, under one step
		glm::vec3 travel{0.0f}; // recent movement, and the time it took
		float travelTime = 0.0f;
	};

	// Turns every constrained bone in `pose` (model space, indexed by node) and carries its children
	// along. `restRotations` is each node's local rest rotation. Returns the turns it added.
	[[nodiscard]] std::vector<JointRotationOffset> ApplyNodeConstraints(std::span<const assets::NodeConstraint> constraints, std::span<const std::int32_t> parents, std::span<const glm::quat> restRotations, std::vector<glm::mat4>& pose);

	// One frame of the VRM spring-bone model. `pose` is the clip's pose in model space, indexed by
	// node; the result turns each swinging bone on top of it. Simulates in fixed 60 Hz steps, so hair
	// hangs the same at any frame rate and uneven frames do not shake it.
	[[nodiscard]] std::vector<JointRotationOffset> StepSpringBones(const assets::SpringRig& rig, std::span<const std::int32_t> parents, std::vector<glm::mat4> pose, const glm::mat4& modelToWorld, float dt, SpringBoneState& state);

	// Swings the hair, skirts and sleeves of any model that carries spring bones, over any clip,
	// after applying its node constraints.
	// Runs after AnimationSystem. The primitives of one character share one simulation.
	class SpringBoneSystem : public System
	{
	public:
		[[nodiscard]] const char* GetName() const override
		{
			return "SpringBoneSystem";
		}

		void Update(World& world, float dt) override;

	private:
		std::unordered_map<std::uint32_t, SpringBoneState> m_states; // by character root
		utils::FrameWorkers m_workers;
	};
} // namespace aether
