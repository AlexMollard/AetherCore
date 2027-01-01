#pragma once

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>

#include <glm/glm.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include "Color.hpp"
#include "Icons.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/FieldLabel.hpp"
#include "imgui/UiAutomation.hpp"

namespace aether::editor::iw
{
	// Floor and ceiling for the label column, in pixels at the default UI scale. A fixed width
	// was the reason "Linear damping", "Max angular velocity" and "Sensor (trigger)" all
	// truncated: 128px is too narrow for the longer reflected field names, while a wide
	// inspector had space going spare. They are scaled below, because the text they bound
	// grows with the UI scale and a fixed ceiling does not.
	inline constexpr float kLabelWidthMin = 124.0f;
	inline constexpr float kLabelWidthMax = 260.0f;

	// Measured from the window rather than the cursor so every call inside one row agrees,
	// including the drawers that position a second widget with SameLine.
	[[nodiscard]] inline float LabelWidth()
	{
		const float content = ImGui::GetWindowContentRegionMax().x - ImGui::GetWindowContentRegionMin().x;
		// Follow the UI scale: at 1.75x the label text is 75% wider, so bounds fixed in pixels
		// hold fewer characters and the long names the ceiling exists for truncate again.
		const float scale = ImGui::GetStyle().FontScaleMain;
		// The floor stands down rather than starve the value field: in a panel narrow enough
		// that a full label column would leave nothing to edit, half the width is the limit.
		const float floorWidth = std::min(kLabelWidthMin * scale, content * 0.5f);
		return std::clamp(content * 0.32f, floorWidth, kLabelWidthMax * scale);
	}

	// Identifies the component a section header belongs to, so the header can carry a
	// right-click menu. Held as an id and raw pointers rather than engine types: this header
	// is pure ImGui and every inspector drawer includes it.
	struct ComponentMenuTarget
	{
		void* services = nullptr;
		void* world = nullptr;
		std::uint32_t entityId = 0;
		// Null means "no menu" - sections that are not components (Tags, Hierarchy, the
		// particle editor's groupings) pass nothing and behave exactly as before.
		const char* component = nullptr;
	};

	// Defined in ComponentDrawers.cpp, which has the world and the undo stack. Returns true
	// when "Remove" was picked, which it only offers when `removable`.
	bool DrawComponentMenu(const char* popupId, const ComponentMenuTarget& target, bool removable);

	[[nodiscard]] inline ImVec4 ToImVec4(const glm::vec4& c)
	{
		return ImVec4(c.r, c.g, c.b, c.a);
	}

	[[nodiscard]] inline ImVec4 WithAlpha(const glm::vec4& c, float a)
	{
		return ImVec4(c.r, c.g, c.b, a);
	}

	inline void ItemTooltip(const char* text)
	{
		if (text != nullptr && text[0] != '\0')
		{
			ImGui::SetItemTooltip("%s", text);
		}
	}

	// inspect_component method on the main thread and consumed on the very next
	inline std::string& InspectorFocusRequest()
	{
		static std::string request;
		return request;
	}

	inline bool BeginSection(const char* label, ImGuiTreeNodeFlags flags)
	{
		std::string& focus = InspectorFocusRequest();
		bool wantFocus = false;
		if (!focus.empty())
		{
			const auto containsIgnoreCase = [](std::string_view haystack, std::string_view needle)
			{
				const auto lower = [](char c)
				{
					return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				};
				if (needle.empty() || needle.size() > haystack.size())
				{
					return false;
				}
				for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i)
				{
					std::size_t j = 0;
					for (; j < needle.size(); ++j)
					{
						if (lower(haystack[i + j]) != lower(needle[j]))
						{
							break;
						}
					}
					if (j == needle.size())
					{
						return true;
					}
				}
				return false;
			};
			wantFocus = containsIgnoreCase(label, focus);
			if (wantFocus)
			{
				ImGui::SetNextItemOpen(true);
			}
		}

		ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
		ImGui::PushStyleColor(ImGuiCol_HeaderHovered, WithAlpha(colors::Orange, 0.14f));
		ImGui::PushStyleColor(ImGuiCol_HeaderActive, WithAlpha(colors::Orange, 0.24f));
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 6.0f));
		const bool open = chrome::Section(label, flags | ImGuiTreeNodeFlags_AllowOverlap);
		ImGui::PopStyleVar();
		ImGui::PopStyleColor(3);
		{
			ImDrawList* headerDrawList = ImGui::GetWindowDrawList();
			const ImVec2 hMin = ImGui::GetItemRectMin();
			const ImVec2 hMax = ImGui::GetItemRectMax();
			if (open)
			{
				headerDrawList->AddRectFilled(ImVec2(hMin.x, hMin.y + 4.0f), ImVec2(hMin.x + 3.0f, hMax.y - 4.0f), ImGui::ColorConvertFloat4ToU32(chrome::kAccent));
			}
			headerDrawList->AddLine(ImVec2(hMin.x, hMax.y), ImVec2(hMax.x, hMax.y), ImGui::ColorConvertFloat4ToU32(chrome::WithAlpha(chrome::kStroke, 0.9f)), 1.0f);
		}

		if (wantFocus)
		{
			ImGui::SetScrollHereY(0.08f);
			focus.clear();
		}
		return open;
	}

	inline bool SectionHeader(const char* label, ImGuiTreeNodeFlags flags = 0, const ComponentMenuTarget& menu = {})
	{
		const bool open = BeginSection(label, flags);
		if (menu.component != nullptr)
		{
			ImGui::PushID(label);
			ImGui::OpenPopupOnItemClick("##sectionMenu", ImGuiPopupFlags_MouseButtonRight);
			DrawComponentMenu("##sectionMenu", menu, false);
			ImGui::PopID();
		}
		return open;
	}

	// Quiet words at the right of the section header just drawn, leaving `room` beside them.
	inline void SectionNote(const char* text, const float room = 0.0f)
	{
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();
		const float size = ImGui::GetFontSize() * 0.93f;
		chrome::TextSized(ImGui::GetWindowDrawList(), size, ImVec2(max.x - chrome::MeasureSized(size, text).x - 8.0f - room, min.y + (max.y - min.y - size) * 0.5f), chrome::kMuted, text);
	}

	// A button at the right of the section header just drawn.
	inline bool SectionButton(const char* label)
	{
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();
		const ImVec2 after = ImGui::GetCursorScreenPos();
		const float height = ImGui::GetFontSize() + 6.0f;
		const float width = ImGui::CalcTextSize(label, nullptr, true).x + 18.0f;
		ImGui::SetCursorScreenPos(ImVec2(max.x - width - 2.0f, min.y + (max.y - min.y - height) * 0.5f));
		const bool pressed = chrome::OutlineButton(label, ImVec2(width, height));
		ImGui::SetCursorScreenPos(after);
		return pressed;
	}

	// A section whose "..." menu, also on right-click, can take the component off again.
	inline bool RemovableSection(const char* label, const char* removeId, bool& removed, ImGuiTreeNodeFlags flags = 0, const ComponentMenuTarget& menu = {})
	{
		const bool open = BeginSection(label, flags);
		ImGui::PushID(removeId);
		ImGui::OpenPopupOnItemClick("##sectionMenu", ImGuiPopupFlags_MouseButtonRight);
		ImGui::SameLine();
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - chrome::ButtonWidth(ICON_FA_ELLIPSIS));
		ImGui::PushStyleColor(ImGuiCol_Text, chrome::kMuted);
		ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
		const bool openMenu = ImGui::SmallButton(ICON_FA_ELLIPSIS);
		ImGui::PopStyleVar();
		ImGui::PopStyleColor(2);
		if (openMenu)
		{
			// Right-aligned under the button: the Inspector usually sits at the window's edge.
			ImGui::OpenPopup("##sectionMenu");
			ImGui::SetNextWindowPos(ImGui::GetItemRectMax(), ImGuiCond_Appearing, ImVec2(1.0f, 0.0f));
		}
		removed = DrawComponentMenu("##sectionMenu", menu, true);
		ImGui::PopID();
		return open;
	}

	// Draws the label in its column so it can never bleed over the field to its right. A label
	// too long for the column is cut on a character boundary with an ellipsis and gets the full
	// text on hover - a hard mid-glyph cut ("Linear dampin") reads as a broken panel, where
	// "Linear damp..." reads as deliberate.
	inline void LabelColumn(const char* label)
	{
		app::NameRow(label);
		ImGui::AlignTextToFramePadding();
		const float startX = ImGui::GetCursorPosX();
		const ImVec2 screenPos = ImGui::GetCursorScreenPos();
		const float column = LabelWidth();
		const float columnWidth = column - ImGui::GetStyle().ItemInnerSpacing.x;
		const bool truncated = ImGui::CalcTextSize(label).x > columnWidth;

		std::string shown;
		if (truncated)
		{
			// Only walks the string in the rare case it does not fit.
			shown = label;
			while (!shown.empty() && ImGui::CalcTextSize((shown + "...").c_str()).x > columnWidth)
			{
				shown.pop_back();
			}
			shown += "...";
		}

		const ImVec2 clipMin = screenPos;
		const ImVec2 clipMax(screenPos.x + columnWidth, screenPos.y + ImGui::GetTextLineHeight() + ImGui::GetStyle().FramePadding.y * 2.0f);
		ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
		ImGui::PushClipRect(clipMin, clipMax, true);
		ImGui::TextUnformatted(truncated ? shown.c_str() : label);
		ImGui::PopClipRect();
		ImGui::PopStyleColor();
		if (truncated && ImGui::IsMouseHoveringRect(clipMin, clipMax))
		{
			ImGui::SetTooltip("%s", label);
		}

		ImGui::SameLine(0.0f, 0.0f);
		ImGui::SetCursorPosX(startX + column);
	}

	// Width a checkbox will occupy, label included. The `true` hides anything after "##", so
	// an id suffix does not inflate the measurement.
	[[nodiscard]] inline float CheckboxWidth(const char* label)
	{
		return ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(label, nullptr, true).x;
	}

	// Places the next control beside the last one if it fits, and otherwise starts a fresh
	// line indented to the value column. Call this instead of ImGui::SameLine() in a run of
	// small controls: an unconditional SameLine walks a row of flags straight off the right
	// edge of a narrow panel, which is how "Two-sided" came to render as "Two-s".
	inline void SameLineOrWrap(const float nextItemWidth, const float columnX)
	{
		const float spacing = ImGui::GetStyle().ItemSpacing.x;
		const float cursorAfterLast = (ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x) + ImGui::GetScrollX() + spacing;
		if (cursorAfterLast + nextItemWidth <= ImGui::GetWindowContentRegionMax().x)
		{
			ImGui::SameLine();
			return;
		}
		ImGui::SetCursorPosX(columnX);
	}

	// Every Prop* helper below draws a WHOLE ROW: the label in the shared left column, then
	// its widget filling what is left. They are not inline widgets. Pairing two with
	// ImGui::SameLine() re-bases the second one's label column from wherever the cursor
	// happens to be, so its widget lands somewhere off to the right instead of the value
	// column, and neither one reads as belonging to its label. To put several small controls
	// on one line, draw them yourself and use SameLineOrWrap above, which is built for it.
	inline void PropLabel(const char* label)
	{
		LabelColumn(label);
		ImGui::SetNextItemWidth(-FLT_MIN);
	}

	// Shown in place of a number the selected entities disagree on.
	inline constexpr const char* kMixedText = "mixed";

	// A drag field. One with a usable range also fills to show how far along it the value is,
	// with the number at the right edge. No `fmt` picks as many decimals as the value needs.
	inline bool PropFloat(const char* label, float* v, float speed = 0.05f, float min = 0.0f, float max = 0.0f, const char* fmt = nullptr, const char* tooltip = nullptr, const bool mixed = false)
	{
		// Beyond this a limit is only a sanity bound, and a fill against it says nothing.
		constexpr float kWidestMeter = 2000.0f;
		const float range = max - min;
		const bool meter = range > 0.0f && range <= kWidestMeter;
		char autoFmt[8] = "%.3f";
		if (fmt == nullptr)
		{
			if (meter)
			{
				std::snprintf(autoFmt, sizeof(autoFmt), "%%.%df", FieldDecimals(*v, range));
			}
			fmt = autoFmt;
		}

		ImGui::PushID(label);
		PropLabel(label);
		const ImGuiID id = ImGui::GetID("##f");
		// The number of a meter is drawn below, over the fill.
		const bool ownText = (meter || mixed) && !ImGui::TempInputIsActive(id);
		if (ownText)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
		}
		const bool changed = ImGui::DragFloat("##f", v, speed, min, max, fmt);
		if (ownText)
		{
			ImGui::PopStyleColor();
		}
		if (!ImGui::TempInputIsActive(id))
		{
			const ImVec2 rectMin = ImGui::GetItemRectMin();
			const ImVec2 rectMax = ImGui::GetItemRectMax();
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			char text[48]{};
			std::snprintf(text, sizeof(text), "%s", kMixedText);
			if (!mixed)
			{
				std::snprintf(text, sizeof(text), fmt, *v); // NOLINT(clang-diagnostic-format-nonliteral): the caller's own printf format, as DragFloat takes it.
			}
			const ImVec2 textSize = ImGui::CalcTextSize(text);
			const float textY = (rectMin.y + rectMax.y - textSize.y) * 0.5f;
			if (mixed)
			{
				drawList->AddText(ImVec2((rectMin.x + rectMax.x - textSize.x) * 0.5f, textY), ImGui::GetColorU32(chrome::kMuted), text);
			}
			else if (meter)
			{
				float filled = std::clamp((*v - min) / range, 0.0f, 1.0f);
				const bool angle = std::string_view(fmt).ends_with("\xc2\xb0");
				if (min >= 0.0f && range > 1.0f && !angle)
				{
					// Everyday values sit at the low end of a generous limit; the root spreads them out.
					filled = std::sqrt(filled);
				}
				const float fillX = rectMin.x + 1.0f + (rectMax.x - rectMin.x - 2.0f) * filled;
				if (filled > 0.0f)
				{
					drawList->AddRectFilled(ImVec2(rectMin.x + 1.0f, rectMin.y + 1.0f), ImVec2(fillX, rectMax.y - 1.0f), ImGui::GetColorU32(chrome::kSelectionBg), ImGui::GetStyle().FrameRounding, ImDrawFlags_RoundCornersLeft);
					drawList->AddRectFilled(ImVec2(std::max(rectMin.x + 1.0f, fillX - 2.0f), rectMin.y + 1.0f), ImVec2(fillX, rectMax.y - 1.0f), ImGui::GetColorU32(chrome::kAccent));
				}
				drawList->AddText(ImVec2(rectMax.x - textSize.x - 10.0f, textY), ImGui::GetColorU32(ImGuiCol_Text), text);
			}
		}
		ItemTooltip(tooltip);
		ImGui::PopID();
		return changed;
	}

	inline bool PropSlider(const char* label, float* v, float min, float max, const char* fmt = "%.3f", const char* tooltip = nullptr)
	{
		ImGui::PushID(label);
		PropLabel(label);
		const bool changed = ImGui::SliderFloat("##s", v, min, max, fmt);
		ItemTooltip(tooltip);
		ImGui::PopID();
		return changed;
	}

	inline bool PropInt(const char* label, int* v, float speed = 1.0f, int min = 0, int max = 0, const char* tooltip = nullptr, const bool mixed = false)
	{
		ImGui::PushID(label);
		PropLabel(label);
		const bool changed = ImGui::DragInt("##i", v, speed, min, max, mixed ? kMixedText : "%d");
		ItemTooltip(tooltip);
		ImGui::PopID();
		return changed;
	}

	// Covers the whole range, which a mask with every bit set needs. That one reads "All".
	inline bool PropUInt(const char* label, std::uint32_t* v, const char* tooltip = nullptr, const bool mixed = false)
	{
		constexpr std::uint32_t kMin = 0;
		constexpr std::uint32_t kMax = (std::numeric_limits<std::uint32_t>::max)();
		ImGui::PushID(label);
		PropLabel(label);
		const bool changed = ImGui::DragScalar("##i", ImGuiDataType_U32, v, 1.0f, &kMin, &kMax, mixed ? kMixedText : *v == kMax ? "All" : "%u");
		ItemTooltip(tooltip);
		ImGui::PopID();
		return changed;
	}

	inline bool PropDrag2(const char* label, float* v, float speed = 0.05f, float min = 0.0f, float max = 0.0f, const char* fmt = "%.2f", const char* tooltip = nullptr)
	{
		ImGui::PushID(label);
		PropLabel(label);
		const bool changed = ImGui::DragFloat2("##d2", v, speed, min, max, fmt);
		ItemTooltip(tooltip);
		ImGui::PopID();
		return changed;
	}

	inline bool PropComboStr(const char* label, int* index, const char* itemsZeroSep)
	{
		ImGui::PushID(label);
		PropLabel(label);
		const bool changed = ImGui::Combo("##comboz", index, itemsZeroSep);
		ImGui::PopID();
		return changed;
	}

	inline bool PropCheckbox(const char* label, bool* v, const char* tooltip = nullptr, const bool mixed = false)
	{
		ImGui::PushID(label);
		PropLabel(label);
		ImGui::PushItemFlag(ImGuiItemFlags_MixedValue, mixed);
		const bool changed = ImGui::Checkbox("##c", v);
		ImGui::PopItemFlag();
		ItemTooltip(tooltip);
		ImGui::PopID();
		return changed;
	}

	// A wide swatch that opens the picker, and the colour as hex beside it. `channels` is 3 or 4.
	// `hdr` lets the picker go past 1, for light a surface gives off.
	inline bool PropColor(const char* label, float* color, const int channels, const char* tooltip, const bool mixed, const bool hdr = false)
	{
		ImGui::PushID(label);
		LabelColumn(label);
		const bool alpha = channels == 4;
		const float spacing = 4.0f;
		const float room = ImGui::GetContentRegionAvail().x;
		const float hexWidth = std::min(ImGui::CalcTextSize(alpha ? "DDDDDDDD" : "DDDDDD").x + ImGui::GetStyle().FramePadding.x * 2.0f + 8.0f, room * 0.5f);
		const ImVec4 shown(color[0], color[1], color[2], alpha ? color[3] : 1.0f);
		bool changed = false;

		const ImGuiColorEditFlags alphaFlags = alpha ? ImGuiColorEditFlags_AlphaPreviewHalf : ImGuiColorEditFlags_NoAlpha;
		if (ImGui::ColorButton("##swatch", shown, alphaFlags | ImGuiColorEditFlags_Float | (tooltip != nullptr ? ImGuiColorEditFlags_NoTooltip : ImGuiColorEditFlags_None), ImVec2(std::max(1.0f, room - hexWidth - spacing), ImGui::GetFrameHeight())))
		{
			ImGui::OpenPopup("##picker");
			ImGui::SetNextWindowPos(ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + 2.0f), ImGuiCond_Appearing);
		}
		if (ImGui::BeginPopup("##picker"))
		{
			ImGui::SetNextItemWidth(ImGui::GetFrameHeight() * 12.0f);
			const ImGuiColorEditFlags pickerFlags = ImGuiColorEditFlags_NoLabel | ImGuiColorEditFlags_Float | ImGuiColorEditFlags_DisplayRGB | ImGuiColorEditFlags_DisplayHSV | ImGuiColorEditFlags_DisplayHex | (hdr ? ImGuiColorEditFlags_HDR : ImGuiColorEditFlags_None);
			changed |= alpha ? ImGui::ColorPicker4("##pick", color, pickerFlags | ImGuiColorEditFlags_AlphaBar) : ImGui::ColorPicker3("##pick", color, pickerFlags);
			ImGui::EndPopup();
		}
		else if (ImGui::BeginDragDropTarget())
		{
			// Any other swatch can be dropped here, as onto a stock ImGui colour field.
			for (const auto& [type, count]: {std::pair{IMGUI_PAYLOAD_TYPE_COLOR_3F, 3}, std::pair{IMGUI_PAYLOAD_TYPE_COLOR_4F, 4}})
			{
				if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(type))
				{
					std::copy_n(static_cast<const float*>(payload->Data), std::min(count, channels), color);
					changed = true;
				}
			}
			ImGui::EndDragDropTarget();
		}
		ItemTooltip(tooltip);

		ImGui::SameLine(0.0f, spacing);
		ImGui::SetNextItemWidth(hexWidth);
		std::string hex;
		for (int i = 0; i < channels && !mixed; ++i)
		{
			char byte[4]{};
			std::snprintf(byte, sizeof(byte), "%02X", static_cast<int>(std::clamp(color[i], 0.0f, 1.0f) * 255.0f + 0.5f));
			hex += byte;
		}
		// Applied as soon as every digit is there; anything shorter is still being typed.
		if (ImGui::InputTextWithHint("##hex", mixed ? kMixedText : "", &hex, ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_CharsUppercase | ImGuiInputTextFlags_AutoSelectAll) && hex.size() == static_cast<std::size_t>(channels) * 2)
		{
			for (int i = 0; i < channels; ++i)
			{
				color[i] = static_cast<float>(std::stoi(hex.substr(static_cast<std::size_t>(i) * 2, 2), nullptr, 16)) / 255.0f;
			}
			changed = true;
		}
		ImGui::PopID();
		return changed;
	}

	inline bool PropColor3(const char* label, float* rgb, const char* tooltip = nullptr, const bool mixed = false, const bool hdr = false)
	{
		return PropColor(label, rgb, 3, tooltip, mixed, hdr);
	}

	inline bool PropColor4(const char* label, float* rgba, const bool mixed = false)
	{
		return PropColor(label, rgba, 4, nullptr, mixed);
	}

	inline bool PropCombo(const char* label, int* index, const char* const items[], int count, const char* tooltip = nullptr, const bool mixed = false)
	{
		ImGui::PushID(label);
		PropLabel(label);
		bool changed = false;
		const char* preview = mixed ? kMixedText : (*index >= 0 && *index < count) ? items[*index] : "";
		if (ImGui::BeginCombo("##combo", preview))
		{
			for (int i = 0; i < count; ++i)
			{
				const bool selected = *index == i;
				if (ImGui::Selectable(items[i], selected))
				{
					*index = i;
					changed = true;
				}
				if (selected)
				{
					ImGui::SetItemDefaultFocus();
				}
			}
			ImGui::EndCombo();
		}
		ItemTooltip(tooltip);
		ImGui::PopID();
		return changed;
	}

	inline bool PropInputText(const char* label, char* buf, std::size_t size, const char* hint = nullptr)
	{
		ImGui::PushID(label);
		PropLabel(label);
		const bool changed = hint != nullptr ? ImGui::InputTextWithHint("##txt", hint, buf, size) : ImGui::InputText("##txt", buf, size);
		ImGui::PopID();
		return changed;
	}

	// callers don't juggle fixed char buffers. Same full-width, label-column layout.
	inline bool PropInputText(const char* label, std::string& str, const char* hint = nullptr)
	{
		ImGui::PushID(label);
		PropLabel(label);
		const bool changed = hint != nullptr ? ImGui::InputTextWithHint("##txt", hint, &str) : ImGui::InputText("##txt", &str);
		ImGui::PopID();
		return changed;
	}

	inline void PropText(const char* label, const char* fmt, ...)
	{
		// Shares LabelColumn so a long label ellipsises here too instead of shoving the value
		// out of alignment with every other row.
		LabelColumn(label);
		va_list args{};
		va_start(args, fmt);
		ImGui::TextV(fmt, args);
		va_end(args);
	}

	// Bit i of `mixedAxes` marks an axis the selected entities disagree on.
	inline bool Vec3Row(const char* label, glm::vec3& value, float resetValue = 0.0f, float speed = 0.05f, const unsigned mixedAxes = 0)
	{
		bool changed = false;
		ImGui::PushID(label);

		const float labelStart = ImGui::GetCursorPosX();
		LabelColumn(label);

		struct AxisChip
		{
			const char* tag;
			ImVec4 color;
			float* component;
		};

		const AxisChip axes[3] = {
		        {"X", ToImVec4(colors::AxisX), &value.x},
		        {"Y", ToImVec4(colors::AxisY), &value.y},
		        {"Z", ToImVec4(colors::AxisZ), &value.z},
		};

		float chipWidth = ImGui::GetFrameHeight();
		const float spacing = 4.0f;
		const float spacingTotal = 2.0f * spacing;
		const auto widestValue = [&value](const char* format)
		{
			float widest = 0.0f;
			for (int i = 0; i < 3; ++i)
			{
				char text[32];
				std::snprintf(text, sizeof(text), format, value[i]);
				widest = std::max(widest, ImGui::CalcTextSize(text).x);
			}
			return widest + 6.0f;
		};

		// In a narrow panel the chips slim down and the numbers borrow what the label column leaves empty.
		if (3.0f * (chipWidth + widestValue("%.2f")) + spacingTotal > ImGui::GetContentRegionAvail().x)
		{
			chipWidth = ImGui::CalcTextSize("X").x + 8.0f;
			const float missing = std::max(0.0f, 3.0f * (chipWidth + widestValue("%.2f")) + spacingTotal - ImGui::GetContentRegionAvail().x);
			const float labelEnd = labelStart + std::max(ImGui::CalcTextSize(label).x, ImGui::CalcTextSize("Rotation").x) + ImGui::GetStyle().ItemInnerSpacing.x;
			ImGui::SetCursorPosX(std::min(ImGui::GetCursorPosX(), std::max(labelEnd, ImGui::GetCursorPosX() - missing)));
		}
		const float avail = ImGui::GetContentRegionAvail().x;

		// A minimum field width used to be forced here, which meant three axes plus their
		// chips could add up to more than the row had - and the Z axis simply rendered off
		// the right-hand edge, so a narrow inspector showed one number out of three. Nothing
		// below may exceed `avail`.
		const float widthWithChips = (avail - 3.0f * chipWidth - spacingTotal) / 3.0f;
		// The chips are the first thing to go: an unreadable field is worse than a missing
		// reset button, and the axis stays identifiable by the tint below.
		const bool showChips = widthWithChips >= widestValue("%.1f");
		// No floor at all: any minimum large enough to matter is a minimum large enough to
		// push the last axis off the edge, which is the bug this replaced.
		const float fieldWidth = std::max(1.0f, showChips ? widthWithChips : (avail - spacingTotal) / 3.0f);
		// Then they drop decimals, together, rather than have their ends cut off.
		const char* const format = widestValue("%.3f") <= fieldWidth ? "%.3f" : widestValue("%.2f") <= fieldWidth ? "%.2f" : "%.1f";

		for (int i = 0; i < 3; ++i)
		{
			if (i > 0)
			{
				ImGui::SameLine(0.0f, spacing);
			}
			if (showChips)
			{
				ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(axes[i].color.x, axes[i].color.y, axes[i].color.z, 0.22f));
				ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(axes[i].color.x, axes[i].color.y, axes[i].color.z, 0.45f));
				ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(axes[i].color.x, axes[i].color.y, axes[i].color.z, 0.65f));
				ImGui::PushStyleColor(ImGuiCol_Text, axes[i].color);
				if (ImGui::Button(axes[i].tag, ImVec2(chipWidth, 0.0f)))
				{
					*axes[i].component = resetValue;
					changed = true;
				}
				ImGui::PopStyleColor(4);
				ImGui::SameLine(0.0f, 0.0f);
			}
			else
			{
				// Without its chip a field would be an anonymous box, so the frame carries
				// the axis colour instead.
				ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(axes[i].color.x, axes[i].color.y, axes[i].color.z, 0.18f));
			}
			ImGui::SetNextItemWidth(fieldWidth);
			char dragId[8];
			std::snprintf(dragId, sizeof(dragId), "##d%d", i);
			const bool axisMixed = (mixedAxes & (1u << i)) != 0;
			ImGui::PushStyleColor(ImGuiCol_Text, axisMixed ? chrome::kMuted : ImGui::GetStyleColorVec4(ImGuiCol_Text));
			app::NameNextWidget(std::string(label) + " " + axes[i].tag);
			changed |= ImGui::DragFloat(dragId, axes[i].component, speed, 0.0f, 0.0f, axisMixed ? kMixedText : format, ImGuiSliderFlags_NoRoundToFormat);
			ImGui::PopStyleColor();
			if (!showChips)
			{
				ImGui::PopStyleColor();
				if (ImGui::IsItemHovered())
				{
					ImGui::SetTooltip("%s", axes[i].tag);
				}
			}
		}

		ImGui::PopID();
		return changed;
	}

	inline bool AccentButton(const char* label, const ImVec2& size = ImVec2(0.0f, 0.0f))
	{
		ImGui::PushStyleColor(ImGuiCol_Button, chrome::kAccent);
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, chrome::kAccentHi);
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, chrome::kAccentDim);
		ImGui::PushStyleColor(ImGuiCol_Text, chrome::kOnAccent);
		const bool clicked = ImGui::Button(label, size);
		ImGui::PopStyleColor(4);
		return clicked;
	}

	inline bool DangerButton(const char* label, const ImVec2& size = ImVec2(0.0f, 0.0f))
	{
		ImGui::PushStyleColor(ImGuiCol_Button, WithAlpha(colors::Red, 0.18f));
		ImGui::PushStyleColor(ImGuiCol_ButtonHovered, WithAlpha(colors::Red, 0.75f));
		ImGui::PushStyleColor(ImGuiCol_ButtonActive, ToImVec4(colors::Red));
		ImGui::PushStyleColor(ImGuiCol_Text, chrome::kText);
		const bool clicked = ImGui::Button(label, size);
		ImGui::PopStyleColor(4);
		return clicked;
	}
} // namespace aether::editor::iw
