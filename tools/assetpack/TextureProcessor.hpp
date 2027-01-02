#pragma once
#include <atomic>
#include <cstddef>
#include <filesystem>
#include <span>

#include "PipelineUtils.hpp"

namespace aether::assetpipeline
{
	namespace TextureProcessor
	{
		enum class BC7Quality : uint8_t
		{
			Normal = 0,
			High = 1,
			Ultra = 2,
		};

		// Returns nothing for an image it cannot read, or soon after cancel, when given, becomes true.
		[[nodiscard]] ByteBuffer ToDDS(std::span<const std::byte> imageData, const std::filesystem::path& sourcePath, bool srgb, BC7Quality quality = BC7Quality::Normal, const std::atomic_bool* cancel = nullptr);
		[[nodiscard]] ByteBuffer ToRGBA8(std::span<const std::byte> imageData);
	} // namespace TextureProcessor
} // namespace aether::assetpipeline
