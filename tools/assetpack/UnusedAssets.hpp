#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aether::assetpipeline
{
	struct PackedFile
	{
		std::string_view path;
		std::uint64_t bytes = 0;
	};

	struct UnusedAsset
	{
		std::string path; // the largest of the files that share this name
		std::uint64_t bytes = 0; // all of them
	};

	// The packed files nothing in the game leads to, largest first. Starts at the project's settings and
	// scripts and follows the names inside each file reached. Scripts can build a name from parts, so
	// anything a part could match counts as used: advice for a person, never a reason to drop a file.
	[[nodiscard]] std::vector<UnusedAsset> FindUnusedAssets(const std::filesystem::path& projectRoot, std::span<const PackedFile> files, const std::function<std::vector<std::byte>(std::size_t)>& read);

	[[nodiscard]] std::string DescribeUnusedAssets(std::span<const UnusedAsset> unused, std::size_t most);
} // namespace aether::assetpipeline
