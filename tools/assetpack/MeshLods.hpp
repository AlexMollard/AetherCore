#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <glm/vec4.hpp>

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

	// Cuts a large, wide triangle list into regions of a few thousand triangles, so each can be culled
	// and simplified by its own distance. Empty when it is not worth cutting.
	std::vector<std::vector<std::uint32_t>> SplitIntoChunks(std::span<const DiskMeshVertex> vertices, std::span<const std::uint32_t> indices);

	// Centre and radius; the radius is never 0, which would mean "do not cull".
	glm::vec4 BoundingSphere(std::span<const DiskMeshVertex> vertices, std::span<const std::uint32_t> indices);

	// Coarser and coarser triangle lists for each part, until one stops being worth having.
	// Vertices flagged in pinned (one flag per vertex) stay put, as do those where parts meet.
	std::vector<std::vector<BakedLod>> BuildMeshLods(std::span<const DiskMeshVertex> vertices, std::span<const std::uint32_t> indices, std::span<const LodPart> parts, std::vector<unsigned char> pinned);
} // namespace aether::assetpipeline
