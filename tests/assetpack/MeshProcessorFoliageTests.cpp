#include <doctest/doctest.h>

#include <cstddef>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <BinaryFormats.hpp>

#include "MeshProcessor.hpp"
#include "utils/BinaryReader.hpp"

using namespace aether;

namespace
{
	// Same shape as the vertex-colour bake test's glTF; the difference is the materials:
	// "leaf" carries alphaMode MASK plus tw-extract's {"foliage":true} extras, "lit" only
	// {"baked_lighting":true}, "plain" is opaque with no extras. "foam" is BLEND with the PS2
	// "blend add" preset tw-extract marks {"additive":true}, "glass" a plain BLEND that is also a
	// skydome layer ({"sky":true}), "solid" an opaque material wrongly carrying the additive mark,
	// "beam" an additive prelit god-ray card ({"light_shaft":true}), and "skin" an object-lit
	// character material ({"character":true}).
	constexpr const char* kGltf = R"({
  "asset": {"version": "2.0"},
  "scene": 0,
  "scenes": [{"nodes": [0, 1, 2, 3, 4, 5, 6, 7]}],
  "nodes": [{"mesh": 0}, {"mesh": 1}, {"mesh": 2}, {"mesh": 3}, {"mesh": 4}, {"mesh": 5}, {"mesh": 6}, {"mesh": 7}],
  "meshes": [
    {"primitives": [{"attributes": {"POSITION": 0, "COLOR_0": 1}, "indices": 2, "material": 0}]},
    {"primitives": [{"attributes": {"POSITION": 0}, "indices": 2, "material": 1}]},
    {"primitives": [{"attributes": {"POSITION": 0, "COLOR_0": 1}, "indices": 2, "material": 2}]},
    {"primitives": [{"attributes": {"POSITION": 0}, "indices": 2, "material": 3}]},
    {"primitives": [{"attributes": {"POSITION": 0}, "indices": 2, "material": 4}]},
    {"primitives": [{"attributes": {"POSITION": 0}, "indices": 2, "material": 5}]},
    {"primitives": [{"attributes": {"POSITION": 0, "COLOR_0": 1}, "indices": 2, "material": 6}]},
    {"primitives": [{"attributes": {"POSITION": 0}, "indices": 2, "material": 7}]}
  ],
  "materials": [
    {"name": "leaf", "alphaMode": "MASK", "alphaCutoff": 0.5, "extras": {"foliage": true}},
    {"name": "plain"},
    {"name": "lit", "extras": {"baked_lighting": true}},
    {"name": "foam", "alphaMode": "BLEND", "extras": {"additive": true, "water": true}},
    {"name": "glass", "alphaMode": "BLEND", "extras": {"sky": true}},
    {"name": "solid", "extras": {"additive": true}},
    {"name": "beam", "alphaMode": "BLEND", "extras": {"additive": true, "light_shaft": true, "baked_lighting": true}},
    {"name": "skin", "extras": {"object_lit": true, "character": true}}
  ],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
    {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC4"},
    {"bufferView": 2, "componentType": 5123, "count": 3, "type": "SCALAR"}
  ],
  "bufferViews": [
    {"buffer": 0, "byteOffset": 0, "byteLength": 36},
    {"buffer": 0, "byteOffset": 36, "byteLength": 48},
    {"buffer": 0, "byteOffset": 84, "byteLength": 6}
  ],
  "buffers": [{"uri": "tri.bin", "byteLength": 92}]
})";

	MaterialHeaderDisk Header(const std::vector<std::pair<std::string, std::vector<std::byte>>>& files, const std::string& name)
	{
		for (const auto& [path, blob]: files)
		{
			if (path.find(name + ".material") != std::string::npos)
			{
				BinaryReader reader(blob);
				const auto hdr = reader.Read<MaterialHeaderDisk>();
				REQUIRE(CheckMagic(hdr));
				return hdr;
			}
		}
		FAIL("no generated material named " << name);
		return {};
	}
}

TEST_CASE("Baked glTF materials carry the foliage, baked-lighting and additive-blend marks exactly where tw-extract put them")
{
	const std::filesystem::path dir = std::filesystem::temp_directory_path() / "aether_foliage_bake";
	std::filesystem::create_directories(dir);

	std::vector<std::byte> bin(92);
	const float pos[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
	const float col[12] = {1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1};
	const std::uint16_t idx[3] = {0, 1, 2};
	std::memcpy(bin.data(), pos, sizeof(pos));
	std::memcpy(bin.data() + 36, col, sizeof(col));
	std::memcpy(bin.data() + 84, idx, sizeof(idx));
	std::ofstream(dir / "tri.bin", std::ios::binary).write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));

	const std::string text = kGltf;
	const auto* p = reinterpret_cast<const std::byte*>(text.data());
	const auto result = assetpipeline::MeshProcessor::Process(std::span<const std::byte>(p, text.size()), dir / "tri.gltf", "models/tri.gltf", dir);
	REQUIRE_FALSE(result.meshData.empty());

	CHECK(Header(result.materialFiles, "leaf").foliage != 0);
	CHECK(Header(result.materialFiles, "leaf").bakedLighting == 0);
	// Sky and baked lighting share one byte as separate bits; neither mark sets the other.
	CHECK(Header(result.materialFiles, "lit").bakedLighting == kMaterialDiskBaked);
	CHECK(Header(result.materialFiles, "glass").bakedLighting == kMaterialDiskSky);
	// The light-shaft bit rides the same byte and keeps the baked bit beside it.
	CHECK(Header(result.materialFiles, "beam").bakedLighting == (kMaterialDiskBaked | kMaterialDiskLightShaft));
	CHECK(Header(result.materialFiles, "beam").alphaBlend == 2);
	CHECK(Header(result.materialFiles, "lit").foliage == 0);
	CHECK(Header(result.materialFiles, "plain").foliage == 0);
	CHECK(Header(result.materialFiles, "plain").bakedLighting == 0);
	// alphaBlend: 0 opaque, 1 mix, 2 additive - and the additive mark alone never makes a draw blend.
	CHECK(Header(result.materialFiles, "foam").alphaBlend == 2);
	// The water bit rides the same byte, alone: it sets neither baked nor sky.
	CHECK(Header(result.materialFiles, "foam").bakedLighting == kMaterialDiskWater);
	// The character bit rides the same byte beside object_lit (its own header field).
	CHECK(Header(result.materialFiles, "skin").bakedLighting == kMaterialDiskCharacter);
	CHECK(Header(result.materialFiles, "skin").objectLit == 1);
	CHECK(Header(result.materialFiles, "glass").alphaBlend == 1);
	CHECK(Header(result.materialFiles, "solid").alphaBlend == 0);
	std::filesystem::remove_all(dir);
}

TEST_CASE("Foliage sway weights plant everything touching other geometry and sway only free tips")
{
	// Submesh 0: a ground quad (not foliage), y = 0 over x,z in [0, 4].
	// Submesh 1 (foliage): a 1 m upright tuft card standing on the ground at x = 1.
	// Submesh 2 (foliage): a fringe skirt whose top edge is welded to the ground's edge at z = 4
	// and hangs 0.8 m down, lying against a wall (submesh 3, not foliage) at z = 4.
	// Submesh 4 (foliage): a free flat decal floating clear of everything.
	const std::vector<float> pos = {
	        0, 0, 0, 4, 0, 0, 4, 0, 4, 0, 0, 4,             // 0-3 ground
	        1, 0, 1, 2, 0, 1, 2, 1, 1, 1, 1, 1,             // 4-7 tuft
	        0, 0, 4, 4, 0, 4, 4, -0.8f, 4, 0, -0.8f, 4,     // 8-11 skirt
	        0, 0, 4.01f, 4, 0, 4.01f, 4, -2, 4.01f, 0, -2, 4.01f, // 12-15 wall
	        10, 5, 10, 11, 5, 10, 11, 5, 11, 10, 5, 11,     // 16-19 decal
	};
	std::vector<std::uint32_t> idx;
	for (std::uint32_t q = 0; q < 5; ++q)
	{
		const std::uint32_t b = q * 4;
		idx.insert(idx.end(), {b, b + 1, b + 2, b, b + 2, b + 3});
	}
	const std::vector<assetpipeline::MeshProcessor::SwaySubMesh> subs = {
	        {0, 6, false}, {6, 6, true}, {12, 6, true}, {18, 6, false}, {24, 6, true}};
	const std::vector<float> w = assetpipeline::MeshProcessor::ComputeFoliageSway(pos, idx, subs);
	REQUIRE(w.size() == 20);
	// The tuft's base touches the ground: still. Its tip, 1 m up, sways fully.
	CHECK(w[4] == 0.0f);
	CHECK(w[5] == 0.0f);
	CHECK(w[6] == doctest::Approx(1.0f));
	CHECK(w[7] == doctest::Approx(1.0f));
	// The skirt lies on the ground edge and the wall: every vertex still, so no seam opens.
	for (std::uint32_t v = 8; v < 12; ++v)
	{
		CHECK(w[v] == 0.0f);
	}
	// A free flat decal has no height to sway from.
	for (std::uint32_t v = 16; v < 20; ++v)
	{
		CHECK(w[v] == 0.0f);
	}
	// Not foliage: 0.
	CHECK(w[0] == 0.0f);
}

TEST_CASE("Real glTF baking admits lit canopy tips and preserves split-mesh trunk contacts")
{
	const auto dir = std::filesystem::temp_directory_path() / "aether_lit_foliage_bake";
	std::filesystem::create_directories(dir);
	const float positions[] = {-2, 0, -2, 2, 0, -2, 2, 0, 2, -2, 0, 2,
	                           0, 0, 0, 1, 0, 0, 1, 2, 0, 0, 2, 0};
	const std::uint16_t indices[] = {0, 1, 2, 0, 2, 3, 0, 1, 2, 0, 2, 3};
	std::vector<std::byte> bin(232);
	std::memcpy(bin.data(), positions, sizeof(positions));
	std::memcpy(bin.data() + 96, indices, sizeof(indices));
	const float weights[] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
	std::memcpy(bin.data() + 136, weights, sizeof(weights));
	const float uv2[] = {.31f, .73f, .31f, .73f, .31f, .73f, .31f, .73f};
	std::memcpy(bin.data() + 200, uv2, sizeof(uv2));
	std::ofstream(dir / "wind.bin", std::ios::binary).write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
	const auto bake = [&](std::string extras, bool skinned = false)
	{
		const std::string text = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1,2]}],
"nodes":[{"mesh":0},{"mesh":1)" + std::string(skinned ? ",\"skin\":0" : "") + R"(},{}],
"skins":[{"joints":[2]}],
"meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_1":6},"indices":2,"material":0}]},
{"primitives":[{"attributes":{"POSITION":1,"TEXCOORD_1":6)" + std::string(skinned ? ",\"JOINTS_0\":4,\"WEIGHTS_0\":5" : "") + R"(},"indices":3,"material":1}]}],
"materials":[{"name":"bark","extras":{"foliage":false}},{"name":"canopy","extras":)" + extras + R"(}],
"buffers":[{"uri":"wind.bin","byteLength":232}],
"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":48},{"buffer":0,"byteOffset":48,"byteLength":48},
{"buffer":0,"byteOffset":96,"byteLength":12},{"buffer":0,"byteOffset":108,"byteLength":12},
{"buffer":0,"byteOffset":120,"byteLength":16},{"buffer":0,"byteOffset":136,"byteLength":64},{"buffer":0,"byteOffset":200,"byteLength":32}],
"accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3","min":[-2,0,-2],"max":[2,0,2]},
{"bufferView":1,"componentType":5126,"count":4,"type":"VEC3","min":[0,0,0],"max":[1,2,0]},
{"bufferView":2,"componentType":5123,"count":6,"type":"SCALAR"},{"bufferView":3,"componentType":5123,"count":6,"type":"SCALAR"},
{"bufferView":4,"componentType":5121,"count":4,"type":"VEC4"},{"bufferView":5,"componentType":5126,"count":4,"type":"VEC4"},
{"bufferView":6,"componentType":5126,"count":4,"type":"VEC2"}]})";
		return assetpipeline::MeshProcessor::Process(std::as_bytes(std::span(text)), dir / "wind.gltf", "models/wind.gltf", dir);
	};
	const auto check = [&](const std::string& extras, bool admitted, bool skinned = false)
	{
		INFO(extras << " skinned=" << skinned);
		const auto result = bake(extras, skinned);
		REQUIRE(result.error.empty());
		REQUIRE(result.meshData.size() >= sizeof(MeshHeaderDisk) + 8 * sizeof(DiskMeshVertex));
		DiskMeshVertex verts[8];
		std::memcpy(verts, result.meshData.data() + sizeof(MeshHeaderDisk), sizeof(verts));
		for (unsigned i = 0; i < 8; ++i)
		{
			if (i < 4 || !admitted)
			{
				CHECK(verts[i].uv2[0] == .31f);
				CHECK(verts[i].uv2[1] == .73f);
			}
			else
			{
				CHECK(verts[i].uv2[0] == doctest::Approx(i < 6 ? 0.0f : 1.0f));
				CHECK(verts[i].uv2[1] == 0);
			}
		}
		CHECK(Header(result.materialFiles, "bark").foliage == 0);
		return Header(result.materialFiles, "canopy");
	};
	CHECK(check(R"({"foliage":true,"baked_lighting":false,"sky":false,"object_lit":false,"character":false})", true).bakedLighting == 0);
	CHECK(check(R"({"foliage":false,"baked_lighting":true})", false).foliage == 0);
	CHECK(check(R"({"foliage":"true","baked_lighting":true})", false).foliage == 0);
	CHECK(check(R"({"nested":{"foliage":true,"baked_lighting":true}})", false).foliage == 0);
	check(R"({"foliage":true,"sky":true})", false);
	check(R"({"foliage":true,"object_lit":true})", false);
	check(R"({"foliage":true,"character":true})", false);
	check(R"({"foliage":true,"baked_lighting":true})", true);
	check(R"({"foliage":true,"baked_lighting":true,"object_lit":true})", true);
	check(R"({"foliage":true})", false, true);
	std::filesystem::remove_all(dir);
}

TEST_CASE("Lit foliage anchors small horizontal and tilted leaves independently of asset scale")
{
	for (const float scale: {.1f, 1.0f, 10.0f})
	{
		for (const float tilt: {0.0f, .7f, 1.57f})
		{
			INFO("scale=" << scale << " tilt=" << tilt);
			std::vector<float> p;
			for (const auto& point: std::vector<std::array<float, 3>>{{0, 1, 0}, {.02f, 1, 0}, {.02f, 1, .03f}, {0, 1, .03f}})
			{
				p.insert(p.end(), {point[0] * scale, (point[1] + point[2] * std::sin(tilt)) * scale, point[2] * std::cos(tilt) * scale});
			}
			const std::vector<std::uint32_t> indices{0, 1, 2, 0, 2, 3};
			const std::vector<assetpipeline::MeshProcessor::SwaySubMesh> sub{{0, 6, true, true}};
			const auto weights = assetpipeline::MeshProcessor::ComputeFoliageSway(p, indices, sub);
			REQUIRE(weights.size() == 4);
			CHECK(std::count(weights.begin(), weights.end(), 0.0f) >= 1);
			CHECK(*std::max_element(weights.begin(), weights.end()) > .5f);
			for (const float w: weights)
			{
				CHECK(std::isfinite(w));
				CHECK(w >= 0);
				CHECK(w <= 1);
			}
		}
	}
}

TEST_CASE("Nearby lit leaves are not rigid contacts but leaves lying on rigid geometry remain still")
{
	using assetpipeline::MeshProcessor::SwaySubMesh;
	const std::vector<std::uint32_t> indices{0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
	std::vector<float> positions{0, 1, 0, .02f, 1, 0, .02f, 1, .03f, 0, 1, .03f,
	                             0, 1.001f, 0, .02f, 1.001f, 0, .02f, 1.001f, .03f, 0, 1.001f, .03f};
	const auto free = assetpipeline::MeshProcessor::ComputeFoliageSway(positions, indices, std::vector<SwaySubMesh>{{0, 12, true, true}});
	CHECK(*std::max_element(free.begin(), free.begin() + 4) == doctest::Approx(1));
	CHECK(*std::max_element(free.begin() + 4, free.end()) == doctest::Approx(1));
	// Replace the upper leaf by a rigid surface at the lower leaf's exact plane.
	for (std::size_t v = 4; v < 8; ++v)
	{
		positions[v * 3 + 1] = 1;
	}
	const auto grounded = assetpipeline::MeshProcessor::ComputeFoliageSway(positions, indices, std::vector<SwaySubMesh>{{0, 6, true, true}, {6, 6, false}});
	for (const float weight: grounded)
	{
		CHECK(weight == 0);
	}
}

TEST_CASE("Detached lit leaves pivot at the corner nearest to any of many rigid triangles")
{
	// Rigid triangles too small to matter, so the nearest corner can be worked out from points.
	std::uint32_t state = 1;
	const auto random = [&state](float range)
	{
		state = state * 1664525u + 1013904223u;
		return static_cast<float>(state >> 8) / static_cast<float>(1u << 24) * range;
	};
	constexpr std::uint32_t kLeaves = 60;
	constexpr std::uint32_t kRigid = 500;
	std::vector<float> positions;
	const auto triangle = [&](float size)
	{
		const std::array<float, 3> centre{random(40), random(40), random(40)};
		for (int corner = 0; corner < 3; ++corner)
		{
			for (const float axis: centre)
			{
				positions.push_back(axis + random(size));
			}
		}
	};
	for (std::uint32_t i = 0; i < kLeaves + kRigid; ++i)
	{
		triangle(i < kLeaves ? 1.0f : 0.0001f);
	}
	std::vector<std::uint32_t> indices(positions.size() / 3);
	for (std::uint32_t i = 0; i < indices.size(); ++i)
	{
		indices[i] = i;
	}
	using assetpipeline::MeshProcessor::SwaySubMesh;
	const auto weights = assetpipeline::MeshProcessor::ComputeFoliageSway(positions, indices, std::vector<SwaySubMesh>{{0, kLeaves * 3, true, true}, {kLeaves * 3, kRigid * 3, false}});
	for (std::uint32_t leaf = 0; leaf < kLeaves; ++leaf)
	{
		std::array<float, 3> nearest{1e9f, 1e9f, 1e9f};
		for (std::uint32_t corner = 0; corner < 3; ++corner)
		{
			for (std::uint32_t v = kLeaves * 3; v < indices.size(); ++v)
			{
				const float* const a = &positions[(leaf * 3 + corner) * 3];
				const float* const b = &positions[v * 3];
				nearest[corner] = std::min(nearest[corner], std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]));
			}
		}
		const auto closest = static_cast<std::uint32_t>(std::min_element(nearest.begin(), nearest.end()) - nearest.begin());
		CAPTURE(leaf);
		CHECK(weights[leaf * 3 + closest] == 0.0f);
		CHECK(weights[leaf * 3 + (closest + 1) % 3] > 0.0f);
	}
}
