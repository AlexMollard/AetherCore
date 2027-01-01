#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "imgui/UiInputScript.hpp"

struct ImGuiIO;

namespace aether::app
{
	// One widget recorded from the current ImGui frame. Rect is screen space.
	struct UiItem
	{
		unsigned int id = 0;
		std::string label;
		std::string window;
		float x = 0.0f;
		float y = 0.0f;
		float w = 0.0f;
		float h = 0.0f;
		// The widget straddles the edge of its window's clip rect, so part of it - usually
		// the tail of a label - was drawn and the rest was not. Rect arithmetic alone cannot
		// see this: a label column narrower than its text reports a full-width rect and
		// draws a truncated string, which is exactly the bug this exists to make
		// measurable. An item scrolled fully out of view is not clipped in this sense.
		bool clipped = false;
		// Clipped on the HORIZONTAL axis specifically. A row straddling the bottom of a
		// scrolling list is clipped too and is entirely ordinary, so that noise drowns the
		// case worth acting on: a control drawn past the side of its panel, where nothing on
		// screen says it is there.
		bool clippedHorizontally = false;
		// Drawn inside BeginDisabled, so a click on it does nothing.
		bool disabled = false;
		// What a person would call it: the words of its label, or for a label that is only an
		// id, what the panel said with NameRow or NameNextWidget, else the id itself.
		std::string name;
	};

	// Call these before drawing a widget whose own label shows no words, such as "##row".
	void NameNextWidget(std::string_view name);

	// Names every such widget on the line about to be drawn: "Size", "Size 2", "Size 3".
	void NameRow(std::string_view name);

	// Global singleton bridging ImGui's test-engine item hooks and synthetic input
	// to the MCP control methods. Lives on the main (loop) thread; all access is
	// from there (ImguiSubsystem per-frame + ControlServer::DrainCommands).
	class UiAutomation
	{
	public:
		static UiAutomation& Get();

		// Per-frame, from ImguiSubsystem::BeginFrame:
		void BeginFrameSwap();      // publish building -> snapshot, clear building
		void ApplyInput(ImGuiIO& io); // drain the input script into io events

		// Reads (main thread):
		[[nodiscard]] const std::vector<UiItem>& Snapshot() const { return m_snapshot; }
		[[nodiscard]] std::optional<UiItem> FindItem(const std::string& window, const std::string& label, std::string& err) const;
		[[nodiscard]] UiInputScript& Input() { return m_input; }

		// Hook sinks (called from the ImGuiTestEngineHook_* symbols):
		void RecordItemAdd(unsigned int id, float x, float y, float w, float h, const char* window, bool clipped = false, bool clippedHorizontally = false, bool disabled = false);
		void RecordItemInfo(unsigned int id, const char* label);
		void RecordNextName(std::string_view name) { m_nextName = name; }
		void RecordRow(std::string_view name, const char* window, float x, float top, float bottom);
		[[nodiscard]] const char* DebugLabel(unsigned int id) const;

	private:
		UiAutomation() = default;

		struct Row
		{
			std::string name;
			std::string window;
			float x = 0.0f;
			float top = 0.0f;
			float bottom = 0.0f;
			int named = 0;
		};

		static constexpr std::size_t kNoRow = static_cast<std::size_t>(-1);

		void NameBuiltItems();

		std::string m_nextName;
		std::vector<Row> m_rows;
		std::vector<std::size_t> m_rowOf; // parallel to m_building
		std::vector<UiItem> m_building;
		std::unordered_map<unsigned int, std::size_t> m_buildingIndex;
		std::vector<UiItem> m_snapshot;
		std::string m_debugLabel; // scratch for DebugLabel return
		UiInputScript m_input;
	};
} // namespace aether::app
