#pragma once

#include "assets/GltfAsset.hpp"
#include "assets/ModelPose.hpp"
#include "scene/Components.hpp"

namespace aether::assets
{
	// Evaluate an animator's current clocks; omit procedural globals for an IK input pose.
	[[nodiscard]] inline Expected<ModelPose> EvaluateAnimationStatePose(const GltfAsset& asset, const SkinnedMeshComponent& state, std::span<const JointPoseOverride> overrides = {})
	{
		const std::optional<std::uint32_t> clip = asset.animations.empty() ? std::nullopt : std::optional(state.clipIndex);
		// AnimationSystem already advances looping clocks. Rewrapping here changes an
		// exact end key or explicit SetTime relative to the native shader's current pose.
		return EvaluateModelPose(asset, clip, state.animTime, false, state.blends, PosedJointOffsets(state), overrides, state.rootOffset);
	}
} // namespace aether::assets
