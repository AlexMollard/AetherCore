#include "layers/DebugLayer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <numeric>
#include <string>

#include <imgui.h>
#include <imgui_internal.h>

#include "AetherCore.hpp"
#include "Icons.hpp"
#include "PlayState.hpp"
#include "debug/ComponentDrawers.hpp"
#include "debug/ConsolePanel.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/NotificationCards.hpp"
#include "debug/ViewportPanel.hpp"
#include "editor/Notifications.hpp"
#include "rendering/RenderingSubsystem.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"
#include "scripting/CSharpScriptingSubsystem.hpp"
#include "utils/FrameTimeline.hpp"
#include "utils/LogRingBuffer.hpp"
#include "vulkan/Swapchain.hpp"

// The strip along the bottom: problems and the newest message, then what is selected and how
// fast the editor is running.
namespace aether::editor
{
	namespace
	{
		constexpr float kPad = 10.0f;
		constexpr float kGap = 6.0f;

		// A flat button that lights up under the pointer. The caller draws on top of it.
		bool Part(const char* id, const ImVec2 pos, const ImVec2 size, const char* tip)
		{
			ImGui::SetCursorScreenPos(pos);
			const bool pressed = ImGui::InvisibleButton(id, size);
			if (ImGui::IsItemHovered())
			{
				ImGui::GetWindowDrawList()->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), chrome::U32(chrome::WithAlpha(chrome::kAccent, ImGui::IsItemActive() ? 0.24f : 0.14f)));
				ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			}
			ImGui::SetItemTooltip("%s", tip);
			return pressed;
		}

		// The engine's own housekeeping only counts when something is wrong with it.
		bool IsNews(const LogRingBuffer::Record& record)
		{
			constexpr std::array<std::string_view, 7> kHousekeeping{"Engine", "Window", "Vulkan", "Render", "FileSystem", "UI", "Audio"};
			return record.level == LogLevel::Error || (record.level >= LogLevel::Info && std::ranges::find(kHousekeeping, record.category) == kHousekeeping.end());
		}

		// "Foo.cs:10  ; expected"
		std::string ProblemLine(const ScriptProblem& problem)
		{
			return problem.file.empty() ? problem.message : std::format("{}:{}  {}", problem.file.substr(problem.file.find_last_of("/\\") + 1), problem.line, problem.message);
		}

		std::string Clock(const double seconds)
		{
			const int whole = static_cast<int>(seconds);
			return std::format("{}:{:02}", whole / 60, whole % 60);
		}
	} // namespace

	float DebugLayer::StatusBarHeight()
	{
		return std::max(26.0f, ImGui::GetFrameHeight());
	}

	void DebugLayer::DrawStatusBar(app::LayerContext& context)
	{
		using namespace chrome;
		ImGui::PushStyleColor(ImGuiCol_ChildBg, kPanel);
		const bool visible = ImGui::BeginChild("##StatusBar", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
		ImGui::PopStyleColor();
		if (!visible)
		{
			ImGui::EndChild();
			return;
		}

		const auto* playState = context.TryGet<app::PlayState>();
		const bool playing = playState != nullptr && playState->IsPlaying();
		const auto* scripting = context.TryGet<app::scripting::CSharpScriptingSubsystem>();
		const bool building = (playState != nullptr && playState->IsCompiling()) || (scripting != nullptr && scripting->IsBuilding());

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const ImVec2 bar = ImGui::GetWindowPos();
		const ImVec2 size = ImGui::GetWindowSize();
		const float textY = bar.y + std::floor((size.y - ImGui::GetFontSize()) * 0.5f);
		const auto text = [&](const float x, const ImVec4& color, const char* words) { drawList->AddText(ImVec2(x, textY), U32(color), words); };
		const auto widthOf = [](const std::string& words) { return ImGui::CalcTextSize(words.c_str()).x; };
		drawList->AddLine(bar, ImVec2(bar.x + size.x, bar.y), U32(playing ? kAccent : kStroke));

		const auto openConsole = [&](auto&& show)
		{
			m_pendingFocusWindow = "Console";
			if (auto* console = dynamic_cast<ConsolePanel*>(FindPanelByName("Console")))
			{
				console->SetVisible(true);
				show(*console);
			}
		};
		const bool scriptsFailed = !m_scriptProblems.All().empty();

		// Problems.
		const LogRingBuffer::LevelCounts counts = LogRingBuffer::Get().Counts();
		const std::string errors = std::to_string(counts.error);
		const std::string warnings = std::to_string(counts.warn);
		const float errorIcon = widthOf(ICON_FA_CIRCLE_EXCLAMATION);
		const float warnIcon = widthOf(ICON_FA_TRIANGLE_EXCLAMATION);
		const float problemsWidth = kPad * 2.0f + errorIcon + 5.0f + widthOf(errors) + kGap * 1.5f + warnIcon + 5.0f + widthOf(warnings);
		const std::string problemsTip = std::format("{} error{}, {} warning{}", counts.error, counts.error == 1 ? "" : "s", counts.warn, counts.warn == 1 ? "" : "s");
		if (Part("Problems", bar, ImVec2(problemsWidth, size.y), problemsTip.c_str()))
		{
			openConsole([&](ConsolePanel& console)
			{
				if (scriptsFailed)
				{
					console.ShowScriptErrors();
				}
				else if (counts.error + counts.warn > 0)
				{
					console.ShowLatestProblem();
				}
				else
				{
					console.ShowNewest();
				}
			});
		}
		float left = bar.x + kPad;
		const auto count = [&](const char* icon, const float iconWidth, const ImVec4& tint, const std::string& number, const bool any)
		{
			text(left, any ? tint : kFaint, icon);
			left += iconWidth + 5.0f;
			text(left, any ? kText : kFaint, number.c_str());
			left += widthOf(number) + kGap * 1.5f;
		};
		count(ICON_FA_CIRCLE_EXCLAMATION, errorIcon, kError, errors, counts.error > 0);
		count(ICON_FA_TRIANGLE_EXCLAMATION, warnIcon, C(colors::Yellow), warnings, counts.warn > 0);
		left = bar.x + problemsWidth;

		// Right to left: bell, speed, view size, selection, work going on, play.
		float right = bar.x + size.x;
		Notifications& notifications = Notifications::Get();
		{
			const std::size_t unread = notifications.Unread();
			const std::string badge = unread == 0 ? std::string() : unread > 99 ? std::string("99") : std::to_string(unread);
			const float small = ImGui::GetFontSize() * 0.82f;
			const float bellWidth = widthOf(ICON_FA_BELL);
			const float pill = badge.empty() ? 0.0f : std::max(MeasureSized(small, badge.c_str()).x + 9.0f, small + 4.0f);
			const float width = kPad * 2.0f + bellWidth + (badge.empty() ? 0.0f : 5.0f + pill);
			right -= width;
			const std::string tip = unread == 0 ? std::string("Notifications") : std::format("{} new notification{}", unread, unread == 1 ? "" : "s");
			if (Part("Bell", ImVec2(right, bar.y), ImVec2(width, size.y), tip.c_str()))
			{
				ImGui::OpenPopup("##notifications");
			}
			text(right + kPad, unread > 0 ? kText : kMuted, ICON_FA_BELL);
			if (!badge.empty())
			{
				const ImVec2 at(right + kPad + bellWidth + 5.0f, bar.y + std::floor((size.y - small - 3.0f) * 0.5f));
				drawList->AddRectFilled(at, ImVec2(at.x + pill, at.y + small + 3.0f), U32(kAccent), 8.0f);
				TextSized(drawList, small, ImVec2(at.x + (pill - MeasureSized(small, badge.c_str()).x) * 0.5f, at.y + 1.5f), kOnAccent, badge.c_str());
			}
			const bool open = DrawNotificationHistory(context, "##notifications", ImVec2(bar.x + size.x - 8.0f, bar.y - 6.0f));
			if (m_bellOpen && !open)
			{
				// Still marked while the list is being read.
				notifications.MarkRead();
			}
			m_bellOpen = open;
		}
		const auto* engine = context.TryGet<AetherCore>();
		const bool idle = engine != nullptr && engine->IsIdleThrottled();
		if (const auto* timeline = context.TryGet<FrameTimeline>(); timeline != nullptr)
		{
			const std::uint64_t seen = timeline->FrameCount();
			const auto fresh = static_cast<std::size_t>(std::min<std::uint64_t>(seen - m_statusFramesSeen, m_statusFrames.size()));
			m_statusFramesSeen = seen;
			if (idle)
			{
				// The long wait before waking up is not a slow frame.
				m_statusFramesSkip = 3;
			}
			else if (m_statusFramesSkip > 0)
			{
				--m_statusFramesSkip;
			}
			else if (fresh > 0)
			{
				std::array<FrameTiming, 64> latest{};
				const std::size_t got = timeline->Snapshot(std::span(latest).first(fresh));
				std::shift_left(m_statusFrames.begin(), m_statusFrames.end(), static_cast<std::ptrdiff_t>(got));
				std::transform(latest.begin(), latest.begin() + static_cast<std::ptrdiff_t>(got), m_statusFrames.end() - static_cast<std::ptrdiff_t>(got), [](const FrameTiming& frame) { return frame.wallMs; });
			}
		}
		const auto measured = std::ranges::count_if(m_statusFrames, [](const float ms) { return ms > 0.0f; });
		const float average = measured > 0 ? std::accumulate(m_statusFrames.begin(), m_statusFrames.end(), 0.0f) / static_cast<float>(measured) : 0.0f;
		const bool roomy = size.x >= 1100.0f;
		{
			constexpr float kGraphWidth = 64.0f;
			constexpr float kGraphHeight = 14.0f;
			const bool resting = idle || average <= 0.0f;
			const std::string speed = resting ? "Idle" : std::format("{:.0f} fps", 1000.0f / average);
			const std::string cost = resting || !roomy ? std::string() : std::format("{:.1f} ms", average);
			// Room for the widest reading, so the rest of the bar does not shuffle as it changes.
			const float speedWidth = resting ? widthOf(speed) : ImGui::CalcTextSize("000 fps").x;
			const float costWidth = cost.empty() ? 0.0f : ImGui::CalcTextSize("00.0 ms").x + kGap;
			const float width = kPad * 2.0f + kGraphWidth + kGap + speedWidth + costWidth;
			right -= width;
			const std::string tip = idle ? std::format("Resting at {:.0f} fps to save power. Full speed returns as soon as you do anything.", static_cast<double>(ImGui::GetIO().Framerate)) : std::string("Open Performance");
			if (Part("Speed", ImVec2(right, bar.y), ImVec2(width, size.y), tip.c_str()))
			{
				m_pendingFocusWindow = "Performance";
				if (DebugPanel* performance = FindPanelByName("Performance"))
				{
					performance->SetVisible(true);
				}
			}
			const float top = std::max(20.0f, std::ranges::max(m_statusFrames));
			const ImVec2 graph(right + kPad, bar.y + std::floor((size.y - kGraphHeight) * 0.5f));
			std::array<ImVec2, 64> points{};
			for (std::size_t i = 0; i < points.size(); ++i)
			{
				points[i] = ImVec2(graph.x + kGraphWidth * static_cast<float>(i) / static_cast<float>(points.size() - 1), graph.y + kGraphHeight * (1.0f - m_statusFrames[i] / top));
			}
			if (measured > 1)
			{
				// Frames not seen yet are left out rather than drawn as zero.
				drawList->AddPolyline(points.data() + (points.size() - static_cast<std::size_t>(measured)), static_cast<int>(measured), U32(resting ? kFaint : kAccentHi), ImDrawFlags_None, 1.3f);
			}
			const float end = right + width - kPad;
			text(end - costWidth - widthOf(speed), resting ? kFaint : kText, speed.c_str());
			text(end - widthOf(cost), kMuted, cost.c_str());
		}
		if (const auto* rendering = context.TryGet<RenderingSubsystem>(); rendering != nullptr && roomy)
		{
			const auto* swapchain = context.TryGet<Swapchain>();
			const gpu::Extent2D view = rendering->ResolveRequestedSceneViewportExtent(swapchain != nullptr ? swapchain->GetExtent() : gpu::Extent2D{});
			const std::string words = std::format("View {} x {}", view.width, view.height);
			right -= widthOf(words) + kPad * 2.0f;
			text(right + kPad, kMuted, words.c_str());
		}
		const World& world = context.Get<World>();
		if (const Entity primary = m_selection.Primary(); primary.IsValid() && world.GetRegistry().valid(World::ToEntt(primary)))
		{
			const auto badge = EntityKindBadge(world, primary);
			std::string name = EntityDisplayName(world, primary);
			if (m_selection.All().size() > 1)
			{
				name = std::format("{} selected", m_selection.All().size());
			}
			const float iconWidth = ImGui::CalcTextSize(badge.icon).x;
			const float nameWidth = std::min(widthOf(name), 220.0f);
			const float width = kPad * 2.0f + iconWidth + kGap + nameWidth;
			right -= width;
			if (Part("Selected", ImVec2(right, bar.y), ImVec2(width, size.y), "Frame it in the viewport"))
			{
				m_viewportPanel->RequestFrameSelection(world);
			}
			text(right + kPad, badge.color, badge.icon);
			const float x = right + kPad + iconWidth + kGap;
			ImGui::RenderTextEllipsis(drawList, ImVec2(x, textY), ImVec2(x + nameWidth + 1.0f, bar.y + size.y), x + nameWidth + 1.0f, name.c_str(), nullptr, nullptr);
		}
		if (const Notifications::Entry* working = notifications.Working())
		{
			const Notice& notice = working->notice;
			const std::string words = notice.progress < 0.0f ? notice.title : std::format("{} {:.0f}%", notice.title, notice.progress * 100.0f);
			const float icon = widthOf(ICON_FA_GEAR);
			const float width = kPad * 2.0f + icon + kGap + widthOf(words);
			right -= width;
			if (Part("Working", ImVec2(right, bar.y), ImVec2(width, size.y), notice.detail.c_str()))
			{
				notifications.Raise(std::string(notice.key), ImGui::GetTime());
			}
			text(right + kPad, kAccentHi, ICON_FA_GEAR);
			text(right + kPad + icon + kGap, kText, words.c_str());
		}
		if (building)
		{
			constexpr float kTrack = 120.0f;
			const std::string words = scripting != nullptr ? "Compiling C# scripts" : "Compiling scripts";
			right -= widthOf(words) + kGap * 1.5f + kTrack + kPad * 2.0f;
			text(right + kPad, kAccentHi, words.c_str());
			const float trackX = right + kPad + widthOf(words) + kGap * 1.5f;
			const float trackY = bar.y + std::floor(size.y * 0.5f) - 1.0f;
			constexpr float kRun = kTrack * 0.34f;
			const double sweep = ImGui::GetTime() * 0.8;
			const float runX = trackX + static_cast<float>(sweep - std::floor(sweep)) * (kTrack - kRun);
			drawList->AddRectFilled(ImVec2(trackX, trackY), ImVec2(trackX + kTrack, trackY + 3.0f), U32(WithAlpha(kAccent, 0.20f)), 1.5f);
			drawList->AddRectFilled(ImVec2(runX, trackY), ImVec2(runX + kRun, trackY + 3.0f), U32(kAccentHi), 1.5f);
		}
		if (playing)
		{
			const std::string words = std::format("{} {}", playState->IsPaused() ? "Paused" : "Playing", Clock(playState->PlayElapsedSeconds()));
			const char* icon = playState->IsPaused() ? ICON_FA_PAUSE : ICON_FA_PLAY;
			right -= widthOf(words) + kGap + ImGui::CalcTextSize(icon).x + kPad * 2.0f;
			text(right + kPad, kAccent, icon);
			text(right + kPad + ImGui::CalcTextSize(icon).x + kGap, kText, words.c_str());
		}

		// The message takes what is left. A broken script stays up until it is fixed.
		const std::optional<LogRingBuffer::Record> newest = LogRingBuffer::Get().Newest(IsNews);
		std::string message = newest ? newest->message : std::string();
		bool failed = newest && newest->level == LogLevel::Error;
		if (scriptsFailed)
		{
			message = ProblemLine(m_scriptProblems.All().front());
			failed = true;
		}
		else if (playing && playState->PlayElapsedSeconds() < 6.0)
		{
			message = "Changes made while playing are dropped on Stop";
			failed = false;
		}
		const std::string line = message.substr(0, message.find_first_of("\r\n"));
		const float room = right - left - kPad;
		if (!line.empty() && room > 60.0f)
		{
			const float width = std::min(widthOf(line), room - kPad);
			if (Part("Message", ImVec2(left, bar.y), ImVec2(width + kPad, size.y), message.c_str()))
			{
				openConsole([&](ConsolePanel& console)
				{
					if (scriptsFailed)
					{
						console.ShowScriptErrors();
					}
					else if (failed)
					{
						console.ShowLatestProblem();
					}
					else
					{
						console.ShowNewest();
					}
				});
			}
			ImGui::PushStyleColor(ImGuiCol_Text, failed ? kError : kMuted);
			const float end = left + 4.0f + width + 1.0f;
			ImGui::RenderTextEllipsis(drawList, ImVec2(left + 4.0f, textY), ImVec2(end, bar.y + size.y), end, line.c_str(), nullptr, nullptr);
			ImGui::PopStyleColor();
		}
		ImGui::EndChild();
	}
} // namespace aether::editor
