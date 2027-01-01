#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <optional>
#include <string>

#include <glm/glm.hpp>
#include <imgui.h>

#include "Icons.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/ViewportLayout.hpp"

// The buttons, menus and small drawings of the split viewport.
namespace aether::editor::viewportui
{
	struct BarButtonLook
	{
		ImVec4 icon = chrome::kMuted;
		ImVec4 text = chrome::kText;
		bool caret = true;
		// A dark plate behind it, for buttons that sit on the picture.
		bool plate = false;
	};

	// A flat button of icon, words and a drop-down arrow, each in its own colour. Any part may be empty.
	inline bool BarButton(const char* id, const char* icon, const char* label, const BarButtonLook& look = {})
	{
		const float pad = 7.0f;
		const float gap = 5.0f;
		const float iconW = icon[0] != '\0' ? ImGui::CalcTextSize(icon).x : 0.0f;
		const float labelW = label[0] != '\0' ? ImGui::CalcTextSize(label).x : 0.0f;
		const float caretSize = ImGui::GetFontSize() * 0.72f;
		const float caretW = look.caret ? chrome::MeasureSized(caretSize, ICON_FA_CARET_DOWN).x : 0.0f;
		float width = pad * 2.0f + iconW + labelW + caretW;
		width += iconW > 0.0f && labelW > 0.0f ? gap : 0.0f;
		width += look.caret ? gap : 0.0f;

		const ImVec2 size(width, ImGui::GetFrameHeight());
		const bool pressed = ImGui::InvisibleButton(id, size);
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		if (look.plate)
		{
			drawList->AddRectFilled(min, max, chrome::U32(chrome::WithAlpha(chrome::kBg, 0.88f)), 4.0f);
		}
		if (ImGui::IsItemHovered() || ImGui::IsItemActive())
		{
			drawList->AddRectFilled(min, max, chrome::U32(chrome::WithAlpha(chrome::kAccent, ImGui::IsItemActive() ? 0.28f : 0.16f)), 4.0f);
		}
		float x = min.x + pad;
		const float y = min.y + (size.y - ImGui::GetFontSize()) * 0.5f;
		if (iconW > 0.0f)
		{
			drawList->AddText(ImVec2(x, y), ImGui::GetColorU32(look.icon), icon);
			x += iconW + (labelW > 0.0f ? gap : 0.0f);
		}
		if (labelW > 0.0f)
		{
			drawList->AddText(ImVec2(x, y), ImGui::GetColorU32(look.text), label);
			x += labelW;
		}
		if (look.caret)
		{
			drawList->AddText(ImGui::GetFont(), caretSize, ImVec2(x + gap, min.y + (size.y - caretSize) * 0.5f), ImGui::GetColorU32(chrome::kMuted), ICON_FA_CARET_DOWN);
		}
		return pressed;
	}

	// A choice of a few, side by side in one box. Returns whether it changed.
	inline bool Segments(const char* id, std::initializer_list<const char*> labels, int& current)
	{
		const float pad = 11.0f;
		const ImVec2 start = ImGui::GetCursorScreenPos();
		const float height = ImGui::GetFrameHeight();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		bool changed = false;
		int index = 0;
		ImVec2 pos = start;
		ImGui::PushID(id);
		for (const char* label: labels)
		{
			const float width = ImGui::CalcTextSize(label).x + pad * 2.0f;
			ImGui::SetCursorScreenPos(pos);
			if (ImGui::InvisibleButton(label, ImVec2(width, height)) && current != index)
			{
				current = index;
				changed = true;
			}
			const bool chosen = current == index;
			const ImVec2 max(pos.x + width, pos.y + height);
			if (chosen || ImGui::IsItemHovered())
			{
				drawList->AddRectFilled(pos, max, chrome::U32(chrome::WithAlpha(chrome::kAccent, chosen ? 0.34f : 0.12f)), 3.0f);
			}
			drawList->AddText(ImVec2(pos.x + pad, pos.y + (height - ImGui::GetFontSize()) * 0.5f), ImGui::GetColorU32(chosen ? chrome::kText : chrome::kMuted), label);
			pos.x = max.x;
			++index;
		}
		ImGui::PopID();
		drawList->AddRect(start, ImVec2(pos.x, start.y + height), chrome::U32(chrome::kStroke), 3.0f);
		// One item for the layout that follows, whatever was inside.
		ImGui::SetCursorScreenPos(start);
		ImGui::Dummy(ImVec2(pos.x - start.x, height));
		return changed;
	}

	// The menu under the button just drawn. Call EndMenu whatever this returns.
	inline bool BeginMenu(const char* id, bool openNow, float minWidth = 236.0f)
	{
		const ImVec2 below(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + 3.0f);
		if (openNow)
		{
			ImGui::OpenPopup(id);
		}
		ImGui::PushStyleColor(ImGuiCol_PopupBg, chrome::kPanel);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 5.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		if (ImGui::IsPopupOpen(id))
		{
			// Kept inside the main window: a menu that spills out becomes an OS window of its own.
			const ImGuiViewport* viewport = ImGui::GetWindowViewport();
			const float right = viewport->Pos.x + viewport->Size.x - minWidth - 8.0f;
			ImGui::SetNextWindowPos(ImVec2(std::min(below.x, right), below.y));
			ImGui::SetNextWindowSizeConstraints(ImVec2(minWidth, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
		}
		return ImGui::BeginPopup(id);
	}

	// The same menu, opened by a right click on the item just drawn. Ends with EndMenu too.
	inline bool BeginContextMenu(const char* id)
	{
		ImGui::PushStyleColor(ImGuiCol_PopupBg, chrome::kPanel);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 5.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		ImGui::SetNextWindowSizeConstraints(ImVec2(236.0f, 0.0f), ImVec2(FLT_MAX, FLT_MAX));
		return ImGui::BeginPopupContextItem(id);
	}

	inline void EndMenu(bool open)
	{
		if (open)
		{
			ImGui::EndPopup();
		}
		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor();
	}

	// A search box whose icon stays while something is typed in it.
	inline bool SearchInput(const char* id, const char* hint, char* buffer, std::size_t size, float width, ImGuiInputTextFlags flags = 0)
	{
		const ImVec2 padding = ImGui::GetStyle().FramePadding;
		const ImVec2 pos = ImGui::GetCursorScreenPos();
		const float icon = ImGui::CalcTextSize(ICON_FA_MAGNIFYING_GLASS).x;
		ImGui::SetNextItemWidth(width);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padding.x + icon + 8.0f, padding.y));
		const bool entered = ImGui::InputTextWithHint(id, hint, buffer, size, flags);
		ImGui::PopStyleVar();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddText(ImVec2(pos.x + padding.x, pos.y + padding.y), chrome::U32(chrome::kMuted), ICON_FA_MAGNIFYING_GLASS);
		if (ImGui::IsItemActive())
		{
			drawList->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.8f)), ImGui::GetStyle().FrameRounding);
		}
		return entered;
	}

	inline void MenuCaption(const char* text)
	{
		const ImVec2 pos = ImGui::GetCursorScreenPos();
		const float size = ImGui::GetFontSize() * 0.82f;
		chrome::TextSized(ImGui::GetWindowDrawList(), size, ImVec2(pos.x + 14.0f, pos.y + 6.0f), chrome::kMuted, text);
		ImGui::Dummy(ImVec2(28.0f + chrome::MeasureSized(size, text).x, size + 11.0f));
	}

	inline void MenuDivider()
	{
		const ImVec2 pos = ImGui::GetCursorScreenPos();
		ImGui::GetWindowDrawList()->AddLine(ImVec2(pos.x, pos.y + 5.0f), ImVec2(pos.x + ImGui::GetWindowWidth(), pos.y + 5.0f), chrome::U32(chrome::kStroke));
		ImGui::Dummy(ImVec2(0.0f, 11.0f));
	}

	struct MenuRowLook
	{
		bool checked = false;
		bool enabled = true;
		// Ticking several things in a row should not need the menu opening each time.
		bool keepOpen = false;
		const char* shortcut = "";
		// A tick alone, for a list where several can be ticked.
		bool filled = true;
		bool danger = false;
	};

	inline bool MenuRow(const char* icon, const char* label, const MenuRowLook& look = {})
	{
		const float textX = 40.0f;
		const float height = ImGui::GetFontSize() + 10.0f;
		const ImVec2 pos = ImGui::GetCursorScreenPos();
		const float needed = textX + ImGui::CalcTextSize(label).x + ImGui::CalcTextSize(look.shortcut).x + 48.0f;
		const float width = std::max(needed, ImGui::GetContentRegionAvail().x);

		ImGui::BeginDisabled(!look.enabled);
		// The words are drawn below, clear of the icon column; the row keeps them as its name.
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
		ImGui::PushStyleColor(ImGuiCol_HeaderHovered, chrome::WithAlpha(chrome::kAccent, 0.30f));
		ImGui::PushStyleColor(ImGuiCol_HeaderActive, chrome::WithAlpha(chrome::kAccent, 0.42f));
		ImGui::PushStyleColor(ImGuiCol_Header, chrome::WithAlpha(chrome::kAccent, 0.30f));
		// A menu that closes on a click is a choice of one, so its ticked row is filled as well.
		const bool chosen = look.checked && look.filled && !look.keepOpen;
		const bool pressed = ImGui::Selectable(label, chosen, look.keepOpen ? ImGuiSelectableFlags_NoAutoClosePopups : ImGuiSelectableFlags_None, ImVec2(width, height));
		ImGui::PopStyleColor(4);
		const bool hovered = ImGui::IsItemHovered();

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const float y = pos.y + (height - ImGui::GetFontSize()) * 0.5f;
		if (icon[0] != '\0')
		{
			const float iconX = pos.x + 25.0f - ImGui::CalcTextSize(icon).x * 0.5f;
			const ImVec4& tint = look.danger ? chrome::kError : (hovered || (look.checked && look.filled) ? chrome::kText : chrome::kMuted);
			drawList->AddText(ImVec2(iconX, y), ImGui::GetColorU32(tint), icon);
		}
		drawList->AddText(ImVec2(pos.x + textX, y), ImGui::GetColorU32(look.danger ? chrome::kError : chrome::kText), label);
		const float right = pos.x + width - 14.0f;
		if (look.checked)
		{
			drawList->AddText(ImVec2(right - ImGui::CalcTextSize(ICON_FA_CHECK).x, y), ImGui::GetColorU32(chrome::kAccent), ICON_FA_CHECK);
		}
		else if (look.shortcut[0] != '\0')
		{
			drawList->AddText(ImVec2(right - ImGui::CalcTextSize(look.shortcut).x, y), ImGui::GetColorU32(chrome::kMuted), look.shortcut);
		}
		ImGui::EndDisabled();
		return pressed;
	}

	// A menu of these rows, opened from the menu bar.
	template<typename Body>
	void TopMenu(const char* label, Body&& body, float minWidth = 236.0f)
	{
		ImGui::PushStyleColor(ImGuiCol_PopupBg, chrome::kPanel);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 5.0f));
		const bool open = ImGui::BeginMenu(label);
		ImGui::PopStyleVar();
		ImGui::PopStyleColor();
		if (open)
		{
			ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
			ImGui::Dummy(ImVec2(minWidth, 0.0f));
			body();
			ImGui::PopStyleVar();
			ImGui::EndMenu();
		}
	}

	// A row that opens another menu beside it. `value` says what is chosen there now.
	template<typename Body>
	void SubMenu(const char* icon, const char* label, const char* value, Body&& body, float minWidth = 200.0f)
	{
		const float textX = 40.0f;
		const float height = ImGui::GetFontSize() + 10.0f;
		const ImVec2 pos = ImGui::GetCursorScreenPos();
		const float width = std::max(textX + ImGui::CalcTextSize(label).x + ImGui::CalcTextSize(value).x + 62.0f, ImGui::GetContentRegionAvail().x);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		ImGui::Dummy(ImVec2(width, 0.0f));

		// The highlight reaches half the spacing above and below the line of text.
		ImGui::SetCursorScreenPos(ImVec2(pos.x, pos.y + 5.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 10.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 5.0f));
		ImGui::PushStyleColor(ImGuiCol_PopupBg, chrome::kPanel);
		ImGui::PushStyleColor(ImGuiCol_Header, chrome::WithAlpha(chrome::kAccent, 0.30f));
		ImGui::PushStyleColor(ImGuiCol_HeaderHovered, chrome::WithAlpha(chrome::kAccent, 0.30f));
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
		// ImGui makes a nested menu a child window, which has no border of its own here.
		ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, ImGui::GetStyle().PopupBorderSize);
		ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ImGui::GetStyle().PopupRounding);
		const bool open = ImGui::BeginMenu(label);
		ImGui::PopStyleColor(4);
		ImGui::PopStyleVar(4);

		const float y = pos.y + 5.0f;
		if (icon[0] != '\0')
		{
			drawList->AddText(ImVec2(pos.x + 25.0f - ImGui::CalcTextSize(icon).x * 0.5f, y), ImGui::GetColorU32(open ? chrome::kText : chrome::kMuted), icon);
		}
		drawList->AddText(ImVec2(pos.x + textX, y), ImGui::GetColorU32(chrome::kText), label);
		const float caretX = pos.x + width - 14.0f - ImGui::CalcTextSize(ICON_FA_CARET_RIGHT).x;
		drawList->AddText(ImVec2(caretX, y), ImGui::GetColorU32(chrome::kText), ICON_FA_CARET_RIGHT);
		drawList->AddText(ImVec2(caretX - 6.0f - ImGui::CalcTextSize(value).x, y), ImGui::GetColorU32(chrome::kMuted), value);

		if (open)
		{
			ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
			ImGui::Dummy(ImVec2(minWidth, 0.0f));
			body();
			ImGui::PopStyleVar();
			ImGui::EndMenu();
		}
		ImGui::SetCursorScreenPos(ImVec2(pos.x, pos.y + height));
		ImGui::Dummy(ImVec2(0.0f, 0.0f));
	}

	// A drawing of the layout itself, for its button and its tile.
	inline void LayoutGlyph(ImDrawList* drawList, ImVec2 min, ImVec2 size, ViewportLayout layout, const ImVec4& color)
	{
		const glm::vec2 split{layout == ViewportLayout::Three ? 0.62f : 0.5f, 0.5f};
		const auto panes = LayoutPanes(layout, {{min.x, min.y}, {size.x, size.y}}, split, std::max(2.0f, size.x * 0.06f));
		for (std::size_t i = 0; i < PaneCount(layout); ++i)
		{
			drawList->AddRect(ImVec2(panes[i].min.x, panes[i].min.y), ImVec2(panes[i].Max().x, panes[i].Max().y), chrome::U32(color));
		}
	}

	inline bool LayoutTile(const char* label, ViewportLayout layout, bool selected)
	{
		const ImVec2 size(94.0f, 78.0f);
		const bool pressed = ImGui::InvisibleButton(label, size);
		const ImVec2 min = ImGui::GetItemRectMin();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		if (selected || ImGui::IsItemHovered())
		{
			drawList->AddRectFilled(min, ImGui::GetItemRectMax(), chrome::U32(chrome::WithAlpha(chrome::kAccent, selected ? 0.34f : 0.14f)), 4.0f);
		}
		LayoutGlyph(drawList, ImVec2(min.x + 22.0f, min.y + 10.0f), ImVec2(50.0f, 34.0f), layout, selected ? chrome::kAccentHi : chrome::kMuted);
		drawList->AddText(ImVec2(min.x + (size.x - ImGui::CalcTextSize(label).x) * 0.5f, min.y + 53.0f), chrome::U32(chrome::kText), label);
		return pressed;
	}

	// A small note in the corner of a view. Returns whether it was clicked, for the ones that do something.
	inline bool Chip(const char* label, const ImVec4& color = chrome::kMuted, bool clickable = false)
	{
		const float fontSize = ImGui::GetFontSize() * 0.86f;
		const ImVec2 text = chrome::MeasureSized(fontSize, label);
		const ImVec2 size(text.x + 14.0f, text.y + 7.0f);
		const ImVec2 min = ImGui::GetCursorScreenPos();
		bool pressed = false;
		bool hovered = false;
		if (clickable)
		{
			pressed = ImGui::InvisibleButton(label, size);
			hovered = ImGui::IsItemHovered();
		}
		else
		{
			ImGui::Dummy(size);
		}
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const ImVec2 max(min.x + size.x, min.y + size.y);
		drawList->AddRectFilled(min, max, chrome::U32(chrome::WithAlpha(chrome::kBg, 0.86f)), 3.0f);
		if (hovered)
		{
			drawList->AddRectFilled(min, max, chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.18f)), 3.0f);
		}
		chrome::TextSized(drawList, fontSize, ImVec2(min.x + 7.0f, min.y + 3.5f), hovered ? chrome::kText : color, label);
		return pressed;
	}

	// The axis ball in the corner of a 3D view. Returns the yaw and pitch to look along when an
	// axis is clicked. `axes` are the world axes in view space: x right, y up, z towards the viewer.
	inline std::optional<glm::vec2> OrientationBall(ImVec2 center, float radius, const std::array<glm::vec3, 3>& axes)
	{
		struct Knob
		{
			int axis;
			bool positive;
			ImVec2 pos;
			float depth;
		};
		std::array<Knob, 6> knobs{};
		const float reach = radius * 0.74f;
		for (int i = 0; i < 6; ++i)
		{
			const glm::vec3 dir = i < 3 ? axes[static_cast<std::size_t>(i)] : -axes[static_cast<std::size_t>(i - 3)];
			knobs[static_cast<std::size_t>(i)] = {i % 3, i < 3, ImVec2(center.x + dir.x * reach, center.y - dir.y * reach), dir.z};
		}
		std::ranges::sort(knobs, {}, &Knob::depth);

		ImGui::SetCursorScreenPos(ImVec2(center.x - radius, center.y - radius));
		const bool pressed = ImGui::InvisibleButton("Orientation", ImVec2(radius * 2.0f, radius * 2.0f));
		const bool hovered = ImGui::IsItemHovered();
		const ImVec2 mouse = ImGui::GetIO().MousePos;
		const float knobRadius = radius * 0.23f;
		int under = -1;
		if (hovered)
		{
			// Front to back, so the knob nearest the viewer wins.
			for (int i = 5; i >= 0 && under < 0; --i)
			{
				const ImVec2 pos = knobs[static_cast<std::size_t>(i)].pos;
				if (std::hypot(mouse.x - pos.x, mouse.y - pos.y) <= knobRadius + 1.0f)
				{
					under = i;
				}
			}
		}

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddCircleFilled(center, radius, chrome::U32(chrome::WithAlpha(chrome::kBg, hovered ? 0.62f : 0.42f)), 48);
		constexpr std::array<const char*, 3> kNames{"X", "Y", "Z"};
		const std::array<ImVec4, 3> tints{chrome::C(colors::AxisX), chrome::C(colors::AxisY), chrome::C(colors::AxisZ)};
		for (int i = 0; i < 6; ++i)
		{
			const Knob& knob = knobs[static_cast<std::size_t>(i)];
			ImVec4 tint = tints[static_cast<std::size_t>(knob.axis)];
			if (i == under)
			{
				tint = chrome::kText;
			}
			if (knob.positive)
			{
				drawList->AddLine(center, knob.pos, chrome::U32(tint), 2.0f);
				drawList->AddCircleFilled(knob.pos, knobRadius, chrome::U32(tint), 20);
				const char* name = kNames[static_cast<std::size_t>(knob.axis)];
				const float size = knobRadius * 1.7f;
				const ImVec2 extent = chrome::MeasureSized(size, name);
				chrome::TextSized(drawList, size, ImVec2(knob.pos.x - extent.x * 0.5f, knob.pos.y - extent.y * 0.5f), chrome::kBg, name);
			}
			else
			{
				drawList->AddCircleFilled(knob.pos, knobRadius * 0.8f, chrome::U32(chrome::WithAlpha(chrome::kBg, 0.7f)), 20);
				drawList->AddCircle(knob.pos, knobRadius * 0.8f, chrome::U32(tint), 20, 1.5f);
			}
		}
		if (!pressed || under < 0)
		{
			return std::nullopt;
		}
		const Knob& chosen = knobs[static_cast<std::size_t>(under)];
		switch (chosen.axis)
		{
			case 0:
				return glm::vec2{chosen.positive ? 90.0f : -90.0f, 0.0f};
			case 1:
				return glm::vec2{0.0f, chosen.positive ? -89.0f : 89.0f};
			default:
				return glm::vec2{chosen.positive ? 0.0f : 180.0f, 0.0f};
		}
	}
} // namespace aether::editor::viewportui
