#include <doctest/doctest.h>

#include <string>

#include "editor/RecentScenes.hpp"

using namespace aether::editor;

TEST_CASE("Recent scenes keep the newest first, once each, per project")
{
	std::string text;
	CHECK(ParseRecentScenes(text).empty());
	text = RememberRecentScene(text, {"C:/a", "menu"});
	text = RememberRecentScene(text, {"C:/a", "levels/one"});
	text = RememberRecentScene(text, {"C:/b", "menu"});
	text = RememberRecentScene(text, {"C:/a", "menu"});
	CHECK(ParseRecentScenes(text) == std::vector<RecentScene>{{"C:/a", "menu"}, {"C:/b", "menu"}, {"C:/a", "levels/one"}});

	for (int i = 0; i < 100; ++i)
	{
		text = RememberRecentScene(text, {"C:/a", "scene" + std::to_string(i)});
	}
	CHECK(ParseRecentScenes(text).size() == 40);
	CHECK(ParseRecentScenes(text).front().scene == "scene99");
	CHECK(ParseRecentScenes("C:/a").empty());
}
