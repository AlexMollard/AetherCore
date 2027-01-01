#include <doctest/doctest.h>

#include "editor/TextMatch.hpp"

using aether::editor::MatchText;

TEST_CASE("MatchText finds the typed text in one piece and says where")
{
	const auto match = MatchText("light", "Select all Lights");
	REQUIRE(match.has_value());
	CHECK(match->begin == 11);
	CHECK(match->length == 5);
}

TEST_CASE("MatchText prefers the start of a word, and one piece over scattered letters")
{
	const auto word = MatchText("light", "Add Point Light");
	const auto middle = MatchText("light", "City_shoplight");
	const auto scattered = MatchText("pl", "Post Lens");
	REQUIRE((word && middle && scattered));
	CHECK(word->score > middle->score);
	CHECK(middle->score > scattered->score);
	CHECK(scattered->length == 0);

	// The later of two places wins when it starts a word.
	CHECK(MatchText("art", "Smart Art")->begin == 6);
}

TEST_CASE("MatchText handles text that is empty, longer than the label or absent")
{
	CHECK(MatchText("", "Play").has_value());
	CHECK_FALSE(MatchText("playing", "Play").has_value());
	CHECK_FALSE(MatchText("xyz", "Play").has_value());
	CHECK_FALSE(MatchText("a", "").has_value());
}
