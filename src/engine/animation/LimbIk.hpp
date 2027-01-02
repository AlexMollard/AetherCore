#pragma once

#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace aether
{
	// How far to turn a limb's two bones, in the space its joints were given in. `lower` is the whole
	// turn of the lower bone, the upper bone's included.
	struct LimbTurn
	{
		glm::quat upper{1.0f, 0.0f, 0.0f, 0.0f};
		glm::quat lower{1.0f, 0.0f, 0.0f, 0.0f};
	};

	namespace limb_ik
	{
		[[nodiscard]] inline glm::vec3 Direction(const glm::vec3& v, const glm::vec3& otherwise)
		{
			const float length = glm::length(v);
			return length > 1e-6f ? v / length : otherwise;
		}

		[[nodiscard]] inline glm::vec3 Across(const glm::vec3& v, const glm::vec3& direction)
		{
			return v - direction * glm::dot(v, direction);
		}
	} // namespace limb_ik

	// Brings the end of a limb (shoulder, elbow, hand) to `target`, or as close as it reaches. The
	// elbow stays on its side; one that is straight bends towards `bend`.
	[[nodiscard]] inline LimbTurn ReachLimb(const glm::vec3& root, const glm::vec3& joint, const glm::vec3& end, const glm::vec3& target, const glm::vec3& bend)
	{
		const glm::vec3 first = joint - root;
		const glm::vec3 second = end - joint;
		const float upper = glm::length(first);
		const float lower = glm::length(second);
		const float shorter = std::min(upper, lower);
		if (shorter < 1e-6f)
		{
			return {};
		}
		const glm::vec3 from = limb_ik::Direction(end - root, first / upper);
		const glm::vec3 to = limb_ik::Direction(target - root, from);
		// Never quite straight, so that a limb pulled too far still knows which way it bends.
		const float reach = std::clamp(glm::distance(target, root), std::abs(upper - lower) + shorter * 0.002f, (upper + lower) * 0.998f);

		const glm::quat swing(from, to);
		const glm::vec3 carried = swing * first;
		glm::vec3 side = limb_ik::Across(carried, to);
		if (glm::length(side) < shorter * 0.05f)
		{
			side = limb_ik::Across(bend, to);
			if (glm::length(side) < 1e-3f)
			{
				side = limb_ik::Across(std::abs(to.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f), to);
			}
		}
		const float along = (upper * upper - lower * lower + reach * reach) / (2.0f * reach);
		const glm::vec3 moved = to * along + glm::normalize(side) * std::sqrt(std::max(upper * upper - along * along, 0.0f));

		LimbTurn turn;
		turn.upper = glm::normalize(glm::quat(carried / upper, glm::normalize(moved)) * swing);
		turn.lower = glm::normalize(glm::quat(turn.upper * second / lower, glm::normalize(to * reach - moved)) * turn.upper);
		return turn;
	}

	// Swings the elbow round the line from shoulder to hand, towards `target`. A straight limb has
	// nothing to swing.
	[[nodiscard]] inline LimbTurn SwingLimb(const glm::vec3& root, const glm::vec3& joint, const glm::vec3& end, const glm::vec3& target)
	{
		const glm::vec3 axis = limb_ik::Direction(end - root, glm::vec3(0.0f));
		const glm::vec3 from = limb_ik::Across(joint - root, axis);
		const glm::vec3 to = limb_ik::Across(target - root, axis);
		const float least = glm::distance(joint, root) * 1e-3f;
		if (axis == glm::vec3(0.0f) || glm::length(from) <= least || glm::length(to) <= least)
		{
			return {};
		}
		const glm::quat turn = glm::angleAxis(std::atan2(glm::dot(glm::cross(from, to), axis), glm::dot(from, to)), axis);
		return {.upper = turn, .lower = turn};
	}
} // namespace aether
