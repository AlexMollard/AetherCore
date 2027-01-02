#include "assets/ModelPose.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include "assets/GltfAsset.hpp"
#include "scene/Components.hpp"
#include "animation/PoseOverrides.hpp"

namespace aether::assets
{
	namespace
	{
		bool Finite(const glm::vec4& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) && std::isfinite(value.w);
		}

		bool Finite(const glm::mat4& value)
		{
			return Finite(value[0]) && Finite(value[1]) && Finite(value[2]) && Finite(value[3]);
		}

		glm::vec4 NormalizeRotation(const glm::vec4& value)
		{
			// Scale first so large finite quaternions cannot overflow the length calculation.
			const float magnitude = std::max({std::abs(value.x), std::abs(value.y), std::abs(value.z), std::abs(value.w)});
			return magnitude == 0.0f ? glm::vec4{0.0f, 0.0f, 0.0f, 1.0f} : glm::normalize(value / magnitude);
		}

		glm::vec4 BlendRotation(const glm::vec4& from, const glm::vec4& to, float weight)
		{
			return NormalizeRotation(glm::mix(from, glm::dot(from, to) < 0.0f ? -to : to, weight));
		}

		glm::vec4 Sample(const GltfAnimationChannel& channel, float time)
		{
			const bool cubic = channel.interpolation == GltfInterpolation::CubicSpline;
			const auto valueAt = [&channel, cubic](std::size_t index)
			{
				return channel.values[cubic ? index * 3 + 1 : index];
			};
			if (time <= channel.times.front())
			{
				return valueAt(0);
			}
			if (time >= channel.times.back())
			{
				return valueAt(channel.times.size() - 1);
			}
			const auto hi = static_cast<std::size_t>(std::upper_bound(channel.times.begin(), channel.times.end(), time) - channel.times.begin());
			const auto lo = hi - 1;
			const glm::vec4 start = valueAt(lo);
			glm::vec4 end = valueAt(hi);
			if (channel.interpolation == GltfInterpolation::Step)
			{
				return start;
			}
			const float duration = channel.times[hi] - channel.times[lo];
			const float alpha = (time - channel.times[lo]) / duration;
			if (cubic)
			{
				const float squared = alpha * alpha;
				const float cubed = squared * alpha;
				return (2.0f * cubed - 3.0f * squared + 1.0f) * start + (cubed - 2.0f * squared + alpha) * duration * channel.values[lo * 3 + 2] + (-2.0f * cubed + 3.0f * squared) * end + (cubed - squared) * duration * channel.values[hi * 3];
			}
			if (channel.path == GltfAnimationPath::Rotation && glm::dot(start, end) < 0.0f)
			{
				end = -end;
			}
			return glm::mix(start, end, alpha);
		}

		float SampleMorphWeight(const GltfAnimationChannel& channel, float time, std::size_t target)
		{
			const auto factor = channel.interpolation == GltfInterpolation::CubicSpline ? 3u : 1u;
			const auto stride = static_cast<std::size_t>(channel.morphTargetCount);
			const auto valueAt = [&channel, factor, stride, target](std::size_t key, std::size_t cubicElement)
			{
				return channel.values[(key * factor + cubicElement) * stride + target].x;
			};
			if (time <= channel.times.front())
			{
				return valueAt(0, factor == 3u ? 1u : 0u);
			}
			if (time >= channel.times.back())
			{
				return valueAt(channel.times.size() - 1, factor == 3u ? 1u : 0u);
			}
			const auto hi = static_cast<std::size_t>(std::upper_bound(channel.times.begin(), channel.times.end(), time) - channel.times.begin());
			const auto lo = hi - 1;
			const float start = valueAt(lo, factor == 3u ? 1u : 0u);
			if (channel.interpolation == GltfInterpolation::Step)
			{
				return start;
			}
			const float end = valueAt(hi, factor == 3u ? 1u : 0u);
			const float duration = channel.times[hi] - channel.times[lo];
			const float alpha = (time - channel.times[lo]) / duration;
			if (factor == 3u)
			{
				const float squared = alpha * alpha;
				const float cubed = squared * alpha;
				return (2.0f * cubed - 3.0f * squared + 1.0f) * start + (cubed - 2.0f * squared + alpha) * duration * valueAt(lo, 2u)
				        + (-2.0f * cubed + 3.0f * squared) * end + (cubed - squared) * duration * valueAt(hi, 0u);
			}
			return glm::mix(start, end, alpha);
		}
	} // namespace

	Expected<ModelPose> EvaluateModelPose(const GltfAsset& asset, std::optional<std::uint32_t> clip, float time, bool looping, std::span<const AnimationBlend> blends, std::span<const JointRotationOffset> offsets, std::span<const JointPoseOverride> overrides, const RootTranslationOffset& rootOffset)
	{
		const auto& animations = asset.animations;
		if (!std::isfinite(time) || asset.nodes.size() > std::numeric_limits<std::uint32_t>::max() || asset.skins.size() > std::numeric_limits<std::uint32_t>::max())
		{
			AE_UNEXPECTED(AetherError::Asset("Model pose has a non-finite time or unsupported node/skin count"));
		}
		if (clip && *clip >= animations.size())
		{
			AE_UNEXPECTED(AetherError::Asset("Model pose animation clip index is out of range"));
		}
		for (const AnimationBlend& blend: blends)
		{
			if (blend.Contributes(animations.size()) && (!std::isfinite(blend.time) || !std::isfinite(blend.weight)))
			{
				AE_UNEXPECTED(AetherError::Asset("Model pose blend has a non-finite time or weight"));
			}
		}

		std::vector<glm::vec3> translations;
		std::vector<glm::vec4> rotations;
		std::vector<glm::vec3> scales;
		std::vector<glm::mat4> locals;
		std::vector<std::vector<float>> morphWeights(asset.nodes.size());
		translations.reserve(asset.nodes.size());
		rotations.reserve(asset.nodes.size());
		scales.reserve(asset.nodes.size());
		locals.reserve(asset.nodes.size());
		for (const auto& node: asset.nodes)
		{
			if (node.parentIndex < -1 || (node.parentIndex >= 0 && static_cast<std::size_t>(node.parentIndex) >= asset.nodes.size()))
			{
				AE_UNEXPECTED(AetherError::Asset("Model pose node parent index is out of range"));
			}
			for (const auto child: node.children)
			{
				if (child >= asset.nodes.size())
				{
					AE_UNEXPECTED(AetherError::Asset("Model pose node child index is out of range"));
				}
			}
			const glm::vec4 rotation{node.rotation.x, node.rotation.y, node.rotation.z, node.rotation.w};
			if (!Finite(glm::vec4(node.translation, 0.0f)) || !Finite(rotation) || !Finite(glm::vec4(node.scale, 0.0f)) || (node.hasMatrix && !Finite(node.matrix)))
			{
				AE_UNEXPECTED(AetherError::Asset("Model pose node transform is non-finite"));
			}
			translations.push_back(node.translation);
			rotations.push_back(NormalizeRotation(rotation));
			scales.push_back(node.scale);
			locals.push_back(node.matrix);
		}
		for (const auto& primitive: asset.primitives)
		{
			if (primitive.nodeIndex >= morphWeights.size() || morphWeights[primitive.nodeIndex].size() >= primitive.morphTargets.size())
			{
				continue;
			}
			auto& weights = morphWeights[primitive.nodeIndex];
			weights.reserve(primitive.morphTargets.size());
			for (const auto& target: primitive.morphTargets)
			{
				weights.push_back(target.defaultWeight);
			}
		}

		// Samples every channel of one clip over the pose. weight >= 1 overwrites; below 1 the
		// sample is blended over what is already there (animation_sample.slang SampleClip: lerp
		// for translation/scale, nlerp for rotation) and nodes it does not animate stay as they are.
		const auto sampleClip = [&](const AnimationBlend& blend, bool clipLooping) -> Expected<void>
		{
			const float clipTime = blend.time;
			const float weight = blend.weight;
			const auto& animation = animations[blend.clipIndex];
			float duration = 0.0f;
			for (const auto& channel: animation.channels)
			{
				const bool cubic = channel.interpolation == GltfInterpolation::CubicSpline;
				const bool weights = channel.path == GltfAnimationPath::Weights;
				const std::size_t valueStride = weights ? channel.morphTargetCount : 1u;
				if (valueStride == 0 || channel.nodeIndex >= asset.nodes.size() || (!weights && asset.nodes[channel.nodeIndex].hasMatrix) || channel.times.empty()
				        || channel.times.size() > std::numeric_limits<std::uint32_t>::max() / ((cubic ? 3u : 1u) * valueStride)
				        || channel.values.size() != channel.times.size() * (cubic ? 3u : 1u) * valueStride
				        || (weights && valueStride != morphWeights[channel.nodeIndex].size()))
				{
					AE_UNEXPECTED(AetherError::Asset("Model pose animation channel has an invalid target or key/value count"));
				}
				if ((channel.path != GltfAnimationPath::Translation && channel.path != GltfAnimationPath::Rotation && channel.path != GltfAnimationPath::Scale && channel.path != GltfAnimationPath::Weights)
				        || (channel.interpolation != GltfInterpolation::Step && channel.interpolation != GltfInterpolation::Linear && !cubic))
				{
					AE_UNEXPECTED(AetherError::Asset("Model pose animation channel path or interpolation is unsupported"));
				}
				float previous = -1.0f;
				for (const float key: channel.times)
				{
					if (!std::isfinite(key) || key < 0.0f || key <= previous)
					{
						AE_UNEXPECTED(AetherError::Asset("Model pose animation key times must be finite, nonnegative and strictly increasing"));
					}
					previous = key;
				}
				for (const auto& value: channel.values)
				{
					if (!Finite(value))
					{
						AE_UNEXPECTED(AetherError::Asset("Model pose animation value is non-finite"));
					}
				}
				duration = std::max(duration, channel.times.back());
			}
			float sampleTime = std::clamp(clipTime, 0.0f, duration);
			if (clipLooping && duration > 0.0f)
			{
				sampleTime = std::fmod(clipTime, duration);
				if (sampleTime < 0.0f)
				{
					sampleTime += duration;
				}
			}
			const bool overwrite = weight >= 1.0f;
			for (const auto& channel: animation.channels)
			{
				const auto node = channel.nodeIndex;
				if (!blend.Covers(node))
				{
					continue;
				}
				// Mirror AnimationCompiler's root-lock targets (children of node zero).
				// Keep the authored duration, as AnimationDatabase::Create does. External
				// import compilation removes locked channels before computing its duration.
				if (animation.rootLocked && channel.path == GltfAnimationPath::Translation && asset.nodes[node].parentIndex == 0)
				{
					continue;
				}
				if (channel.path == GltfAnimationPath::Weights)
				{
					for (std::size_t target = 0; target < morphWeights[node].size(); ++target)
					{
						const float sample = SampleMorphWeight(channel, sampleTime, target);
						if (!std::isfinite(sample))
						{
							AE_UNEXPECTED(AetherError::Asset("Model pose morph animation sample overflowed"));
						}
						morphWeights[node][target] = overwrite ? sample : glm::mix(morphWeights[node][target], sample, weight);
					}
					continue;
				}
				const glm::vec4 sample = Sample(channel, sampleTime);
				if (!Finite(sample))
				{
					AE_UNEXPECTED(AetherError::Asset("Model pose animation sample overflowed"));
				}
				switch (channel.path)
				{
					case GltfAnimationPath::Translation:
						translations[node] = overwrite ? glm::vec3(sample) : glm::mix(translations[node], glm::vec3(sample), weight);
						break;
					case GltfAnimationPath::Rotation:
					{
						const glm::vec4 incoming = NormalizeRotation(sample);
						rotations[node] = overwrite ? incoming : BlendRotation(rotations[node], incoming, weight);
						break;
					}
					case GltfAnimationPath::Scale:
						scales[node] = overwrite ? glm::vec3(sample) : glm::mix(scales[node], glm::vec3(sample), weight);
						break;
					case GltfAnimationPath::Weights:
						break;
					default:
						break;
				}
			}
			return {};
		};
		if (clip)
		{
			const bool fades = std::ranges::any_of(blends, [](const AnimationBlend& blend) { return blend.layer == AnimationBlend::kBaseFade; });
			const auto bindTranslations = fades ? translations : decltype(translations){};
			const auto bindRotations = fades ? rotations : decltype(rotations){};
			const auto bindScales = fades ? scales : decltype(scales){};
			const auto bindMorphs = fades ? morphWeights : decltype(morphWeights){};
			AE_TRY_VOID(sampleClip({.clipIndex = *clip, .time = time}, looping));
			for (const AnimationBlend& blend: blends)
			{
				if (!blend.Contributes(animations.size()))
				{
					continue;
				}
				if (blend.layer != AnimationBlend::kBaseFade)
				{
					AE_TRY_VOID(sampleClip(blend, false));
					continue;
				}
				// A fading clip is a whole pose: what it does not animate is at bind.
				const auto belowTranslations = std::exchange(translations, bindTranslations);
				const auto belowRotations = std::exchange(rotations, bindRotations);
				const auto belowScales = std::exchange(scales, bindScales);
				const auto belowMorphs = std::exchange(morphWeights, bindMorphs);
				AE_TRY_VOID(sampleClip({.clipIndex = blend.clipIndex, .time = blend.time, .mask = blend.mask}, false));
				for (std::size_t node = 0; blend.weight < 1.0f && node < translations.size(); ++node)
				{
					translations[node] = glm::mix(belowTranslations[node], translations[node], blend.weight);
					rotations[node] = BlendRotation(belowRotations[node], rotations[node], blend.weight);
					scales[node] = glm::mix(belowScales[node], scales[node], blend.weight);
					for (std::size_t target = 0; target < morphWeights[node].size(); ++target)
					{
						morphWeights[node][target] = glm::mix(belowMorphs[node][target], morphWeights[node][target], blend.weight);
					}
				}
			}
		}
		if (rootOffset.node < translations.size())
		{
			translations[rootOffset.node] += rootOffset.translation;
		}

		ModelPose pose;
		pose.nodeWorld.resize(asset.nodes.size());
		pose.morphWeights = std::move(morphWeights);
		if (!ValidateJointPoseOverrides(overrides, asset.nodes.size()))
		{
			AE_UNEXPECTED(AetherError::Asset("Model pose correction has an invalid node, affine transform or duplicate target"));
		}
		std::vector<const glm::mat4*> globalOverrides;
		if (!overrides.empty())
		{
			globalOverrides.resize(asset.nodes.size(), nullptr);
		}
		for (const auto& correction: overrides)
		{
			globalOverrides[correction.node] = &correction.transform;
		}
		std::vector<std::uint8_t> states(asset.nodes.size(), 0);
		std::vector<std::size_t> chain;
		for (std::size_t node = 0; node < asset.nodes.size(); ++node)
		{
			if (!asset.nodes[node].hasMatrix)
			{
				const auto& q = rotations[node];
				locals[node] = glm::translate(glm::mat4{1.0f}, translations[node]) * glm::mat4_cast(glm::quat{q.w, q.x, q.y, q.z}) * glm::scale(glm::mat4{1.0f}, scales[node]);
			}
		}
		for (const auto& offset: offsets)
		{
			if (offset.node < locals.size())
			{
				locals[offset.node] *= glm::mat4_cast(offset.rotation);
			}
		}
		for (std::size_t node = 0; node < asset.nodes.size(); ++node)
		{
			chain.clear();
			auto current = static_cast<std::int64_t>(node);
			while (current >= 0 && states[static_cast<std::size_t>(current)] == 0)
			{
				const auto index = static_cast<std::size_t>(current);
				states[index] = 1;
				chain.push_back(index);
				current = asset.nodes[index].parentIndex;
			}
			if (current >= 0 && states[static_cast<std::size_t>(current)] == 1)
			{
				AE_UNEXPECTED(AetherError::Asset("Model pose node hierarchy contains a cycle"));
			}
			for (auto entry = chain.rbegin(); entry != chain.rend(); ++entry)
			{
				const auto parent = asset.nodes[*entry].parentIndex;
				pose.nodeWorld[*entry] = !globalOverrides.empty() && globalOverrides[*entry] ? CanonicalAffinePoseMatrix(*globalOverrides[*entry]) : parent < 0 ? locals[*entry] : pose.nodeWorld[static_cast<std::size_t>(parent)] * locals[*entry];
				if (!Finite(pose.nodeWorld[*entry]))
				{
					AE_UNEXPECTED(AetherError::Asset("Model pose node hierarchy transform overflowed"));
				}
				states[*entry] = 2;
			}
		}
		pose.skins.reserve(asset.skins.size());
		for (const auto& skin: asset.skins)
		{
			if (skin.joints.size() > std::numeric_limits<std::uint32_t>::max() || (!skin.inverseBindMatrices.empty() && skin.inverseBindMatrices.size() != skin.joints.size()) || skin.skeletonRoot < -1
			        || (skin.skeletonRoot >= 0 && static_cast<std::size_t>(skin.skeletonRoot) >= asset.nodes.size()))
			{
				AE_UNEXPECTED(AetherError::Asset("Model pose skin has invalid joint/bind counts or skeleton root"));
			}
			auto& palette = pose.skins.emplace_back();
			palette.reserve(skin.joints.size());
			for (std::size_t joint = 0; joint < skin.joints.size(); ++joint)
			{
				if (skin.joints[joint] >= pose.nodeWorld.size())
				{
					AE_UNEXPECTED(AetherError::Asset("Model pose skin joint index is out of range"));
				}
				palette.push_back(pose.nodeWorld[skin.joints[joint]] * (skin.inverseBindMatrices.empty() ? glm::mat4{1.0f} : skin.inverseBindMatrices[joint]));
				if (!Finite(palette.back()))
				{
					AE_UNEXPECTED(AetherError::Asset("Model pose skin matrix is non-finite"));
				}
			}
		}
		return pose;
	}
} // namespace aether::assets
