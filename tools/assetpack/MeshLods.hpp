#pragma once

#include <cstdint>
#include <span>
#include <vector>

struct DiskMeshVertex;

namespace aether::assetpipeline
{
	struct BakedLod
	{
		std::vector<std::uint32_t> indices; // into the same vertices as the full mesh
		float error = 0.0f;                 // in mesh units, never less than the level before
	};

	struct LodPart
	{
		std::uint32_t firstIndex = 0;
		std::uint32_t indexCount = 0;
	};

	// Coarser and coarser triangle lists for each part, until one stops being worth having.
	// Vertices flagged in pinned (one flag per vertex) stay put, as do those where parts meet.
	std::vector<std::vector<BakedLod>> BuildMeshLods(std::span<const DiskMeshVertex> vertices, std::span<const std::uint32_t> indices, std::span<const LodPart> parts, std::vector<unsigned char> pinned);
} // namespace aether::assetpipeline
