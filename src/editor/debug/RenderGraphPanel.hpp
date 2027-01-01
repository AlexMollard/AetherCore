#pragma once

#include <array>
#include <string>
#include <unordered_map>
#include <vector>

#include "debug/DebugPanel.hpp"
#include "rendering/RenderGraph.hpp"

namespace aether::editor
{
	class RenderGraphPanel final : public DebugPanel
	{
	public:
		std::string_view GetName() const override
		{
			return "Render Graph";
		}

		void OnImGui(app::LayerContext& context) override;

	private:
		static constexpr std::size_t kCpuSamples = 240;

		struct PassHistory
		{
			std::array<float, kCpuSamples> cpuMs{};
			std::size_t head = 0;
			std::size_t count = 0;
			float gpuMs = -1.0f; // smoothed, so the numbers can be read
			float shownMs = 0.0f; // the same, taken once a second, so rows keep still
		};

		void Measure(const std::vector<RenderGraph::PassInfo>& passes);
		void DrawFigures(const RenderGraph& graph, const std::vector<RenderGraph::PassInfo>& passes) const;
		void DrawPasses(RenderGraph& graph, const std::vector<RenderGraph::PassInfo>& passes);
		void DrawRow(RenderGraph& graph, const RenderGraph::PassInfo& pass, float longestMs, float nameWidth);
		void DrawPicked(app::LayerContext& context, const std::vector<RenderGraph::PassInfo>& passes);
		void DrawAllocation(app::LayerContext& context, const RenderGraph& graph, const std::vector<RenderGraph::PassInfo>& passes) const;

		std::unordered_map<std::string, PassHistory> m_history;
		double m_orderAt = 0.0;
		std::string m_picked;
		char m_search[96] = {};
		int m_sort = 0; // cost, order, name
		bool m_showSmall = false;
	};
} // namespace aether::editor
