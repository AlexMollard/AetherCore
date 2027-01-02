#pragma once

#include "scene/System.hpp"

namespace aether
{
	class ClipCatalog;
}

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

		// For hosts without AnimationDatabases (the browser). Not owned.
		void SetClipCatalog(const ClipCatalog* catalog)
		{
			m_catalog = catalog;
		}

		void Update(World& world, float dt) override;

	private:
		const ClipCatalog* m_catalog = nullptr;
	};
} // namespace aether::app
