#pragma once

#include <cstddef>
#include <filesystem>
#include <span>

#include "PipelineUtils.hpp"

namespace aether::assetpipeline
{
	namespace MaterialProcessor
	{
		// sourcePath is the on-disk path to the .toml file. Empty on failure, with the reason in `error`.
		[[nodiscard]] ByteBuffer Process(std::span<const std::byte> tomlData, const std::filesystem::path& sourcePath, const std::filesystem::path& sourceDir, std::string* error = nullptr);
	} // namespace MaterialProcessor
} // namespace aether::assetpipeline
