#include "mesh/GrassMeshData.hpp"
#include "rendering/GrassTilePool.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <tuple>
#include <doctest/doctest.h>

using namespace aether;

namespace
{
	MeshGen::MeshData Slope(float x0, float z0, float x1, float z1)
	{
		MeshGen::MeshData mesh;
		for (const auto p: {glm::vec2{x0, z0}, glm::vec2{x1, z0}, glm::vec2{x0, z1}, glm::vec2{x1, z1}})
		{
			mesh.vertices.push_back({.position = {p.x, p.x * 0.25f + p.y * 0.5f, p.y}});
		}
		mesh.indices = {0, 2, 1, 1, 2, 3};
		return mesh;
	}

	GrassComponent Rings()
	{
		GrassComponent s;
		s.regionMin = {-40, -40};
		s.regionMax = {40, 40};
		s.spacing = 0.25f;
		s.lodDistances = {4, 8};
		s.drawDistance = 16;
		return s;
	}

	// Every blade of every ring whose tile overlaps the square, decoded to field space
	std::vector<MeshGen::GrassBladeSample> Blades(const MeshGen::GrassField& field, const GrassComponent& s, glm::vec2 lo, glm::vec2 hi)
	{
		std::vector<MeshGen::GrassBladeSample> blades;
		const auto rings = MeshGen::GrassRingLayout(s);
		for (std::uint32_t ring = 0; ring < rings.count; ++ring)
		{
			const float edge = rings.TileEdge(ring);
			for (auto z = static_cast<std::int32_t>(std::floor(lo.y / edge)); z <= static_cast<std::int32_t>(std::floor(hi.y / edge)); ++z)
			{
				for (auto x = static_cast<std::int32_t>(std::floor(lo.x / edge)); x <= static_cast<std::int32_t>(std::floor(hi.x / edge)); ++x)
				{
					auto tile = field.GenerateTile({x, z, ring});
					REQUIRE(tile.has_value());
					CHECK(tile->records.size() == tile->header.bladeCount);
					CHECK(tile->records.size() <= MeshGen::kGrassTileBlades);
					for (const auto record: tile->records)
					{
						const auto blade = MeshGen::DecodeGrassBlade(*tile, record);
						if (blade.root.x >= lo.x && blade.root.x < hi.x && blade.root.z >= lo.y && blade.root.z < hi.y)
						{
							blades.push_back(blade);
						}
					}
				}
			}
		}
		return blades;
	}
}

TEST_CASE("Grass rings double spacing and radius out to the draw distance")
{
	const auto rings = MeshGen::GrassRingLayout(Rings());
	REQUIRE(rings.count == 3);
	CHECK(rings.Spacing(1) == doctest::Approx(0.5f));
	CHECK(rings.Radius(0) == doctest::Approx(4.0f));
	CHECK(rings.Radius(1) == doctest::Approx(8.0f));
	CHECK(rings.Radius(2) == doctest::Approx(16.0f));
	CHECK(rings.TileEdge(2) == doctest::Approx(32.0f));
	auto single = Rings();
	single.lodDistances = {16, 16};
	CHECK(MeshGen::GrassRingLayout(single).count == 1);
}

TEST_CASE("Grass ring windows stay bounded, nearest first and shrink for a high camera")
{
	const auto s = Rings();
	auto field = MeshGen::GrassField::Create(s);
	REQUIRE(field.has_value());
	const auto rings = MeshGen::GrassRingLayout(s);
	std::vector<MeshGen::GrassTileRequest> selected;
	REQUIRE(field->SelectTiles({1.0f, 0.0f, -2.0f}, selected).has_value());
	REQUIRE_FALSE(selected.empty());
	std::set<MeshGen::GrassTileKey> unique;
	std::array<std::size_t, 3> perRing{};
	for (std::size_t i = 0; i < selected.size(); ++i)
	{
		const auto& request = selected[i];
		REQUIRE(request.key.ring < rings.count);
		CHECK(request.distance <= rings.Radius(request.key.ring) + 1.5f + 1e-4f);
		if (i > 0)
		{
			CHECK(selected[i - 1].distance <= request.distance);
		}
		unique.insert(request.key);
		++perRing[request.key.ring];
	}
	CHECK(unique.size() == selected.size());
	// Ring tiles grow with their spacing, so every ring needs a similar handful of tiles
	for (const auto count: perRing)
	{
		CHECK(count >= 1);
		CHECK(count <= 9);
	}

	std::vector<MeshGen::GrassTileRequest> raised;
	REQUIRE(field->SelectTiles({1.0f, 12.0f, -2.0f}, raised).has_value());
	CHECK(raised.size() < selected.size());
	CHECK(std::ranges::none_of(raised, [](const auto& request) { return request.key.ring == 0; }));
	REQUIRE(field->SelectTiles({1.0f, 100.0f, -2.0f}, raised).has_value());
	CHECK(raised.empty());
	CHECK_FALSE(field->SelectTiles({0.0f, NAN, 0.0f}, raised).has_value());
}

TEST_CASE("Grass ring layers are disjoint, deterministic and sum to full density near the camera")
{
	const auto s = Rings();
	auto field = MeshGen::GrassField::Create(s);
	REQUIRE(field.has_value());
	const auto blades = Blades(*field, s, {-3, -3}, {3, 3});
	// 36 m2 at 1 / 0.25^2: 3/4 of rings 0 and 1 plus all of the outermost ring
	CHECK(static_cast<double>(blades.size()) == doctest::Approx(576.0).epsilon(0.1));
	std::set<std::tuple<float, float>> roots;
	for (const auto& blade: blades)
	{
		roots.insert({blade.root.x, blade.root.z});
		CHECK(blade.height >= s.heightRange.x - 0.01f);
		CHECK(blade.height <= s.heightRange.y + 0.01f);
		CHECK(blade.dry >= 0.0f);
		CHECK(blade.dry <= 1.0f);
	}
	CHECK(roots.size() == blades.size());

	auto again = MeshGen::GrassField::Create(s);
	REQUIRE(again.has_value());
	for (const MeshGen::GrassTileKey key: {MeshGen::GrassTileKey{0, 0, 0}, MeshGen::GrassTileKey{-1, 0, 1}, MeshGen::GrassTileKey{0, -1, 2}})
	{
		auto first = field->GenerateTile(key), second = again->GenerateTile(key);
		REQUIRE(first.has_value());
		REQUIRE(second.has_value());
		CHECK(first->records == second->records);
		CHECK(first->header.bladeCount == second->header.bladeCount);
		CHECK(first->header.ring == key.ring);
		CHECK(first->header.fadeEnd == doctest::Approx(MeshGen::GrassRingLayout(s).Radius(key.ring)));
		CHECK(first->header.fadeStart == doctest::Approx(0.75f * first->header.fadeEnd));
	}
	CHECK_FALSE(field->GenerateTile({0, 0, 3}).has_value());
}

TEST_CASE("Grass ring tiles follow the surface within quantisation and honour exclusions and holes")
{
	GrassComponent s = Rings();
	s.regionMin = {0, 0};
	s.regionMax = {12, 8};
	const auto terrain = Slope(0, 0, 8, 8), path = Slope(3, 0, 5, 8);
	auto field = MeshGen::GrassField::Create(s, {terrain.vertices, terrain.indices}, {path.vertices, path.indices});
	REQUIRE(field.has_value());
	const auto blades = Blades(*field, s, {-1, -1}, {13, 9});
	REQUIRE(blades.size() > 100);
	const auto rings = MeshGen::GrassRingLayout(s);
	for (const auto& blade: blades)
	{
		// Positions quantise down by at most one step of the widest tile
		const float slack = rings.TileEdge(rings.count - 1) / 65536.0f;
		CHECK(blade.root.x >= -slack);
		CHECK(blade.root.x < 8.0f);
		CHECK((blade.root.x < 3.0f || blade.root.x > 5.0f - slack));
		CHECK(std::abs(blade.root.y - (blade.root.x * 0.25f + blade.root.z * 0.5f)) < 2e-3f);
	}
	auto hole = field->GenerateTile({1, 0, 0});
	REQUIRE(hole.has_value());
	CHECK(hole->records.empty());
	CHECK(hole->header.bladeCount == 0);
}

TEST_CASE("Grass slot allocator never hands out a slot twice and drains retired slots after the frame ring")
{
	GrassSlotAllocator slots(4, 3);
	std::set<std::uint32_t> taken;
	for (int i = 0; i < 4; ++i)
	{
		const auto slot = slots.Allocate();
		REQUIRE(slot.has_value());
		CHECK(*slot < 4);
		taken.insert(*slot);
	}
	CHECK(taken.size() == 4);
	CHECK(slots.Used() == 4);
	CHECK_FALSE(slots.Allocate().has_value());

	slots.Retire(1, 10);
	CHECK(slots.Used() == 4);
	slots.BeginFrame(11);
	CHECK_FALSE(slots.Allocate().has_value());
	slots.BeginFrame(12);
	CHECK_FALSE(slots.Allocate().has_value());
	slots.BeginFrame(13);
	const auto drained = slots.Allocate();
	REQUIRE(drained.has_value());
	CHECK(*drained == 1);

	slots.Free(*drained);
	CHECK(slots.Allocate() == std::optional<std::uint32_t>{1});
	slots.Retire(2, 20);
	slots.FreeRetired();
	CHECK(slots.Allocate() == std::optional<std::uint32_t>{2});
	CHECK_FALSE(slots.Allocate().has_value());
}
