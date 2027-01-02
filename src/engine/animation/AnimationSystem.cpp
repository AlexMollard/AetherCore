#include "animation/AnimationSystem.hpp"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "animation/AnimationGraph.hpp"
#include "animation/ClipCatalog.hpp"
#include "animation/RootMotion.hpp"
#include "scene/Components.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/World.hpp"
#include "utils/Profiler.hpp"

namespace aether
{
	namespace
	{
		// Clips one layer (or the base) can have fading out at once; the faintest goes first.
		constexpr std::ptrdiff_t kMaxFadingClips = 8;

		float Advance(float time, float dt, float speed, bool looping, float duration)
		{
			time += dt * speed;
			if (looping && duration > 0.f && (time > duration || time < 0.f))
			{
				time = std::fmod(time, duration);
				time += time < 0.f ? duration : 0.f;
			}
			return time;
		}

		void Stop(AnimationBlend& blend, float seconds)
		{
			blend.stopping = true;
			blend.targetWeight = 0.f;
			// Never slower than a fade it is already in.
			blend.rate = std::max(blend.rate, blend.weight / seconds);
		}

		void DropExcessFades(std::vector<AnimationBlend>& blends, std::int32_t layer)
		{
			const auto fading = [layer](const AnimationBlend& blend) { return blend.layer == layer && blend.stopping; };
			while (std::ranges::count_if(blends, fading) > kMaxFadingClips)
			{
				blends.erase(std::ranges::min_element(blends, {}, [&](const AnimationBlend& blend) { return fading(blend) ? blend.weight : HUGE_VALF; }));
			}
		}

		AnimationBlend* FindLayer(SkinnedMeshComponent& smc, std::int32_t layer)
		{
			return const_cast<AnimationBlend*>(FindAnimationLayer(smc, layer));
		}

		// Queues the events `clip` passes in the next dt seconds.
		void FireEvents(AnimationEventsComponent& component, const ClipSource& source, const AnimationBlend& clip, float dt)
		{
			const float duration = source.Duration(clip.clipIndex);
			const float from = clip.time;
			const float to = clip.time + dt * clip.speed;
			const bool looping = clip.looping && duration > 0.f;
			const bool once = !clip.looping && duration > 0.f;
			// Still, or standing at the end it already reached.
			if (from == to || (once && (to > from ? from >= duration : from <= 0.f)))
			{
				return;
			}
			// Times differ a little from frame to frame by rounding, and from one half of a split clip to
			// the other. Both ends of the span shift by this, so an event right on one still counts once.
			constexpr float kEdge = 0.0001f;
			const bool ends = once && (to > from ? to >= duration : to <= 0.f);
			const std::string_view name = source.ClipName(clip.clipIndex);
			for (const AnimationEvent& event: component.events)
			{
				if (event.clip != name || (duration > 0.f && event.time > duration + kEdge))
				{
					continue;
				}
				// Forwards covers [from, to) and backwards (to, from], so no moment counts twice.
				const auto passed = [&](float moment)
				{
					return to > from ? moment >= from - kEdge && moment < (ends ? duration + kEdge : to - kEdge)
					                 : moment <= from + kEdge && moment > (ends ? -kEdge : to + kEdge);
				};
				const float lap = to > from ? 1.f : -1.f;
				// From the lap before, for an event the shift moved over the turn.
				for (int i = looping ? -1 : 0; i < static_cast<int>(AnimationEventsComponent::kMaxQueued); ++i)
				{
					const float moment = event.time + lap * static_cast<float>(i) * duration;
					if (passed(moment))
					{
						component.fired.push_back({.name = event.name, .clipIndex = clip.clipIndex, .time = event.time});
					}
					if (!looping || (to > from ? moment >= to : moment <= to))
					{
						break;
					}
				}
			}
			while (component.fired.size() > AnimationEventsComponent::kMaxQueued)
			{
				component.fired.pop_front();
			}
		}
	} // namespace

	std::vector<Animator> AnimatorsOf(World& world, Entity owner)
	{
		std::vector<Animator> animators;
		const auto add = [&](Entity entity)
		{
			if (auto* smc = world.TryGet<SkinnedMeshComponent>(entity); smc != nullptr && !ecs::HasDisabledAncestor(world, entity))
			{
				animators.push_back({entity, smc});
			}
		};
		add(owner);
		if (const auto* hierarchy = world.TryGet<HierarchyComponent>(owner))
		{
			for (const Entity child: hierarchy->children)
			{
				add(child);
			}
		}
		return animators;
	}

	void CrossFadeTo(SkinnedMeshComponent& smc, std::uint32_t clip, float seconds)
	{
		if (seconds > 0.f)
		{
			for (AnimationBlend& blend: smc.blends)
			{
				if (blend.layer == AnimationBlend::kBaseFade)
				{
					Stop(blend, seconds);
				}
			}
			// Under the older fades: they were showing over it, and still are.
			smc.blends.insert(smc.blends.begin(), AnimationBlend{.clipIndex = smc.clipIndex, .time = smc.animTime, .rate = 1.f / seconds, .looping = smc.looping, .stopping = true});
			DropExcessFades(smc.blends, AnimationBlend::kBaseFade);
		}
		else
		{
			std::erase_if(smc.blends, [](const AnimationBlend& blend) { return blend.layer == AnimationBlend::kBaseFade; });
		}
		smc.clipIndex = clip;
		smc.animTime = 0.f;
	}

	const AnimationBlend* FindAnimationLayer(const SkinnedMeshComponent& smc, std::int32_t layer)
	{
		const auto found = std::ranges::find_if(smc.blends, [layer](const AnimationBlend& blend) { return blend.layer == layer && !blend.stopping; });
		return found != smc.blends.end() ? &*found : nullptr;
	}

	void PlayAnimationLayer(SkinnedMeshComponent& smc, AnimationBlend entry, float seconds)
	{
		const AnimationBlend* playing = FindAnimationLayer(smc, entry.layer);
		// Hidden under a clip that covers the same body at full weight, it can start at its own.
		const bool hidden = playing != nullptr && playing->weight >= 1.f && SameMask(*playing, entry);
		entry.targetWeight = entry.weight;
		entry.fadeOutSeconds = std::max(seconds, 0.f);
		entry.stopping = false;
		if (seconds > 0.f && !hidden)
		{
			entry.rate = entry.weight / seconds;
			entry.weight = 0.f;
		}
		StopAnimationLayer(smc, entry.layer, seconds);
		const std::int32_t layer = entry.layer;
		smc.blends.insert(std::ranges::find_if(smc.blends, [layer](const AnimationBlend& blend) { return blend.layer >= layer; }), std::move(entry));
		DropExcessFades(smc.blends, layer);
	}

	void StopAnimationLayer(SkinnedMeshComponent& smc, std::int32_t layer, float seconds)
	{
		if (!(seconds > 0.f))
		{
			std::erase_if(smc.blends, [layer](const AnimationBlend& blend) { return blend.layer == layer; });
			return;
		}
		for (AnimationBlend& blend: smc.blends)
		{
			if (blend.layer == layer && !blend.stopping)
			{
				blend.rate = 0.f; // a fade-in's own rate does not apply to the way out
				Stop(blend, seconds);
			}
		}
	}

	bool SetAnimationLayerWeight(SkinnedMeshComponent& smc, std::int32_t layer, float weight, float seconds)
	{
		AnimationBlend* blend = FindLayer(smc, layer);
		if (blend == nullptr)
		{
			return false;
		}
		blend->targetWeight = weight;
		if (seconds > 0.f)
		{
			blend->rate = std::abs(weight - blend->weight) / seconds;
		}
		else
		{
			blend->weight = weight;
		}
		return true;
	}

	void AdvanceAnimation(SkinnedMeshComponent& smc, float dt, const std::function<float(std::uint32_t)>& duration)
	{
		smc.animTime = Advance(smc.animTime, dt, smc.playbackSpeed, smc.looping, duration(smc.clipIndex));
		for (AnimationBlend& blend: smc.blends)
		{
			const bool layer = blend.layer != AnimationBlend::kBaseFade;
			const float speed = layer ? blend.speed : smc.playbackSpeed;
			const float length = duration(blend.clipIndex);
			blend.time = Advance(blend.time, dt, speed, blend.looping, length);
			// A clip that plays once leaves so that it is gone as it ends.
			if (layer && blend.layer != AnimationBlend::kTimeline && !blend.looping && !blend.stopping && speed != 0.f && length > 0.f)
			{
				const float left = (speed > 0.f ? length - blend.time : blend.time) / std::abs(speed);
				if (left <= blend.fadeOutSeconds)
				{
					if (blend.fadeOutSeconds > 0.f && left > 0.f)
					{
						blend.rate = 0.f;
						Stop(blend, left);
					}
					else
					{
						blend.stopping = true;
						blend.weight = blend.targetWeight = 0.f;
					}
				}
			}
			const float step = blend.rate * dt;
			blend.weight = blend.weight < blend.targetWeight ? std::min(blend.targetWeight, blend.weight + step) : std::max(blend.targetWeight, blend.weight - step);
		}
		std::erase_if(smc.blends, [](const AnimationBlend& blend) { return blend.stopping && blend.weight <= 0.f; });
	}

	void AnimationSystem::Update(World& world, float dt)
	{
		AE_PROFILE_ZONE();

		// Graphs first, so events and root motion see the clip that this update plays.
		for (const auto entity: world.View<AnimationGraphComponent>())
		{
			const auto animators = AnimatorsOf(world, World::FromEntt(entity));
			if (animators.empty())
			{
				continue;
			}
			std::vector<SkinnedMeshComponent*> meshes(animators.size());
			std::ranges::transform(animators, meshes.begin(), &Animator::smc);
			UpdateAnimationGraph(world.Get<AnimationGraphComponent>(World::FromEntt(entity)), meshes, ClipSource(*meshes.front(), animators.front().entity, m_catalog), dt);
		}

		// Both read the clocks as they are before this update moves them.
		for (const auto entity: world.View<AnimationEventsComponent>())
		{
			auto& component = world.Get<AnimationEventsComponent>(World::FromEntt(entity));
			if (component.events.empty())
			{
				continue;
			}
			const auto animators = AnimatorsOf(world, World::FromEntt(entity));
			if (animators.empty())
			{
				continue;
			}
			const SkinnedMeshComponent& smc = *animators.front().smc;
			const ClipSource source(smc, animators.front().entity, m_catalog);
			FireEvents(component, source, {.clipIndex = smc.clipIndex, .time = smc.animTime, .speed = smc.playbackSpeed, .looping = smc.looping}, dt);
			for (const AnimationBlend& blend: smc.blends)
			{
				if (!blend.stopping && (blend.weight > 0.f || blend.targetWeight > 0.f))
				{
					FireEvents(component, source, blend, dt);
				}
			}
		}
		for (const auto entity: world.View<RootMotionComponent>())
		{
			auto& component = world.Get<RootMotionComponent>(World::FromEntt(entity));
			component.worldDelta = glm::vec3{0.f};
			const auto animators = component.enabled ? AnimatorsOf(world, World::FromEntt(entity)) : std::vector<Animator>{};
			if (!animators.empty())
			{
				const auto& [animator, smc] = animators.front();
				const auto* transform = world.TryGet<TransformComponent>(animator);
				component.worldDelta = glm::mat3(transform != nullptr ? transform->localToWorld : glm::mat4{1.f}) * RootMotionDelta(ClipSource(*smc, animator, m_catalog), *smc, dt);
			}
		}

		auto view = world.View<SkinnedMeshComponent>();
		for (auto entity: view)
		{
			auto& smc = view.get<SkinnedMeshComponent>(entity);
			smc.rootOffset = {};
			if (ecs::HasDisabledAncestor(world, World::FromEntt(entity)))
			{
				continue;
			}
			const ClipSource source(smc, World::FromEntt(entity), m_catalog);
			if (source.HasClips())
			{
				AdvanceAnimation(smc, dt, [&source](std::uint32_t clip) { return source.Duration(clip); });
			}
		}

		for (const auto entity: world.View<RootMotionComponent>())
		{
			if (!world.Get<RootMotionComponent>(World::FromEntt(entity)).enabled)
			{
				continue;
			}
			const auto animators = AnimatorsOf(world, World::FromEntt(entity));
			if (animators.empty())
			{
				continue;
			}
			const auto offset = RootMotionOffset(ClipSource(*animators.front().smc, animators.front().entity, m_catalog), *animators.front().smc);
			for (const Animator& animator: animators)
			{
				animator.smc->rootOffset = offset;
			}
		}
	}
} // namespace aether
