#include <doctest/doctest.h>

#include <filesystem>
#include <string>

#include "FontProcessor.hpp"

using namespace aether::assetpipeline;

namespace
{
	std::filesystem::path EngineFont()
	{
		return std::filesystem::path(AETHER_SCENES_SOURCE_DIR) / ".." / "fonts" / "Roboto-Regular.ttf";
	}

	std::filesystem::path FreshDir()
	{
		const std::filesystem::path dir = std::filesystem::temp_directory_path() / "aefont_bake_test";
		std::filesystem::remove_all(dir);
		std::filesystem::create_directories(dir);
		return dir;
	}
} // namespace

TEST_CASE("bake-font axis settings parse a four-character tag and a finite value")
{
	FontProcessor::AxisSetting axis;
	CHECK(FontProcessor::ParseAxisSetting("wght=700", axis));
	CHECK(axis.tag == "wght");
	CHECK(axis.value == doctest::Approx(700.f));
	CHECK(FontProcessor::ParseAxisSetting("opsz=10.5", axis));
	CHECK(axis.value == doctest::Approx(10.5f));
	CHECK_FALSE(FontProcessor::ParseAxisSetting("wgt=700", axis));
	CHECK_FALSE(FontProcessor::ParseAxisSetting("wght=", axis));
	CHECK_FALSE(FontProcessor::ParseAxisSetting("wght=7x", axis));
	CHECK_FALSE(FontProcessor::ParseAxisSetting("wght=nan", axis));
}

TEST_CASE("bake-font writes a named stem and refuses axes on a static font or a path stem")
{
	const std::filesystem::path out = FreshDir();
	FontProcessor::BakeOptions named;
	named.outputStem = "Body-Regular";
	const auto baked = FontProcessor::BakeFont(EngineFont(), out, named);
	REQUIRE(baked.success);
	CHECK(std::filesystem::exists(out / "Body-Regular.fontcurves"));
	CHECK_FALSE(std::filesystem::exists(out / "Roboto-Regular.fontcurves"));

	FontProcessor::BakeOptions weighted;
	weighted.axes.push_back({"wght", 700.f});
	const auto refused = FontProcessor::BakeFont(EngineFont(), out, weighted);
	CHECK_FALSE(refused.success);
	CHECK(refused.error.find("variable font") != std::string::npos);

	FontProcessor::BakeOptions escaping;
	escaping.outputStem = "../Escaped";
	CHECK_FALSE(FontProcessor::BakeFont(EngineFont(), out, escaping).success);
	CHECK_FALSE(std::filesystem::exists(out.parent_path() / "Escaped.fontcurves"));
	std::filesystem::remove_all(out);
}
