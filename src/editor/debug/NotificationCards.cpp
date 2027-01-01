#include "debug/NotificationCards.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <ranges>
#include <string>
#include <vector>

#include <imgui_internal.h>

#include "AetherCore.hpp"
#include "Icons.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/OpenInEditor.hpp"
#include "debug/ViewportWidgets.hpp"
#include "debug/EditorWindowActions.hpp"
#include "editor/Notifications.hpp"
#include "editor/UndoStack.hpp"
#include "layers/AppLayer.hpp"

namespace aether::editor
{
	namespace
	{
		using Entry = Notifications::Entry;

		constexpr float kCardWidth = 400.0f;
		constexpr float kIndent = 26.0f;
		constexpr float kPad = 12.0f;
		constexpr std::size_t kMostProblems = 3;

		struct Look
		{
			const char* icon;
			ImVec4 tint;
		};

		Look LookOf(const NoticeKind kind)
		{
			switch (kind)
			{
				case NoticeKind::Error:
					return {ICON_FA_CIRCLE_EXCLAMATION, chrome::kError};
				case NoticeKind::Warning:
					return {ICON_FA_TRIANGLE_EXCLAMATION, chrome::C(colors::Yellow)};
				case NoticeKind::Success:
					return {ICON_FA_CIRCLE_CHECK, chrome::kSuccess};
				case NoticeKind::Progress:
					return {ICON_FA_GEAR, chrome::kAccentHi};
				case NoticeKind::Info:
					break;
			}
			return {ICON_FA_CLOCK, chrome::kAccentHi};
		}

		std::string Ago(const double seconds)
		{
			const int minutes = static_cast<int>(seconds / 60.0);
			return minutes < 1 ? "now" : minutes < 60 ? std::format("{} min", minutes) : std::format("{} hr", minutes / 60);
		}

		std::string Percent(const Notice& notice)
		{
			return notice.progress < 0.0f ? std::string() : std::format("{:.0f}%", notice.progress * 100.0f);
		}

		std::string Title(const Entry& entry)
		{
			return entry.count > 1 ? std::format("{} ({})", entry.notice.title, entry.count) : entry.notice.title;
		}

		std::string FileName(const ScriptProblem& problem)
		{
			return problem.file.substr(problem.file.find_last_of("/\\") + 1);
		}

		// The start of a long message; the Console has the rest.
		std::string Shortened(const std::string& text)
		{
			constexpr std::size_t kMost = 320;
			return text.size() <= kMost ? text : text.substr(0, text.rfind(' ', kMost)) + " ...";
		}

		void Ellipsis(ImDrawList* drawList, const ImVec2 pos, const float endX, const ImVec4& color, const std::string& text)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, color);
			ImGui::RenderTextEllipsis(drawList, pos, ImVec2(endX, pos.y + ImGui::GetFontSize() + 2.0f), endX, text.c_str(), text.c_str() + text.size(), nullptr);
			ImGui::PopStyleColor();
		}

		// The lines around the first problem, read once per card.
		const std::vector<std::string>& Excerpt(const Entry& entry)
		{
			static std::uint64_t shownId = 0;
			static double shownAt = -1.0;
			static std::vector<std::string> lines;
			if (shownId != entry.id || shownAt != entry.raisedAt)
			{
				shownId = entry.id;
				shownAt = entry.raisedAt;
				lines.clear();
				const ScriptProblem& problem = entry.notice.problems.front();
				std::ifstream file(std::filesystem::path(std::u8string(problem.file.begin(), problem.file.end())));
				std::string line;
				for (int number = 1; number <= problem.line + 1 && std::getline(file, line); ++number)
				{
					if (number < problem.line - 1)
					{
						continue;
					}
					std::erase(line, '\r');
					std::string tidy = std::format("{}   ", number);
					for (const char c: line)
					{
						tidy += c == '\t' ? std::string("    ") : std::string(1, c);
					}
					lines.push_back(std::move(tidy));
				}
			}
			return lines;
		}

		void DrawProblems(const Entry& entry)
		{
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const float font = ImGui::GetFontSize();
			const float width = ImGui::GetContentRegionAvail().x;
			std::string previous;
			const auto shown = entry.notice.problems | std::views::take(kMostProblems);
			for (const ScriptProblem& problem: shown)
			{
				const ImVec2 pos = ImGui::GetCursorScreenPos();
				const std::string name = problem.file.empty() || problem.file == previous ? std::string() : FileName(problem);
				const std::string line = problem.file.empty() ? std::string() : name.empty() ? std::format("line {}", problem.line) : std::format(":{}", problem.line);
				ImGui::PushID(&problem);
				if (ImGui::InvisibleButton("problem", ImVec2(width, font + 9.0f)) && !problem.file.empty())
				{
					OpenInEditor(problem.file, problem.line);
				}
				ImGui::PopID();
				if (ImGui::IsItemHovered())
				{
					drawList->AddRectFilled(ImVec2(pos.x - 6.0f, pos.y), ImVec2(pos.x + width, pos.y + font + 9.0f), ImGui::GetColorU32(chrome::WithAlpha(chrome::kAccent, 0.14f)), 3.0f);
					ImGui::SetTooltip("%s\n%s %s", problem.file.c_str(), problem.code.c_str(), problem.message.c_str());
				}
				const float y = pos.y + 4.0f;
				float x = pos.x;
				drawList->AddText(ImVec2(x, y), ImGui::GetColorU32(chrome::kAccentHi), name.c_str());
				x += ImGui::CalcTextSize(name.c_str()).x;
				drawList->AddText(ImVec2(x, y), ImGui::GetColorU32(chrome::kMuted), line.c_str());
				x += ImGui::CalcTextSize(line.c_str()).x + (line.empty() ? 0.0f : 8.0f);
				Ellipsis(drawList, ImVec2(x, y), pos.x + width, chrome::kText, problem.message);
				previous = problem.file;
			}

			const ScriptProblem& first = entry.notice.problems.front();
			if (first.file.empty() || first.line <= 0)
			{
				return;
			}
			const std::vector<std::string>& lines = Excerpt(entry);
			if (lines.empty())
			{
				return;
			}
			const float row = font + 4.0f;
			ImGui::Dummy(ImVec2(0.0f, 3.0f));
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const ImVec2 max(pos.x + width, pos.y + row * static_cast<float>(lines.size()) + 12.0f);
			drawList->AddRectFilled(pos, max, ImGui::GetColorU32(chrome::kBg), 4.0f);
			const std::string bad = std::format("{} ", first.line);
			float y = pos.y + 6.0f;
			for (const std::string& line: lines)
			{
				const bool broken = line.starts_with(bad);
				if (broken)
				{
					drawList->AddRectFilled(ImVec2(pos.x, y), ImVec2(max.x, y + row), ImGui::GetColorU32(chrome::WithAlpha(chrome::kError, 0.14f)));
				}
				Ellipsis(drawList, ImVec2(pos.x + 10.0f, y + 2.0f), max.x - 6.0f, broken ? chrome::kText : chrome::kFaint, line);
				y += row;
			}
			ImGui::Dummy(ImVec2(width, max.y - pos.y));
		}

		// Filled as far as the work has come. Runs back and forth when there is no telling.
		void DrawBar(ImDrawList* drawList, const ImVec2 min, const ImVec2 max, const float fraction)
		{
			drawList->AddRectFilled(min, max, ImGui::GetColorU32(chrome::WithAlpha(chrome::kAccent, 0.16f)));
			const float width = max.x - min.x;
			const double sweep = ImGui::GetTime() * 0.7;
			const float run = width * 0.3f;
			const float from = fraction >= 0.0f ? min.x : min.x + static_cast<float>(sweep - std::floor(sweep)) * (width - run);
			const float to = fraction >= 0.0f ? min.x + width * std::min(fraction, 1.0f) : from + run;
			drawList->AddRectFilled(ImVec2(from, min.y), ImVec2(to, max.y), ImGui::GetColorU32(chrome::kAccentHi));
		}

		bool ActionButton(const NoticeAction& action, const bool main)
		{
			ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, ImGui::GetStyle().FramePadding.y));
			bool pressed = false;
			if (main)
			{
				pressed = chrome::PrimaryButton(action.label.c_str());
			}
			else
			{
				ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
				ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, chrome::WithAlpha(chrome::kAccent, 0.16f));
				ImGui::PushStyleColor(ImGuiCol_ButtonActive, chrome::WithAlpha(chrome::kAccent, 0.26f));
				pressed = ImGui::Button(action.label.c_str());
				ImGui::PopStyleColor(3);
				ImGui::PopStyleVar();
			}
			ImGui::PopStyleVar();
			return pressed;
		}

		// What a click on a card or a row asked for, run once nothing is being drawn.
		struct Asked
		{
			std::function<void(app::LayerContext&)> run;
			std::uint64_t dismiss = 0;
		};

		void DrawCard(const Entry& entry, const double now, Asked& asked)
		{
			const Notice& notice = entry.notice;
			const Look look = LookOf(notice.kind);
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const ImVec2 corner = ImGui::GetWindowPos();
			const float font = ImGui::GetFontSize();
			const float right = corner.x + kCardWidth - kPad;

			const ImVec2 top = ImGui::GetCursorScreenPos();
			const float close = font + 4.0f;
			ImGui::SetCursorScreenPos(ImVec2(right - close + 4.0f, top.y - 2.0f));
			if (chrome::GhostIconButton(ICON_FA_XMARK, "##dismiss", ImVec2(close, close)))
			{
				asked.dismiss = entry.id;
			}
			ImGui::SetItemTooltip("%s", notice.kind == NoticeKind::Progress ? "Hide. It carries on, and stays behind the bell" : "Dismiss");
			const std::string when = notice.kind == NoticeKind::Progress ? Percent(notice) : Ago(now - entry.raisedAt);
			const float small = font * 0.88f;
			const float whenX = right - close - 4.0f - chrome::MeasureSized(small, when.c_str()).x;
			drawList->AddText(ImGui::GetFont(), small, ImVec2(whenX, top.y + 1.0f), ImGui::GetColorU32(chrome::kFaint), when.c_str());
			drawList->AddText(ImVec2(top.x + 8.0f - ImGui::CalcTextSize(look.icon).x * 0.5f, top.y), ImGui::GetColorU32(look.tint), look.icon);
			Ellipsis(drawList, ImVec2(top.x + kIndent, top.y), whenX - 8.0f, chrome::kText, Title(entry));
			ImGui::SetCursorScreenPos(ImVec2(top.x, top.y + font + 5.0f));

			ImGui::Indent(kIndent);
			if (!notice.problems.empty())
			{
				DrawProblems(entry);
			}
			else if (!notice.detail.empty())
			{
				ImGui::PushTextWrapPos(kCardWidth - kPad);
				ImGui::PushStyleColor(ImGuiCol_Text, chrome::kMuted);
				ImGui::TextUnformatted(Shortened(notice.detail).c_str());
				ImGui::PopStyleColor();
				ImGui::PopTextWrapPos();
			}
			if (!notice.actions.empty())
			{
				ImGui::Dummy(ImVec2(0.0f, notice.detail.empty() && notice.problems.empty() ? 2.0f : 6.0f));
				// Stopping or undoing something is there when wanted, not what the card is asking for.
				const bool quiet = notice.kind == NoticeKind::Progress || notice.kind == NoticeKind::Info;
				for (std::size_t i = 0; i < notice.actions.size(); ++i)
				{
					if (i > 0)
					{
						ImGui::SameLine(0.0f, 7.0f);
					}
					if (ActionButton(notice.actions[i], i == 0 && !quiet))
					{
						asked.run = notice.actions[i].run;
						asked.dismiss = notice.actions[i].keepsCard ? asked.dismiss : entry.id;
					}
				}
			}
			ImGui::Unindent(kIndent);
			ImGui::Dummy(ImVec2(0.0f, 1.0f));

			const float bottom = corner.y + ImGui::GetWindowHeight();
			if (notice.kind == NoticeKind::Progress)
			{
				DrawBar(drawList, ImVec2(corner.x + 1.0f, bottom - 4.0f), ImVec2(corner.x + kCardWidth - 1.0f, bottom - 1.0f), notice.progress);
			}
			else if (notice.countdown)
			{
				DrawBar(drawList, ImVec2(corner.x + 1.0f, bottom - 4.0f), ImVec2(corner.x + kCardWidth - 1.0f, bottom - 1.0f), static_cast<float>(1.0 - std::clamp((now - entry.fadeFrom) / Notifications::kFadeAfter, 0.0, 1.0)));
			}
		}

		void Carry(app::LayerContext& context, const Asked& asked)
		{
			if (asked.dismiss != 0)
			{
				Notifications::Get().Dismiss(asked.dismiss, ImGui::GetTime());
			}
			if (asked.run)
			{
				asked.run(context);
			}
		}

		void HistoryRow(const Entry& entry, const double now, Asked& asked)
		{
			const Notice& notice = entry.notice;
			const Look look = LookOf(notice.kind);
			const float font = ImGui::GetFontSize();
			const float small = font * 0.88f;
			const float height = font * 2.0f + 18.0f;
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const float width = ImGui::GetContentRegionAvail().x;
			ImDrawList* drawList = ImGui::GetWindowDrawList();

			drawList->AddLine(pos, ImVec2(pos.x + width, pos.y), chrome::U32(chrome::kStroke));
			if (entry.unread)
			{
				drawList->AddRectFilled(pos, ImVec2(pos.x + 3.0f, pos.y + height),chrome::U32(chrome::kAccent));
			}
			drawList->AddText(ImVec2(pos.x + 19.0f - ImGui::CalcTextSize(look.icon).x * 0.5f, pos.y + (height - font) * 0.5f), chrome::U32(look.tint), look.icon);

			const std::string when = notice.kind == NoticeKind::Progress ? Percent(notice) : Ago(now - entry.raisedAt);
			chrome::TextSized(drawList, small, ImVec2(pos.x + width - 12.0f - chrome::MeasureSized(small, when.c_str()).x, pos.y + (height - small) * 0.5f), chrome::kFaint, when.c_str());
			float textEnd = pos.x + width - 64.0f;
			if (!notice.actions.empty())
			{
				const NoticeAction& action = notice.actions.front();
				const float button = chrome::ButtonWidth(action.label.c_str());
				textEnd -= button;
				ImGui::SetCursorScreenPos(ImVec2(textEnd, pos.y + (height - ImGui::GetFrameHeight()) * 0.5f));
				if (chrome::GhostButton(action.label.c_str(), ImVec2(0.0f, 0.0f), chrome::kAccentHi))
				{
					asked.run = action.run;
					asked.dismiss = action.keepsCard ? 0 : entry.id;
				}
				textEnd -= 6.0f;
			}

			std::string detail = notice.detail.substr(0, notice.detail.find('\n'));
			if (!notice.problems.empty())
			{
				const ScriptProblem& problem = notice.problems.front();
				detail = problem.file.empty() ? problem.message : std::format("{}:{}  {}", FileName(problem), problem.line, problem.message);
			}
			const float textX = pos.x + 36.0f;
			const float titleY = detail.empty() ? pos.y + (height - font) * 0.5f : pos.y + 7.0f;
			Ellipsis(drawList, ImVec2(textX, titleY), textEnd, chrome::kText, Title(entry));
			if (!detail.empty())
			{
				ImGui::PushFont(nullptr, small);
				Ellipsis(drawList, ImVec2(textX, titleY + font + 3.0f), textEnd, chrome::kMuted, detail);
				ImGui::PopFont();
			}
			ImGui::SetCursorScreenPos(pos);
			ImGui::Dummy(ImVec2(width, height));
			if (ImGui::IsItemHovered() && !notice.detail.empty())
			{
				ImGui::SetTooltip("%s", Shortened(notice.detail).c_str());
			}
		}
	} // namespace

	void DrawNotificationCards(app::LayerContext& context, const float bottomInset)
	{
		static std::uint64_t held = 0;
		Notifications& store = Notifications::Get();
		const double now = ImGui::GetTime();
		for (const Entry& entry: store.Entries())
		{
			if (entry.notice.stillTrue && !entry.notice.stillTrue(context))
			{
				store.Resolve(entry.notice.key);
			}
		}
		store.Update(now, held);
		held = 0;

		constexpr float kMargin = 12.0f;
		constexpr float kBetween = 10.0f;
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		const float right = viewport->WorkPos.x + viewport->WorkSize.x - kMargin;
		float bottom = viewport->WorkPos.y + viewport->WorkSize.y - bottomInset - kMargin;
		bool moving = false;
		Asked asked;
		// The newest sits lowest, nearest the bell.
		for (const Entry& entry: std::views::reverse(store.Entries()))
		{
			if (!entry.card)
			{
				continue;
			}
			const double age = now - entry.raisedAt;
			const auto in = static_cast<float>(std::clamp(age / 0.16, 0.0, 1.0));
			const float out = entry.leavingAt < 0.0 ? 1.0f : static_cast<float>(1.0 - std::clamp((now - entry.leavingAt) / Notifications::kLeaveSeconds, 0.0, 1.0));
			const float shown = std::min(in, out);
			const float eased = 1.0f - (1.0f - shown) * (1.0f - shown);
			// An idle editor draws too seldom for a card to slide, or to leave on time.
			moving = moving || shown < 1.0f || entry.notice.countdown || entry.notice.kind == NoticeKind::Progress;

			ImGui::SetNextWindowViewport(viewport->ID);
			ImGui::SetNextWindowPos(ImVec2(right + (1.0f - eased) * 24.0f, bottom), ImGuiCond_Always, ImVec2(1.0f, 1.0f));
			ImGui::SetNextWindowSize(ImVec2(kCardWidth, 0.0f), ImGuiCond_Always);
			ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(eased, 0.01f));
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kPad, kPad));
			ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f);
			ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
			ImGui::PushStyleColor(ImGuiCol_WindowBg, chrome::kPanelHi);
			const bool visible = ImGui::Begin(std::format("##notice{}", entry.id).c_str(), nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
			ImGui::PopStyleColor();
			if (visible)
			{
				DrawCard(entry, now, asked);
			}
			if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
			{
				held = entry.id;
			}
			bottom -= (ImGui::GetWindowHeight() + kBetween) * eased;
			ImGui::End();
			ImGui::PopStyleVar(4);
		}
		if (auto* engine = context.TryGet<AetherCore>(); engine != nullptr && moving)
		{
			engine->RequestActivity();
		}
		Carry(context, asked);
	}

	void NotifyDeleted(const app::LayerContext& context, const std::size_t count)
	{
		const auto* undo = context.TryGet<UndoStack>();
		if (undo == nullptr || !undo->IsRecording() || count < 2)
		{
			return;
		}
		Notifications::Get().Post({
		        .kind = NoticeKind::Info,
		        .title = std::format("Deleted {} entities", count),
		        .key = "deleted",
		        .actions = {{"Undo", [](app::LayerContext& now) { now.Get<EditorWindowActions>().historyStep(false); }}},
		        // Undo takes back the newest edit, so this only holds until there is another.
		        .stillTrue = [sequence = undo->EditSequence()](const app::LayerContext& now)
		        {
			        const auto* history = now.TryGet<UndoStack>();
			        return history != nullptr && history->EditSequence() == sequence;
		        },
		        .countdown = true,
		        .replaces = true,
		});
	}

	bool DrawNotificationHistory(app::LayerContext& context, const char* id, const ImVec2 corner)
	{
		constexpr float kWidth = 460.0f;
		Notifications& store = Notifications::Get();
		ImGui::SetNextWindowPos(corner, ImGuiCond_Always, ImVec2(1.0f, 1.0f));
		ImGui::SetNextWindowSize(ImVec2(kWidth, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 6.0f);
		ImGui::PushStyleColor(ImGuiCol_PopupBg, chrome::kPanelHi);
		const bool open = ImGui::BeginPopup(id);
		ImGui::PopStyleColor();
		ImGui::PopStyleVar(2);
		if (!open)
		{
			return false;
		}

		Asked asked;
		const double now = ImGui::GetTime();
		const float frame = ImGui::GetFrameHeight();
		const ImVec2 top = ImGui::GetCursorScreenPos();
		const float header = frame + 14.0f;
		ImGui::GetWindowDrawList()->AddText(ImVec2(top.x + 12.0f, top.y + (header - ImGui::GetFontSize()) * 0.5f), chrome::U32(chrome::kText), "Notifications");
		const float clear = chrome::ButtonWidth("Clear");
		ImGui::SetCursorScreenPos(ImVec2(top.x + kWidth - 8.0f - frame - 4.0f - clear, top.y + 7.0f));
		if (chrome::GhostButton("Clear"))
		{
			store.Clear();
		}
		ImGui::SetCursorScreenPos(ImVec2(top.x + kWidth - 8.0f - frame, top.y + 7.0f));
		const bool settings = chrome::GhostIconButton(ICON_FA_GEAR, "##popups", ImVec2(frame, frame));
		ImGui::SetItemTooltip("What pops up");
		const bool choosing = viewportui::BeginMenu("##popupKinds", settings, 210.0f);
		if (choosing)
		{
			using enum Notifications::Popups;
			viewportui::MenuCaption("Pop up in the corner");
			const auto choose = [&](const char* label, const Notifications::Popups value)
			{
				if (viewportui::MenuRow("", label, {.checked = store.popups == value}))
				{
					store.popups = value;
				}
			};
			choose("Everything", All);
			choose("Only problems", Problems);
			choose("Nothing", None);
		}
		viewportui::EndMenu(choosing);

		ImGui::SetCursorScreenPos(ImVec2(top.x, top.y + header));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		if (store.Entries().empty())
		{
			ImGui::GetWindowDrawList()->AddLine(ImGui::GetCursorScreenPos(), ImVec2(top.x + kWidth, top.y + header), chrome::U32(chrome::kStroke));
			ImGui::Dummy(ImVec2(0.0f, 14.0f));
			ImGui::SetCursorPosX(12.0f);
			ImGui::TextColored(chrome::kMuted, "Nothing yet");
			ImGui::Dummy(ImVec2(0.0f, 14.0f));
		}
		else
		{
			const float row = ImGui::GetFontSize() * 2.0f + 18.0f;
			const float rows = row * static_cast<float>(std::min<std::size_t>(store.Entries().size(), 8));
			ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
			ImGui::BeginChild("##rows", ImVec2(kWidth, rows));
			ImGui::PopStyleColor();
			for (const Entry& entry: std::views::reverse(store.Entries()))
			{
				ImGui::PushID(static_cast<int>(entry.id));
				HistoryRow(entry, now, asked);
				ImGui::PopID();
			}
			ImGui::EndChild();
		}
		ImGui::PopStyleVar();
		if (asked.run)
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
		Carry(context, asked);
		return true;
	}
} // namespace aether::editor
