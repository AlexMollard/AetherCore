#include <doctest/doctest.h>

#include <cstdint>
#include <filesystem>
#include <vector>

#include "io/ImageIO.hpp"

using namespace aether;

TEST_CASE("A JPEG preview shrinks to the longest side and keeps the colours")
{
	// Left half red, right half blue.
	constexpr int kWidth = 300;
	constexpr int kHeight = 90;
	std::vector<std::uint8_t> rgba;
	for (int i = 0; i < kWidth * kHeight; ++i)
	{
		const bool left = i % kWidth < kWidth / 2;
		rgba.insert(rgba.end(), {static_cast<std::uint8_t>(left ? 255 : 0), 0, static_cast<std::uint8_t>(left ? 0 : 255), 255});
	}
	const auto path = std::filesystem::temp_directory_path() / "aether_preview_test.jpg";
	std::vector<std::uint8_t> read;
	int width = 0;
	int height = 0;

	REQUIRE(io::WriteJpegPreview(path, rgba.data(), kWidth, kHeight, 100));
	REQUIRE(io::LoadPngRgba(path, read, width, height));
	CHECK(width == 100);
	CHECK(height == 30);
	const std::size_t row = 15u * 100u * 4u;
	CHECK(read[row + 10 * 4] > 200);
	CHECK(read[row + 10 * 4 + 2] < 60);
	CHECK(read[row + 90 * 4] < 60);
	CHECK(read[row + 90 * 4 + 2] > 200);

	// One that already fits keeps its size.
	REQUIRE(io::WriteJpegPreview(path, rgba.data(), kWidth, kHeight, 1568));
	REQUIRE(io::LoadPngRgba(path, read, width, height));
	CHECK(width == kWidth);
	CHECK(height == kHeight);

	CHECK_FALSE(io::WriteJpegPreview(path, rgba.data(), 0, kHeight, 100));
	std::filesystem::remove(path);
}
