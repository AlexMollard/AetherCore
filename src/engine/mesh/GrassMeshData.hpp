#pragma once

#include <cmath>
#include <compare>
#include <memory>
#include <span>
#include <vector>

#include "mesh/MeshGen.hpp"
#include "scene/GrassComponent.hpp"
#include "utils/Expected.hpp"

namespace aether::MeshGen
{
	struct GrassSurface
	{
		std::span<const MeshVertex> vertices;
		std::span<const std::uint32_t> indices;
	};

	// Camera rings: ring k has spacing s0 * 2^k and reaches R0 * 2^k (the last one the draw distance).
	inline constexpr std::uint32_t kGrassTileCells = 32;
	inline constexpr std::uint32_t kGrassTileBlades = kGrassTileCells * kGrassTileCells;
	inline constexpr std::uint32_t kGrassMaxRings = 8;

	struct GrassRings
	{
		float spacing = 0.0f;
		float radius = 0.0f;
		float drawDistance = 0.0f;
		std::uint32_t count = 1;

		[[nodiscard]] float Spacing(std::uint32_t ring) const { return std::ldexp(spacing, static_cast<int>(ring)); }
		[[nodiscard]] float TileEdge(std::uint32_t ring) const { return Spacing(ring) * static_cast<float>(kGrassTileCells); }
		[[nodiscard]] float Radius(std::uint32_t ring) const { return ring + 1 >= count ? drawDistance : std::ldexp(radius, static_cast<int>(ring)); }
	};

	struct GrassTileKey
	{
		std::int32_t x = 0;
		std::int32_t z = 0;
		std::uint32_t ring = 0;
		auto operator<=>(const GrassTileKey&) const = default;
	};

	struct GrassTileRequest
	{
		GrassTileKey key;
		// Nearest distance from the camera to the tile in local units
		float distance = 0.0f;
	};

	// Leads every tile slot on the GPU; GrassBlade.slangh reads the same layout.
	struct GrassTileHeader
	{
		glm::vec3 baseColor{0.0f};
		float dryTint = 0.0f;
		glm::vec3 tipColor{0.0f};
		float heightMax = 0.0f;
		float yMin = 0.0f;
		float yStep = 0.0f;
		float positionStep = 0.0f;
		std::uint32_t bladeCount = 0;
		float fadeStart = 0.0f;
		float fadeEnd = 0.0f;
		std::uint32_t ring = 0;
		std::uint32_t reserved = 0;
	};
	static_assert(sizeof(GrassTileHeader) == 64);

	// One blade: x = x16 | z16 inside the tile, y = height above yMin 16 | blade height 8 | dryness 8.
	using GrassBladeRecord = glm::uvec2;
	static_assert(sizeof(GrassBladeRecord) == 8);
	inline constexpr std::size_t kGrassTileBytes = sizeof(GrassTileHeader) + kGrassTileBlades * sizeof(GrassBladeRecord);

	struct GrassTile
	{
		glm::vec3 origin{0.0f};
		// Tile-local sphere around every blade at full height plus its wind lean
		glm::vec4 bounds{0.0f};
		GrassTileHeader header;
		std::vector<GrassBladeRecord> records;
	};

	struct GrassBladeSample
	{
		glm::vec3 root{0.0f};
		float height = 0.0f;
		float dry = 0.0f;
	};

	// Immutable prepared terrain and exclusions are shared by all streamed tiles of a field.
	class GrassField
	{
	public:
		GrassField();
		~GrassField();
		GrassField(GrassField&&) noexcept;
		GrassField& operator=(GrassField&&) noexcept;
		GrassField(const GrassField&) = delete;
		GrassField& operator=(const GrassField&) = delete;

		[[nodiscard]] static Expected<GrassField> Create(const GrassComponent& settings, GrassSurface surface = {}, GrassSurface exclusions = {});
		[[nodiscard]] static Expected<GrassField> Load(const GrassComponent& settings);
		// Ring tiles near the camera, nearest first; the camera's height above the surface shrinks each ring.
		[[nodiscard]] Expected<void> SelectTiles(glm::vec3 cameraLocal, std::vector<GrassTileRequest>& selected, float localDistanceScale = 1.0f) const;
		[[nodiscard]] Expected<GrassTile> GenerateTile(GrassTileKey key) const;

	private:
		struct Impl;
		std::unique_ptr<Impl> m_impl;
	};

	// Includes geometry settings and source content stamps; suitable for resident mesh caches.
	// Shader-only settings (wind, backlight, far width) stay out so tweaking them keeps the tiles.
	[[nodiscard]] std::uint64_t GrassMeshKey(const GrassComponent& settings);

	// Disjoint layer of a grid cell: 12/16 of cells are layer 0, 3/16 layer 1, 1/16 layer 2; rings keep layer 0.
	[[nodiscard]] std::uint32_t GrassCellLayer(std::int32_t x, std::int32_t z, std::uint32_t seed);
	// Position of a blade inside its cell from a unit random; jitter 0 centres it, 1 spans the cell.
	[[nodiscard]] float GrassCellOffset(float random, float jitter);

	[[nodiscard]] GrassRings GrassRingLayout(const GrassComponent& settings);
	// MaterialAsset::grassParams: blade width, widening start (the first ring radius, so full-density blades
	// near the camera keep their width), far width, backlight.
	[[nodiscard]] glm::vec4 GrassTileMaterialParams(const GrassComponent& settings);
	[[nodiscard]] GrassBladeSample DecodeGrassBlade(const GrassTile& tile, GrassBladeRecord record);
}
