#pragma once

#include <filesystem>
#include <span>
#include <string>

namespace aether::assetpipeline
{
	struct GameUpdateResult
	{
		bool ok = false;
		std::string message; // the error, or what the update holds
	};

	// Writes to outputDir, which must be new or empty, the files that turn any of the released copies
	// of a game into newPackage when a player copies them over it. All are published folders, oldest
	// first. Paks become patches against the first one: the update must work for every player, and
	// those who updated before still have that pak.
	[[nodiscard]] GameUpdateResult MakeGameUpdate(const std::filesystem::path& newPackage, const std::filesystem::path& outputDir, std::span<const std::filesystem::path> releases);
} // namespace aether::assetpipeline
