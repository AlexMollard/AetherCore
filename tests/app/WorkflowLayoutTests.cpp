#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>

#include "debug/FieldLabel.hpp"
#include "debug/LayoutPins.hpp"
#include "debug/WorkflowLayouts.hpp"

using namespace aether::editor;

namespace
{
	// The panels need a live editor to construct, so read their names from the declarations.
	std::set<std::string> DeclaredPanelNames()
	{
		static const std::regex kName(R"re(string_view GetName\(\) const override\s*\{\s*return "([^"]+)")re");
		std::set<std::string> names;
		for (const auto& entry: std::filesystem::directory_iterator(std::filesystem::path(AETHER_TESTS_SOURCE_DIR) / ".." / "src" / "editor" / "debug"))
		{
			if (entry.path().extension() != ".hpp")
			{
				continue;
			}
			std::stringstream text;
			text << std::ifstream(entry.path()).rdbuf();
			const std::string source = text.str();
			std::smatch match;
			if (std::regex_search(source, match, kName))
			{
				names.insert(match[1]);
			}
		}
		return names;
	}
} // namespace

TEST_CASE("Built-in layouts place real panels, once each, in slots with room")
{
	const std::set<std::string> panels = DeclaredPanelNames();
	REQUIRE(panels.contains("Viewport"));
	std::set<std::string> names;
	for (const WorkflowLayoutDef& layout: kWorkflowLayouts)
	{
		CAPTURE(layout.name);
		CHECK(names.insert(layout.name).second);
		CHECK(layout.Has(LayoutSlot::Center));
		CHECK(layout.Shows("Viewport"));
		std::set<std::string> placed;
		for (const LayoutTabs& tabs: layout.slots)
		{
			for (const std::string_view tab: tabs)
			{
				if (!tab.empty())
				{
					CAPTURE(tab);
					CHECK(panels.contains(std::string(tab)));
					CHECK(placed.insert(std::string(tab)).second);
				}
			}
		}
		for (const LayoutSlot slot: {LayoutSlot::Left, LayoutSlot::LeftBottom, LayoutSlot::Right, LayoutSlot::RightBottom, LayoutSlot::Bottom, LayoutSlot::BottomRight})
		{
			CHECK(layout.Has(slot) == (layout.Split(slot) > 0.0f));
		}
		// It is cut from the bottom tray, so it needs one.
		CHECK((!layout.Has(LayoutSlot::BottomRight) || layout.Has(LayoutSlot::Bottom)));
	}
}

TEST_CASE("A narrow window keeps every panel of a layout in one left column")
{
	for (const WorkflowLayoutDef& layout: kWorkflowLayouts)
	{
		CAPTURE(layout.name);
		const WorkflowLayoutDef narrow = NarrowLayout(layout);
		CHECK_FALSE(narrow.Has(LayoutSlot::LeftBottom));
		CHECK_FALSE(narrow.Has(LayoutSlot::BottomRight));
		CHECK(narrow.Tabs(LayoutSlot::Left)[0] == layout.Tabs(LayoutSlot::Left)[0]);
		for (const LayoutTabs& tabs: layout.slots)
		{
			for (const std::string_view tab: tabs)
			{
				CAPTURE(tab);
				CHECK((tab.empty() || narrow.Shows(tab)));
			}
		}
	}
}

TEST_CASE("Every editor panel has a place in some built-in layout")
{
	for (const std::string& panel: DeclaredPanelNames())
	{
		// Colours of the editor itself: opened from the Window menu, part of no workflow.
		if (panel == "Theme")
		{
			continue;
		}
		CAPTURE(panel);
		CHECK(std::ranges::any_of(kWorkflowLayouts, [&](const WorkflowLayoutDef& layout) { return layout.Shows(panel); }));
	}
}

TEST_CASE("Layout tabs keep their order through the settings, and the first ones exist")
{
	const std::vector<std::string> pins = ParseLayoutPins(kDefaultLayoutPins);
	REQUIRE(pins.size() == 4);
	for (const std::string& pin: pins)
	{
		CAPTURE(pin);
		CHECK(std::ranges::any_of(kWorkflowLayouts, [&](const WorkflowLayoutDef& layout) { return pin == layout.name; }));
	}
	CHECK(JoinLayoutPins(pins) == kDefaultLayoutPins);
	CHECK(ParseLayoutPins("").empty());
	CHECK(ParseLayoutPins("|b||a|b|") == std::vector<std::string>{"b", "a"});
	CHECK(LayoutTabLabel("3D / Scene") == "Scene");
	CHECK(LayoutTabLabel("UI / HUD") == "UI");
	CHECK(LayoutTabLabel("Mine") == "Mine");
}

TEST_CASE("Component field names read as words in the Inspector")
{
	using aether::editor::FieldLabel;
	CHECK(FieldLabel("minDistance") == "Min distance");
	CHECK(FieldLabel("cone_inner_degrees") == "Cone inner degrees");
	CHECK(FieldLabel("castAO") == "Cast AO");
	CHECK(FieldLabel("bus") == "Bus");
	CHECK(FieldLabel("") == "");
}

TEST_CASE("Inspector numbers show enough decimals to be exact, and no more")
{
	using aether::editor::FieldDecimals;
	CHECK(FieldDecimals(36.0f, 1000.0f) == 1);
	CHECK(FieldDecimals(36.25f, 1000.0f) == 2);
	CHECK(FieldDecimals(0.1f, 10.0f) == 2);
	CHECK(FieldDecimals(0.0022f, 1.0f) == 4);
	CHECK(FieldDecimals(0.123456f, 1.0f) == 4);
	CHECK(FieldDecimals(-0.5f, 2.0f) == 2);
}
