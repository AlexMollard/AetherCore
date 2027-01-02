#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "animation/AnimationBlend.hpp"
#include "utils/Expected.hpp"

namespace aether { struct JointRotationOffset; struct JointPoseOverride; }

namespace aether::assets
{
	struct GltfAsset;

	struct ModelPose
	{
		std::vector<glm::mat4> nodeWorld;
		std::vector<std::vector<glm::mat4>> skins;
		std::vector<std::vector<float>> morphWeights;
	};

	// Model-space node transforms and global-joint * inverse-bind skin palettes. Blends are sampled
	// at their exact times: AnimationSystem has already wrapped them.
	[[nodiscard]] Expected<ModelPose> EvaluateModelPose(const GltfAsset& asset, std::optional<std::uint32_t> clip = {}, float time = 0.0f, bool looping = true, std::span<const AnimationBlend> blends = {}, std::span<const JointRotationOffset> offsets = {}, std::span<const JointPoseOverride> overrides = {}, const RootTranslationOffset& rootOffset = {});
} // namespace aether::assets
