#include "debug/ConsolePanel.hpp"
#include "debug/EditorChrome.hpp"
#include "Icons.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <format>
#include <ranges>
#include <utility>

#include <imgui.h>
#include <imgui_internal.h>

#include "debug/OpenInEditor.hpp"
#include "debug/ViewportWidgets.hpp"
#include "editor/TextMatch.hpp"
#include "io/FileUtil.hpp"
#include "io/PlatformPaths.hpp"
#include "utils/LogCategory.hpp"
#include "utils/Logger.hpp"

namespace aether::editor
{
	namespace
	{
		ImVec4 LevelColor(LogLevel level)
		{
			switch (level)
			{
				case LogLevel::Error:
					return chrome::kError;
				case LogLevel::Warn:
					return ImVec4(0.96f, 0.73f, 0.25f, 1.0f);
				default:
					return chrome::kMuted;
			}
		}

		const char* LevelIcon(LogLevel level)
		{
			switch (level)
			{
				case LogLevel::Error:
					return ICON_FA_CIRCLE_EXCLAMATION;
				case LogLevel::Warn:
					return ICON_FA_TRIANGLE_EXCLAMATION;
				default:
					return ICON_FA_CIRCLE_INFO;
			}
		}

		const char* LevelTag(LogLevel level)
		{
			switch (level)
			{
				case LogLevel::Error:
					return "ERR";
				case LogLevel::Warn:
					return "WRN";
				case LogLevel::Info:
					return "INF";
				default:
					return "VRB";
			}
		}

		// "Swapchain.cpp:116", or nothing when the message names no file.
		std::string LocationText(const LogRingBuffer::Record& record)
		{
			return record.line > 0 ? std::format("{}:{}", std::filesystem::path(record.file).filename().string(), record.line) : std::string{};
		}

		// A whole line as text, for the clipboard and for a saved log.
		std::string LineText(const StackedRecord& line)
		{
			const LogRingBuffer::Record& r = line.record;
			std::string text = r.time.empty() ? std::string{} : std::format("[{}] ", r.time);
			text += std::format("[{}] {}: {}", LevelTag(r.level), r.category, r.message);
			if (line.count > 1)
			{
				text += std::format("  x{}", line.count);
			}
			if (const std::string location = LocationText(r); !location.empty())
			{
				text += std::format("  ({})", location);
			}
			return text;
		}

		// Rows are all one line high, which is what lets the clipper skip those out of view.
		std::string ToSingleLine(const std::string& text)
		{
			std::string out;
			out.reserve(text.size());
			for (const char c: text)
			{
				if (c != '\n' && c != '\r')
				{
					out += c;
				}
				else if (!out.ends_with("  |  "))
				{
					out += "  |  ";
				}
			}
			return out;
		}

		// Shows or hides the messages of one severity, and counts them.
		void LevelButton(const char* id, LogLevel level, std::size_t count, bool& shown, const char* tooltip)
		{
			const std::string number = std::to_string(count);
			const char* icon = LevelIcon(level);
			const float iconWidth = ImGui::CalcTextSize(icon).x;
			const ImVec2 padding = ImGui::GetStyle().FramePadding;
			const ImVec2 size(iconWidth + 6.0f + ImGui::CalcTextSize(number.c_str()).x + padding.x * 2.0f, ImGui::GetFrameHeight());
			if (ImGui::InvisibleButton(id, size))
			{
				shown = !shown;
			}
			ImGui::SetItemTooltip("%s %s", shown ? "Hide" : "Show", tooltip);
			const ImVec2 min = ImGui::GetItemRectMin();
			const ImVec2 max = ImGui::GetItemRectMax();
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const float fade = shown ? 1.0f : 0.4f;
			if (ImGui::IsItemHovered())
			{
				drawList->AddRectFilled(min, max, chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.12f)), 3.0f);
			}
			drawList->AddRect(min, max, chrome::U32(shown && count > 0 ? chrome::WithAlpha(chrome::kAccent, 0.65f) : chrome::kStroke), 3.0f);
			drawList->AddText(ImVec2(min.x + padding.x, min.y + padding.y), chrome::U32(chrome::WithAlpha(LevelColor(level), fade)), icon);
			drawList->AddText(ImVec2(min.x + padding.x + iconWidth + 6.0f, min.y + padding.y), chrome::U32(chrome::WithAlpha(chrome::kText, fade)), number.c_str());
		}
	} // namespace

	void ConsolePanel::ShowLatestProblem()
	{
		m_filter[0] = 0;
		RevealProblem();
	}

	void ConsolePanel::ShowNewest()
	{
		m_filter[0] = 0;
		m_showInfo = true;
		m_showWarn = true;
		m_showError = true;
		m_hiddenCategories.clear();
		m_following = true;
	}

	void ConsolePanel::ShowScriptErrors()
	{
		// The prefix every script failure is logged with, so the Console shows those and
		// nothing else - a build error is not easier to find among a hundred info lines.
		std::snprintf(m_filter, sizeof(m_filter), "C# script error");
		RevealProblem();
	}

	void ConsolePanel::RevealProblem()
	{
		// Anything that could hide the entry we are about to jump to has to come off, or the
		// jump silently lands on nothing - which is exactly how "clicking the badge does
		// nothing" looked.
		m_showError = true;
		m_showWarn = true;
		m_hiddenCategories.clear();
		// Following new lines would immediately undo the jump.
		m_following = false;
		m_revealProblem = true;
	}

	bool ConsolePanel::Shows(const LogRingBuffer::Record& record) const
	{
		const bool level = record.level == LogLevel::Error ? m_showError : record.level == LogLevel::Warn ? m_showWarn : record.level == LogLevel::Info ? m_showInfo : m_showVerbose;
		// Letters scattered along a message say nothing: almost any word is in a long one that way.
		const auto contains = [this](std::string_view text)
		{
			const auto match = MatchText(m_filter, text);
			return match && match->length > 0;
		};
		return level && !m_hiddenCategories.contains(record.category) && (m_filter[0] == '\0' || contains(record.message) || contains(record.category));
	}

	void ConsolePanel::OnImGui(app::LayerContext& /*context*/)
	{
		BeginWindow();

		std::vector<LogRingBuffer::Record> records;
		LogRingBuffer::Get().Snapshot(records);
		const LogRingBuffer::LevelCounts counts = LogRingBuffer::Get().Counts();
		std::set<std::string> categories;
		for (const auto& r: records)
		{
			if (!r.category.empty())
			{
				categories.insert(r.category);
			}
		}

		// Filtered before stacking, so a count covers only lines that can be seen.
		std::erase_if(records, [this](const LogRingBuffer::Record& r) { return !Shows(r); });
		std::vector<StackedRecord> display;
		if (m_stack)
		{
			display = StackRepeats(records);
		}
		else
		{
			display.reserve(records.size());
			for (auto& r: records)
			{
				const std::uint64_t seq = r.seq;
				display.push_back({std::move(r), 1, seq});
			}
		}

		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, ImGui::GetStyle().ItemSpacing.y));
		LevelButton("##errors", LogLevel::Error, counts.error, m_showError, "errors");
		ImGui::SameLine();
		LevelButton("##warnings", LogLevel::Warn, counts.warn, m_showWarn, "warnings");
		ImGui::SameLine();
		LevelButton("##info", LogLevel::Info, counts.info, m_showInfo, "information");
		ImGui::SameLine();

		const char* follow = m_following ? ICON_FA_CARET_DOWN "  Following" : ICON_FA_CARET_DOWN "  Follow";
		const float buttons = ImGui::CalcTextSize(follow).x + ImGui::GetStyle().FramePadding.x * 2.0f + 2.0f * (ImGui::GetFrameHeight() + 4.0f) + 18.0f;
		// The filter drops to a row of its own in a narrow window.
		if (ImGui::GetContentRegionAvail().x < buttons + ImGui::GetFontSize() * 7.0f)
		{
			ImGui::NewLine();
		}
		viewportui::SearchInput("##logfilter", "Filter", m_filter, sizeof(m_filter), std::max(ImGui::GetFontSize() * 4.0f, ImGui::GetContentRegionAvail().x - buttons));
		ImGui::SameLine();

		ImGui::PushStyleColor(ImGuiCol_Button, chrome::WithAlpha(chrome::kAccent, m_following ? 0.26f : 0.0f));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, chrome::WithAlpha(chrome::kAccent, 0.34f));
		ImGui::PushStyleColor(ImGuiCol_Text, m_following ? chrome::kAccentHi : chrome::kMuted);
		if (ImGui::Button(std::format("{}###follow", follow).c_str()))
		{
			m_following = !m_following;
		}
		ImGui::PopStyleColor(3);
		ImGui::SetItemTooltip("%s", m_following ? "The newest line stays in view. Scroll up to stop." : "Jump to the newest line and stay there");
		ImGui::SameLine();

		const ImVec2 square(ImGui::GetFrameHeight() + 4.0f, ImGui::GetFrameHeight());
		const bool options = chrome::GhostIconButton(ICON_FA_SLIDERS, "##options", square);
		ImGui::SetItemTooltip("Options");
		ImGui::PopStyleVar();
		const bool optionsOpen = viewportui::BeginMenu("ConsoleOptions", options);
		if (optionsOpen)
		{
			DrawOptions(display, categories);
		}
		viewportui::EndMenu(optionsOpen);
		ImGui::SameLine(0.0f, 6.0f);
		if (chrome::GhostIconButton(ICON_FA_TRASH, "##clear", square))
		{
			LogRingBuffer::Get().Clear();
			display.clear();
		}
		ImGui::SetItemTooltip("Clear the log");

		if (std::exchange(m_revealProblem, false))
		{
			m_scrollToSelected = true;
			// The newest error, or the newest warning when there is no error.
			for (const LogLevel level: {LogLevel::Error, LogLevel::Warn})
			{
				const auto newest = std::ranges::find(display | std::views::reverse, level, [](const StackedRecord& line) { return line.record.level; });
				if (newest != display.rend())
				{
					m_selected = newest->firstSeq;
					break;
				}
			}
		}

		const auto picked = std::ranges::find(display, m_selected, &StackedRecord::firstSeq);
		const bool detail = picked != display.end();
		const float detailHeight = detail ? std::min(ImGui::GetFontSize() * 5.6f, ImGui::GetContentRegionAvail().y * 0.5f) : 0.0f;
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		if (ImGui::BeginChild("##loglines", ImVec2(0.0f, ImGui::GetContentRegionAvail().y - detailHeight)))
		{
			DrawRows(display);
		}
		ImGui::EndChild();
		ImGui::PopStyleVar();
		if (detail)
		{
			DrawDetail(*picked);
		}
		ImGui::End();
	}

	void ConsolePanel::DrawOptions(const std::vector<StackedRecord>& display, const std::set<std::string>& categories)
	{
		if (viewportui::MenuRow("", "Stack Repeats", {.checked = m_stack, .keepOpen = true}))
		{
			m_stack = !m_stack;
		}
		if (viewportui::MenuRow("", "Verbose Messages", {.checked = m_showVerbose, .keepOpen = true}))
		{
			m_showVerbose = !m_showVerbose;
		}
		const std::string hidden = m_hiddenCategories.empty() ? "All" : std::format("{} hidden", m_hiddenCategories.size());
		viewportui::SubMenu(ICON_FA_LIST_UL, "Categories", hidden.c_str(), [&]
		{
			if (viewportui::MenuRow("", "Show All", {.keepOpen = true}))
			{
				m_hiddenCategories.clear();
			}
			if (viewportui::MenuRow("", "Hide All", {.keepOpen = true}))
			{
				m_hiddenCategories = categories;
			}
			viewportui::MenuDivider();
			for (const std::string& category: categories)
			{
				const bool shown = !m_hiddenCategories.contains(category);
				if (viewportui::MenuRow("", category.c_str(), {.checked = shown, .keepOpen = true}))
				{
					shown ? (void) m_hiddenCategories.insert(category) : (void) m_hiddenCategories.erase(category);
				}
			}
		});
		viewportui::MenuDivider();
		const auto everything = [&]
		{
			std::string text;
			for (const StackedRecord& line: display)
			{
				text += LineText(line) + '\n';
			}
			return text;
		};
		if (viewportui::MenuRow(ICON_FA_COPY, "Copy All Lines"))
		{
			ImGui::SetClipboardText(everything().c_str());
		}
		if (viewportui::MenuRow(ICON_FA_FLOPPY_DISK, "Save to a File"))
		{
			if (const auto dir = io::PlatformPaths::GetUserConfigDir(); !dir.empty())
			{
				const auto path = dir / "console-log.txt";
				if (io::file_util::WriteText(path, everything()))
				{
					AE_INFO(LogCategory::UI, "Console log saved to {}", path.string());
				}
				else
				{
					AE_ERROR(LogCategory::UI, "Could not save the console log to {}", path.string());
				}
			}
		}
	}

	void ConsolePanel::DrawRows(const std::vector<StackedRecord>& display)
	{
		const float rowHeight = ImGui::GetFontSize() + 7.0f;
		const float categoryX = 32.0f;
		const float messageX = categoryX + ImGui::GetFontSize() * 6.2f;
		if (std::exchange(m_scrollToSelected, false))
		{
			if (const auto it = std::ranges::find(display, m_selected, &StackedRecord::firstSeq); it != display.end())
			{
				// Only as far as it takes to show the whole row.
				const float rowTop = static_cast<float>(it - display.begin()) * rowHeight;
				const float lowest = std::max(0.0f, rowTop + rowHeight - ImGui::GetWindowHeight());
				ImGui::SetScrollY(std::clamp(ImGui::GetScrollY(), lowest, std::max(lowest, rowTop)));
			}
		}

		ImGuiListClipper clipper;
		clipper.Begin(static_cast<int>(display.size()), rowHeight);
		while (clipper.Step())
		{
			for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
			{
				const StackedRecord& line = display[static_cast<std::size_t>(i)];
				const LogRingBuffer::Record& r = line.record;
				ImGui::PushID(i);
				const ImVec2 pos = ImGui::GetCursorScreenPos();
				const float width = ImGui::GetContentRegionAvail().x;
				const bool selected = line.firstSeq == m_selected;
				app::NameNextWidget(r.message);
				if (ImGui::InvisibleButton("##row", ImVec2(std::max(width, 1.0f), rowHeight)))
				{
					// A second click on the line closes its details.
					m_selected = selected ? kNone : line.firstSeq;
					// The details take room from the list, which could cover the line they are about.
					m_scrollToSelected = !selected;
					m_following &= selected;
				}
				ImDrawList* drawList = ImGui::GetWindowDrawList();
				const ImVec2 max(pos.x + width, pos.y + rowHeight);
				if (selected || ImGui::IsItemHovered())
				{
					drawList->AddRectFilled(pos, max, chrome::U32(chrome::WithAlpha(chrome::kAccent, selected ? 0.24f : 0.08f)));
				}
				if (selected)
				{
					drawList->AddRectFilled(pos, ImVec2(pos.x + 3.0f, max.y), chrome::U32(chrome::kAccent));
				}

				const float y = pos.y + (rowHeight - ImGui::GetFontSize()) * 0.5f;
				const char* icon = LevelIcon(r.level);
				drawList->AddText(ImVec2(pos.x + 17.0f - ImGui::CalcTextSize(icon).x * 0.5f, y), chrome::U32(LevelColor(r.level)), icon);
				drawList->PushClipRect(pos, ImVec2(pos.x + messageX - 6.0f, max.y), true);
				drawList->AddText(ImVec2(pos.x + categoryX, y), chrome::U32(chrome::kMuted), r.category.c_str());
				drawList->PopClipRect();

				float right = max.x - 8.0f;
				if (line.count > 1)
				{
					const std::string count = std::format("\xc3\x97{}", line.count);
					const float size = ImGui::GetFontSize() * 0.85f;
					const ImVec2 text = chrome::MeasureSized(size, count.c_str());
					const ImVec2 chip(right - text.x - 10.0f, pos.y + 3.0f);
					drawList->AddRectFilled(chip, ImVec2(right, max.y - 3.0f), chrome::U32(chrome::WithAlpha(chrome::kText, 0.08f)), 3.0f);
					chrome::TextSized(drawList, size, ImVec2(chip.x + 5.0f, pos.y + (rowHeight - text.y) * 0.5f), chrome::kMuted, count.c_str());
					right = chip.x - 8.0f;
				}
				const std::string message = ToSingleLine(r.message);
				ImGui::PushStyleColor(ImGuiCol_Text, r.level == LogLevel::Verbose ? chrome::kMuted : r.level == LogLevel::Error ? chrome::kError : chrome::kText);
				// Given an explicit end, or ImGui would drop everything after a "##" in the message.
				ImGui::RenderTextEllipsis(drawList, ImVec2(pos.x + messageX, y), ImVec2(right, max.y), right, message.c_str(), message.c_str() + message.size(), nullptr);
				ImGui::PopStyleColor();

				if (r.line > 0 && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
				{
					m_selected = line.firstSeq;
					OpenInEditor(r.file, r.line);
				}
				ImGui::PopID();
			}
		}

		const bool wheeled = ImGui::IsWindowHovered() && ImGui::GetIO().MouseWheel != 0.0f;
		const bool scrollbarHeld = ImGui::GetActiveID() == ImGui::GetWindowScrollbarID(ImGui::GetCurrentWindow(), ImGuiAxis_Y);
		if (wheeled || scrollbarHeld)
		{
			m_following = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f;
		}
		else if (m_following)
		{
			ImGui::SetScrollY(ImGui::GetScrollMaxY());
		}
	}

	void ConsolePanel::DrawDetail(const StackedRecord& line)
	{
		const LogRingBuffer::Record& r = line.record;
		const ImVec2 top = ImGui::GetCursorScreenPos();
		const float width = ImGui::GetContentRegionAvail().x;
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(top, ImVec2(top.x + width, top.y + ImGui::GetContentRegionAvail().y), chrome::U32(chrome::kPanel));
		drawList->AddLine(top, ImVec2(top.x + width, top.y), chrome::U32(chrome::kStroke));

		const bool opens = r.line > 0;
		constexpr const char* kOpen = ICON_FA_FILE_CODE "  Open in IDE";
		constexpr const char* kCopy = ICON_FA_COPY "  Copy";
		const float padding = ImGui::GetStyle().FramePadding.x * 2.0f;
		const float copyWidth = ImGui::CalcTextSize(kCopy).x + padding;
		const float openWidth = opens ? ImGui::CalcTextSize(kOpen).x + padding + 8.0f : 0.0f;

		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 10.0f));
		const bool open = ImGui::BeginChild("##detail", ImVec2(width - copyWidth - openWidth - 24.0f, 0.0f), ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_NoBackground);
		ImGui::PopStyleVar();
		if (open)
		{
			ImGui::PushTextWrapPos(0.0f);
			ImGui::TextUnformatted(r.message.c_str(), r.message.c_str() + r.message.size());
			std::string source = r.time.empty() ? r.category : std::format("{}    {}", r.time, r.category);
			if (opens)
			{
				source += "    " + LocationText(r);
			}
			if (line.count > 1)
			{
				source += std::format("    Latest of {}", line.count);
			}
			ImGui::PushStyleColor(ImGuiCol_Text, chrome::kMuted);
			ImGui::TextUnformatted(source.c_str());
			ImGui::PopStyleColor();
			ImGui::PopTextWrapPos();
		}
		ImGui::EndChild();

		const float buttonY = top.y + std::max(0.0f, (ImGui::GetItemRectSize().y - ImGui::GetFrameHeight()) * 0.5f);
		if (opens)
		{
			ImGui::SetCursorScreenPos(ImVec2(top.x + width - copyWidth - openWidth - 12.0f, buttonY));
			if (chrome::OutlineButton(kOpen))
			{
				OpenInEditor(r.file, r.line);
			}
			ImGui::SetItemTooltip("%s", r.file.c_str());
		}
		ImGui::SetCursorScreenPos(ImVec2(top.x + width - copyWidth - 12.0f, buttonY));
		if (chrome::GhostButton(kCopy))
		{
			ImGui::SetClipboardText(LineText(line).c_str());
		}
	}
} // namespace aether::editor
