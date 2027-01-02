#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include <glm/glm.hpp>

namespace aether
{
	// One bit per skeleton node: bit (n & 31) of word (n >> 5).
	using NodeMask = std::vector<std::uint32_t>;

	// A clip mixed over the playing one. SkinnedMeshComponent::blends is ordered: each entry is
	// blended at `weight` over the result of everything before it. A layer touches only the nodes
	// its clip animates; a fading base clip is a whole pose, at bind where the clip is silent.
	struct AnimationBlend
	{
		// `layer` of the clips a crossfade is fading out. Script layers are 0 and up.
		static constexpr std::int32_t kBaseFade = -1;
		// Clips a timeline shows, over everything else. Put there anew by every timeline update.
		static constexpr std::int32_t kTimeline = INT32_MAX;

		std::uint32_t clipIndex = 0;
		float time = 0.0f;
		float weight = 1.0f;
		float targetWeight = 0.0f; // weight moves here at `rate` per second
		float rate = 0.0f;
		float speed = 1.0f;          // script layers only; a base fade follows playbackSpeed
		float fadeOutSeconds = 0.0f; // how long a non-looping layer takes to leave at its end
		std::int32_t layer = kBaseFade;
		bool looping = true;
		bool stopping = false; // removed once its weight reaches zero
		std::shared_ptr<const NodeMask> mask; // null covers every node

		[[nodiscard]] bool Contributes(std::size_t clipCount) const
		{
			return weight > 0.0f && clipIndex < clipCount;
		}

		[[nodiscard]] bool Covers(std::uint32_t node) const
		{
			return !mask || ((node >> 5u) < mask->size() && (((*mask)[node >> 5u] >> (node & 31u)) & 1u) != 0u);
		}
	};

	// Moves one node in its parent's space after blending. Root motion uses it to take the travel
	// out of the pose. UINT32_MAX = none.
	struct RootTranslationOffset
	{
		std::uint32_t node = UINT32_MAX;
		glm::vec3 translation{0.0f};

		[[nodiscard]] bool operator==(const RootTranslationOffset&) const = default;
	};

	[[nodiscard]] inline bool SameMask(const AnimationBlend& a, const AnimationBlend& b)
	{
		return a.mask == b.mask || (a.mask && b.mask && *a.mask == *b.mask);
	}

	// Whether two lists sample to the same pose. Floats compare by bits.
	[[nodiscard]] inline bool SameBlendPose(std::span<const AnimationBlend> a, std::span<const AnimationBlend> b)
	{
		if (a.size() != b.size())
		{
			return false;
		}
		for (std::size_t i = 0; i < a.size(); ++i)
		{
			if (a[i].clipIndex != b[i].clipIndex || std::bit_cast<std::uint32_t>(a[i].time) != std::bit_cast<std::uint32_t>(b[i].time)
			        || std::bit_cast<std::uint32_t>(a[i].weight) != std::bit_cast<std::uint32_t>(b[i].weight)
			        || (a[i].layer == AnimationBlend::kBaseFade) != (b[i].layer == AnimationBlend::kBaseFade) || !SameMask(a[i], b[i]))
			{
				return false;
			}
		}
		return true;
	}

	template<typename Mix>
	void HashBlendPose(std::span<const AnimationBlend> blends, Mix&& mix)
	{
		mix(blends.size());
		for (const AnimationBlend& blend: blends)
		{
			mix((static_cast<std::uint64_t>(blend.clipIndex) << 32) | std::bit_cast<std::uint32_t>(blend.time));
			mix(std::bit_cast<std::uint32_t>(blend.weight));
			if (blend.mask)
			{
				for (const std::uint32_t word: *blend.mask)
				{
					mix(word);
				}
			}
		}
	}
} // namespace aether
