#include "PerformancePanel.hpp"
#include "AetherCore.hpp"
#include "debug/EditorChrome.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <string>
#include <vector>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include "Icons.hpp"
#include "PlayState.hpp"

#include "debug/EditorWindowActions.hpp"
#include "debug/InspectorWidgets.hpp"
#include "debug/ViewportWidgets.hpp"
#include "layers/AppLayer.hpp"
#include "scene/WorldStreaming.hpp"
#include "scripting/SceneContext.hpp"
#include "utils/FrameStats.hpp"
#include "utils/Profiler.hpp"
#include "utils/TomlConfig.hpp"

namespace aether::editor
{
	namespace
	{
		constexpr ImVec4 kFrameColor{0.37f, 0.51f, 0.69f, 1.0f};
		constexpr ImVec4 kGameColor{0.80f, 0.55f, 0.24f, 1.0f};
		constexpr ImVec4 kCapColor{0.42f, 0.41f, 0.39f, 1.0f};
		constexpr ImVec4 kOtherColor{0.51f, 0.62f, 0.33f, 1.0f};

		// The end of the timeline, no further back than `from`.
		void Take(const FrameTimeline& timeline, std::uint64_t from, std::vector<FrameTiming>& out)
		{
			const std::uint64_t recorded = timeline.FrameCount();
			const std::uint64_t count = recorded > from ? recorded - from + 1 : 0;
			out.resize(static_cast<std::size_t>(std::min<std::uint64_t>(count, FrameTimeline::kCapacity)));
			out.resize(timeline.Snapshot(out));
			if (out.empty())
			{
				return;
			}
			// A record's wallMs is clocked at the start of its frame, so it measures the work of
			// the record before it. Put the two together, or a slow frame is blamed on the next.
			for (std::size_t i = out.size() - 1; i > 0; --i)
			{
				out[i].gameWorkMs = out[i - 1].gameWorkMs;
				out[i].inFlightWaitMs = out[i - 1].inFlightWaitMs;
				out[i].pacerIdleMs = out[i - 1].pacerIdleMs;
				out[i].renderExecMs = out[i - 1].renderExecMs;
				out[i].presentWaitMs = out[i - 1].presentWaitMs;
			}
			out.erase(out.begin());
		}

		void DrawStreamingValue(const char* label, const nlohmann::json& value)
		{
			if (value.is_object() || value.is_array())
			{
				if (ImGui::TreeNode(label))
				{
					if (value.is_object())
					{
						for (auto it = value.begin(); it != value.end(); ++it)
						{
							DrawStreamingValue(it.key().c_str(), it.value());
						}
					}
					else
					{
						for (std::size_t i = 0; i < value.size(); ++i)
						{
							const auto index = std::to_string(i);
							DrawStreamingValue(index.c_str(), value[i]);
						}
					}
					ImGui::TreePop();
				}
			}
			else
			{
				const auto text = value.is_string() ? value.get<std::string>() : value.dump();
				ImGui::TextWrapped("%s: %s", label, text.c_str());
			}
		}

		float MeanOf(std::span<const FrameTiming> frames, float FrameTiming::*field)
		{
			float total = 0.0f;
			for (const FrameTiming& frame: frames)
			{
				total += frame.*field;
			}
			return frames.empty() ? 0.0f : total / static_cast<float>(frames.size());
		}

		// One figure: what it is, its value, and a line on what to make of it.
		void Figure(ImVec2 pos, const char* caption, const std::string& value, const std::string& note, const ImVec4& color)
		{
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const float font = ImGui::GetFontSize();
			chrome::TextSized(drawList, font * 0.86f, pos, chrome::kMuted, caption);
			chrome::TextSized(drawList, font * 1.5f, ImVec2(pos.x, pos.y + font * 1.0f), color, value.c_str());
			chrome::TextSized(drawList, font * 0.86f, ImVec2(pos.x, pos.y + font * 2.65f), chrome::kMuted, note.c_str());
		}
	} // namespace

	void PerformancePanel::LoadSettings(TomlConfig& config, app::LayerContext& /*context*/)
	{
		m_budgetHz = std::clamp(static_cast<int>(config.GetFloat("performance.budget_hz", 60.0f)), 24, 360);
	}

	void PerformancePanel::SaveSettings(TomlConfig& config, app::LayerContext& /*context*/) const
	{
		config.Set("performance.budget_hz", m_budgetHz);
	}

	// A frame held to the refresh rate lands a hair either side of it, which is on time.
	bool PerformancePanel::OverBudget(const FrameTiming& frame) const
	{
		return frame.wallMs > BudgetMs() * 1.1f;
	}

	void PerformancePanel::OnUpdate(app::LayerContext& context)
	{
		// Here and not while drawing: the run has to be kept even if this window is closed.
		const auto* playState = context.TryGet<app::PlayState>();
		const auto* timeline = context.TryGet<FrameTimeline>();
		const bool playing = playState != nullptr && playState->IsPlaying();
		if (timeline == nullptr || playing == m_playing)
		{
			return;
		}
		m_playing = playing;
		if (playing)
		{
			// The frame being timed now set the game up, and the record after it measures that.
			m_playFrom = timeline->FrameCount() + 2;
			m_view = kPlayed;
			m_held = false;
			m_picked = kNoFrame;
			m_played.clear();
		}
		else if (!m_held)
		{
			Take(*timeline, m_playFrom, m_played);
		}
	}

	void PerformancePanel::DrawBar(const FrameTimeline& timeline, const bool idle)
	{
		if (viewportui::Segments("view", {"Live", "While playing"}, m_view))
		{
			m_picked = kNoFrame;
			m_held = false;
		}

		const char* note = "";
		if (m_view == kPlayed)
		{
			note = m_playing ? "Recording this run" : m_played.empty() ? "Press Play to record a run" : "The last play run";
		}
		else if (idle)
		{
			note = "The editor is resting at 10 frames a second";
		}

		constexpr int kRates[] = {30, 60, 90, 120, 144};
		const std::string budget = std::format("{} Hz budget", m_budgetHz);
		const float square = ImGui::GetFrameHeight() + 2.0f;
		const float comboWidth = ImGui::CalcTextSize("144 Hz budget").x + ImGui::GetFrameHeight() + 18.0f;
		const float right = ImGui::GetWindowContentRegionMax().x - comboWidth - square * 2.0f - 12.0f;
		ImGui::SameLine(0.0f, 12.0f);
		ImGui::AlignTextToFramePadding();
		if (ImGui::GetCursorPosX() + ImGui::CalcTextSize(note).x < right)
		{
			ImGui::TextDisabled("%s", note);
			ImGui::SameLine();
		}
		if (ImGui::GetCursorPosX() < right)
		{
			ImGui::SetCursorPosX(right);
		}
		ImGui::SetNextItemWidth(comboWidth);
		if (ImGui::BeginCombo("##budget", budget.c_str()))
		{
			for (const int rate: kRates)
			{
				if (ImGui::Selectable(std::format("{} Hz   {:.1f} ms", rate, 1000.0 / rate).c_str(), rate == m_budgetHz))
				{
					m_budgetHz = rate;
				}
			}
			ImGui::EndCombo();
		}
		ImGui::SameLine(0.0f, 6.0f);
		ImGui::BeginDisabled(m_view == kPlayed && !m_playing);
		if (chrome::GhostIconButton(m_held ? ICON_FA_PLAY : ICON_FA_PAUSE, "##hold", ImVec2(square, ImGui::GetFrameHeight()), m_held ? chrome::kAccentHi : chrome::kMuted))
		{
			m_held = !m_held;
		}
		ImGui::EndDisabled();
		ImGui::SetItemTooltip("%s", m_held ? "Carry on measuring" : "Hold the graph still");
		ImGui::SameLine(0.0f, 6.0f);
		if (chrome::GhostIconButton(ICON_FA_TRASH, "##clear", ImVec2(square, ImGui::GetFrameHeight())))
		{
			(m_view == kPlayed ? m_playFrom : m_liveFrom) = timeline.FrameCount();
			Frames().clear();
			m_picked = kNoFrame;
		}
		ImGui::SetItemTooltip("Clear these frames");
	}

	void PerformancePanel::DrawNumbers(const FrameTimingStats& stats, const bool judged, const float width)
	{
		const std::vector<FrameTiming>& frames = Frames();
		const float font = ImGui::GetFontSize();
		const float rowHeight = font * 4.3f;
		const ImVec2 pos = ImGui::GetCursorScreenPos();
		const float column = width * 0.5f;
		const auto figure = [&](int x, int y) { return ImVec2(pos.x + column * static_cast<float>(x), pos.y + rowHeight * static_cast<float>(y)); };

		Figure(figure(0, 0), "Typical frame", std::format("{:.1f} ms", stats.medianMs), std::format("{:.0f} FPS", stats.medianMs > 0.0f ? 1000.0f / stats.medianMs : 0.0f), chrome::kText);
		const bool slow = judged && stats.p99Ms > BudgetMs() * 1.1f;
		Figure(figure(1, 0), "Slowest 1%", std::format("{:.1f} ms", stats.p99Ms), !judged ? "" : slow ? "over budget" : "in budget", slow ? chrome::kAccentHi : chrome::kText);
		Figure(figure(0, 1), "Game work", std::format("{:.1f} ms", MeanOf(frames, &FrameTiming::gameWorkMs)), "per frame", chrome::kText);

		const auto over = [this](const FrameTiming& frame) { return OverBudget(frame); };
		const auto spikes = judged ? std::ranges::count_if(frames, over) : 0;
		Figure(figure(1, 1), "Spikes", judged ? std::to_string(spikes) : "-", spikes > 0 ? "click to jump" : "", chrome::kText);
		if (spikes > 0)
		{
			ImGui::SetCursorScreenPos(figure(1, 1));
			if (ImGui::InvisibleButton("##spikes", ImVec2(column - 8.0f, rowHeight - 4.0f)))
			{
				// The next one after the picked frame, round to the first again.
				const auto after = std::ranges::find_if(frames, [&](const FrameTiming& frame) { return over(frame) && m_picked != kNoFrame && frame.frameIndex > m_picked; });
				m_picked = (after != frames.end() ? after : std::ranges::find_if(frames, over))->frameIndex;
			}
			ImGui::SetMouseCursor(ImGui::IsItemHovered() ? ImGuiMouseCursor_Hand : ImGui::GetMouseCursor());
		}
		ImGui::SetCursorScreenPos(pos);
		ImGui::Dummy(ImVec2(width, rowHeight * 2.0f - font * 0.6f));
	}

	void PerformancePanel::DrawFrames(const FrameTimingStats& stats, const bool judged)
	{
		const std::vector<FrameTiming>& frames = Frames();
		const float font = ImGui::GetFontSize();
		const ImVec2 pos = ImGui::GetCursorScreenPos();
		const ImVec2 size(std::max(ImGui::GetContentRegionAvail().x, 60.0f), font * 6.4f);
		const ImVec2 max(pos.x + size.x, pos.y + size.y);
		ImGui::InvisibleButton("##frames", size);
		const bool hovered = ImGui::IsItemHovered();
		const bool clicked = ImGui::IsItemClicked();

		// A bar stands for several frames when they do not all fit, and shows the slowest of
		// them: a spike must never be averaged away.
		constexpr float kBarWidth = 5.0f;
		const auto room = static_cast<std::size_t>(size.x / kBarWidth);
		const std::size_t perBar = std::max<std::size_t>(1, (frames.size() + room - 1) / room);
		const std::size_t bars = (frames.size() + perBar - 1) / perBar;
		const float budget = BudgetMs();
		// Fixed by the budget and the typical slow frame, so the graph does not breathe.
		const float top = std::clamp(stats.p99Ms * 1.15f, budget * 1.3f, std::max(budget * 4.0f, stats.medianMs * 1.4f));

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const float left = max.x - static_cast<float>(bars) * kBarWidth;
		const FrameTiming* under = nullptr;
		for (std::size_t bar = 0; bar < bars; ++bar)
		{
			const auto first = frames.begin() + static_cast<std::ptrdiff_t>(bar * perBar);
			const auto last = frames.begin() + static_cast<std::ptrdiff_t>(std::min(frames.size(), (bar + 1) * perBar));
			const FrameTiming& frame = *std::max_element(first, last, [](const FrameTiming& a, const FrameTiming& b) { return a.wallMs < b.wallMs; });
			const float x = left + static_cast<float>(bar) * kBarWidth;
			const float height = std::clamp(frame.wallMs / top, 0.0f, 1.0f) * size.y;
			const bool picked = m_picked != kNoFrame && m_picked >= first->frameIndex && m_picked <= (last - 1)->frameIndex;
			if (hovered && ImGui::GetIO().MousePos.x >= x && ImGui::GetIO().MousePos.x < x + kBarWidth)
			{
				under = &frame;
				drawList->AddRectFilled(ImVec2(x, pos.y), ImVec2(x + kBarWidth - 1.0f, max.y), chrome::U32(chrome::WithAlpha(chrome::kText, 0.08f)));
			}
			const ImVec4& color = !judged ? kCapColor : OverBudget(frame) ? chrome::kAccentHi : kFrameColor;
			drawList->AddRectFilled(ImVec2(x, max.y - height), ImVec2(x + kBarWidth - 1.0f, max.y), chrome::U32(color));
			if (picked)
			{
				drawList->AddRect(ImVec2(x - 1.0f, max.y - height - 1.0f), ImVec2(x + kBarWidth, max.y + 1.0f), chrome::U32(chrome::kText));
			}
		}

		const float line = max.y - budget / top * size.y;
		for (float x = pos.x; x < max.x; x += 9.0f)
		{
			drawList->AddLine(ImVec2(x, line), ImVec2(std::min(x + 5.0f, max.x), line), chrome::U32(chrome::kMuted));
		}
		const std::string budgetText = std::format("{:.1f} ms", budget);
		const ImVec2 budgetSize = chrome::MeasureSized(font * 0.86f, budgetText.c_str());
		const ImVec2 budgetPos(max.x - budgetSize.x - 3.0f, std::max(pos.y, line - budgetSize.y - 2.0f));
		drawList->AddRectFilled(ImVec2(budgetPos.x - 3.0f, budgetPos.y), ImVec2(max.x, budgetPos.y + budgetSize.y), chrome::U32(chrome::WithAlpha(chrome::kBg, 0.85f)), 2.0f);
		chrome::TextSized(drawList, font * 0.86f, budgetPos, chrome::kMuted, budgetText.c_str());

		if (under != nullptr)
		{
			if (clicked)
			{
				m_picked = under->frameIndex;
			}
			ImGui::SetTooltip("%.2f ms, %.2f ms of it game work", static_cast<double>(under->wallMs), static_cast<double>(under->gameWorkMs));
		}

		ImGui::Dummy(ImVec2(0.0f, 2.0f));
		const std::string key = perBar == 1 ? "Each bar is one frame, newest on the right" : std::format("Each bar is the slowest of {} frames, newest on the right", perBar);
		chrome::TextSized(drawList, font * 0.86f, ImGui::GetCursorScreenPos(), chrome::kMuted, key.c_str());
		ImGui::Dummy(ImVec2(0.0f, font));
	}

	void PerformancePanel::DrawPickedFrame(app::LayerContext& context)
	{
		const std::vector<FrameTiming>& frames = Frames();
		auto frame = std::ranges::find(frames, m_picked, &FrameTiming::frameIndex);
		const bool picked = frame != frames.end();
		if (!picked)
		{
			frame = std::ranges::max_element(frames, {}, &FrameTiming::wallMs);
		}

		// The game thread's own timeline, whose parts follow one another and add up to the
		// frame. What the render thread and the GPU do overlaps them, so it is not a part.
		struct Part
		{
			const char* label;
			float ms;
			ImVec4 color;
			const char* advice;
			const char* window;
		};
		const float cap = frame->pacerWaitMs + frame->pacerIdleMs;
		const float known = frame->gameWorkMs + frame->inFlightWaitMs + cap;
		// Presenting that takes most of the wait means the picture was ready and the screen was not.
		// A frame over budget had no time to spare, whatever the present was waiting on.
		const bool screen = frame->presentWaitMs > frame->inFlightWaitMs * 0.7f && !OverBudget(*frame);
		const Part parts[] = {
		        {"Game", frame->gameWorkMs, kGameColor, "Most of this frame was the game's own work: scripts, physics and animation.", nullptr},
		        {"Waiting for the picture", frame->inFlightWaitMs, kFrameColor,
		                screen ? "Most of this frame was spent waiting for the screen to refresh, so there was time to spare." : "Most of this frame was spent waiting for the picture to be drawn. Open Render Graph to see each pass.",
		                screen ? nullptr : "Render Graph"},
		        {"Frame cap", cap, kCapColor, "Most of this frame was the frame cap holding the editor back, so there was time to spare.", nullptr},
		        {"Other", std::max(0.0f, frame->wallMs - known), kOtherColor, "Most of this frame was outside the game loop, such as Windows or a debugger.", nullptr},
		};

		const float font = ImGui::GetFontSize();
		ImGui::Text("%s frame: %.1f ms", picked ? "Selected" : "Slowest", static_cast<double>(frame->wallMs));
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		for (const Part& part: parts)
		{
			if (part.ms < 0.05f)
			{
				continue;
			}
			const std::string label = std::format("{} {:.1f}", part.label, part.ms);
			const float width = font + chrome::MeasureSized(font * 0.86f, label.c_str()).x;
			ImGui::SameLine(0.0f, 16.0f);
			if (ImGui::GetContentRegionAvail().x < width)
			{
				ImGui::NewLine();
			}
			const ImVec2 at = ImGui::GetCursorScreenPos();
			drawList->AddRectFilled(ImVec2(at.x, at.y + font * 0.2f), ImVec2(at.x + font * 0.65f, at.y + font * 0.85f), chrome::U32(part.color));
			chrome::TextSized(drawList, font * 0.86f, ImVec2(at.x + font, at.y + font * 0.08f), chrome::kMuted, label.c_str());
			ImGui::Dummy(ImVec2(width, font));
		}

		const ImVec2 bar = ImGui::GetCursorScreenPos();
		const float width = ImGui::GetContentRegionAvail().x;
		const float height = font * 1.5f;
		// The whole bar is the budget, or the frame if that is longer.
		const float scale = width / std::max({frame->wallMs, BudgetMs(), known});
		drawList->AddRectFilled(bar, ImVec2(bar.x + width, bar.y + height), chrome::U32(chrome::kPanelHi), 2.0f);
		float x = bar.x;
		for (const Part& part: parts)
		{
			drawList->AddRectFilled(ImVec2(x, bar.y), ImVec2(x + part.ms * scale, bar.y + height), chrome::U32(part.color));
			x += part.ms * scale;
		}
		ImGui::Dummy(ImVec2(width, height + 2.0f));

		const Part& most = *std::ranges::max_element(parts, {}, &Part::ms);
		if (most.window == nullptr)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, chrome::kMuted);
			ImGui::TextWrapped("%s", most.advice);
			ImGui::PopStyleColor();
		}
		else if (chrome::GhostButton(std::format(ICON_FA_ARROW_RIGHT "  {}", most.advice).c_str()))
		{
			if (const auto* windows = context.TryGet<EditorWindowActions>(); windows != nullptr && windows->focusWindow)
			{
				windows->focusWindow(most.window);
			}
		}
	}

	void PerformancePanel::DrawPhaseBreakdown(const std::span<const FrameTiming> frames) const
	{
		if (!ImGui::BeginTable("##phases", 2, ImGuiTableFlags_RowBg))
		{
			return;
		}
		ImGui::TableSetupColumn("Phase", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 14.0f);
		ImGui::TableSetupColumn("Mean", ImGuiTableColumnFlags_WidthStretch);
		const struct
		{
			const char* label;
			float FrameTiming::*field;
		} rows[] = {
		        {"Game work", &FrameTiming::gameWorkMs},
		        {"In-flight wait", &FrameTiming::inFlightWaitMs},
		        {"Frame cap wait", &FrameTiming::pacerWaitMs},
		        {"Latency pacer idle", &FrameTiming::pacerIdleMs},
		        {"Input staleness", &FrameTiming::inputStaleMs},
		        {"Loop tail", &FrameTiming::tailMs},
		        {"Render exec", &FrameTiming::renderExecMs},
		        {"Present wait", &FrameTiming::presentWaitMs},
		};
		for (const auto& row: rows)
		{
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(row.label);
			ImGui::TableNextColumn();
			ImGui::Text("%.3f", static_cast<double>(MeanOf(frames, row.field)));
		}

		// The producer's phases against the frame they have to fit inside. Render exec and
		// present wait belong to the render thread and overlap the producer, so they are
		// excluded from the sum rather than double-counted.
		const float accounted = MeanOf(frames, &FrameTiming::gameWorkMs) + MeanOf(frames, &FrameTiming::inFlightWaitMs)
		        + MeanOf(frames, &FrameTiming::pacerWaitMs) + MeanOf(frames, &FrameTiming::pacerIdleMs)
		        + MeanOf(frames, &FrameTiming::tailMs);
		const float wall = MeanOf(frames, &FrameTiming::wallMs);
		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		ImGui::TextDisabled("Accounted for, of the frame");
		ImGui::TableNextColumn();
		const bool balances = wall <= 0.0f || std::abs(wall - accounted) < wall * 0.1f;
		ImGui::TextColored(balances ? chrome::kMuted : chrome::kWarning, "%.3f of %.3f", static_cast<double>(accounted), static_cast<double>(wall));
		ImGui::EndTable();
	}

	void PerformancePanel::DrawLatency(app::LayerContext& context) const
	{
		auto* engine = context.TryGet<AetherCore>();
		if (engine == nullptr)
		{
			return;
		}
		// The only end-to-end number here: from the frame sampling input to that frame being
		// on screen, measured by the present-wait thread. Everything in the breakdown above is
		// a component of it, and none of them is a substitute for it.
		const float latchToFlip = engine->LatchToFlipMs();
		if (latchToFlip > 0.0f)
		{
			ImGui::Text("%.2f ms", static_cast<double>(latchToFlip));
			ImGui::SameLine();
			ImGui::TextDisabled("from input to the screen, measured");
		}
		else
		{
			ImGui::TextDisabled("Not measured: the graphics driver lacks VK_KHR_present_wait.");
		}

		// Focus decides whether the compositor throttles this window at all, so a reading
		// taken while it is in the background describes a machine nobody is looking at.
		if (!engine->IsWindowFocused())
		{
			ImGui::TextColored(chrome::kWarning, ICON_FA_TRIANGLE_EXCLAMATION "  The window is not focused, so these numbers are not what you feel when using it.");
		}
	}

	void PerformancePanel::DrawSimVsReal(const std::span<const FrameTiming> frames) const
	{
		std::size_t clamped = 0;
		float lostMs = 0.0f;
		for (const FrameTiming& frame: frames)
		{
			if (frame.wallMs > frame.simDtMs + 0.01f)
			{
				++clamped;
				lostMs += frame.wallMs - frame.simDtMs;
			}
		}
		if (clamped == 0)
		{
			ImGui::TextColored(chrome::kSuccess, "The simulation received the full frame time.");
			return;
		}
		ImGui::TextColored(chrome::kWarning, "%zu of %zu frames were cut short, losing %.1f ms of simulation time.",
		        clamped, frames.size(), static_cast<double>(lostMs));
		ImGui::TextDisabled("The world advances slower than the clock, so motion falls behind.");
	}

	void PerformancePanel::DrawDetails(app::LayerContext& context, const FrameTimingStats& stats)
	{
		const std::vector<FrameTiming>& frames = Frames();
		ImGui::TextDisabled("min %.2f   median %.2f   p95 %.2f   p99 %.2f   max %.2f ms   %s",
		        static_cast<double>(stats.minMs), static_cast<double>(stats.medianMs), static_cast<double>(stats.p95Ms),
		        static_cast<double>(stats.p99Ms), static_cast<double>(stats.maxMs), std::string(SmoothnessLabel(stats.smoothness)).c_str());
		ImGui::SeparatorText("Where the time goes (mean ms)");
		DrawPhaseBreakdown(frames);
		ImGui::SeparatorText("Input latency");
		DrawLatency(context);
		ImGui::SeparatorText("Simulation and real time");
		DrawSimVsReal(frames);
		ImGui::SeparatorText("World streaming");
		if (const auto* scene = context.TryGet<app::scripting::SceneContext>(); scene != nullptr && scene->streaming != nullptr)
		{
			const auto diagnostics = nlohmann::json::parse(scene->streaming->GetDiagnosticsJson(), nullptr, false);
			if (diagnostics.is_object())
			{
				for (auto it = diagnostics.begin(); it != diagnostics.end(); ++it)
				{
					DrawStreamingValue(it.key().c_str(), it.value());
				}
			}
			else
			{
				ImGui::TextUnformatted("The streaming report could not be read.");
			}
		}
		else
		{
			ImGui::TextDisabled("Not in use.");
		}
	}

	void PerformancePanel::OnImGui(app::LayerContext& context)
	{
		AE_PROFILE_ZONE();

		const auto* engine = context.TryGet<AetherCore>();
		const bool idle = engine != nullptr && engine->IsIdleThrottled();
		// An idle editor reads 10 FPS, which looks like a catastrophe rather than the
		// deliberate power saving it is, so the tab says so.
		BeginWindow(idle ? "  idle" : "");
		const auto* timeline = context.TryGet<FrameTimeline>();
		if (timeline == nullptr)
		{
			// Deliberately no fallback to context.deltaTimeSeconds, which is clamped: reporting
			// it as frame time would hide every slow frame.
			ImGui::TextColored(chrome::kError, "No frame timeline available.");
			ImGui::End();
			return;
		}

		if (!m_held)
		{
			Take(*timeline, m_liveFrom, m_live);
			if (m_playing)
			{
				Take(*timeline, m_playFrom, m_played);
			}
		}
		DrawBar(*timeline, idle);
		ImGui::Dummy(ImVec2(0.0f, 2.0f));

		const std::vector<FrameTiming>& frames = Frames();
		if (frames.empty())
		{
			chrome::EmptyState(ICON_FA_CLOCK, "No frames yet", m_view == kPlayed ? "Press Play. The run stays here after you stop." : "They appear as the editor draws.");
			ImGui::End();
			return;
		}

		const FrameTimingStats stats = ComputeFrameStats(frames);
		// An editor resting on purpose has no budget to miss.
		const bool judged = m_view == kPlayed || !idle;
		const float font = ImGui::GetFontSize();
		const float numbers = font * 15.0f;
		const bool beside = ImGui::GetContentRegionAvail().x > numbers + font * 16.0f;
		DrawNumbers(stats, judged, beside ? numbers : ImGui::GetContentRegionAvail().x);
		if (beside)
		{
			ImGui::SameLine(0.0f, font);
		}
		ImGui::BeginGroup();
		DrawFrames(stats, judged);
		ImGui::EndGroup();

		ImGui::Separator();
		ImGui::Dummy(ImVec2(0.0f, 2.0f));
		DrawPickedFrame(context);
		ImGui::Dummy(ImVec2(0.0f, 4.0f));
		if (iw::SectionHeader("More detail"))
		{
			DrawDetails(context, stats);
		}
		ImGui::End();
	}
} // namespace aether::editor
