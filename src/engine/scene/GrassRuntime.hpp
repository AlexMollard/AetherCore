#pragma once

#include <cstdint>
#include <atomic>
#include <memory>
#include <vector>
#include <glm/glm.hpp>
#include "mesh/Mesh.hpp"
#include "mesh/GrassMeshData.hpp"
#include "material/MaterialHandle.hpp"
#include "material/MaterialAsset.hpp"

namespace aether
{
	class GraphicsPipeline;

	// One ring tile; the render thread owns slot, retired and mesh until ready publishes the mesh.
	struct GrassRuntimeTile
	{
		glm::vec3 origin{0.0f};
		glm::vec4 bounds{0.0f};
		MeshGen::GrassTileKey key{};
		std::uint32_t bladeCount = 0;
		Mesh mesh;
		std::uint32_t slot = UINT32_MAX;
		bool retired = false;
		std::atomic<bool> ready{false};
	};

	struct GrassUpload
	{
		std::shared_ptr<GrassRuntimeTile> tile;
		// GrassTileHeader followed by the blade records
		std::vector<std::byte> bytes;
	};

	struct GrassMaterialState
	{
		MaterialHandle handle{};
		std::uint32_t slot = 0;
		const GraphicsPipeline* pipeline = nullptr;
		std::atomic<bool> ready{false};
	};

	struct GrassMaterialRequest
	{
		std::shared_ptr<GrassMaterialState> state;
		MaterialAsset material;
		MaterialHandle sourceKeepalive{};
	};

	struct GrassStreamingCommands
	{
		std::vector<GrassUpload> uploads;
		std::vector<GrassMaterialRequest> materials;
		std::vector<std::shared_ptr<GrassMaterialState>> retiredMaterials;
		std::vector<std::shared_ptr<GrassRuntimeTile>> retired;
	};

	struct GrassRuntimeDraw
	{
		const GrassRuntimeTile* tile = nullptr;
		std::uint32_t materialSlot = 0xFFFFFFFFu;
	};

	// References remain valid until the renderer is drained.
	struct GrassRuntimeComponent
	{
		std::uint64_t key = 0;
		const GraphicsPipeline* pipeline = nullptr;
		std::vector<MeshGen::GrassTileKey> selected;
		std::vector<GrassRuntimeDraw> draws;
	};
}
