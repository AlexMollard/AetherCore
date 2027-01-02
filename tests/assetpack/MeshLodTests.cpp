#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <span>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <BinaryFormats.hpp>

#include "MeshLods.hpp"
#include "assets/GltfAsset.hpp"
#include "mesh/MeshLod.hpp"

using namespace aether;

namespace
{
	constexpr std::uint32_t kGrid = 48;

	// A gently rolling square of kGrid x kGrid cells, 1 unit wide, whose triangles run row by row.
	std::vector<DiskMeshVertex> Hills()
	{
		std::vector<DiskMeshVertex> vertices;
		for (std::uint32_t y = 0; y <= kGrid; ++y)
		{
			for (std::uint32_t x = 0; x <= kGrid; ++x)
			{
				DiskMeshVertex vertex{};
				vertex.position[0] = vertex.uv[0] = static_cast<float>(x) / kGrid;
				vertex.position[1] = vertex.uv[1] = static_cast<float>(y) / kGrid;
				vertex.position[2] = 0.05f * std::sin(6.0f * vertex.position[0]) * std::cos(5.0f * vertex.position[1]);
				vertex.normal[2] = 1.0f;
				vertex.color = 0xFFFFFFFFu;
				vertices.push_back(vertex);
			}
		}
		return vertices;
	}

	std::vector<std::uint32_t> HillIndices()
	{
		std::vector<std::uint32_t> indices;
		for (std::uint32_t y = 0; y < kGrid; ++y)
		{
			for (std::uint32_t x = 0; x < kGrid; ++x)
			{
				const std::uint32_t a = y * (kGrid + 1) + x;
				const std::uint32_t c = a + kGrid + 1;
				indices.insert(indices.end(), {a, a + 1, c + 1, a, c + 1, c});
			}
		}
		return indices;
	}

	struct Level
	{
		std::vector<std::uint32_t> indices;
		float error = 0.0f;
	};

	struct Chunk
	{
		float radius = 1.0f;
		std::vector<Level> levels;
	};

	// One submesh of four vertices and two triangles, followed by the given levels and chunks.
	std::vector<std::byte> MeshBytes(const std::vector<Level>& levels, std::uint32_t lodCount, std::uint32_t firstIndexShift = 0, const std::vector<Chunk>& chunks = {}, std::uint32_t version = MESH_VERSION)
	{
		std::vector<std::uint32_t> indices{0, 1, 2, 0, 2, 3};
		const auto store = [&](const std::vector<Level>& source)
		{
			std::vector<MeshLodDisk> lods;
			for (const Level& level: source)
			{
				lods.push_back({.firstIndex = static_cast<std::uint32_t>(indices.size()) + firstIndexShift, .indexCount = static_cast<std::uint32_t>(level.indices.size()), .error = level.error});
				indices.insert(indices.end(), level.indices.begin(), level.indices.end());
			}
			return lods;
		};
		const std::vector<MeshLodDisk> lods = store(levels);
		std::vector<std::vector<MeshLodDisk>> chunkLods;
		for (const Chunk& chunk: chunks)
		{
			chunkLods.push_back(store(chunk.levels));
		}

		MeshHeaderDisk header{};
		std::memcpy(header.magic, MESH_MAGIC, 4);
		header.version = version;
		header.vertexCount = 5; // the last one is in no triangle of the full mesh
		header.indexCount = static_cast<std::uint32_t>(indices.size());
		header.subMeshCount = 1;
		header.indexType = 1;

		std::vector<std::byte> bytes;
		const auto append = [&bytes](const void* data, std::size_t size)
		{
			const auto* first = static_cast<const std::byte*>(data);
			bytes.insert(bytes.end(), first, first + size);
		};
		append(&header, sizeof(header));
		for (std::uint32_t v = 0; v < header.vertexCount; ++v)
		{
			DiskMeshVertex vertex{};
			vertex.position[0] = static_cast<float>(v);
			append(&vertex, sizeof(vertex));
		}
		append(indices.data(), indices.size() * sizeof(std::uint32_t));
		const SubMeshHeaderDisk part{.firstIndex = 0, .indexCount = 6, .materialIndex = 0};
		append(&part, sizeof(part));
		constexpr std::uint16_t keyLength = 0;
		append(&keyLength, sizeof(keyLength));
		constexpr std::uint32_t noMorphs[2] = {0, 0};
		append(noMorphs, sizeof(noMorphs));
		append(&lodCount, sizeof(lodCount));
		append(lods.data(), lods.size() * sizeof(MeshLodDisk));
		if (version >= 7)
		{
			const auto chunkCount = static_cast<std::uint32_t>(chunks.size());
			append(&chunkCount, sizeof(chunkCount));
		}
		for (std::size_t i = 0; i < chunks.size(); ++i)
		{
			const MeshChunkDisk chunk{.sphere = {1, 2, 3, chunks[i].radius}, .levelCount = static_cast<std::uint32_t>(chunkLods[i].size())};
			append(&chunk, sizeof(chunk));
			append(chunkLods[i].data(), chunkLods[i].size() * sizeof(MeshLodDisk));
		}
		return bytes;
	}

	bool Loads(const std::vector<Level>& levels, std::uint32_t lodCount, std::uint32_t firstIndexShift = 0)
	{
		return assets::GltfAsset::LoadFromMemory(MeshBytes(levels, lodCount, firstIndexShift), "lods.mesh").has_value();
	}
} // namespace

TEST_CASE("Mesh LODs shrink, stray further each level and keep what must not move")
{
	const auto vertices = Hills();
	const auto indices = HillIndices();
	const auto half = static_cast<std::uint32_t>(indices.size() / 2);
	const assetpipeline::LodPart parts[] = {{.firstIndex = 0, .indexCount = half}, {.firstIndex = half, .indexCount = half}};
	constexpr std::uint32_t kPinned = 7 * (kGrid + 1) + 11; // inside the first part
	std::vector<unsigned char> pinned(vertices.size());
	pinned[kPinned] = 1;

	const auto lods = assetpipeline::BuildMeshLods(vertices, indices, parts, pinned);
	REQUIRE(lods.size() == 2);
	for (std::size_t p = 0; p < lods.size(); ++p)
	{
		CAPTURE(p);
		REQUIRE(lods[p].size() >= 2);
		CHECK(lods[p].size() <= kMaxMeshLods);
		std::size_t count = half;
		float error = 0.0f;
		for (const auto& lod: lods[p])
		{
			CHECK(lod.indices.size() % 3 == 0);
			CHECK(lod.indices.size() < count);
			CHECK(lod.error >= error);
			CHECK(lod.error <= 0.1f);
			count = lod.indices.size();
			error = lod.error;

			// The row where the two parts meet stays whole, so no crack opens between levels.
			const std::set<std::uint32_t> used(lod.indices.begin(), lod.indices.end());
			for (std::uint32_t x = 0; x <= kGrid; ++x)
			{
				CHECK(used.contains(kGrid / 2 * (kGrid + 1) + x));
			}
			CHECK((p != 0 || used.contains(kPinned)));
		}
	}
}

TEST_CASE("Mesh LODs are left out where a mesh is already simple or has no size")
{
	const auto vertices = Hills();
	const std::vector<std::uint32_t> quad{0, 1, 50, 0, 50, 49};
	const std::vector<std::uint32_t> point(300, 5);
	const auto build = [&](const std::vector<std::uint32_t>& indices)
	{
		const assetpipeline::LodPart part{.firstIndex = 0, .indexCount = static_cast<std::uint32_t>(indices.size())};
		return assetpipeline::BuildMeshLods(vertices, indices, {&part, 1}, {});
	};
	CHECK(build(quad).front().empty());
	CHECK(build(point).front().empty());
}

TEST_CASE("Mesh LODs load apart from the full mesh and survive vertex storage being packed")
{
	auto asset = assets::GltfAsset::LoadFromMemory(MeshBytes({{.indices = {0, 1, 3}, .error = 0.5f}, {.indices = {1, 2, 3}, .error = 0.75f}}, 2), "lods.mesh");
	REQUIRE(asset.has_value());
	auto& primitive = asset->primitives.front();
	CHECK(primitive.indices.size() == 6);
	REQUIRE(primitive.lods.size() == 2);
	CHECK(primitive.lods[0].firstIndex == 6);
	CHECK(primitive.lods[1].firstIndex == 9);
	CHECK(primitive.lods[1].indexCount == 3);
	CHECK(primitive.lods[1].error == 0.75f);

	REQUIRE(asset->OptimizeVertexStorage().has_value());
	REQUIRE(primitive.lodIndices.size() == 6);
	std::vector<float> corners;
	for (const std::uint32_t index: primitive.lodIndices)
	{
		corners.push_back(primitive.vertices.at(index).position.x);
	}
	CHECK(corners == std::vector<float>{0, 1, 3, 1, 2, 3});
}

TEST_CASE("Damaged mesh LODs are refused")
{
	const Level good{.indices = {0, 1, 3}, .error = 0.5f};
	REQUIRE(Loads({good}, 1));
	REQUIRE(Loads({}, 0));
	CHECK_FALSE(Loads({good}, 2));                                          // fewer than it promises
	CHECK_FALSE(Loads({}, kMaxMeshLods + 1));                               // too many
	CHECK_FALSE(Loads({good}, 1, 1));                                       // runs past the index data
	CHECK_FALSE(Loads({good}, 1, 0xFFFFFFF0u));                             // wraps around
	CHECK_FALSE(Loads({{.indices = {}, .error = 0.5f}}, 1));                // empty
	CHECK_FALSE(Loads({{.indices = {0, 1}, .error = 0.5f}}, 1));            // not whole triangles
	CHECK_FALSE(Loads({{.indices = {0, 1, 4}, .error = 0.5f}}, 1));         // a vertex the full mesh lacks
	CHECK_FALSE(Loads({{.indices = {0, 1, 3}, .error = NAN}}, 1));
	CHECK_FALSE(Loads({{.indices = {0, 1, 3}, .error = -1.0f}}, 1));
	CHECK_FALSE(Loads({good, {.indices = {0, 1, 3}, .error = 0.25f}}, 2)); // more accurate than the level before
}

TEST_CASE("Mesh chunks load with their levels, and damaged ones are refused")
{
	const Level first{.indices = {0, 1, 2}};
	const Level second{.indices = {0, 2, 3}};
	const Level coarse{.indices = {1, 2, 3}, .error = 0.5f};
	const auto load = [](const std::vector<Chunk>& chunks) { return assets::GltfAsset::LoadFromMemory(MeshBytes({}, 0, 0, chunks), "chunks.mesh"); };

	auto asset = load({{.levels = {first}}, {.radius = 4.0f, .levels = {second, coarse}}});
	REQUIRE(asset.has_value());
	auto& primitive = asset->primitives.front();
	CHECK(primitive.indices.size() == 6);
	REQUIRE(primitive.chunks.size() == 2);
	CHECK(primitive.chunks[1].sphere == glm::vec4(1, 2, 3, 4));
	REQUIRE(primitive.chunks[1].levels.size() == 2);
	CHECK(primitive.chunks[0].levels[0].firstIndex == 6);
	CHECK(primitive.chunks[1].levels[0].firstIndex == 9);
	CHECK(primitive.chunks[1].levels[1].firstIndex == 12);
	CHECK(primitive.lodIndices == std::vector<std::uint32_t>{0, 1, 2, 0, 2, 3, 1, 2, 3});

	CHECK_FALSE(load({{.levels = {first}}}).has_value()); // half the mesh is missing
	CHECK_FALSE(load({{.levels = {first}}, {.levels = {}}}).has_value());
	CHECK_FALSE(load({{.levels = {first}}, {.radius = 0.0f, .levels = {second}}}).has_value());
	CHECK_FALSE(load({{.levels = {first}}, {.radius = NAN, .levels = {second}}}).has_value());
	CHECK_FALSE(load({{.levels = {first}}, {.levels = {{.indices = {0, 2, 4}}}}}).has_value()); // a vertex the mesh lacks
	CHECK_FALSE(load(std::vector<Chunk>(kMaxMeshChunks + 1, Chunk{.levels = {first}})).has_value());

	// Files from before chunks still load.
	CHECK(assets::GltfAsset::LoadFromMemory(MeshBytes({coarse}, 1, 0, {}, 6), "v6.mesh").has_value());
}

TEST_CASE("A large wide mesh is cut into compact chunks that hold every triangle once")
{
	// 200 x 200 cells over 100 m, and the same grid squeezed into 1 m.
	constexpr std::uint32_t kCells = 200;
	const auto grid = [](float size)
	{
		std::vector<DiskMeshVertex> vertices((kCells + 1) * (kCells + 1));
		for (std::uint32_t v = 0; v < vertices.size(); ++v)
		{
			vertices[v].position[0] = size * static_cast<float>(v % (kCells + 1)) / kCells;
			vertices[v].position[2] = size * static_cast<float>(v / (kCells + 1)) / kCells;
		}
		return vertices;
	};
	std::vector<std::uint32_t> indices;
	for (std::uint32_t cell = 0; cell < kCells * kCells; ++cell)
	{
		const std::uint32_t a = cell / kCells * (kCells + 1) + cell % kCells;
		indices.insert(indices.end(), {a, a + 1, a + kCells + 2, a, a + kCells + 2, a + kCells + 1});
	}
	const auto triangles = [](std::span<const std::uint32_t> list)
	{
		std::vector<std::array<std::uint32_t, 3>> result;
		for (std::size_t k = 0; k < list.size(); k += 3)
		{
			result.push_back({list[k], list[k + 1], list[k + 2]});
		}
		std::ranges::sort(result);
		return result;
	};

	const auto wide = grid(100.0f);
	const auto chunks = assetpipeline::SplitIntoChunks(wide, indices);
	REQUIRE(chunks.size() > 8);
	CHECK(chunks.size() <= kMaxMeshChunks);
	std::vector<std::uint32_t> joined;
	for (const auto& chunk: chunks)
	{
		CHECK(chunk.size() <= 4096 * 3);
		CHECK(assetpipeline::BoundingSphere(wide, chunk).w < 30.0f);
		joined.insert(joined.end(), chunk.begin(), chunk.end());
	}
	CHECK(triangles(joined) == triangles(indices));

	CHECK(assetpipeline::SplitIntoChunks(grid(1.0f), indices).empty());                            // too small to matter
	CHECK(assetpipeline::SplitIntoChunks(wide, std::span(indices).first(3000)).empty()); // too few triangles
}

TEST_CASE("A mesh LOD is drawn only where its error stays under the pixel limit")
{
	const std::vector<MeshLod> lods{{.firstIndex = 30, .indexCount = 12, .error = 0.01f}, {.firstIndex = 42, .indexCount = 6, .error = 0.1f}};
	const glm::mat4 projection = glm::perspective(glm::radians(90.0f), 1.0f, 0.1f, 1000.0f);
	// 90 degrees over 1000 pixels: one pixel spans 2 mm per metre of distance.
	const float perMetre = MeshLodErrorPerMetre(projection, 1000, 1.0f);
	CHECK(perMetre == doctest::Approx(0.002f));
	const auto pick = [&](float distance, float scale = 1.0f, float limit = -1.0f) -> std::uint32_t
	{
		const MeshLod* lod = SelectMeshLod(lods, glm::vec4(0, 0, -distance, 1.0f), glm::scale(glm::mat4(1.0f), glm::vec3(1.0f, scale, 1.0f)), glm::vec3(0.0f), limit < 0.0f ? perMetre : limit);
		return lod != nullptr ? lod->indexCount : 0;
	};
	CHECK(pick(0.5f) == 0); // inside the bounds
	CHECK(pick(5.0f) == 0);
	CHECK(pick(7.0f) == 12);
	CHECK(pick(50.0f) == 12);
	CHECK(pick(52.0f) == 6);
	CHECK(pick(52.0f, 2.0f) == 12); // stretched, so its error is twice as large
	CHECK(pick(1000.0f, 1.0f, 0.0f) == 0);
	CHECK(pick(NAN) == 0);

	CHECK(MeshLodErrorPerMetre(projection, 1000, 0.0f) == 0.0f);
	CHECK(MeshLodErrorPerMetre(projection, 0, 1.0f) == 0.0f);
	CHECK(MeshLodErrorPerMetre(glm::ortho(-1.0f, 1.0f, -1.0f, 1.0f), 1000, 1.0f) == 0.0f);
}
