#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aether::editor
{
	// A square picture here becomes the published game's icon, on desktop and on the web.
	inline constexpr std::string_view kProjectIconPath = "assets/icon.png";

	// Shrinks or enlarges a square RGBA8 picture by averaging, so small icons stay readable.
	[[nodiscard]] std::vector<std::uint8_t> ResizeIcon(std::span<const std::uint8_t> rgba, int side, int targetSide);

	// Gives `executable` the picture at `png` as its file and window icon, using `scratch` for
	// the sizes in between. Windows only: elsewhere an executable carries no icon.
	[[nodiscard]] bool ApplyExecutableIcon(const std::filesystem::path& executable, const std::filesystem::path& png, const std::filesystem::path& scratch, std::string& error);
} // namespace aether::editor
