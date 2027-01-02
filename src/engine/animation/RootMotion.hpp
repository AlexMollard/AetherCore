#pragma once

#include <glm/glm.hpp>

#include "animation/AnimationBlend.hpp"

namespace aether
{
	class ClipSource;
	struct SkinnedMeshComponent;

	// Root motion is the ground a clip covers: the horizontal movement of the topmost joint that
	// ends the clip somewhere other than where it started. Bobbing and turning stay in the pose.

	// Model-space ground covered by the next `dt` seconds of the animator's clips, mixed by weight.
	// Call before AdvanceAnimation.
	[[nodiscard]] glm::vec3 RootMotionDelta(const ClipSource& source, const SkinnedMeshComponent& smc, float dt);

	// What to add to the pose at the animator's current clocks so that the ground already reported
	// by RootMotionDelta does not show twice.
	[[nodiscard]] RootTranslationOffset RootMotionOffset(const ClipSource& source, const SkinnedMeshComponent& smc);
} // namespace aether
