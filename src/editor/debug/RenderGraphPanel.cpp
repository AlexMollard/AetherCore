#include "debug/RenderGraphPanel.hpp"
#include "debug/EditorChrome.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <string_view>
#include <utility>

#include <imgui.h>

#include "Icons.hpp"
#include "debug/EditorWindowActions.hpp"
#include "debug/FieldLabel.hpp"
#include "debug/InspectorWidgets.hpp"
#include "debug/OpenInEditor.hpp"
#include "debug/TextureInspectorPanel.hpp"
#include "debug/ViewportWidgets.hpp"
#include "imgui/ImguiSubsystem.hpp"
#include "layers/AppLayer.hpp"
#include "rendering/RenderGraph.hpp"
#include "utils/Profiler.hpp"
#include "vulkan/RenderGraphStorage.hpp"

namespace aether::editor
{
	namespace
	{
		using PassInfo = RenderGraph::PassInfo;

		constexpr ImVec4 kGraphicsColor{0.37f, 0.51f, 0.69f, 1.0f};
		constexpr ImVec4 kComputeColor{0.49f, 0.62f, 0.31f, 1.0f};
		// Below this a pass is not worth a row of its own until asked for.
		constexpr float kSmallMs = 0.1f;

		bool ContainsText(std::string_view text, std::string_view wanted)
		{
			return !std::ranges::search(text, wanted, [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); }).empty();
		}

		bool Matches(const PassInfo& pass, std::string_view wanted)
		{
			if (wanted.empty() || ContainsText(pass.name, wanted) || ContainsText(pass.declaredFile, wanted) || ContainsText(pass.sideEffectReason, wanted))
			{
				return true;
			}
			for (const auto* names: {&pass.logicalDependencies, &pass.producedDrawLists, &pass.consumedDrawLists, &pass.producedFrameProducts, &pass.consumedFrameProducts, &pass.contractWarnings})
			{
				if (std::ranges::any_of(*names, [&](const std::string& name) { return ContainsText(name, wanted); }))
				{
					return true;
				}
			}
			return false;
		}

		std::string Joined(const std::vector<std::string>& values)
		{
			std::string joined;
			for (const std::string& value: values)
			{
				joined += (joined.empty() ? "" : ", ") + value;
			}
			return joined;
		}

		// "struct aether::FrameTextureProduct:SceneDepth" reads as "Scene Depth".
		std::string DataLabel(std::string_view name)
		{
			return FieldLabel(name.substr(name.rfind(':') + 1));
		}

		double Megabytes(std::uint64_t bytes)
		{
			return static_cast<double>(bytes) / (1024.0 * 1024.0);
		}

		void Figure(ImVec2 pos, float width, const char* caption, const std::string& value, const std::string& note)
		{
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const float font = ImGui::GetFontSize();
			drawList->PushClipRect(pos, ImVec2(pos.x + width - 6.0f, pos.y + font * 4.0f), true);
			chrome::TextSized(drawList, font * 0.86f, pos, chrome::kMuted, caption);
			chrome::TextSized(drawList, font * 1.3f, ImVec2(pos.x, pos.y + font * 1.05f), chrome::kText, value.c_str());
			chrome::TextSized(drawList, font * 0.86f, ImVec2(pos.x, pos.y + font * 2.5f), chrome::kMuted, note.c_str());
			drawList->PopClipRect();
		}

		void Legend(const char* label, const ImVec4& color)
		{
			const float font = ImGui::GetFontSize();
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const float box = font * 0.62f;
			const float top = pos.y + (font - box) * 0.5f;
			ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(pos.x, top), ImVec2(pos.x + box, top + box), chrome::U32(color));
			ImGui::Dummy(ImVec2(box, font));
			ImGui::SameLine(0.0f, 6.0f);
			ImGui::TextDisabled("%s", label);
		}

		// Chips that go on to the next line when the row is full.
		class ChipRow
		{
		public:
			explicit ChipRow(const char* caption) : m_caption(caption)
			{
			}

			bool Add(const char* icon, const std::string& name, const char* tooltip)
			{
				if (std::ranges::contains(m_added, name))
				{
					return false;
				}
				const std::string label = std::string(icon) + "  " + name;
				if (m_added.empty())
				{
					ImGui::TextDisabled("%s", m_caption);
				}
				else
				{
					chrome::SameLineOrWrap(chrome::MeasureSized(ImGui::GetFontSize() * 0.86f, label.c_str()).x + 14.0f, 6.0f);
				}
				m_added.push_back(name);
				ImGui::PushID(m_caption);
				const bool clicked = viewportui::Chip(label.c_str(), chrome::kText, tooltip != nullptr);
				ImGui::PopID();
				ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), chrome::U32(chrome::kStroke), 3.0f);
				if (tooltip != nullptr)
				{
					ImGui::SetItemTooltip("%s", tooltip);
				}
				return clicked;
			}

		private:
			const char* m_caption;
			std::vector<std::string> m_added;
		};
	} // namespace

	void RenderGraphPanel::OnImGui(app::LayerContext& context)
	{
		AE_PROFILE_ZONE();

		if (!BeginWindow())
		{
			ImGui::End();
			return;
		}
		auto* graph = context.TryGet<RenderGraph>();
		if (graph == nullptr)
		{
			chrome::EmptyState(ICON_FA_DIAGRAM_PROJECT, "No render graph", "Nothing is being drawn.");
			ImGui::End();
			return;
		}

		const std::vector<PassInfo> passes = graph->GetPasses();
		Measure(passes);
		DrawFigures(*graph, passes);
		DrawPasses(*graph, passes);
		DrawPicked(context, passes);
		if (iw::SectionHeader(ICON_FA_GAUGE_HIGH "  Allocation and cache"))
		{
			DrawAllocation(context, *graph, passes);
		}
		ImGui::End();
	}

	void RenderGraphPanel::Measure(const std::vector<PassInfo>& passes)
	{
		const bool reorder = ImGui::GetTime() >= m_orderAt;
		if (reorder)
		{
			m_orderAt = ImGui::GetTime() + 1.0;
		}
		for (const PassInfo& pass: passes)
		{
			PassHistory& history = m_history[pass.name];
			history.cpuMs[history.head] = pass.lastCpuTimeMs;
			history.head = (history.head + 1) % history.cpuMs.size();
			history.count = std::min(history.count + 1, history.cpuMs.size());
			const float gpuMs = pass.isCulled || pass.isDebugDisabled ? 0.0f : pass.lastGpuTimeMs;
			const bool first = history.gpuMs < 0.0f;
			history.gpuMs = first ? gpuMs : history.gpuMs + (gpuMs - history.gpuMs) * 0.1f;
			if (first || reorder)
			{
				history.shownMs = history.gpuMs;
			}
		}
	}

	void RenderGraphPanel::DrawFigures(const RenderGraph& graph, const std::vector<PassInfo>& passes) const
	{
		float total = 0.0f;
		float biggest = 0.0f;
		std::string biggestName = "-";
		for (const PassInfo& pass: passes)
		{
			const float ms = m_history.at(pass.name).shownMs;
			total += ms;
			if (ms > biggest)
			{
				biggest = ms;
				biggestName = ShortRenderPassName(pass.name);
			}
		}
		// Copied once: the render thread rewrites these while the window draws.
		const FrameStats stats = graph.GetFrameStats();
		const auto saved = stats.transientLogicalBytes > stats.transientPhysicalBytes ? stats.transientLogicalBytes - stats.transientPhysicalBytes : 0;

		const ImVec2 pos = ImGui::GetCursorScreenPos();
		const float width = ImGui::GetContentRegionAvail().x;
		const float column = width / 3.0f;
		Figure(pos, column, "GPU, all passes", std::format("{:.1f} ms", total), std::format("{} passes", passes.size()));
		Figure(ImVec2(pos.x + column, pos.y), column, "Biggest", std::format("{:.1f} ms", biggest), biggestName);
		Figure(ImVec2(pos.x + column * 2.0f, pos.y), column, "Memory", std::format("{:.0f} MB", Megabytes(stats.transientPhysicalBytes)), std::format("reuse saves {:.0f} MB", Megabytes(saved)));
		ImGui::Dummy(ImVec2(width, ImGui::GetFontSize() * 3.6f));
	}

	void RenderGraphPanel::DrawPasses(RenderGraph& graph, const std::vector<PassInfo>& passes)
	{
		const float font = ImGui::GetFontSize();
		const float sortWidth = font * 7.0f;
		const bool sources = std::ranges::any_of(passes, [](const PassInfo& pass) { return !pass.declaredFile.empty(); });
		viewportui::SearchInput("##passes", sources ? "Search passes or source files" : "Search passes", m_search, sizeof(m_search), std::max(font * 6.0f, ImGui::GetContentRegionAvail().x - sortWidth - 6.0f));
		ImGui::SameLine(0.0f, 6.0f);
		ImGui::SetNextItemWidth(sortWidth);
		ImGui::Combo("##sort", &m_sort, "By cost\0By order\0By name\0");

		Legend("Graphics", kGraphicsColor);
		ImGui::SameLine(0.0f, 14.0f);
		Legend("Compute", kComputeColor);
		const auto skipped = std::ranges::count_if(passes, &PassInfo::isDebugDisabled);
		const std::string note = skipped == 0 ? "Untick to skip a pass" : std::format("{} skipped, turn on", skipped);
		const float noteWidth = ImGui::CalcTextSize(note.c_str()).x;
		ImGui::SameLine();
		if (ImGui::GetContentRegionAvail().x >= noteWidth)
		{
			ImGui::SetCursorPosX(ImGui::GetContentRegionMax().x - noteWidth);
		}
		else
		{
			ImGui::NewLine();
		}
		ImGui::TextColored(skipped == 0 ? chrome::kMuted : chrome::kAccentHi, "%s", note.c_str());
		if (skipped > 0)
		{
			ImGui::SetItemTooltip("Turn every pass back on");
			ImGui::SetMouseCursor(ImGui::IsItemHovered() ? ImGuiMouseCursor_Hand : ImGui::GetMouseCursor());
			if (ImGui::IsItemClicked())
			{
				graph.ClearDebugDisabledPasses();
			}
		}

		const auto shownMs = [this](const PassInfo* pass) { return m_history.at(pass->name).shownMs; };
		std::vector<const PassInfo*> rows;
		float longest = 0.001f;
		float nameWidth = 0.0f;
		for (const PassInfo& pass: passes)
		{
			longest = std::max(longest, shownMs(&pass));
			if (Matches(pass, m_search))
			{
				rows.push_back(&pass);
				nameWidth = std::max(nameWidth, ImGui::CalcTextSize(ShortRenderPassName(pass.name).c_str()).x);
			}
		}
		nameWidth = std::min(nameWidth, ImGui::GetContentRegionAvail().x * 0.45f);
		if (m_sort == 0)
		{
			std::ranges::stable_sort(rows, [&](const PassInfo* a, const PassInfo* b) { return shownMs(a) > shownMs(b); });
		}
		else if (m_sort == 2)
		{
			std::ranges::stable_sort(rows, {}, &PassInfo::name);
		}
		if (m_picked.empty() && !passes.empty())
		{
			m_picked = std::ranges::max_element(passes, {}, [&](const PassInfo& pass) { return shownMs(&pass); })->name;
		}

		// Searching shows every match; otherwise the many tiny passes wait behind one line.
		const auto small = [&](const PassInfo* pass) { return m_search[0] == '\0' && !pass->isDebugDisabled && shownMs(pass) < kSmallMs; };
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
		for (const PassInfo* pass: rows)
		{
			if (!small(pass))
			{
				DrawRow(graph, *pass, longest, nameWidth);
			}
		}
		if (rows.empty())
		{
			ImGui::TextDisabled("No pass matches.");
		}
		if (const auto hidden = std::ranges::count_if(rows, small); hidden > 0)
		{
			const std::string more = std::format("{}   {} more {}, each under 0.1 ms###small", m_showSmall ? ICON_FA_CARET_DOWN : ICON_FA_CARET_RIGHT, hidden, hidden == 1 ? "pass" : "passes");
			if (chrome::GhostButton(more.c_str()))
			{
				m_showSmall = !m_showSmall;
			}
			for (const PassInfo* pass: rows)
			{
				if (m_showSmall && small(pass))
				{
					DrawRow(graph, *pass, longest, nameWidth);
				}
			}
		}
		ImGui::PopStyleVar();
		ImGui::Dummy(ImVec2(0.0f, 2.0f));
	}

	void RenderGraphPanel::DrawRow(RenderGraph& graph, const PassInfo& pass, const float longestMs, const float nameWidth)
	{
		const float font = ImGui::GetFontSize();
		const float height = std::floor(font * 1.75f);
		const float box = std::floor(font * 1.15f);
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const ImVec2 max(min.x + ImGui::GetContentRegionAvail().x, min.y + height);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		ImGui::PushID(pass.name.c_str());

		ImGui::SetNextItemAllowOverlap();
		app::NameNextWidget(pass.name);
		if (ImGui::InvisibleButton("##row",ImVec2(max.x - min.x, height)))
		{
			m_picked = pass.name;
		}
		const ImVec2 after = ImGui::GetCursorScreenPos();
		if (m_picked == pass.name)
		{
			drawList->AddRectFilled(min, max, chrome::U32(chrome::kSelectionBg));
			drawList->AddRectFilled(min, ImVec2(min.x + 3.0f, max.y), chrome::U32(chrome::kSelectionBar));
		}
		else if (ImGui::IsItemHovered())
		{
			drawList->AddRectFilled(min, max, chrome::U32(chrome::kHoverBg));
		}

		ImGui::SetCursorScreenPos(ImVec2(min.x + 8.0f, min.y + std::floor((height - box) * 0.5f)));
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, (box - font) * 0.5f));
		bool on = !pass.isDebugDisabled;
		if (ImGui::Checkbox("##on", &on))
		{
			graph.SetPassDebugDisabled(pass.name, !on);
		}
		ImGui::PopStyleVar();

		const float textY = min.y + (height - font) * 0.5f;
		const float nameX = min.x + 8.0f + box + 8.0f;
		const ImVec4& ink = on && !pass.isCulled ? chrome::kText : chrome::kFaint;
		drawList->PushClipRect(ImVec2(nameX, min.y), ImVec2(nameX + nameWidth, max.y), true);
		drawList->AddText(ImVec2(nameX, textY), chrome::U32(ink), ShortRenderPassName(pass.name).c_str());
		drawList->PopClipRect();

		const float ms = m_history.at(pass.name).shownMs;
		const std::string cost = !on ? "skipped" : pass.isCulled ? "unused" : ms >= 0.0995f ? std::format("{:.1f} ms", ms) : std::format("{:.3f} ms", ms);
		const float costWidth = ImGui::CalcTextSize("00.000 ms").x;
		drawList->AddText(ImVec2(max.x - 4.0f - ImGui::CalcTextSize(cost.c_str()).x, textY), chrome::U32(ink), cost.c_str());

		const float barLeft = nameX + nameWidth + 12.0f;
		const float barRight = max.x - costWidth - 10.0f;
		if (barRight > barLeft + 8.0f)
		{
			const float thick = std::floor(font * 0.6f);
			const float top = min.y + std::floor((height - thick) * 0.5f);
			drawList->AddRectFilled(ImVec2(barLeft, top), ImVec2(barRight, top + thick), chrome::U32(chrome::kPanelHi));
			if (on && ms > 0.0f)
			{
				const float length = std::max(1.0f, (barRight - barLeft) * std::min(1.0f, ms / longestMs));
				drawList->AddRectFilled(ImVec2(barLeft, top), ImVec2(barLeft + length, top + thick), chrome::U32(pass.isCompute ? kComputeColor : kGraphicsColor));
			}
		}
		ImGui::PopID();
		ImGui::SetCursorScreenPos(after);
	}

	void RenderGraphPanel::DrawPicked(app::LayerContext& context, const std::vector<PassInfo>& passes)
	{
		const auto picked = std::ranges::find(passes, m_picked, &PassInfo::name);
		if (picked == passes.end())
		{
			return;
		}
		const PassInfo& pass = *picked;
		const std::string header = std::string(ICON_FA_LINK "  ") + ShortRenderPassName(pass.name) + "###picked";
		const bool open = iw::SectionHeader(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
		const char* kind = pass.isAsyncCompute ? "Async compute" : pass.isCompute ? "Compute" : "Graphics";
		const float small = ImGui::GetFontSize() * 0.86f;
		const ImVec2 kindSize = chrome::MeasureSized(small, kind);
		const ImVec2 headerMin = ImGui::GetItemRectMin();
		const ImVec2 headerMax = ImGui::GetItemRectMax();
		chrome::TextSized(ImGui::GetWindowDrawList(), small, ImVec2(headerMax.x - kindSize.x - 6.0f, (headerMin.y + headerMax.y - kindSize.y) * 0.5f), chrome::kMuted, kind);
		if (!open)
		{
			return;
		}

		const auto show = [&](const std::uint32_t transient)
		{
			TextureInspectorPanel::ShowRequest() = std::format("RenderGraph.Transient.Aliased[{}]", transient);
			if (const auto* windows = context.TryGet<EditorWindowActions>(); windows != nullptr && windows->focusWindow)
			{
				windows->focusWindow("Textures");
			}
		};

		ChipRow reads("Reads");
		const bool named = !pass.consumedFrameProducts.empty() || !pass.consumedDrawLists.empty();
		for (const auto names: {&PassInfo::consumedFrameProducts, &PassInfo::consumedDrawLists})
		{
			const auto made = names == &PassInfo::consumedFrameProducts ? &PassInfo::producedFrameProducts : &PassInfo::producedDrawLists;
			for (const std::string& name: pass.*names)
			{
				const auto maker = std::ranges::find_if(passes, [&](const PassInfo& other) { return std::ranges::contains(other.*made, name); });
				const std::string tip = maker != passes.end() ? "Made by " + ShortRenderPassName(maker->name) + ", click to go there" : "Made outside the graph";
				if (reads.Add(ICON_FA_EYE, DataLabel(name), tip.c_str()) && maker != passes.end())
				{
					m_picked = maker->name;
				}
			}
		}
		for (const auto& resource: pass.resources)
		{
			// The named data above is made of these same resources.
			if (resource.writes || named)
			{
				continue;
			}
			// The pass that filled it last before this one says more than the number it goes by.
			const PassInfo* writer = nullptr;
			for (auto it = passes.begin(); it != picked; ++it)
			{
				if (std::ranges::any_of(it->resources, [&](const auto& other) { return other.writes && other.kind == resource.kind && other.id == resource.id; }))
				{
					writer = &*it;
				}
			}
			if (writer != nullptr && reads.Add(ICON_FA_EYE, "from " + ShortRenderPassName(writer->name), "Go to this pass"))
			{
				m_picked = writer->name;
			}
		}

		ChipRow writes("Writes");
		for (const auto* names: {&pass.producedFrameProducts, &pass.producedDrawLists})
		{
			for (const std::string& name: *names)
			{
				writes.Add(ICON_FA_PENCIL, DataLabel(name), nullptr);
			}
		}
		std::optional<std::uint32_t> output;
		int colours = 0;
		for (const auto& resource: pass.resources)
		{
			if (!resource.writes)
			{
				continue;
			}
			// A multisampled picture cannot be shown, but what it resolves into can.
			if (!output.has_value() || (resource.usage == "Resolve" && resource.transientImage.has_value()))
			{
				output = resource.transientImage;
			}
			std::string name = resource.kind == PassInfo::ResourceAccessInfo::Kind::Buffer ? "Buffer" : resource.usage == "Depth write" ? "Depth" : resource.usage == "Resolve" ? "Resolved colour" : "Image";
			if (resource.usage == "Color write")
			{
				name = ++colours == 1 ? "Colour" : std::format("Colour {}", colours);
			}
			if (writes.Add(ICON_FA_PENCIL, name, resource.transientImage.has_value() ? "Show in Textures" : nullptr))
			{
				show(*resource.transientImage);
			}
		}

		for (const std::string& warning: pass.contractWarnings)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, chrome::kWarning);
			ImGui::TextWrapped("%s", warning.c_str());
			ImGui::PopStyleColor();
		}
		ImGui::Dummy(ImVec2(0.0f, 1.0f));
		if (output.has_value() && chrome::OutlineButton(ICON_FA_IMAGE "  Show its output"))
		{
			show(*output);
		}
		if (!pass.declaredFile.empty())
		{
			if (output.has_value())
			{
				chrome::SameLineOrWrap(chrome::ButtonWidth(ICON_FA_FILE_CODE "  Open source"));
			}
			if (chrome::GhostButton(ICON_FA_FILE_CODE "  Open source"))
			{
				OpenInEditor(pass.declaredFile, static_cast<int>(pass.declaredLine));
			}
			ImGui::SetItemTooltip("%s:%u", pass.declaredFile.c_str(), static_cast<unsigned>(pass.declaredLine));
		}
		ImGui::Dummy(ImVec2(0.0f, 2.0f));
	}

	void RenderGraphPanel::DrawAllocation(app::LayerContext& context, const RenderGraph& graph, const std::vector<PassInfo>& passes) const
	{
		const FrameStats stats = graph.GetFrameStats();
		const FrameResourceContext frame = graph.GetLastFrameContext();
		float cpuMs = 0.0f;
		for (const PassInfo& pass: passes)
		{
			cpuMs += pass.lastCpuTimeMs;
		}
		iw::PropText("Heap", "%.1f of %.1f MB", Megabytes(stats.heapUsed), Megabytes(stats.heapCapacity));
		iw::PropText("Without reuse", "%.1f MB", Megabytes(stats.transientLogicalBytes));
		iw::PropText("Sharing memory", "%u images, %u buffers", static_cast<unsigned>(stats.aliasedImageCount), static_cast<unsigned>(stats.aliasedBufferCount));
		iw::PropText("Cache", "%llu hits, %llu misses, %llu kept", static_cast<unsigned long long>(stats.transientCacheHit), static_cast<unsigned long long>(stats.transientCacheMiss), static_cast<unsigned long long>(stats.cacheSize));
		iw::PropText("Barriers", "%u", static_cast<unsigned>(stats.barrierCount));
		iw::PropText("Drawn at", "%u x %u", frame.extent.width, frame.extent.height);
		iw::PropText("CPU, passes", "%.2f ms", static_cast<double>(cpuMs));
		if (const auto* imgui = context.TryGet<ImguiSubsystem>())
		{
			iw::PropText("CPU, editor", "%.2f ms", static_cast<double>(imgui->GetLastRenderCpuTimeMs()));
		}

		if (const auto picked = std::ranges::find(passes, m_picked, &PassInfo::name); picked != passes.end())
		{
			const PassInfo& pass = *picked;
			ImGui::Dummy(ImVec2(0.0f, 2.0f));
			ImGui::TextDisabled("%s", ShortRenderPassName(pass.name).c_str());
			const PassHistory& history = m_history.at(pass.name);
			std::array<float, kCpuSamples> ordered{};
			for (std::size_t i = 0; i < history.count; ++i)
			{
				ordered[i] = history.cpuMs[(history.head + history.cpuMs.size() - history.count + i) % history.cpuMs.size()];
			}
			const float most = *std::ranges::max_element(ordered);
			const std::string overlay = std::format("CPU {:.3f} ms, at most {:.3f}", pass.lastCpuTimeMs, most);
			ImGui::PlotLines("##cpu", ordered.data(), static_cast<int>(history.count), 0, overlay.c_str(), 0.0f, std::max(0.05f, most * 1.25f), ImVec2(-1.0f, ImGui::GetFontSize() * 4.0f));
			iw::PropText("Its barriers", "%u image, %u buffer, %u signal", pass.preBarrierCount, pass.bufferBarrierCount, pass.signalBarrierCount);
			if (pass.extentOverride.has_value())
			{
				iw::PropText("Its size", "%u x %u", pass.extentOverride->width, pass.extentOverride->height);
			}
			if (!pass.logicalDependencies.empty())
			{
				iw::PropText("Runs after", "%s", Joined(pass.logicalDependencies).c_str());
			}
			if (pass.hasSideEffects)
			{
				iw::PropText("Always runs", "%s", pass.sideEffectReason.empty() ? "Yes" : pass.sideEffectReason.c_str());
			}
		}

		const auto products = graph.GetBlackboard().GetProducts();
		if (!products.empty())
		{
			ImGui::Dummy(ImVec2(0.0f, 2.0f));
			if (ImGui::BeginTable("##products", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_Resizable))
			{
				ImGui::TableSetupColumn("Shared data");
				ImGui::TableSetupColumn("From");
				ImGui::TableSetupColumn("Used by");
				ImGui::TableHeadersRow();
				for (const auto& product: products)
				{
					const std::string users = Joined(product.consumerPasses);
					ImGui::TableNextRow();
					ImGui::TableSetColumnIndex(0);
					ImGui::TextUnformatted(product.name.c_str());
					ImGui::SetItemTooltip("%s", product.typeName.c_str());
					ImGui::TableSetColumnIndex(1);
					ImGui::TextDisabled("%s", product.producerPass.empty() ? "outside the graph" : product.producerPass.c_str());
					ImGui::TableSetColumnIndex(2);
					ImGui::TextDisabled("%s", users.empty() ? "nothing" : users.c_str());
					if (!users.empty())
					{
						ImGui::SetItemTooltip("%s", users.c_str());
					}
				}
				ImGui::EndTable();
			}
		}
	}
} // namespace aether::editor
