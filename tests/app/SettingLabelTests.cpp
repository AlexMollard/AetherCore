#include <doctest/doctest.h>

#include <string_view>

#include "debug/SettingGroups.hpp"
#include "utils/EngineSettings.hpp"

using aether::editor::kSettingGroups;
using aether::editor::SettingGroupOf;
using aether::editor::SettingLabel;
using aether::editor::SettingLabelInGroup;

TEST_CASE("Setting keys read as words in the settings window")
{
	CHECK(SettingLabel("width") == "Width");
	CHECK(SettingLabel("lowLatencyPresent") == "Low latency present");
	CHECK(SettingLabel("syncSlackMs") == "Sync slack (ms)");
	CHECK(SettingLabel("fxaa") == "FXAA");
	CHECK(SettingLabel("gtaoRadius") == "GTAO radius");
	CHECK(SettingLabel("targetFPS") == "Target FPS");
	CHECK(SettingLabel("uploadBudgetKiBPerFrame") == "Upload budget (KiB) per frame");
	CHECK(SettingLabel("").empty());
}

TEST_CASE("A setting does not repeat the name of its group")
{
	CHECK(SettingLabelInGroup("graphics.exposureKey") == "Key");
	CHECK(SettingLabelInGroup("graphics.exposure") == "Exposure");
	CHECK(SettingLabelInGroup("graphics.gradeTint") == "Tint");
}

TEST_CASE("Every setting the engine has is listed under a named group")
{
	const auto group = [](const std::string_view key) { return std::string_view(kSettingGroups[SettingGroupOf(key)].name); };
	CHECK(group("graphics.exposureKey") == "Exposure");
	CHECK(group("graphics.somethingNew") == "Quality");
	CHECK(group("unheard.of") == "Other");

	aether::EngineSettings settings;
	aether::ForEachSettingField(settings, [&](const std::string_view key, const auto&) { CHECK_MESSAGE(group(key) != "Other", key); });
}
