#include <doctest/doctest.h>

#include "debug/SettingLabel.hpp"

using aether::editor::SettingLabel;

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
