#pragma once

#include "scene/System.hpp"

namespace aether::app
{
	// Plays every TimelineComponent. Runs before scripts, so that they see this frame's values and
	// have the last word.
	class TimelineSystem final : public System
	{
	public:
		[[nodiscard]] const char* GetName() const override
		{
			return "TimelineSystem";
		}

		void Update(World& world, float dt) override;
	};
} // namespace aether::app
