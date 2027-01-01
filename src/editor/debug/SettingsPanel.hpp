#pragma once

#include <cstddef>

#include "debug/DebugPanel.hpp"

namespace aether
{
	class SettingsService;
}

namespace aether::editor
{
	class SettingsPanel final : public DebugPanel
	{
	public:
		std::string_view GetName() const override
		{
			return "Settings";
		}

		void OnImGui(app::LayerContext& context) override;

	private:
		void DrawGroupList(SettingsService& settings);
		void DrawGroup(SettingsService& settings, std::size_t group);
		static void DrawFooter(SettingsService& settings);

		// Matches the key AND the description, so "latency" finds it across groups and
		// "greyscale" finds saturation. Searching looks through every group at once.
		char m_filter[64] = {};
		bool m_onlyModified = false;
		std::size_t m_group = 0;
	};
} // namespace aether::editor
