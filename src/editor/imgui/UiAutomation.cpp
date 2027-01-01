#include "imgui/UiAutomation.hpp"

#include <string>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

namespace aether::app
{
	namespace
	{
		// The part of a label a person reads: no "##id", no icon glyphs (the private use
		// area, U+E000 to U+F8FF), no space around what is left.
		std::string VisibleWords(std::string_view label)
		{
			label = label.substr(0, label.find("##"));
			std::string words;
			for (std::size_t i = 0; i < label.size(); ++i)
			{
				const auto byte = [&](const std::size_t at) { return at < label.size() ? static_cast<unsigned char>(label[at]) : 0u; };
				if (byte(i) == 0xEE || (byte(i) == 0xEF && byte(i + 1) < 0xA4))
				{
					i += 2;
					continue;
				}
				words += label[i];
			}
			const std::size_t first = words.find_first_not_of(' ');
			return first == std::string::npos ? std::string{} : words.substr(first, words.find_last_not_of(' ') - first + 1);
		}
	} // namespace

	void NameNextWidget(const std::string_view name)
	{
		UiAutomation::Get().RecordNextName(name);
	}

	void NameRow(const std::string_view name)
	{
		const ImVec2 at = ImGui::GetCursorScreenPos();
		UiAutomation::Get().RecordRow(name, ImGui::GetCurrentWindow()->Name, at.x, at.y, at.y + ImGui::GetFrameHeight());
	}

	UiAutomation& UiAutomation::Get()
	{
		static UiAutomation instance;
		return instance;
	}

	void UiAutomation::RecordItemAdd(unsigned int id, float x, float y, float w, float h, const char* window, bool clipped, bool clippedHorizontally, bool disabled)
	{
		m_buildingIndex[id] = m_building.size();
		UiItem& item = m_building.emplace_back(UiItem{id, std::string{}, window != nullptr ? window : "", x, y, w, h, clipped, clippedHorizontally, disabled, std::exchange(m_nextName, std::string{})});
		const float middle = y + h * 0.5f;
		const bool inRow = !m_rows.empty() && m_rows.back().window == item.window && x >= m_rows.back().x && middle >= m_rows.back().top && middle <= m_rows.back().bottom;
		m_rowOf.push_back(inRow ? m_rows.size() - 1 : kNoRow);
	}

	void UiAutomation::RecordRow(std::string_view name, const char* window, float x, float top, float bottom)
	{
		m_rows.push_back(Row{std::string(name), window != nullptr ? window : "", x, top, bottom});
	}

	// Run when the frame is complete, because ImGui reports an item's label after the item.
	void UiAutomation::NameBuiltItems()
	{
		for (std::size_t i = 0; i < m_building.size(); ++i)
		{
			UiItem& item = m_building[i];
			if (!item.name.empty())
			{
				item.name = VisibleWords(item.name);
				continue;
			}
			item.name = VisibleWords(item.label);
			if (!item.name.empty())
			{
				continue;
			}
			if (m_rowOf[i] != kNoRow)
			{
				Row& row = m_rows[m_rowOf[i]];
				item.name = VisibleWords(row.name);
				if (++row.named > 1)
				{
					item.name += " " + std::to_string(row.named);
				}
				continue;
			}
			if (const std::size_t id = item.label.rfind("##"); id != std::string::npos)
			{
				item.name = item.label.substr(id + 2);
			}
		}
		m_rows.clear();
		m_rowOf.clear();
		m_nextName.clear();
	}

	void UiAutomation::RecordItemInfo(unsigned int id, const char* label)
	{
		const auto it = m_buildingIndex.find(id);
		if (it != m_buildingIndex.end() && label != nullptr)
		{
			m_building[it->second].label = label;
		}
	}

	const char* UiAutomation::DebugLabel(unsigned int id) const
	{
		for (const UiItem& item: m_snapshot)
		{
			if (item.id == id && !item.label.empty())
			{
				return item.label.c_str();
			}
		}
		return "";
	}

	void UiAutomation::BeginFrameSwap()
	{
		NameBuiltItems();
		m_snapshot = std::move(m_building);
		m_building.clear();
		m_buildingIndex.clear();
	}

	std::optional<UiItem> UiAutomation::FindItem(const std::string& window, const std::string& label, std::string& err) const
	{
		// Exact first, then substring. ui_query is the documented way to find a target and
		// filters by substring, so what it hands back has to work here - and what it hands
		// back is ImGui's real label, carrying "###id" suffixes, icon glyphs and whatever
		// the panel appended. Matching only exactly meant the discovery tool and the action
		// tool disagreed about what a filter means, and the values you had just been shown
		// were rejected.
		//
		// Exact is still tried first so a label that is a prefix of a longer one ("Save"
		// beside "Save As...") resolves to itself rather than reporting an ambiguity. The
		// readable name comes second: a label is what ImGui itself tells widgets apart by.
		enum class Match
		{
			Label,
			Name,
			Part
		};
		for (const Match match: {Match::Label, Match::Name, Match::Part})
		{
			const bool exact = match != Match::Part;
			std::vector<const UiItem*> hits;
			for (const UiItem& item: m_snapshot)
			{
				const bool labelMatches = match == Match::Label ? item.label == label
				                          : match == Match::Name ? item.name == label
				                                                 : item.label.find(label) != std::string::npos || item.name.find(label) != std::string::npos;
				if (!labelMatches)
				{
					continue;
				}
				// A docked window shows "icon  Label###Name", and callers know it as Name.
				const bool windowMatches = window.empty() || (exact ? item.window == window || item.window.ends_with("###" + window) : item.window.find(window) != std::string::npos);
				if (!windowMatches)
				{
					continue;
				}
				hits.push_back(&item);
			}

			if (hits.size() == 1)
			{
				return *hits.front();
			}
			if (hits.size() > 1)
			{
				// Name the candidates: "pass a window to disambiguate" is no help when the
				// windows are what you cannot see from here.
				err = "ambiguous: " + std::to_string(hits.size()) + " widgets match label '" + label + "'";
				constexpr std::size_t kMaxListed = 6;
				for (std::size_t i = 0; i < hits.size() && i < kMaxListed; ++i)
				{
					const bool labelSaysIt = hits[i]->label.find(hits[i]->name) != std::string::npos;
					err += "\n  '" + (labelSaysIt ? hits[i]->label : hits[i]->name) + "' in '" + hits[i]->window + "'";
				}
				if (hits.size() > kMaxListed)
				{
					err += "\n  ... and " + std::to_string(hits.size() - kMaxListed) + " more";
				}
				return std::nullopt;
			}
		}

		err = "no widget labelled '" + label + "'" + (window.empty() ? "" : " in window '" + window + "'");
		return std::nullopt;
	}

	void UiAutomation::ApplyInput(ImGuiIO& io)
	{
		for (const SynEvent& e: m_input.Step())
		{
			switch (e.kind)
			{
				case SynKind::MousePos:
					io.AddMousePosEvent(e.x, e.y);
					break;
				case SynKind::MouseButton:
					io.AddMouseButtonEvent(e.button, e.down);
					break;
				case SynKind::Key:
					io.AddKeyEvent(static_cast<ImGuiKey>(e.key), e.down);
					break;
				case SynKind::Char:
					io.AddInputCharacter(e.ch);
					break;
			}
		}
	}
} // namespace aether::app

// ── ImGui test-engine hook symbols ──────────────────────────────────────────
// Required by imgui.cpp when IMGUI_ENABLE_TEST_ENGINE is defined. Forward every
// item into the singleton registry. Signatures must match imgui_internal.h.

void ImGuiTestEngineHook_ItemAdd(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* item)
{
	const ImGuiWindow* current = (ctx != nullptr) ? ctx->CurrentWindow : nullptr;
	const char* window = (current != nullptr) ? current->Name : "";
	// ImGui clips drawing to this rect, so anything of the item outside it is invisible.
	// Partially outside only: an item entirely outside has simply been scrolled out of
	// view, which is ordinary and would drown the genuinely half-drawn ones in noise.
	const bool clipped = current != nullptr && current->ClipRect.Overlaps(bb) && !current->ClipRect.Contains(bb);
	const bool clippedHorizontally = clipped && (bb.Max.x > current->ClipRect.Max.x || bb.Min.x < current->ClipRect.Min.x);
	const bool disabled = item != nullptr && (item->ItemFlags & ImGuiItemFlags_Disabled) != 0;
	aether::app::UiAutomation::Get().RecordItemAdd(static_cast<unsigned int>(id), bb.Min.x, bb.Min.y, bb.Max.x - bb.Min.x, bb.Max.y - bb.Min.y, window, clipped, clippedHorizontally, disabled);
}

void ImGuiTestEngineHook_ItemInfo(ImGuiContext*, ImGuiID id, const char* label, ImGuiItemStatusFlags)
{
	aether::app::UiAutomation::Get().RecordItemInfo(static_cast<unsigned int>(id), label != nullptr ? label : "");
}

void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}

const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID id)
{
	return aether::app::UiAutomation::Get().DebugLabel(static_cast<unsigned int>(id));
}
