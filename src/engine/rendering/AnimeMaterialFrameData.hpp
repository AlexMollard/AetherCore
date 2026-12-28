#pragma once

#include <cstdint>
#include <vector>
#include <array>

#include "material/AnimeMaterial.hpp"
#include "material/MaterialBuffer.hpp"

namespace aether
{
	struct AnimeMaterialFrameEntry
	{
		std::uint32_t materialIndex = 0;
		GpuAnimeMaterial material{};
	};

	struct AnimeMaterialFrameData
	{
		bool enabled = true;
		bool outlines = true;
		bool rimLighting = true;
		float outlineScale = 1.0f;
		float shadingStrength = 1.0f;
		float faceShadowStrength = 1.0f;
		std::vector<AnimeMaterialFrameEntry> entries;
	};

	struct GpuAnimeFrameSettings
	{
		glm::vec4 scales{1.0f, 1.0f, 1.0f, 1.0f};
		std::uint32_t flags = 0;
		std::uint32_t padding0 = 0;
		std::uint32_t padding1 = 0;
		std::uint32_t padding2 = 0;

		static constexpr std::uint32_t kEnabled = 1u << 0u;
		static constexpr std::uint32_t kOutlines = 1u << 1u;
		static constexpr std::uint32_t kRimLighting = 1u << 2u;
	};

	struct GpuAnimeModuleData
	{
		GpuAnimeFrameSettings settings{};
		std::array<GpuAnimeMaterial, MaterialBuffer::kMaxMaterials> materials{};
	};

	static_assert(sizeof(GpuAnimeFrameSettings) == 32);
} // namespace aether
