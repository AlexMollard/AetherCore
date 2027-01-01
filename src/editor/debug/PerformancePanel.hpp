#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "debug/DebugPanel.hpp"
#include "utils/FrameStats.hpp"
#include "utils/FrameTimeline.hpp"

namespace aether::editor
{
	// A view over the engine's FrameTimeline. The one thing it keeps itself is the end of the
	// last play run, which the timeline soon overwrites with the editor's own idle frames.
	class PerformancePanel final : public DebugPanel
	{
	public:
		std::string_view GetName() const override
		{
			return "Performance";
		}

		void OnUpdate(app::LayerContext& context) override;
		void OnImGui(app::LayerContext& context) override;
		void LoadSettings(TomlConfig& config, app::LayerContext& context) override;
		void SaveSettings(TomlConfig& config, app::LayerContext& context) const override;

	private:
		enum View : int
		{
			kLive,
			kPlayed,
		};
		static constexpr std::uint64_t kNoFrame = ~std::uint64_t{0};

		[[nodiscard]] std::vector<FrameTiming>& Frames()
		{
			return m_view == kPlayed ? m_played : m_live;
		}
		[[nodiscard]] float BudgetMs() const
		{
			return 1000.0f / static_cast<float>(m_budgetHz);
		}
		[[nodiscard]] bool OverBudget(const FrameTiming& frame) const;

		void DrawBar(const FrameTimeline& timeline, bool idle);
		void DrawNumbers(const FrameTimingStats& stats, bool judged, float width);
		void DrawFrames(const FrameTimingStats& stats, bool judged);
		void DrawPickedFrame(app::LayerContext& context);
		void DrawDetails(app::LayerContext& context, const FrameTimingStats& stats);
		void DrawPhaseBreakdown(std::span<const FrameTiming> frames) const;
		void DrawLatency(app::LayerContext& context) const;
		void DrawSimVsReal(std::span<const FrameTiming> frames) const;

		int m_view = kLive;
		int m_budgetHz = 60;
		bool m_held = false;
		bool m_playing = false;
		// Frames before these belong to something else: a cleared graph, or the editor before Play.
		std::uint64_t m_liveFrom = 0;
		std::uint64_t m_playFrom = 0;
		std::uint64_t m_picked = kNoFrame;
		std::vector<FrameTiming> m_live;
		std::vector<FrameTiming> m_played;
	};
} // namespace aether::editor
