#include "debug/SettingsPanel.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <string>
#include <string_view>
#include <type_traits>

#include <imgui.h>

#include "debug/EditorChrome.hpp"
#include "debug/InspectorWidgets.hpp"
#include "debug/SettingGroups.hpp"
#include "debug/ViewportWidgets.hpp"
#include "Icons.hpp"
#include "layers/AppLayer.hpp"
#include "utils/EngineSettings.hpp"
#include "utils/Profiler.hpp"
#include "utils/SettingsService.hpp"

namespace aether::editor
{
	namespace
	{
		// The bounds in SettingInfo are the ones EngineSettingsIO::Sanitize enforces on
		// load. Applying them at the widget means a value the loader would silently clamp
		// cannot be entered in the first place - the old panel let you type framesInFlight
		// 99, showed it back, and quietly ran 3.
		template<class T>
		bool DrawSettingWidget(const char* label, T& field, const SettingInfo& info)
		{
			const bool bounded = info.minValue != info.maxValue;
			if constexpr (std::is_same_v<T, bool>)
			{
				return iw::PropCheckbox(label, &field);
			}
			else if constexpr (std::is_same_v<T, int>)
			{
				const int lo = bounded ? static_cast<int>(info.minValue) : 0;
				const int hi = bounded ? static_cast<int>(info.maxValue) : 0;
				const bool changed = iw::PropInt(label, &field, bounded ? std::max(0.05f, static_cast<float>(hi - lo) / 400.0f) : 1.0f, lo, hi);
				if (changed && bounded)
				{
					field = std::clamp(field, lo, hi); // Ctrl+click types a raw value past the ends
				}
				return changed;
			}
			else if constexpr (std::is_same_v<T, float>)
			{
				const float lo = bounded ? static_cast<float>(info.minValue) : 0.0f;
				const float hi = bounded ? static_cast<float>(info.maxValue) : 0.0f;
				const bool changed = iw::PropFloat(label, &field, bounded ? (hi - lo) / 400.0f : 0.05f, lo, hi);
				if (changed && bounded)
				{
					field = std::clamp(field, lo, hi);
				}
				return changed;
			}
			else if constexpr (std::is_same_v<T, std::string>)
			{
				// A closed set gets a list. A misspelt window mode parsed as nothing and fell
				// back to windowed, with the wrong word still showing in the field.
				if (!info.choices.empty())
				{
					bool changed = false;
					ImGui::PushID(label);
					iw::PropLabel(label);
					if (ImGui::BeginCombo("##choice", field.c_str()))
					{
						for (const std::string_view choice: info.choices)
						{
							const std::string option(choice);
							const bool selected = field == option;
							if (ImGui::Selectable(option.c_str(), selected))
							{
								field = option;
								changed = true;
							}
							if (selected)
							{
								ImGui::SetItemDefaultFocus();
							}
						}
						ImGui::EndCombo();
					}
					ImGui::PopID();
					return changed;
				}
				return iw::PropInputText(label, field);
			}
			else
			{
				static_assert(sizeof(T) == 0, "DrawSettingWidget missing a branch for a setting field type");
				return false;
			}
		}

		// Matches the description as well as the key, because what you remember about a
		// setting is usually what it does, not what it is called - "greyscale" finds
		// saturation, "beam" finds the volumetrics, and neither word is in a key.
		bool MatchesFilter(const std::string_view key, const std::string_view description, const char* filter)
		{
			if (filter[0] == '\0')
			{
				return true;
			}
			const auto lower = [](std::string text)
			{
				std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				return text;
			};
			const std::string needle = lower(std::string(filter));
			return lower(std::string(key)).find(needle) != std::string::npos
			        || lower(SettingLabel(key.substr(key.rfind('.') + 1))).find(needle) != std::string::npos
			        || lower(kSettingGroups[SettingGroupOf(key)].name).find(needle) != std::string::npos
			        || lower(std::string(description)).find(needle) != std::string::npos;
		}

		template<class T>
		bool IsModified(const std::string_view key, const T& field)
		{
			T defaultValue{};
			return DefaultSettingValue<T>(key, defaultValue) && field != defaultValue;
		}

		void Commit(SettingsService& settings, const std::string_view key)
		{
			if (key.starts_with("streaming."))
			{
				EngineSettingsIO::Sanitize(settings.Values());
			}
			settings.ApplyField(key);
			settings.MarkDirty();
		}
	} // namespace

	void SettingsPanel::DrawGroupList(SettingsService& settings)
	{
		std::array<int, kSettingGroups.size()> changed{};
		std::array<bool, kSettingGroups.size()> used{};
		ForEachSettingField(settings.Values(),
		        [&](std::string_view key, auto& field)
		        {
			        const std::size_t group = SettingGroupOf(key);
			        used[group] = true;
			        changed[group] += IsModified(key, field) ? 1 : 0;
		        });

		const float font = ImGui::GetFontSize();
		const float width = ImGui::GetContentRegionAvail().x;
		const float height = font + 11.0f;
		const bool searching = m_filter[0] != '\0' || m_onlyModified;
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		for (std::size_t i = 0; i < kSettingGroups.size(); ++i)
		{
			if (!used[i])
			{
				continue;
			}
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			if (ImGui::InvisibleButton(kSettingGroups[i].name, ImVec2(width, height)))
			{
				m_group = i;
				m_filter[0] = '\0';
				m_onlyModified = false;
			}
			const bool chosen = i == m_group && !searching;
			const bool hovered = ImGui::IsItemHovered();
			if (chosen || hovered)
			{
				drawList->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), chrome::U32(chrome::WithAlpha(chrome::kAccent, chosen ? 0.30f : 0.12f)));
			}
			if (chosen)
			{
				drawList->AddRectFilled(pos, ImVec2(pos.x + 3.0f, pos.y + height), chrome::U32(chrome::kAccent));
			}
			const float y = pos.y + (height - font) * 0.5f;
			const ImVec4& color = chosen || hovered ? chrome::kText : chrome::kMuted;
			drawList->AddText(ImVec2(pos.x + 19.0f - ImGui::CalcTextSize(kSettingGroups[i].icon).x * 0.5f, y), chrome::U32(chosen ? chrome::kAccentHi : chrome::kMuted), kSettingGroups[i].icon);
			drawList->AddText(ImVec2(pos.x + 34.0f, y), chrome::U32(color), kSettingGroups[i].name);
			if (changed[i] > 0)
			{
				const std::string count = std::to_string(changed[i]);
				drawList->AddText(ImVec2(pos.x + width - 8.0f - ImGui::CalcTextSize(count.c_str()).x, y), chrome::U32(color), count.c_str());
			}
		}
		ImGui::PopStyleVar();
	}

	void SettingsPanel::DrawGroup(SettingsService& settings, const std::size_t group)
	{
		const bool searching = m_filter[0] != '\0' || m_onlyModified;
		bool started = false;
		bool anyModified = false;
		ForEachSettingField(settings.Values(),
		        [&](std::string_view key, auto& field)
		        {
			        if (SettingGroupOf(key) != group)
			        {
				        return;
			        }
			        const SettingInfo& info = SettingMetadata(key);
			        const bool modified = IsModified(key, field);
			        if (!MatchesFilter(key, info.description, m_filter) || (m_onlyModified && !modified))
			        {
				        return;
			        }
			        if (!started)
			        {
				        started = true;
				        ImGui::TextUnformatted(kSettingGroups[group].name);
				        ImGui::Dummy(ImVec2(0.0f, 2.0f));
			        }
			        anyModified |= modified;

			        const std::string id(key);
			        ImGui::PushID(id.c_str());
			        const float reset = ImGui::GetFrameHeight();
			        // The widgets fill what room there is, and the arrow's column is kept free.
			        if (ImGui::BeginTable("##row", 2, ImGuiTableFlags_NoPadOuterX))
			        {
				        ImGui::TableSetupColumn("setting", ImGuiTableColumnFlags_WidthStretch);
				        ImGui::TableSetupColumn("reset", ImGuiTableColumnFlags_WidthFixed, reset);
				        ImGui::TableNextColumn();
				        const ImVec2 rowMin = ImGui::GetCursorScreenPos();
				        // A changed setting is the one that ends up in a file and the one to
				        // suspect when a build looks wrong, so it reads at full strength.
				        if (modified)
				        {
					        ImGui::PushStyleColor(ImGuiCol_TextDisabled, chrome::kText);
				        }
				        const bool changed = DrawSettingWidget(SettingLabelInGroup(key).c_str(), field, info);
				        if (modified)
				        {
					        ImGui::PopStyleColor();
				        }
				        if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(rowMin, ImVec2(rowMin.x + iw::LabelWidth(), rowMin.y + reset)) && ImGui::BeginTooltip())
				        {
					        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.0f);
					        if (!info.description.empty())
					        {
						        ImGui::TextUnformatted(std::string(info.description).c_str());
						        ImGui::Spacing();
					        }
					        ImGui::TextColored(chrome::kMuted, "%s",
					                SettingsHomeFor(key) == SettingsHome::Project ? "Saved with the project, so it ships with the game."
					                                                              : "Saved for this computer only.");
					        if (info.restartRequired)
					        {
						        ImGui::TextColored(chrome::kWarning, "Takes effect the next time the editor starts.");
					        }
					        ImGui::TextColored(chrome::kFaint, "%s", id.c_str());
					        ImGui::PopTextWrapPos();
					        ImGui::EndTooltip();
				        }
				        ImGui::TableNextColumn();
				        bool wasReset = false;
				        if (modified)
				        {
					        wasReset = chrome::GhostIconButton(ICON_FA_ROTATE_LEFT, "##reset", ImVec2(reset, reset), chrome::kAccent);
					        ImGui::SetItemTooltip("Back to the engine's value");
				        }
				        if (wasReset)
				        {
					        std::decay_t<decltype(field)> value{};
					        DefaultSettingValue(key, value);
					        field = value;
				        }
				        ImGui::EndTable();
				        if (changed || wasReset)
				        {
					        Commit(settings, key);
				        }
			        }
			        ImGui::PopID();
		        });
		if (!started)
		{
			return;
		}
		ImGui::Dummy(ImVec2(0.0f, 6.0f));
		if (anyModified && !searching)
		{
			ImGui::Separator();
			ImGui::Dummy(ImVec2(0.0f, 2.0f));
			ImGui::TextColored(chrome::kAccent, ICON_FA_ROTATE_LEFT);
			ImGui::SameLine();
			ImGui::PushStyleColor(ImGuiCol_Text, chrome::kMuted);
			ImGui::TextWrapped("You changed these. Click an arrow to go back to the engine's value.");
			ImGui::PopStyleColor();
		}
	}

	void SettingsPanel::DrawFooter(SettingsService& settings)
	{
		const std::string& error = settings.LastSaveError();
		const bool dirty = settings.IsDirty();
		ImGui::Separator();
		ImGui::AlignTextToFramePadding();
		if (!error.empty())
		{
			ImGui::TextColored(chrome::kError, ICON_FA_TRIANGLE_EXCLAMATION "  %s", error.c_str());
			ImGui::SetItemTooltip("%s", error.c_str());
		}
		else if (dirty)
		{
			ImGui::TextColored(chrome::kWarning, ICON_FA_CIRCLE_EXCLAMATION "  Not saved yet");
		}
		else
		{
			ImGui::TextColored(chrome::kSuccess, ICON_FA_CIRCLE_CHECK);
			ImGui::SameLine();
			ImGui::TextDisabled("Saved");
		}
		if (settings.ProjectFile().empty())
		{
			ImGui::SameLine();
			ImGui::TextDisabled("for this computer only, as no project is open");
		}
		if (dirty)
		{
			const float width = chrome::ButtonWidth("Save") + 20.0f;
			ImGui::SameLine(std::max(0.0f, ImGui::GetContentRegionMax().x - width));
			if (chrome::PrimaryButton("Save", ImVec2(width, 0.0f)))
			{
				settings.Save();
			}
		}
	}

	void SettingsPanel::OnImGui(app::LayerContext& context)
	{
		AE_PROFILE_ZONE();

		// A settings window that opens as a 32-pixel stub is useless, and ImGui has no idea
		// what a sensible size for one is. FirstUseEver so a resized window stays resized.
		ImGui::SetNextWindowSize(ImVec2(560.0f, 720.0f), ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSizeConstraints(ImVec2(360.0f, 240.0f), ImVec2(FLT_MAX, FLT_MAX));
		BeginWindow();

		auto* settings = context.TryGet<SettingsService>();
		if (settings == nullptr)
		{
			ImGui::TextUnformatted("Settings service unavailable.");
			ImGui::End();
			return;
		}

		const char* toggle = ICON_FA_ROTATE_LEFT "  Changed";
		const float toggleWidth = chrome::ButtonWidth(toggle);
		viewportui::SearchInput("##settingsFilter", "Search settings", m_filter, sizeof(m_filter), ImGui::GetContentRegionAvail().x - toggleWidth - 6.0f);
		ImGui::SameLine(0.0f, 6.0f);
		const bool only = m_onlyModified;
		if (only ? chrome::PrimaryButton(toggle, ImVec2(toggleWidth, 0.0f)) : chrome::OutlineButton(toggle, ImVec2(toggleWidth, 0.0f)))
		{
			m_onlyModified = !m_onlyModified;
		}
		ImGui::SetItemTooltip("Only what you changed from the engine's values, in every group");

		const float font = ImGui::GetFontSize();
		const float footer = ImGui::GetFrameHeight() + 10.0f;
		const float list = std::min(font * 9.6f, ImGui::GetContentRegionAvail().x * 0.36f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 4.0f));
		ImGui::PushStyleColor(ImGuiCol_ChildBg, chrome::kPanel);
		ImGui::BeginChild("##groups", ImVec2(list, -footer), ImGuiChildFlags_AlwaysUseWindowPadding);
		DrawGroupList(*settings);
		ImGui::EndChild();
		ImGui::PopStyleColor();
		ImGui::PopStyleVar();

		ImGui::SameLine(0.0f, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 6.0f));
		ImGui::BeginChild("##settings", ImVec2(0.0f, -footer), ImGuiChildFlags_AlwaysUseWindowPadding);
		ImGui::PopStyleVar();
		if (m_filter[0] == '\0' && !m_onlyModified)
		{
			DrawGroup(*settings, m_group);
		}
		else
		{
			const float before = ImGui::GetCursorPosY();
			for (std::size_t group = 0; group < kSettingGroups.size(); ++group)
			{
				DrawGroup(*settings, group);
			}
			if (ImGui::GetCursorPosY() == before)
			{
				ImGui::TextDisabled("%s", m_filter[0] != '\0' ? "Nothing matches." : "Everything is at the engine's values.");
			}
		}
		ImGui::EndChild();

		DrawFooter(*settings);
		ImGui::End();
	}
} // namespace aether::editor
