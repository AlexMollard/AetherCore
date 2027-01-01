#include <ostream> // doctest prints a failed string_view through it

#include <doctest/doctest.h>

#include "debug/NumberedStem.hpp"

using aether::editor::NumberedStem;

TEST_CASE("Numbered copies share one stem in the scene list")
{
	CHECK(NumberedStem("Shop Light 12") == "Shop Light");
	CHECK(NumberedStem("Shop Light (3)") == "Shop Light");
	CHECK(NumberedStem("shop_light_07") == "shop_light");
	CHECK(NumberedStem("Marker0") == "Marker");
	CHECK(NumberedStem("Shop Light") == "Shop Light");
}

TEST_CASE("Names that only look numbered keep their whole text")
{
	CHECK(NumberedStem("1024") == "1024");
	CHECK(NumberedStem("(4)") == "(4)");
	CHECK(NumberedStem("Door (open)") == "Door (open)");
	CHECK(NumberedStem("Door 2)") == "Door 2)");
	CHECK(NumberedStem("Wall ()") == "Wall ()");
	CHECK(NumberedStem("Physics2D") == "Physics2D");
	CHECK(NumberedStem("").empty());
}
