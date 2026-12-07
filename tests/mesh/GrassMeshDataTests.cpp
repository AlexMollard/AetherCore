#include "mesh/GrassMeshData.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <doctest/doctest.h>

using namespace aether;

namespace
{
	MeshGen::MeshData Rectangle(float x0, float z0, float x1, float z1)
	{
		MeshGen::MeshData mesh;
		for (const auto p: {glm::vec2{x0, z0}, glm::vec2{x1, z0}, glm::vec2{x0, z1}, glm::vec2{x1, z1}})
		{
			mesh.vertices.push_back({.position = {p.x, p.x * 0.25f + p.y * 0.5f, p.y}});
		}
		mesh.indices = {0, 2, 1, 1, 2, 3};
		return mesh;
	}

	// One ring that keeps every cell, so tile (0, 0, 0) holds one candidate per spacing cell
	GrassComponent SingleRing(GrassComponent s)
	{
		s.lodDistances = {s.drawDistance, s.drawDistance};
		return s;
	}

	std::vector<MeshGen::GrassBladeSample> TileBlades(const MeshGen::GrassField& field, MeshGen::GrassTileKey key)
	{
		auto tile = field.GenerateTile(key);
		REQUIRE(tile.has_value());
		std::vector<MeshGen::GrassBladeSample> blades;
		for (const auto record: tile->records)
		{
			blades.push_back(MeshGen::DecodeGrassBlade(*tile, record));
		}
		return blades;
	}
}

TEST_CASE("Grass camera planner stays bounded and deterministic in huge regions")
{
	GrassComponent s; s.regionMin = {-100000, -100000}; s.regionMax = {100000, 100000};
	auto field = MeshGen::GrassField::Create(s); REQUIRE(field.has_value());
	std::vector<MeshGen::GrassTileRequest> a, b;
	REQUIRE(field->SelectTiles({0.1f, 0.0f, 0.2f}, a).has_value());
	REQUIRE(field->SelectTiles({0.9f, 0.0f, 0.8f}, b).has_value());
	CHECK_FALSE(a.empty()); CHECK(a.size() < 2000); CHECK_FALSE(b.empty()); CHECK(b.size() < 2000);
	REQUIRE(field->SelectTiles({0.1f, 0.0f, 0.2f}, b, 2.0f).has_value());
	CHECK(b.size() > a.size());
	CHECK_FALSE(field->SelectTiles({0, 0, 0}, b, 0).has_value());
	CHECK(b.empty());
	CHECK_FALSE(field->SelectTiles({0, 0, 0}, b, std::numeric_limits<float>::infinity()).has_value());
	CHECK(b.empty());
}

TEST_CASE("Grass validates inputs and source geometry")
{
	GrassComponent s;
	SUBCASE("Zero spacing") { s.spacing = 0; }
	SUBCASE("Nonfinite bounds") { s.regionMax.x = std::numeric_limits<float>::infinity(); }
	SUBCASE("Reversed height") { s.heightRange = {1, 0.5f}; }
	SUBCASE("Unbounded window") { s.drawDistance = 100000; }
	SUBCASE("Jitter past the cell") { s.jitter = 1.5f; }
	SUBCASE("Negative dry tint") { s.dryTint = -0.1f; }
	SUBCASE("Negative backlight") { s.backlight = -1; }
	SUBCASE("Narrowing far width") { s.farWidth = 0.5f; }
	SUBCASE("Nonfinite far width") { s.farWidth = std::numeric_limits<float>::quiet_NaN(); }
	CHECK_FALSE(MeshGen::GrassField::Create(s).has_value());
}

TEST_CASE("Grass jitter spans the whole cell and zero jitter centres blades")
{
	GrassComponent s = SingleRing(GrassComponent{});
	std::array<float, 2> lo{1, 1}, hi{0, 0};
	auto field = MeshGen::GrassField::Create(s); REQUIRE(field.has_value());
	const auto blades = TileBlades(*field, {0, 0, 0});
	REQUIRE(blades.size() > 500);
	for (const auto& blade: blades)
	{
		const std::array<float, 2> cell{blade.root.x / s.spacing - std::floor(blade.root.x / s.spacing), blade.root.z / s.spacing - std::floor(blade.root.z / s.spacing)};
		for (std::size_t axis = 0; axis < 2; ++axis)
		{
			lo[axis] = std::min(lo[axis], cell[axis]);
			hi[axis] = std::max(hi[axis], cell[axis]);
		}
	}
	for (std::size_t axis = 0; axis < 2; ++axis)
	{
		CHECK(lo[axis] < 0.05f);
		CHECK(hi[axis] > 0.95f);
	}
	s.jitter = 0;
	auto centred = MeshGen::GrassField::Create(s); REQUIRE(centred.has_value());
	const auto centredBlades = TileBlades(*centred, {0, 0, 0});
	REQUIRE_FALSE(centredBlades.empty());
	for (const auto& blade: centredBlades)
	{
		// Positions quantise down by up to 1/65536 of the tile edge
		CHECK(blade.root.x / s.spacing - std::floor(blade.root.x / s.spacing) == doctest::Approx(0.5f).epsilon(2e-3));
		CHECK(blade.root.z / s.spacing - std::floor(blade.root.z / s.spacing) == doctest::Approx(0.5f).epsilon(2e-3));
	}
}

TEST_CASE("Grass cell layers are hash ranked with fixed shares")
{
	std::array<std::size_t, 3> layers{};
	for (std::int32_t z = -128; z < 128; ++z)
	{
		for (std::int32_t x = -128; x < 128; ++x)
		{
			const auto layer = MeshGen::GrassCellLayer(x, z, 7);
			REQUIRE(layer < 3);
			++layers[layer];
		}
	}
	const double total = 256.0 * 256.0;
	CHECK(layers[0] / total == doctest::Approx(12.0 / 16.0).epsilon(0.02));
	CHECK(layers[1] / total == doctest::Approx(3.0 / 16.0).epsilon(0.05));
	CHECK(layers[2] / total == doctest::Approx(1.0 / 16.0).epsilon(0.08));
}

TEST_CASE("Grass mesh key follows geometry fields and material params follow shader fields")
{
	GrassComponent s;
	const auto key = MeshGen::GrassMeshKey(s);
	auto changed = s; changed.jitter = 0.5f; CHECK(MeshGen::GrassMeshKey(changed) != key);
	changed = s; changed.dryTint = 0.2f; CHECK(MeshGen::GrassMeshKey(changed) != key);
	changed = s; changed.backlight = 2; CHECK(MeshGen::GrassMeshKey(changed) == key);
	changed = s; changed.farWidth = 4; CHECK(MeshGen::GrassMeshKey(changed) == key);

	CHECK(MeshGen::GrassTileMaterialParams(s) == glm::vec4(0.035f, 10, 2, 1));
	s.farWidth = 8; s.backlight = 0.25f;
	CHECK(MeshGen::GrassTileMaterialParams(s) == glm::vec4(0.035f, 10, 8, 0.25f));
	s.farWidth = 0.5f; s.backlight = std::numeric_limits<float>::infinity();
	CHECK(MeshGen::GrassTileMaterialParams(s) == glm::vec4(0.035f, 10, 1, 1));
}

TEST_CASE("Grass rejects malformed terrain indices")
{
	auto terrain = Rectangle(-10, -10, 10, 10); terrain.indices[0] = 100;
	CHECK_FALSE(MeshGen::GrassField::Create(GrassComponent{}, {terrain.vertices, terrain.indices}).has_value());
}

TEST_CASE("Grass interpolates surface masks and keys runtime settings")
{
	GrassComponent s;
	s.regionMin = {0, 0}; s.regionMax = {4, 4}; s.spacing = 1; s.surfaceMask = true;
	s = SingleRing(s);
	auto terrain = Rectangle(0, 0, 4, 4);
	for (auto& vertex: terrain.vertices)
	{
		vertex.color = {0, 1, 0};
	}
	auto empty = MeshGen::GrassField::Create(s, {terrain.vertices, terrain.indices});
	REQUIRE(empty.has_value());
	CHECK(TileBlades(*empty, {0, 0, 0}).empty());
	s.heightRange = {1, 1};
	for (auto& vertex: terrain.vertices)
	{
		vertex.color = {1, 0.25f + vertex.position.x * 0.1875f, 1};
	}
	auto masked = MeshGen::GrassField::Create(s, {terrain.vertices, terrain.indices});
	REQUIRE(masked.has_value());
	const auto blades = TileBlades(*masked, {0, 0, 0});
	REQUIRE_FALSE(blades.empty());
	for (const auto& blade: blades)
	{
		// Heights quantise to 1/255 of the tallest blade
		CHECK(blade.height == doctest::Approx(0.25f + blade.root.x * 0.1875f).epsilon(0.01));
		CHECK(blade.dry == doctest::Approx(1.0f));
	}
	const auto key = MeshGen::GrassMeshKey(s);
	s.enabled = false; CHECK(MeshGen::GrassMeshKey(s) == key);
	s.windStrength += 1; CHECK(MeshGen::GrassMeshKey(s) == key);
}
