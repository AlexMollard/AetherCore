#include <doctest/doctest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

#include <BinaryFormats.hpp>

#include "MeshProcessor.hpp"
#include "assets/ExternalAnimation.hpp"
#include "assets/GltfAsset.hpp"
#include "io/FileSystem.hpp"
#include "utils/BinaryReader.hpp"

using namespace aether;

namespace
{
	// One triangle drawn twice: once with COLOR_0 (material "lit"), once without (material "plain").
	constexpr const char* kGltf = R"({
  "asset": {"version": "2.0"},
  "scene": 0,
  "scenes": [{"nodes": [0, 1]}],
  "nodes": [{"mesh": 0}, {"mesh": 1}],
  "meshes": [
    {"primitives": [{"attributes": {"POSITION": 0, "COLOR_0": 1}, "indices": 2, "material": 0}]},
    {"primitives": [{"attributes": {"POSITION": 0}, "indices": 2, "material": 1}]}
  ],
  "materials": [{"name": "lit"}, {"name": "plain"}],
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

	bool VertexColorFlag(const std::vector<std::pair<std::string, std::vector<std::byte>>>& files, const std::string& name)
	{
		for (const auto& [path, blob]: files)
		{
			if (path.find(name + ".material") != std::string::npos)
			{
				BinaryReader reader(blob);
				const auto hdr = reader.Read<MaterialHeaderDisk>();
				REQUIRE(CheckMagic(hdr));
				return hdr.modulateVertexColor != 0;
			}
		}
		FAIL("no generated material named " << name);
		return false;
	}

	std::vector<std::byte> EmbeddedTextureGlb(const bool named = true)
	{
		static constexpr std::array<std::uint8_t, 8> kPngSignature{0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a};
		std::vector<std::byte> binary(44 + kPngSignature.size());
		const float positions[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
		const std::uint16_t indices[3] = {0, 1, 2};
		std::memcpy(binary.data(), positions, sizeof(positions));
		std::memcpy(binary.data() + 36, indices, sizeof(indices));
		std::memcpy(binary.data() + 44, kPngSignature.data(), kPngSignature.size());
		while (binary.size() % 4 != 0)
			binary.push_back(std::byte{0});

		std::string json = R"({
  "asset":{"version":"2.0"},
  "scene":0,
  "scenes":[{"nodes":[0]}],
  "nodes":[{"mesh":0}],
  "meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]}],
  "materials":[{"name":"embedded","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}],
  "textures":[{"source":0}],
  "images":[{"bufferView":2,"mimeType":"image/png"}],
  "accessors":[
    {"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
    {"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}
  ],
  "bufferViews":[
    {"buffer":0,"byteOffset":0,"byteLength":36},
    {"buffer":0,"byteOffset":36,"byteLength":6},
    {"buffer":0,"byteOffset":44,"byteLength":8}
  ],
  "buffers":[{"byteLength":52}]
})";
		if (!named)
		{
			const std::string materialName = R"("name":"embedded",)";
			json.replace(json.find(materialName), materialName.size(), "");
		}
		std::vector<std::byte> jsonBytes;
		jsonBytes.reserve((json.size() + 3) & ~std::size_t{3});
		jsonBytes.insert(jsonBytes.end(), reinterpret_cast<const std::byte*>(json.data()), reinterpret_cast<const std::byte*>(json.data()) + json.size());
		while (jsonBytes.size() % 4 != 0)
			jsonBytes.push_back(std::byte{' '});

		std::vector<std::byte> glb(12 + 8 + jsonBytes.size() + 8 + binary.size());
		std::size_t offset = 0;
		const auto append = [&glb, &offset](const void* data, const std::size_t bytes)
		{
			std::memcpy(glb.data() + offset, data, bytes);
			offset += bytes;
		};
		const std::uint32_t magic = 0x46546c67;
		const std::uint32_t version = 2;
		const auto totalSize = static_cast<std::uint32_t>(glb.size());
		const auto jsonSize = static_cast<std::uint32_t>(jsonBytes.size());
		const std::uint32_t jsonType = 0x4e4f534a;
		const auto binarySize = static_cast<std::uint32_t>(binary.size());
		const std::uint32_t binaryType = 0x004e4942;
		append(&magic, sizeof(magic));
		append(&version, sizeof(version));
		append(&totalSize, sizeof(totalSize));
		append(&jsonSize, sizeof(jsonSize));
		append(&jsonType, sizeof(jsonType));
		append(jsonBytes.data(), jsonBytes.size());
		append(&binarySize, sizeof(binarySize));
		append(&binaryType, sizeof(binaryType));
		append(binary.data(), binary.size());
		return glb;
	}

	std::vector<std::byte> MorphGlb()
	{
		std::vector<std::byte> binary(96);
		const float positions[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
		const float morphPositions[9] = {0, 0.25f, 0, 0, 0.25f, 0, 0, 0.25f, 0};
		const std::uint16_t indices[3] = {0, 1, 2};
		std::memcpy(binary.data(), positions, sizeof(positions));
		std::memcpy(binary.data() + 36, indices, sizeof(indices));
		std::memcpy(binary.data() + 44, morphPositions, sizeof(morphPositions));
		const float animationTimes[2] = {0.0f, 1.0f};
		const float animationWeights[2] = {0.0f, 1.0f};
		std::memcpy(binary.data() + 80, animationTimes, sizeof(animationTimes));
		std::memcpy(binary.data() + 88, animationWeights, sizeof(animationWeights));
		while (binary.size() % 4 != 0)
			binary.push_back(std::byte{0});

		const std::string json = R"({
  "asset":{"version":"2.0"},
  "scene":0,
  "scenes":[{"nodes":[0]}],
  "nodes":[{"mesh":0}],
  "meshes":[{"weights":[0.2],"primitives":[{"attributes":{"POSITION":0},"indices":1,"targets":[{"POSITION":2}]}]}],
  "accessors":[
    {"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
    {"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"},
    {"bufferView":2,"componentType":5126,"count":3,"type":"VEC3"},
    {"bufferView":3,"componentType":5126,"count":2,"type":"SCALAR"},
    {"bufferView":4,"componentType":5126,"count":2,"type":"SCALAR"}
  ],
  "bufferViews":[
    {"buffer":0,"byteOffset":0,"byteLength":36},
    {"buffer":0,"byteOffset":36,"byteLength":6},
    {"buffer":0,"byteOffset":44,"byteLength":36},
    {"buffer":0,"byteOffset":80,"byteLength":8},
    {"buffer":0,"byteOffset":88,"byteLength":8}
  ],
  "animations":[{"name":"Smile","samplers":[{"input":3,"output":4}],"channels":[{"sampler":0,"target":{"node":0,"path":"weights"}}]}],
  "buffers":[{"byteLength":96}],
  "extensions":{"VRM":{"blendShapeMaster":{"blendShapeGroups":[{"name":"Smile","presetName":"joy","binds":[{"mesh":0,"index":0,"weight":100}],"materialValues":[]}]}}}
})";
		std::vector<std::byte> jsonBytes(json.size());
		std::memcpy(jsonBytes.data(), json.data(), json.size());
		while (jsonBytes.size() % 4 != 0)
			jsonBytes.push_back(std::byte{' '});
		std::vector<std::byte> glb(28 + jsonBytes.size() + binary.size());
		const std::uint32_t magic = 0x46546c67, version = 2, jsonSize = static_cast<std::uint32_t>(jsonBytes.size()), jsonType = 0x4e4f534a;
		const std::uint32_t binarySize = static_cast<std::uint32_t>(binary.size()), binaryType = 0x004e4942;
		std::size_t offset = 0;
		const auto append = [&](const void* data, const std::size_t size)
		{
			std::memcpy(glb.data() + offset, data, size);
			offset += size;
		};
		append(&magic, 4); append(&version, 4);
		const std::uint32_t totalSize = static_cast<std::uint32_t>(glb.size());
		append(&totalSize, 4); append(&jsonSize, 4); append(&jsonType, 4); append(jsonBytes.data(), jsonBytes.size());
		append(&binarySize, 4); append(&binaryType, 4); append(binary.data(), binary.size());
		return glb;
	}
}

TEST_CASE("Baked glTF preserves morph targets and VRM expression bindings")
{
	const auto glb = MorphGlb();
	const auto result = assetpipeline::MeshProcessor::Process(glb, "morph.gltf", "models/morph.gltf", std::filesystem::temp_directory_path());
	REQUIRE(result.error.empty());
	REQUIRE_FALSE(result.meshData.empty());
	if (!io::FileSystem::IsInitialized())
	{
		io::FileSystem::Initialize();
	}
	io::FileSystem::Mount("morph_fixture", std::filesystem::temp_directory_path());
	const auto loaded = assets::GltfAsset::LoadFromMemory(result.meshData, "morph_fixture://morph.mesh");
	REQUIRE(loaded.has_value());
	REQUIRE(loaded->primitives.size() == 1);
	const auto& primitive = loaded->primitives.front();
	REQUIRE(primitive.morphTargets.size() == 1);
	CHECK(primitive.morphTargets[0].defaultWeight == doctest::Approx(0.2f));
	REQUIRE(primitive.morphTargets[0].vertices.size() == primitive.vertices.size());
	for (const auto& delta: primitive.morphTargets[0].vertices)
		CHECK(delta.position.y == doctest::Approx(0.25f));
	REQUIRE(primitive.morphExpressions.size() == 1);
	CHECK(primitive.morphExpressions[0].name == "Smile");
	CHECK(primitive.morphExpressions[0].presetName == "joy");
	REQUIRE(primitive.morphExpressions[0].bindings.size() == 1);
	CHECK(primitive.morphExpressions[0].bindings[0].targetIndex == 0);
	CHECK(primitive.morphExpressions[0].bindings[0].weight == doctest::Approx(1.0f));
	REQUIRE(result.animFiles.size() == 1);
	const auto animation = assets::ParseExternalAnimation(result.animFiles.front().second);
	REQUIRE(animation.has_value());
	REQUIRE(animation->channels.size() == 1);
	CHECK(animation->channels[0].path == assets::GltfAnimationPath::Weights);
	CHECK(animation->channels[0].morphTargetCount == 1);
	REQUIRE(animation->channels[0].values.size() == 2);
	CHECK(animation->channels[0].values[1].x == doctest::Approx(1.0f));
}

TEST_CASE("Prepared browser mesh versions preserve legacy layout and RGBA vertex opacity")
{
	const std::string metadata = R"({"materials":[],"skins":[],"animations":[],"bounds":[0,0,0,1,1,0,0.5,0.5,0,1],
"nodes":[{"name":"triangle","parentIndex":-1,"meshIndex":0,"skinIndex":-1,"translation":[0,0,0],"rotation":[0,0,0,1],"scale":[1,1,1],"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],"hasMatrix":false,"children":[]}],
"primitives":[{"materialIndex":-1,"skinIndex":-1,"primitiveKey":"alpha","vertexCount":3,"indexCount":3}]})";
	const std::uint32_t indices[] = {2, 0, 1};
	for (const bool legacy: {true, false})
	{
		CAPTURE(legacy);
		const std::size_t stride = legacy ? 100 : 104;
		const auto metadataBytes = static_cast<std::uint32_t>(metadata.size());
		const auto streamBytes = static_cast<std::uint32_t>(3 * stride + sizeof(indices));
		std::vector<std::byte> data(16 + metadataBytes + streamBytes);
		std::memcpy(data.data(), legacy ? "AEP2" : "AEP3", 4);
		std::memcpy(data.data() + 4, &metadataBytes, 4);
		std::memcpy(data.data() + 8, &streamBytes, 4);
		std::memcpy(data.data() + 16, metadata.data(), metadata.size());
		for (std::size_t i = 0; i < 3; ++i)
		{
			MeshVertex vertex{};
			vertex.position = glm::vec3(static_cast<float>(i), 2.0f, 3.0f);
			vertex.color = glm::vec3(0.25f, 0.5f, 0.75f);
			vertex.colorAlpha = static_cast<float>(i) * 0.5f;
			std::memcpy(data.data() + 16 + metadataBytes + i * stride, &vertex, stride);
		}
		std::memcpy(data.data() + 16 + metadataBytes + 3 * stride, indices, sizeof(indices));
		const auto loaded = assets::GltfAsset::FromPrepared(data, "vertex_alpha_fixture://prepared.mesh");
		REQUIRE(loaded.has_value());
		REQUIRE(loaded->primitives.size() == 1);
		const auto& primitive = loaded->primitives.front();
		REQUIRE(primitive.vertices.size() == 3);
		CHECK(primitive.indices == std::vector<std::uint32_t>{2, 0, 1});
		for (std::size_t i = 0; i < primitive.vertices.size(); ++i)
		{
			const auto& vertex = primitive.vertices[i];
			CHECK(vertex.position == glm::vec3(static_cast<float>(i), 2.0f, 3.0f));
			CHECK(vertex.color == glm::vec3(0.25f, 0.5f, 0.75f));
			CHECK(vertex.jointWeights == glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
			CHECK(vertex.colorAlpha == (legacy ? 1.0f : static_cast<float>(i) * 0.5f));
		}
		if (!legacy)
		{
			const float nonfinite = std::numeric_limits<float>::quiet_NaN();
			std::memcpy(data.data() + 16 + metadataBytes + 100, &nonfinite, sizeof(nonfinite));
			CHECK_FALSE(assets::GltfAsset::FromPrepared(data, "vertex_alpha_fixture://nonfinite.mesh").has_value());
		}
		data.pop_back();
		CHECK_FALSE(assets::GltfAsset::FromPrepared(data, "vertex_alpha_fixture://truncated.mesh").has_value());
	}
}

TEST_CASE("Baked glTF materials modulate by vertex colour exactly where a primitive carries COLOR_0")
{
	const std::filesystem::path dir = std::filesystem::temp_directory_path() / "aether_vtxcolor_bake";
	std::filesystem::create_directories(dir);

	std::vector<std::byte> bin(92);
	const float pos[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
	const float col[12] = {1, 0, 0, 0, 0, 1, 0, 0.5f, 0, 0, 1, 1};
	const std::uint16_t idx[3] = {0, 1, 2};
	std::memcpy(bin.data(), pos, sizeof(pos));
	std::memcpy(bin.data() + 36, col, sizeof(col));
	std::memcpy(bin.data() + 84, idx, sizeof(idx));
	std::ofstream(dir / "tri.bin", std::ios::binary).write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));

	const std::string text = kGltf;
	const auto* p = reinterpret_cast<const std::byte*>(text.data());
	const auto result = assetpipeline::MeshProcessor::Process(std::span<const std::byte>(p, text.size()), dir / "tri.gltf", "models/tri.gltf", dir);
	REQUIRE_FALSE(result.meshData.empty());

	CHECK(VertexColorFlag(result.materialFiles, "lit"));
	CHECK_FALSE(VertexColorFlag(result.materialFiles, "plain"));
	if (!io::FileSystem::IsInitialized())
	{
		io::FileSystem::Initialize();
	}
	io::FileSystem::Mount("vertex_alpha_fixture", dir);
	const auto loaded = assets::GltfAsset::LoadFromMemory(result.meshData, "vertex_alpha_fixture://vertex-alpha-test.mesh");
	REQUIRE(loaded.has_value());
	REQUIRE(loaded->primitives.size() == 2);
	bool transparent = false, partial = false, opaque = false;
	for (const auto& vertex: loaded->primitives.front().vertices)
	{
		transparent |= vertex.colorAlpha == 0.0f;
		// The existing RGBA8 baker truncates 0.5 * 255 to 127.
		partial |= vertex.colorAlpha == doctest::Approx(127.0f / 255.0f);
		opaque |= vertex.colorAlpha == 1.0f;
	}
	CHECK(transparent);
	CHECK(partial);
	CHECK(opaque);
	for (const auto& vertex: loaded->primitives.back().vertices)
	{
		CHECK(vertex.colorAlpha == 1.0f);
	}
	std::filesystem::remove_all(dir);
}

TEST_CASE("Baked vertex colours without alpha are opaque")
{
	const std::filesystem::path dir = std::filesystem::temp_directory_path() / "aether_vtxcolor_rgb";
	std::filesystem::create_directories(dir);
	std::vector<std::byte> bin(92);
	const float pos[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
	const std::uint16_t idx[3] = {0, 1, 2};
	std::memcpy(bin.data(), pos, sizeof(pos));
	std::memcpy(bin.data() + 84, idx, sizeof(idx));
	std::ofstream(dir / "tri.bin", std::ios::binary).write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));

	std::string text = kGltf;
	text.replace(text.find("VEC4"), 4, "VEC3");
	const auto* p = reinterpret_cast<const std::byte*>(text.data());
	const auto result = assetpipeline::MeshProcessor::Process(std::span<const std::byte>(p, text.size()), dir / "tri.gltf", "models/tri.gltf", dir);
	REQUIRE_FALSE(result.meshData.empty());
	BinaryReader reader(result.meshData);
	const auto header = reader.Read<MeshHeaderDisk>();
	REQUIRE(header.vertexCount > 0);
	for (std::uint32_t i = 0; i < header.vertexCount; ++i)
	{
		CHECK((reader.Read<DiskMeshVertex>().color >> 24) == 0xff);
	}
	std::filesystem::remove_all(dir);
}

TEST_CASE("Baked GLB extracts embedded material textures")
{
	const std::vector<std::byte> glb = EmbeddedTextureGlb();
	const auto result = assetpipeline::MeshProcessor::Process(glb, "embedded.glb", "assets/models/embedded.glb", std::filesystem::temp_directory_path());
	REQUIRE(result.error.empty());
	REQUIRE(result.textureFiles.size() == 1);
	CHECK(result.textureFiles.front().first == "assets/models/textures/embedded_embedded_0.png");
	CHECK(result.textureFiles.front().second.size() == 8);

	REQUIRE(result.materialFiles.size() == 1);
	BinaryReader reader(result.materialFiles.front().second);
	const auto header = reader.Read<MaterialHeaderDisk>();
	REQUIRE(CheckMagic(header));
	CHECK(header.texturePathCount == 1);
	CHECK(reader.Read<std::uint8_t>() == static_cast<std::uint8_t>(TextureTypeDisk::BaseColor));
	CHECK(reader.ReadString() == "assets/models/textures/embedded_embedded_0.png");
}

TEST_CASE("Baked GLB generates a material for unnamed embedded material")
{
	const std::vector<std::byte> glb = EmbeddedTextureGlb(false);
	const auto result = assetpipeline::MeshProcessor::Process(glb, "embedded.glb", "assets/models/embedded.glb", std::filesystem::temp_directory_path());
	REQUIRE(result.error.empty());
	REQUIRE(result.materialFiles.size() == 1);
	CHECK(result.materialFiles.front().first == "assets/models/materials/material_0.material");
}
