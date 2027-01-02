#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "animation/AnimationBlend.hpp"
#include "scene/Entity.hpp"
#include "scene/System.hpp"

namespace aether
{
	class ClipCatalog;
	struct SkinnedMeshComponent;

	struct Animator
	{
		Entity entity{};
		SkinnedMeshComponent* smc = nullptr;
	};

	// The animators that `owner`'s animation components speak for: its own and its spawned
	// meshes'. They play in step, so the first one is measured.
	[[nodiscard]] std::vector<Animator> AnimatorsOf(World& world, Entity owner);

	// Starts `clip` from time 0 while the clip playing now keeps its own clock and fades out over
	// `seconds`. Mid-fade, the clips already fading out keep doing so, so the pose never jumps.
	// seconds <= 0 switches outright. Script layers play on either way.
	void CrossFadeTo(SkinnedMeshComponent& smc, std::uint32_t clip, float seconds);

	// Plays `entry` on entry.layer, reaching entry.weight over `seconds` while whatever that layer
	// was playing fades out. Higher layers go over lower ones.
	void PlayAnimationLayer(SkinnedMeshComponent& smc, AnimationBlend entry, float seconds);
	void StopAnimationLayer(SkinnedMeshComponent& smc, std::int32_t layer, float seconds);
	// False when nothing plays on the layer.
	bool SetAnimationLayerWeight(SkinnedMeshComponent& smc, std::int32_t layer, float weight, float seconds);
	// What a layer is playing, or null. A clip that is fading out no longer counts.
	[[nodiscard]] const AnimationBlend* FindAnimationLayer(const SkinnedMeshComponent& smc, std::int32_t layer);

	// Advances every clock and fade by dt. `duration(clip)` wraps looping clips and ends the others.
	void AdvanceAnimation(SkinnedMeshComponent& smc, float dt, const std::function<float(std::uint32_t)>& duration);

	class AnimationSystem : public System
	{
	public:
		[[nodiscard]] const char* GetName() const override
		{
			return "AnimationSystem";
		}

		// For hosts without AnimationDatabases (the browser). Not owned.
		void SetClipCatalog(const ClipCatalog* catalog)
		{
			m_catalog = catalog;
		}

		void Update(World& world, float dt) override;

	private:
		const ClipCatalog* m_catalog = nullptr;
	};
} // namespace aether
