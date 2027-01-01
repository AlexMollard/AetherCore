#pragma once

#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "debug/DebugPanel.hpp"
#include "utils/LogRingBuffer.hpp"

namespace aether::editor
{
	class ConsolePanel final : public DebugPanel
	{
	public:
		[[nodiscard]] std::string_view GetName() const override
		{
			return "Console";
		}

		// Part of the default layout: where script errors and Log.Info land.
		[[nodiscard]] bool DefaultVisible() const override
		{
			return true;
		}

		void OnImGui(app::LayerContext& context) override;

		// Filter the Console down to the C# script errors and jump to the newest one.
		// Focusing the Console alone was not enough: while it follows new lines the failure sat
		// far above the view and clicking the badge appeared to do nothing at all.
		void ShowScriptErrors();
		// The same jump, but unfiltered: for engine problems, which have no shared prefix to
		// filter on and could be anything from a failed shader to a missing asset.
		void ShowLatestProblem();
		// Everything, at its newest line.
		void ShowNewest();

	private:
		// Shared tail of both: make sure nothing hides the entry, then jump to it.
		void RevealProblem();
		[[nodiscard]] bool Shows(const LogRingBuffer::Record& record) const;
		void DrawOptions(const std::vector<StackedRecord>& display, const std::set<std::string>& categories);
		void DrawRows(const std::vector<StackedRecord>& display);
		void DrawDetail(const StackedRecord& line);

		char m_filter[128] = {};
		bool m_showVerbose = false;
		bool m_showInfo = true;
		bool m_showWarn = true;
		bool m_showError = true;
		// Keeps the newest line in view until the user scrolls away from it. Only their own
		// scrolling changes it: a layout switch or resize also moves the scroll position.
		bool m_following = true;
		// Consumed by the next draw, the only place that knows where each row is.
		bool m_revealProblem = false;
		bool m_scrollToSelected = false;
		bool m_stack = true;
		std::set<std::string> m_hiddenCategories;
		// The picked line, by the sequence number of its message.
		std::uint64_t m_selected = kNone;
		static constexpr std::uint64_t kNone = ~std::uint64_t{0};
	};
} // namespace aether::editor
