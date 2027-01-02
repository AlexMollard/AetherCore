#include <doctest/doctest.h>
#include <BinaryFormats.hpp>

#include <array>
#include <cstring>
#include <functional>
#include <random>
#include <set>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>
#include "assets/GltfAsset.hpp"

namespace
{
	using namespace aether;
	using assets::GltfAsset;
	std::vector<MeshVertex> TriangleCorners()
	{
		std::vector<MeshVertex> vertices(6);
		for (std::size_t index = 0; index < vertices.size(); ++index)
		{
			auto& vertex = vertices[index]; vertex.position = {index % 3 == 1 ? 1.f : 0.f, index % 3 == 2 ? 1.f : 0.f, 0};
			vertex.normal = {0, 0, 1}; vertex.tangent = {1, 0, 0, 1}; vertex.uv = {vertex.position.x, vertex.position.y}; vertex.uv2 = {0, 0}; vertex.color = {1, 1, 1};
			vertex.jointIndices = {0, 1, 0, 0}; vertex.jointWeights = {1, 0, 0, 0}; vertex.colorAlpha = 1;
		}
		return vertices;
	}
	void Append(std::vector<std::byte>& bytes, const void* source, std::size_t count)
	{
		const auto* first = static_cast<const std::byte*>(source); bytes.insert(bytes.end(), first, first + count);
	}
	std::vector<std::byte> MeshBytes(const std::vector<MeshVertex>& vertices, const std::vector<std::uint32_t>& indices, bool named = false, int primitiveCount = 1)
	{
		MeshHeaderDisk header; header.version = named ? 4 : 3; header.vertexCount = static_cast<std::uint32_t>(vertices.size()); header.indexCount = static_cast<std::uint32_t>(indices.size()); header.subMeshCount = primitiveCount; header.indexType = 1;
		header.aabbMax[0] = header.aabbMax[1] = 1; header.sphereCenter[0] = header.sphereCenter[1] = .5f; header.sphereRadius = 1;
		std::vector<std::byte> bytes; Append(bytes, &header, sizeof(header));
		for (const auto& vertex : vertices)
		{
			DiskMeshVertex disk{}; std::memcpy(disk.position, &vertex.position, 12); std::memcpy(disk.normal, &vertex.normal, 12); std::memcpy(disk.tangent, &vertex.tangent, 16); std::memcpy(disk.uv, &vertex.uv, 8); std::memcpy(disk.uv2, &vertex.uv2, 8);
			disk.color = static_cast<std::uint32_t>(vertex.color.r * 255) | (static_cast<std::uint32_t>(vertex.color.g * 255) << 8) | (static_cast<std::uint32_t>(vertex.color.b * 255) << 16) | (static_cast<std::uint32_t>(vertex.colorAlpha * 255) << 24);
			std::memcpy(disk.jointIndices, &vertex.jointIndices, 16); std::memcpy(disk.jointWeights, &vertex.jointWeights, 16); Append(bytes, &disk, sizeof(disk));
		}
		Append(bytes, indices.data(), indices.size() * sizeof(std::uint32_t));
		for (int primitive = 0; primitive < primitiveCount; ++primitive) { const SubMeshHeaderDisk submesh{0, header.indexCount, 0}; Append(bytes, &submesh, sizeof(submesh)); }
		if (named) { for (int primitive = 0; primitive < primitiveCount; ++primitive) { const std::string key = "logical:part" + std::to_string(primitive); const auto length = static_cast<std::uint16_t>(key.size()); Append(bytes, &length, sizeof(length)); Append(bytes, key.data(), key.size()); } }
		return bytes;
	}
	std::vector<std::byte> PreparedBytes(const std::vector<MeshVertex>& vertices, const std::vector<std::uint32_t>& indices, bool legacy = false)
	{
		const std::string metadata = std::string(R"({"materials":[],"skins":[],"animations":[],"bounds":[0,0,0,1,1,0,0.5,0.5,0,1],"nodes":[{"name":"triangle","parentIndex":-1,"meshIndex":0,"skinIndex":-1,"translation":[0,0,0],"rotation":[0,0,0,1],"scale":[1,1,1],"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],"hasMatrix":false,"children":[]}],"primitives":[{"materialIndex":-1,"skinIndex":-1,"primitiveKey":"","vertexCount":)") + std::to_string(vertices.size()) + ",\"indexCount\":" + std::to_string(indices.size()) + "}]}";
		const auto stride = legacy ? 100u : static_cast<unsigned>(sizeof(MeshVertex)); const std::uint32_t lengths[]{static_cast<std::uint32_t>(metadata.size()), static_cast<std::uint32_t>(vertices.size() * stride + indices.size() * 4), 0};
		std::vector<std::byte> bytes; Append(bytes, legacy ? "AEP2" : "AEP3", 4); Append(bytes, lengths, sizeof(lengths)); Append(bytes, metadata.data(), metadata.size());
		for (const auto& vertex : vertices) { Append(bytes, &vertex, stride); } Append(bytes, indices.data(), indices.size() * 4); return bytes;
	}
}

TEST_CASE("Native and prepared vertex indexing preserve original geometry identities despite different old topologies")
{
	using namespace aether; const auto expanded = TriangleCorners(); auto indexed = expanded; indexed.resize(3);
	const std::vector<std::uint32_t> expandedIndices{0, 1, 2, 3, 4, 5}, indexedIndices{0, 1, 2, 0, 1, 2};
	std::vector<std::string> keys;
	for (bool wasIndexed : {false, true})
	{
		const auto& vertices = wasIndexed ? indexed : expanded; const auto& indices = wasIndexed ? indexedIndices : expandedIndices;
		assets::GltfPrimitive original; original.vertices = vertices; original.indices = indices; const auto key = assets::GltfAsset::GeometryPrimitiveKey(original); keys.push_back(key);
		const auto native = assets::GltfAsset::LoadFromMemory(MeshBytes(vertices, indices), ""); REQUIRE(native.has_value()); REQUIRE(native->primitives.size() == 1);
		for (bool legacy : {false, true})
		{
			const auto prepared = assets::GltfAsset::FromPrepared(PreparedBytes(vertices, indices, legacy), "identity-test.mesh"); REQUIRE(prepared.has_value()); REQUIRE(prepared->primitives.size() == 1);
			for (const auto* primitive : {&native->primitives[0], &prepared->primitives[0]})
			{
				CHECK(primitive->vertices.size() == 3); CHECK(primitive->vertices.capacity() == 3); CHECK(primitive->indices == indexedIndices);
				CHECK(assets::GltfAsset::PrimitiveKey(*primitive) == key); CHECK(assets::GltfAsset::GeometryPrimitiveKey(*primitive) == key);
				for (std::size_t corner = 0; corner < indices.size(); ++corner) { CHECK(std::memcmp(&primitive->vertices[primitive->indices[corner]], &vertices[indices[corner]], sizeof(MeshVertex)) == 0); }
			}
		}
	}
	REQUIRE(keys.size() == 2); CHECK(keys[0] != keys[1]);
	const auto named = assets::GltfAsset::LoadFromMemory(MeshBytes(expanded, expandedIndices, true, 2), ""); REQUIRE(named.has_value()); REQUIRE(named->primitives.size() == 2);
	CHECK(assets::GltfAsset::PrimitiveKey(named->primitives[0]) == "logical:part0"); CHECK(assets::GltfAsset::PrimitiveKey(named->primitives[1]) == "logical:part1");
	CHECK(named->primitives[0].vertices.size() == 3); CHECK(named->primitives[1].vertices.size() == 3);
	CHECK(assets::GltfAsset::GeometryPrimitiveKey(named->primitives[0]) == keys[0]); CHECK(named->primitives[0].sphereRadius == 1);
}

TEST_CASE("Vertex indexing merges exactly the corners that match in every attribute and face shape")
{
	using namespace aether;
	std::mt19937 random(7);
	assets::GltfAsset asset;
	auto& primitive = asset.primitives.emplace_back();
	primitive.vertices.resize(400);
	primitive.morphTargets.resize(2);
	for (auto& target : primitive.morphTargets) { target.vertices.resize(primitive.vertices.size()); }
	for (std::size_t vertex = 0; vertex < primitive.vertices.size(); ++vertex)
	{
		primitive.vertices[vertex].position.x = static_cast<float>(random() % 20);
		for (auto& target : primitive.morphTargets) { target.vertices[vertex].position.y = static_cast<float>(random() % 2); }
	}
	for (int corner = 0; corner < 900; ++corner) { primitive.indices.push_back(random() % 300); }
	for (int corner = 0; corner < 300; ++corner) { primitive.lodIndices.push_back(primitive.indices[random() % 900]); }
	const auto original = primitive;
	using Key = std::array<float, 3>;
	const auto key = [](const assets::GltfPrimitive& source, std::uint32_t index)
	{
		return Key{source.vertices[index].position.x, source.morphTargets[0].vertices[index].position.y, source.morphTargets[1].vertices[index].position.y};
	};
	std::set<Key> distinct;
	for (const auto index : original.indices) { distinct.insert(key(original, index)); }

	REQUIRE(asset.OptimizeVertexStorage().has_value());

	CHECK(primitive.vertices.size() == distinct.size());
	for (const auto& target : primitive.morphTargets) { CHECK(target.vertices.size() == distinct.size()); }
	for (std::size_t corner = 0; corner < original.indices.size(); ++corner) { REQUIRE(key(primitive, primitive.indices[corner]) == key(original, original.indices[corner])); }
	for (std::size_t corner = 0; corner < original.lodIndices.size(); ++corner) { REQUIRE(key(primitive, primitive.lodIndices[corner]) == key(original, original.lodIndices[corner])); }
}

TEST_CASE("Runtime vertex indexing preserves every full-attribute seam and rejects invalid prepared indices")
{
	using namespace aether;
	const std::vector<std::pair<const char*, std::function<void(MeshVertex&)>>> seams{
		{"normal", [](auto& v) { v.normal = {1, 0, 0}; }}, {"tangent", [](auto& v) { v.tangent.w = -1; }},
		{"uv", [](auto& v) { v.uv.x = .25f; }}, {"uv2 sway", [](auto& v) { v.uv2.x = .75f; }}, {"uv2 secondary", [](auto& v) { v.uv2.y = .5f; }},
		{"color", [](auto& v) { v.color.r = 0; }}, {"opacity", [](auto& v) { v.colorAlpha = 0; }},
		{"joints", [](auto& v) { v.jointIndices.x = 1; }}, {"weights", [](auto& v) { v.jointWeights = {.5f, .5f, 0, 0}; }}
	};
	const std::vector<std::uint32_t> indices{0, 1, 2, 3, 4, 5};
	for (const auto& [name, mutate] : seams)
	{
		CAPTURE(name); auto vertices = TriangleCorners(); mutate(vertices[3]);
		const auto native = assets::GltfAsset::LoadFromMemory(MeshBytes(vertices, indices), ""); const auto prepared = assets::GltfAsset::FromPrepared(PreparedBytes(vertices, indices), "seam-test.mesh");
		REQUIRE(native.has_value()); REQUIRE(prepared.has_value());
		for (const auto* primitive : {&native->primitives[0], &prepared->primitives[0]})
		{
			CHECK(primitive->vertices.size() == 4); CHECK(primitive->indices[0] != primitive->indices[3]);
			for (std::size_t corner = 0; corner < indices.size(); ++corner) { CHECK(std::memcmp(&primitive->vertices[primitive->indices[corner]], &vertices[indices[corner]], sizeof(MeshVertex)) == 0); }
		}
	}
	auto bad = indices; bad[0] = 6; CHECK_FALSE(assets::GltfAsset::FromPrepared(PreparedBytes(TriangleCorners(), bad), "invalid.mesh").has_value());
	CHECK_FALSE(assets::GltfAsset::LoadFromMemory(MeshBytes(TriangleCorners(), indices), "", [](std::size_t) { return false; }).has_value());
}
