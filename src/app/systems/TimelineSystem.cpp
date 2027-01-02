#include "systems/TimelineSystem.hpp"

#include <cstdint>
#include <memory>
#include <vector>

#include "animation/Timeline.hpp"
#include "scene/Components.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/TimelineTargets.hpp"
#include "scene/World.hpp"
#include "utils/Logger.hpp"

namespace aether::app
{
	namespace
	{
		// On the entity, so that it goes when the entity does.
		struct TimelineBinding
		{
			scene::TimelineWriter writer;
			std::shared_ptr<const Timeline> timeline;
			bool played = false;
		};
	} // namespace

	void TimelineSystem::Update(World& world, float dt)
	{
		std::vector<Timeline::Event> passed;
		for (const auto handle: world.View<TimelineComponent>())
		{
			const Entity entity = World::FromEntt(handle);
			auto& component = world.Get<TimelineComponent>(entity);
			if (ecs::HasDisabledAncestor(world, entity))
			{
				continue;
			}
			passed.clear();
			const bool write = AdvanceTimeline(component, dt, passed);
			auto* binding = world.TryGet<TimelineBinding>(entity);
			if (!write)
			{
				if (binding != nullptr)
				{
					binding->played = false;
				}
				continue;
			}
			if (binding == nullptr)
			{
				binding = &world.Emplace<TimelineBinding>(entity);
			}
			// Looked up again on every start, for children that have come or gone since.
			if (!binding->played || binding->timeline != component.timeline)
			{
				binding->timeline = component.timeline;
				binding->writer.Bind(world, entity, *component.timeline);
				for (std::size_t index = 0; index < component.timeline->tracks.size(); ++index)
				{
					if (binding->writer.Targets()[index].component == nullptr)
					{
						const Timeline::Track& track = component.timeline->tracks[index];
						AE_WARN(LogCategory::Scene, "Timeline '{}' has nothing to animate for '{}' {} {}", component.path, track.child, track.component, track.field);
					}
				}
			}
			binding->played = component.playing;
			binding->writer.Write(world, *component.timeline, component.time);
			if (!passed.empty())
			{
				auto& fired = world.GetRegistry().get_or_emplace<AnimationEventsComponent>(handle).fired;
				for (Timeline::Event& event: passed)
				{
					fired.push_back({.name = std::move(event.name), .clipIndex = UINT32_MAX, .time = event.time});
				}
				while (fired.size() > AnimationEventsComponent::kMaxQueued)
				{
					fired.pop_front();
				}
			}
		}
	}
} // namespace aether::app
