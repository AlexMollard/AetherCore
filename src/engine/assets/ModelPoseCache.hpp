#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "assets/AnimationStatePose.hpp"
#include "rendering/AnimJobDedupe.hpp"

namespace aether::assets
{
	// Lookup inputs are borrowed; cache entries snapshot correction vectors below.
	// Separate mesh children own separate vectors, so offsets compare by contents.
	struct ModelPoseKey
	{
		const GltfAsset* asset = nullptr;
		std::optional<std::uint32_t> clip;
		float time = 0.0f;
		std::vector<AnimationBlend> blends; // only those that show
		RootTranslationOffset rootOffset;
		std::span<const JointRotationOffset> offsets;
		std::span<const JointPoseOverride> overrides;

		[[nodiscard]] static ModelPoseKey From(const GltfAsset& model, const SkinnedMeshComponent* state)
		{
			ModelPoseKey key{.asset = &model};
			if (state)
			{
				if (!model.animations.empty()) { key.clip = state->clipIndex; }
				key.time = state->animTime;
				std::ranges::copy_if(state->blends, std::back_inserter(key.blends), [&model](const AnimationBlend& blend) { return blend.Contributes(model.animations.size()); });
				key.rootOffset = state->rootOffset;
				key.offsets = state->jointOffsets;
				key.overrides = state->jointPoseOverrides;
			}
			return key;
		}

		[[nodiscard]] bool operator==(const ModelPoseKey& other) const
		{
			if (asset != other.asset || clip != other.clip || Bits(time) != Bits(other.time) || !SameBlendPose(blends, other.blends) || rootOffset != other.rootOffset
			    || offsets.size() != other.offsets.size() || overrides.size() != other.overrides.size()) { return false; }
			for (std::size_t i = 0; i < offsets.size(); ++i)
			{
				if (offsets[i].node != other.offsets[i].node) { return false; }
				for (int component = 0; component < 4; ++component)
				{
					if (Bits(offsets[i].rotation[component]) != Bits(other.offsets[i].rotation[component])) { return false; }
				}
			}
			for (std::size_t i = 0; i < overrides.size(); ++i)
			{
				if (overrides[i].node != other.overrides[i].node) { return false; }
				for (int column = 0; column < 4; ++column)
				{
					for (int row = 0; row < 4; ++row)
					{
						if (Bits(overrides[i].transform[column][row]) != Bits(other.overrides[i].transform[column][row])) { return false; }
					}
				}
			}
			return true;
		}

		[[nodiscard]] std::uint64_t Hash() const
		{
			std::uint64_t hash = 0xcbf29ce484222325ull;
			const auto mix = [&hash](std::uint64_t value) { hash = (hash ^ value) * 0x100000001b3ull; hash ^= hash >> 29; };
			mix(reinterpret_cast<std::uintptr_t>(asset));
			mix(clip.has_value());
			mix(clip.value_or(0));
			mix(Bits(time));
			HashBlendPose(blends, mix);
			mix(rootOffset.node);
			for (int axis = 0; axis < 3; ++axis) { mix(Bits(rootOffset.translation[axis])); }
			mix(offsets.size());
			for (const JointRotationOffset& offset: offsets)
			{
				mix(offset.node);
				for (int component = 0; component < 4; ++component) { mix(Bits(offset.rotation[component])); }
			}
			mix(overrides.size());
			for (const JointPoseOverride& correction: overrides)
			{
				mix(correction.node);
				for (int column = 0; column < 4; ++column)
				{
					for (int row = 0; row < 4; ++row) { mix(Bits(correction.transform[column][row])); }
				}
			}
			return hash;
		}

	private:
		static std::uint32_t Bits(float value) { return std::bit_cast<std::uint32_t>(value); }
	};

	// Clear between extraction calls, before model assets can change or retire.
	// Indices remain valid until Clear; each draw still owns its copied skin palette.
	class FrameModelPoseCache
	{
	public:
		FrameModelPoseCache() = default;
		// Stored key spans refer to this cache's owned correction buffers.
		FrameModelPoseCache(const FrameModelPoseCache&) = delete;
		FrameModelPoseCache& operator=(const FrameModelPoseCache&) = delete;
		FrameModelPoseCache(FrameModelPoseCache&&) = delete;
		FrameModelPoseCache& operator=(FrameModelPoseCache&&) = delete;

		[[nodiscard]] Expected<std::uint32_t> FindOrEvaluate(const GltfAsset& asset, const SkinnedMeshComponent* state = nullptr)
		{
			const ModelPoseKey key = ModelPoseKey::From(asset, state);
			const std::uint32_t found = m_keys.Find(key);
			if (found != decltype(m_keys)::kNone)
			{
				++m_hits;
				return found;
			}
			++m_evaluations;
			auto pose = state ? EvaluateAnimationStatePose(asset, *state, state->jointPoseOverrides) : EvaluateModelPose(asset);
			if (!pose) { return std::unexpected(pose.error()); }
			m_inputs.push_back({{key.offsets.begin(), key.offsets.end()}, {key.overrides.begin(), key.overrides.end()}});
			ModelPoseKey stored = key;
			stored.offsets = m_inputs.back().offsets;
			stored.overrides = m_inputs.back().overrides;
			const auto index = m_keys.Add(stored);
			m_poses.push_back(std::move(*pose));
			return index;
		}

		[[nodiscard]] const ModelPose& GetPose(std::uint32_t index) const { return m_poses[index]; }
		[[nodiscard]] std::uint64_t EvaluationCount() const { return m_evaluations; }
		[[nodiscard]] std::uint64_t HitCount() const { return m_hits; }
		void Clear()
		{
			m_keys.Clear(); m_poses.clear(); m_inputs.clear(); m_evaluations = m_hits = 0;
		}

	private:
		struct Inputs
		{
			std::vector<JointRotationOffset> offsets;
			std::vector<JointPoseOverride> overrides;
		};
		render_queue_anim::DedupeTable<ModelPoseKey> m_keys;
		std::vector<ModelPose> m_poses;
		std::vector<Inputs> m_inputs;
		std::uint64_t m_evaluations = 0;
		std::uint64_t m_hits = 0;
	};
}
