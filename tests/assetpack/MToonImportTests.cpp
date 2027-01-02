#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include <BinaryFormats.hpp>

#include "MeshProcessor.hpp"
#include "material/MaterialSerializer.hpp"
#include "utils/BinaryReader.hpp"

using namespace aether;

namespace
{
	// Two hair locks drawing one triangle each out of a shared four-vertex pool, as VRoid exports them.
	constexpr const char* kHair = R"({
  "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
  "nodes": [{"name": "Hair", "mesh": 0}],
  "materials": [{"name": "Front_HAIR", "alphaMode": "BLEND", "emissiveFactor": [1, 1, 1]}, {"name": "Plain"}],
  "meshes": [{"name": "Hair", "primitives": [
    {"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 2, "material": 0},
    {"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 3, "material": 0}]}],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
    {"bufferView": 1, "componentType": 5126, "count": 4, "type": "VEC3"},
    {"bufferView": 2, "componentType": 5123, "count": 3, "type": "SCALAR"},
    {"bufferView": 2, "byteOffset": 6, "componentType": 5123, "count": 3, "type": "SCALAR"}],
  "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 48}, {"buffer": 0, "byteOffset": 48, "byteLength": 48}, {"buffer": 0, "byteOffset": 96, "byteLength": 12}],
  "buffers": [{"uri": "hair.bin", "byteLength": 108}],
  "extensions": {"VRM": {"materialProperties": [
    {"name": "Front_HAIR", "shader": "VRM/MToon", "floatProperties": {"_OutlineWidthMode": 1, "_OutlineWidth": 0.1},
     "vectorProperties": {"_Color": [1, 1, 1, 1], "_ShadeColor": [0, 1, 1, 1], "_OutlineColor": [0, 0, 0, 1]}},
    {"name": "Plain", "shader": "VRM_USE_GLTFSHADER"}]}}
})";
}

TEST_CASE("MToon materials import as anime materials and their meshes are baked for ink")
{
	const auto dir = std::filesystem::temp_directory_path() / "aether_mtoon_import";
	std::filesystem::create_directories(dir);
	const float positions[12] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0};
	const float normals[12] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
	const std::uint16_t indices[6] = {0, 1, 2, 1, 3, 2};
	std::ofstream bin(dir / "hair.bin", std::ios::binary);
	bin.write(reinterpret_cast<const char*>(positions), sizeof(positions));
	bin.write(reinterpret_cast<const char*>(normals), sizeof(normals));
	bin.write(reinterpret_cast<const char*>(indices), sizeof(indices));
	bin.close();

	const std::string text = kHair;
	const auto result = assetpipeline::MeshProcessor::Process(std::as_bytes(std::span(text)), dir / "hair.gltf", "models/hair.gltf", dir);
	std::filesystem::remove_all(dir);
	REQUIRE(result.error.empty());

	// Both locks became one draw, without the vertices neither of them uses twice.
	BinaryReader mesh(result.meshData);
	const auto header = mesh.Read<MeshHeaderDisk>();
	CHECK(header.subMeshCount == 1);
	CHECK(header.vertexCount == 6);
	CHECK(header.indexCount == 6);
	// The ink normal (+Z) sits in UV2 beyond any real coordinate.
	const auto vertex = mesh.Read<DiskMeshVertex>();
	CHECK(vertex.uv2[0] == doctest::Approx(2.5f));
	CHECK(vertex.uv2[1] == doctest::Approx(2.5f));

	std::optional<AnimeMaterialSettings> hair;
	std::optional<AnimeMaterialSettings> plain;
	for (const auto& [path, bytes]: result.materialFiles)
	{
		BinaryReader reader(bytes);
		const auto material = reader.Read<MaterialHeaderDisk>();
		reader.ReadString();
		const bool isHair = path.find("HAIR") != std::string::npos;
		REQUIRE(MaterialSerializer::ReadAnimeRecord(reader, material.version, isHair ? hair : plain));
		if (isHair)
		{
			CHECK(material.alphaBlend == 0);
			CHECK(material.alphaMask == 1);
			CHECK(material.emissiveFactor[0] == 0.0f);
		}
	}
	REQUIRE(hair.has_value());
	CHECK_FALSE(plain.has_value());
	CHECK(hair->role == AnimeMaterialRole::Hair);
	CHECK(hair->shadeColor.r < hair->shadeColor.g);
	CHECK(hair->outlineWidth > 0.0f);
}

namespace
{
	// A VRM 1.0 character cut down to what each extension needs. Bones have the author's own names;
	// "Hips" is a decoy, and the collider and the chain's tail sit on nodes no skin uses.
	constexpr const char* kVrm1 = R"({
  "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0, 1]}],
  "nodes": [
    {"name": "Body", "mesh": 0, "skin": 0},
    {"name": "koshi", "translation": [0, 1, 0], "children": [2, 3, 8, 9]},
    {"name": "Hips"},
    {"name": "atama", "translation": [0, 0.5, 0], "children": [4, 7]},
    {"name": "hairA", "translation": [0, 0.1, -0.1], "children": [5]},
    {"name": "hairB", "translation": [0, -0.2, 0], "children": [6]},
    {"name": "hairTip", "translation": [0, -0.15, 0]},
    {"name": "headCollider", "translation": [0, 0.05, 0]},
    {"name": "oyayubi", "extensions": {"VRMC_node_constraint": {"specVersion": "1.0", "constraint": {"roll": {"source": 9, "rollAxis": "Y", "weight": 0.5}}}}},
    {"name": "twist", "extensions": {"VRMC_node_constraint": {"specVersion": "1.0", "constraint": {"aim": {"source": 3, "aimAxis": "NegativeZ"}}}}}],
  "skins": [{"joints": [1, 2, 3, 4, 5, 8, 9]}],
  "materials": [
    {"name": "Skirt", "pbrMetallicRoughness": {"baseColorFactor": [0.5, 0.5, 0.5, 1]}, "extensions": {"KHR_materials_unlit": {}, "VRMC_materials_mtoon":
      {"specVersion": "1.0", "shadeColorFactor": [0.1, 0.25, 0.5], "shadingShiftFactor": -0.1, "outlineWidthMode": "worldCoordinates", "outlineWidthFactor": 0.001, "outlineColorFactor": [0.1, 0, 0]}}},
    {"name": "Lashes", "alphaMode": "BLEND", "extensions": {"VRMC_materials_mtoon": {"specVersion": "1.0", "outlineWidthMode": "screenCoordinates", "outlineWidthFactor": 0.002}}}],
  "meshes": [{"name": "Body", "primitives": [
    {"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 2, "material": 0},
    {"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 3, "material": 1}]}],
  "accessors": [
    {"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
    {"bufferView": 1, "componentType": 5126, "count": 4, "type": "VEC3"},
    {"bufferView": 2, "componentType": 5123, "count": 3, "type": "SCALAR"},
    {"bufferView": 2, "byteOffset": 6, "componentType": 5123, "count": 3, "type": "SCALAR"}],
  "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 48}, {"buffer": 0, "byteOffset": 48, "byteLength": 48}, {"buffer": 0, "byteOffset": 96, "byteLength": 12}],
  "buffers": [{"uri": "body.bin", "byteLength": 108}],
  "extensions": {
    "VRMC_vrm": {"specVersion": "1.0", "humanoid": {"humanBones": {"hips": {"node": 1}, "head": {"node": 3}, "leftThumbProximal": {"node": 8}, "leftEye": {"node": 4}}}},
    "VRMC_springBone": {"specVersion": "1.0",
      "colliders": [
        {"node": 7, "shape": {"sphere": {"offset": [0, 0.01, 0], "radius": 0.1}}},
        {"node": 3, "shape": {"capsule": {"offset": [0, 0, 0], "tail": [0, 0.2, 0], "radius": 0.05}}}],
      "colliderGroups": [{"colliders": [0]}, {"colliders": [0, 1]}],
      "springs": [
        {"joints": [{"node": 5, "stiffness": 2, "gravityPower": 0.5, "hitRadius": 0.02}, {"node": 6}], "colliderGroups": [1], "center": 1},
        {"joints": [{"node": 4}, {"node": 5}]}]}}
})";
} // namespace

TEST_CASE("A VRM 1.0 character imports its bones, springs, constraints and toon materials")
{
	const auto dir = std::filesystem::temp_directory_path() / "aether_vrm1_import";
	std::filesystem::create_directories(dir);
	const float vectors[24] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
	const std::uint16_t indices[6] = {0, 1, 2, 1, 3, 2};
	std::ofstream bin(dir / "body.bin", std::ios::binary);
	bin.write(reinterpret_cast<const char*>(vectors), sizeof(vectors));
	bin.write(reinterpret_cast<const char*>(indices), sizeof(indices));
	bin.close();
	const std::string text = kVrm1;
	const auto result = assetpipeline::MeshProcessor::Process(std::as_bytes(std::span(text)), dir / "body.vrm", "models/body.vrm", dir);
	std::filesystem::remove_all(dir);
	REQUIRE(result.error.empty());

	BinaryReader skel(result.skelData);
	const auto header = skel.Read<SkelHeaderDisk>();
	REQUIRE(header.version == SKEL_VERSION);
	skel.Skip(header.nameLen);
	std::vector<std::string> names;
	for (std::uint32_t i = 0; i < header.boneCount; ++i)
	{
		names.emplace_back(skel.Read<BoneEntryHeaderDisk>().nameLen, '\0');
		skel.ReadRaw(names.back().data(), names.back().size());
		skel.Skip(sizeof(std::int32_t) + sizeof(float) * 16);
	}
	const auto bone = [&names](const char* name) { return static_cast<std::uint32_t>(std::ranges::find(names, name) - names.begin()); };
	const std::uint32_t head = bone("head");
	const std::uint32_t thumb = bone("leftthumb2");
	REQUIRE(bone("hips") < names.size());
	REQUIRE(head < names.size());
	REQUIRE(thumb < names.size());
	CHECK(bone("Hips_") < names.size());
	CHECK(bone("Hips") == names.size());

	std::vector<SpringColliderDisk> colliders(skel.Read<std::uint32_t>());
	skel.ReadRaw(colliders.data(), colliders.size() * sizeof(SpringColliderDisk));
	REQUIRE(colliders.size() == 3);
	CHECK(colliders[0].bone == head);
	CHECK(colliders[0].offset[1] == doctest::Approx(0.06f));
	CHECK(colliders[0].tail[1] == doctest::Approx(0.06f));
	CHECK(colliders[2].group == 1);
	CHECK(colliders[2].tail[1] == doctest::Approx(0.2f));

	std::vector<SpringBoneDisk> springs(skel.Read<std::uint32_t>());
	skel.ReadRaw(springs.data(), springs.size() * sizeof(SpringBoneDisk));
	REQUIRE(springs.size() == 2);
	// Parents first, whatever order the file lists its chains in; unset values take the format's defaults.
	CHECK(springs[0].bone == bone("hairA"));
	CHECK(springs[0].stiffness == 1.0f);
	CHECK(springs[0].drag == 0.5f);
	CHECK(springs[0].center == UINT32_MAX);
	CHECK(springs[1].bone == bone("hairB"));
	CHECK(springs[1].tail[1] == doctest::Approx(-0.15f));
	CHECK(springs[1].gravity[1] == doctest::Approx(-0.5f));
	CHECK(springs[1].colliderGroups == 2);
	CHECK(springs[1].center == bone("hips"));

	std::vector<NodeConstraintDisk> constraints(skel.Read<std::uint32_t>());
	skel.ReadRaw(constraints.data(), constraints.size() * sizeof(NodeConstraintDisk));
	REQUIRE(constraints.size() == 2);
	// The thumb follows the twist bone, so the twist bone is turned first.
	CHECK(constraints[0].bone == bone("twist"));
	CHECK(constraints[0].kind == 1);
	CHECK(constraints[0].axis[2] == -1.0f);
	CHECK(constraints[1].bone == thumb);
	CHECK(constraints[1].source == bone("twist"));
	CHECK(constraints[1].axis[1] == 1.0f);
	CHECK(constraints[1].weight == 0.5f);
	CHECK(skel.Read<glm::mat4>() == glm::mat4(1.0f)); // no armature above the root joint
	CHECK(skel.Remaining() == 0);

	REQUIRE(result.materialFiles.size() == 2);
	for (const auto& [path, bytes]: result.materialFiles)
	{
		BinaryReader reader(bytes);
		const auto material = reader.Read<MaterialHeaderDisk>();
		reader.ReadString();
		std::optional<AnimeMaterialSettings> anime;
		REQUIRE(MaterialSerializer::ReadAnimeRecord(reader, material.version, anime));
		REQUIRE(anime.has_value());
		if (path.find("Skirt") != std::string::npos)
		{
			CHECK(anime->shadeColor.r < anime->shadeColor.g);
			CHECK(anime->shadeColor.b == doctest::Approx(1.0f));
			CHECK(anime->shadeThreshold == doctest::Approx(0.1f));
			CHECK(anime->outlineWidth == doctest::Approx(2.0f));
			CHECK(anime->outlineColor.r == doctest::Approx(0.4f));
		}
		else
		{
			CHECK(anime->outlineWidth == 0.0f); // see-through paint takes no ink
		}
	}
}
