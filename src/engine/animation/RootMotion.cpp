#include "animation/RootMotion.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

#include "animation/ClipCatalog.hpp"
#include "scene/Components.hpp"

namespace aether
{
	namespace
	{
		struct TravelNode
		{
			std::uint32_t node = 0;
			glm::mat3 parentToModel{1.0f};
		};

		glm::vec3 Ground(const glm::mat3& parentToModel, const glm::vec3& offset)
		{
			const glm::vec3 model = parentToModel * offset;
			return {model.x, 0.0f, model.z};
		}

		// A clip that only sways in place also moves its hips, but comes back; that stays in the pose.
		bool Travels(const TranslationTrack& track, const glm::mat3& parentToModel)
		{
			const glm::vec3 first = track.Key(0);
			const float travelled = glm::length(Ground(parentToModel, track.Key(track.times.size() - 1) - first));
			if (!(travelled > 1e-6f))
			{
				return false;
			}
			float reach = 0.0f;
			for (std::size_t key = 0; key < track.times.size(); ++key)
			{
				reach = std::max(reach, glm::length(Ground(parentToModel, track.Key(key) - first)));
			}
			return travelled > 0.1f * reach;
		}

		// shortcut: one travelling joint per animator, placed by its parents' bind pose; revisit for
		// rigs that animate a joint above it, or that mix clips moving different joints.
		std::optional<TravelNode> FindTravelNode(const ClipSource& source, const SkinnedMeshComponent& smc)
		{
			const std::uint32_t nodeCount = source.NodeCount();
			const auto inClip = [&](const AnimationBlend& clip)
			{
				std::optional<TravelNode> best;
				std::uint32_t bestDepth = std::numeric_limits<std::uint32_t>::max();
				for (const TranslationTrack& track: source.Translations(clip.clipIndex))
				{
					if (track.node >= nodeCount || !clip.Covers(track.node))
					{
						continue;
					}
					std::uint32_t depth = 0;
					glm::mat4 toModel{1.0f};
					for (auto parent = source.NodeParent(track.node); parent >= 0 && static_cast<std::uint32_t>(parent) < nodeCount && depth < nodeCount; parent = source.NodeParent(static_cast<std::uint32_t>(parent)))
					{
						toModel = source.BindLocal(static_cast<std::uint32_t>(parent)) * toModel;
						++depth;
					}
					if (depth < bestDepth && Travels(track, glm::mat3(toModel)))
					{
						best = TravelNode{.node = track.node, .parentToModel = glm::mat3(toModel)};
						bestDepth = depth;
					}
				}
				return best;
			};

			if (auto found = inClip({.clipIndex = smc.clipIndex}))
			{
				return found;
			}
			for (const AnimationBlend& blend: smc.blends)
			{
				if (blend.Contributes(source.ClipCount()))
				{
					if (auto found = inClip(blend))
					{
						return found;
					}
				}
			}
			return std::nullopt;
		}

		// Mixes `measure(track, clip)` over the animator's clips exactly as the samplers mix the
		// joint's position, so the result matches what the pose shows.
		template<typename Measure>
		glm::vec3 Fold(const ClipSource& source, const SkinnedMeshComponent& smc, const TravelNode& travel, Measure&& measure)
		{
			glm::vec3 result{0.0f};
			const auto mixIn = [&](const AnimationBlend& clip)
			{
				if (!clip.Covers(travel.node))
				{
					return;
				}
				const auto tracks = source.Translations(clip.clipIndex);
				const auto track = std::ranges::find(tracks, travel.node, &TranslationTrack::node);
				if (track == tracks.end() && clip.layer != AnimationBlend::kBaseFade)
				{
					return;
				}
				const glm::vec3 value = track != tracks.end() && Travels(*track, travel.parentToModel) ? measure(*track, clip) : glm::vec3{0.0f};
				result = clip.weight >= 1.0f ? value : glm::mix(result, value, clip.weight);
			};
			mixIn({.clipIndex = smc.clipIndex, .time = smc.animTime, .speed = smc.playbackSpeed, .looping = smc.looping});
			for (const AnimationBlend& blend: smc.blends)
			{
				if (blend.Contributes(source.ClipCount()))
				{
					mixIn(blend);
				}
			}
			return result;
		}
	} // namespace

	glm::vec3 RootMotionDelta(const ClipSource& source, const SkinnedMeshComponent& smc, float dt)
	{
		const auto travel = FindTravelNode(source, smc);
		if (!travel)
		{
			return glm::vec3{0.0f};
		}
		return Fold(source, smc, *travel, [&](const TranslationTrack& track, const AnimationBlend& clip)
		{
			const float speed = clip.layer == AnimationBlend::kBaseFade ? smc.playbackSpeed : clip.speed;
			const float duration = source.Duration(clip.clipIndex);
			const glm::vec3 start = track.Sample(0.0f);
			const glm::vec3 lap = track.Sample(duration) - start;
			const auto covered = [&](float time) -> glm::vec3
			{
				if (!clip.looping || duration <= 0.0f)
				{
					return track.Sample(time) - start;
				}
				const float laps = std::floor(time / duration);
				return laps * lap + track.Sample(time - laps * duration) - start;
			};
			return Ground(travel->parentToModel, covered(clip.time + dt * speed) - covered(clip.time));
		});
	}

	RootTranslationOffset RootMotionOffset(const ClipSource& source, const SkinnedMeshComponent& smc)
	{
		const auto travel = FindTravelNode(source, smc);
		if (!travel || std::abs(glm::determinant(travel->parentToModel)) < 1e-12f)
		{
			return {};
		}
		const glm::vec3 shown = Fold(source, smc, *travel, [&](const TranslationTrack& track, const AnimationBlend& clip)
		{
			return Ground(travel->parentToModel, track.Sample(clip.time) - track.Sample(0.0f));
		});
		return {.node = travel->node, .translation = -(glm::inverse(travel->parentToModel) * shown)};
	}
} // namespace aether
