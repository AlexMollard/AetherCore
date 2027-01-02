#include <doctest/doctest.h>
#include <BinaryFormats.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>
#include "MeshProcessor.hpp"
#include "BakeAll.hpp"
#include "BakeOutputs.hpp"
#include "AssetPipeline.hpp"
#include "PakWriter.hpp"
#include "assets/ExternalAnimation.hpp"
#include "assets/GltfAsset.hpp"
#include "assets/ModelPose.hpp"
#include "io/FileUtil.hpp"
#include "io/FileSystem.hpp"
#include "io/MemoryPak.hpp"

namespace
{
	aether::assetpipeline::ByteBuffer ReadBakeBytes(const std::filesystem::path& path)
	{
		const auto bytes = aether::io::file_util::ReadBinary(path);
		REQUIRE(bytes.has_value());
		return *bytes;
	}

	struct ModelBakeFixture
	{
		std::filesystem::path root = std::filesystem::temp_directory_path() / ("ae-bake-integrity-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		nlohmann::json document = nlohmann::json::parse(R"({
			"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"name":"Body","mesh":0}],
			"meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]}],
			"materials":[{"name":"Shared","pbrMetallicRoughness":{"baseColorFactor":[1,0,0,1]}}],
			"animations":[{"name":"turn","channels":[{"sampler":0,"target":{"node":0,"path":"rotation"}}],"samplers":[{"input":2,"output":3}]}],
			"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},
			{"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"},{"bufferView":2,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[1]},
			{"bufferView":3,"componentType":5126,"count":2,"type":"VEC4"}],
			"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":6},
			{"buffer":0,"byteOffset":44,"byteLength":8},{"buffer":0,"byteOffset":52,"byteLength":32}],"buffers":[{"uri":"geometry.bin","byteLength":84}]
		})");

		ModelBakeFixture()
		{
			std::filesystem::create_directories(root / "assets/models");
			std::array<std::byte, 84> binary{};
			const float positions[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
			const std::uint16_t indices[3] = {0, 1, 2};
			const float times[2] = {0, 1};
			const float rotations[8] = {0, 0, 0, 1, 0, 0, 0.7071068f, 0.7071068f};
			std::memcpy(binary.data(), positions, sizeof(positions));
			std::memcpy(binary.data() + 36, indices, sizeof(indices));
			std::memcpy(binary.data() + 44, times, sizeof(times));
			std::memcpy(binary.data() + 52, rotations, sizeof(rotations));
			std::ofstream(root / "assets/models/geometry.bin", std::ios::binary).write(reinterpret_cast<const char*>(binary.data()), binary.size());
			WriteModel("first");
		}

		~ModelBakeFixture()
		{
			std::error_code ignored;
			std::filesystem::remove_all(root, ignored);
		}

		void WriteModel(const std::string& name)
		{
			std::ofstream(root / "assets/models" / (name + ".gltf"), std::ios::binary | std::ios::trunc) << document.dump();
		}

		aether::assetpipeline::MeshProcessor::ProcessedResult Process(const std::string& name)
		{
			const auto path = root / "assets/models" / (name + ".gltf");
			const auto bytes = aether::io::file_util::ReadBinary(path);
			REQUIRE(bytes.has_value());
			auto result = aether::assetpipeline::MeshProcessor::Process(*bytes, path, "assets/models/" + name + ".gltf", root);
			REQUIRE(result.error.empty());
			REQUIRE_FALSE(result.meshData.empty());
			return result;
		}

		bool LoadMesh(const aether::assetpipeline::ByteBuffer& bytes)
		{
			// Runtime decoding resolves companions through VFS. Use a fixture-owned
			// prefix without replacing project:// or shutting down shared suite state.
			if (!aether::io::FileSystem::IsInitialized())
			{
				aether::io::FileSystem::Initialize();
			}
			aether::io::FileSystem::Mount("model_bake_fixture", root);
			return aether::assets::GltfAsset::LoadFromMemory(bytes, "model_bake_fixture://assets/models/first.mesh").has_value();
		}
	};
}

namespace
{
	std::vector<std::byte> DecodeAccountingMesh(std::uint32_t vertexCount, std::uint32_t indexCount, std::uint32_t subMeshes)
	{
		MeshHeaderDisk header;
		header.version = 3; // No logical-key strings are needed for this decoder fixture.
		header.vertexCount = vertexCount; header.indexCount = indexCount; header.indexType = 1; header.subMeshCount = subMeshes;
		std::vector<DiskMeshVertex> vertices(vertexCount);
		for (std::uint32_t i = 0; i < vertexCount; ++i)
		{
			vertices[i].position[0] = static_cast<float>(i);
			vertices[i].normal[1] = 1; vertices[i].tangent[0] = vertices[i].tangent[3] = 1;
			vertices[i].color = 0xffffffffu; vertices[i].jointWeights[0] = 1;
		}
		std::vector<std::uint32_t> indices(indexCount);
		for (std::uint32_t i = 0; i < indexCount; ++i) { indices[i] = i % 3 == 0 ? 0 : i % 3 == 1 ? vertexCount / 2 : vertexCount - 1; }
		std::vector<std::byte> bytes(sizeof(header) + vertices.size() * sizeof(DiskMeshVertex) + indices.size() * sizeof(std::uint32_t) + subMeshes * sizeof(SubMeshHeaderDisk));
		std::size_t offset = 0;
		auto append = [&](const void* value, std::size_t size) { std::memcpy(bytes.data() + offset, value, size); offset += size; };
		append(&header, sizeof(header)); append(vertices.data(), vertices.size() * sizeof(DiskMeshVertex)); append(indices.data(), indices.size() * sizeof(std::uint32_t));
		for (std::uint32_t i = 0; i < subMeshes; ++i)
		{
			const SubMeshHeaderDisk sub{0, indexCount, 0}; append(&sub, sizeof(sub));
		}
		return bytes;
	}
}

TEST_CASE("Prepared geometry admission excludes binary streams from JSON expansion")
{
	using namespace aether;
	const std::string metadata = R"({"materials":[],"skins":[],"animations":[],"nodes":[{"name":"Root","parentIndex":-1,"meshIndex":0,"skinIndex":-1,"translation":[0,0,0],"rotation":[0,0,0,1],"scale":[1,1,1],"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1],"hasMatrix":false,"children":[]}],"primitives":[{"materialIndex":-1,"skinIndex":-1,"primitiveKey":"Root/0","vertexCount":4096,"indexCount":4096}],"bounds":[0,0,0,1,1,1,0,0,0,1]})";
	constexpr std::uint32_t count = 4096;
	const std::uint32_t streams = count * (sizeof(MeshVertex) + sizeof(std::uint32_t));
	const std::uint32_t metadataSize = static_cast<std::uint32_t>(metadata.size());
	std::vector<std::byte> bytes(16 + metadata.size() + streams);
	std::memcpy(bytes.data(), "AEP3", 4);
	std::memcpy(bytes.data() + 4, &metadataSize, 4);
	std::memcpy(bytes.data() + 8, &streams, 4);
	std::memcpy(bytes.data() + 16, metadata.data(), metadata.size());
	for (std::uint32_t i = 0; i < count; ++i)
	{
		MeshVertex vertex{};
		vertex.position.x = static_cast<float>(i);
		std::memcpy(bytes.data() + 16 + metadata.size() + i * sizeof(MeshVertex), &vertex, sizeof(vertex));
		std::memcpy(bytes.data() + 16 + metadata.size() + count * sizeof(MeshVertex) + i * 4, &i, 4);
	}
	std::size_t admitted = 0;
	auto decoded = assets::GltfAsset::FromPrepared(bytes, "fixture.mesh", [&](std::size_t size)
	{
		if (size > bytes.size() * 3 - admitted) { return false; }
		admitted += size; return true;
	});
	REQUIRE(decoded);
	CHECK(decoded->primitives.front().vertices.size() == count);
	auto retained = decoded->ResidentBytes();
	REQUIRE(retained);
	CHECK(*retained < admitted);
	bool rejectedGeometry = false;
	CHECK_FALSE(assets::GltfAsset::FromPrepared(bytes, "fixture.mesh", [&](std::size_t size)
	{
		if (size == count * sizeof(MeshVertex)) { rejectedGeometry = true; return false; }
		return true;
	}));
	CHECK(rejectedGeometry);
}

TEST_CASE("Binary mesh admission charges indexed geometry without a 32-fold vertex penalty")
{
	const auto bytes = DecodeAccountingMesh(32768, 90000, 1);
	std::size_t admitted = 0;
	const auto model = aether::assets::GltfAsset::LoadFromMemory(bytes, "", [&](std::size_t request)
	{
		const std::size_t limit = bytes.size() * 3;
		if (request > limit - admitted) { return false; }
		admitted += request; return true;
	});
	REQUIRE(model); REQUIRE(model->primitives.size() == 1);
	CHECK(model->primitives[0].vertices.size() == 3);
	CHECK(model->primitives[0].indices.size() == 90000);
	CHECK(admitted < bytes.size() * 3);
	const auto resident = model->ResidentBytes(); REQUIRE(resident);
	CHECK(*resident < admitted);
	CHECK(*resident < 1024 * 1024);
}

TEST_CASE("Sparse remaps and overlapping submeshes still require allocation admission")
{
	const auto sparse = DecodeAccountingMesh(32768, 90000, 1);
	bool sawRemap = false;
	const auto rejected = aether::assets::GltfAsset::LoadFromMemory(sparse, "", [&](std::size_t request)
	{
		if (request == 32768 * sizeof(std::uint32_t)) { sawRemap = true; return false; }
		return true;
	});
	CHECK_FALSE(rejected); CHECK(sawRemap);
	const auto overlapping = DecodeAccountingMesh(3, 3, 64);
	std::size_t primitiveVertexCharges = 0;
	CHECK_FALSE(aether::assets::GltfAsset::LoadFromMemory(overlapping, "", [&](std::size_t request)
	{
		if (request == 3 * sizeof(aether::MeshVertex)) { return ++primitiveVertexCharges <= 4; }
		return true;
	}));
	CHECK(primitiveVertexCharges == 5);
	auto corrupt = sparse; MeshHeaderDisk header; std::memcpy(&header, corrupt.data(), sizeof(header)); header.indexType = 7; std::memcpy(corrupt.data(), &header, sizeof(header));
	CHECK_FALSE(aether::assets::GltfAsset::LoadFromMemory(corrupt, ""));
}

TEST_CASE("Model resident accounting follows retained capacities instead of decode working memory")
{
	aether::assets::GltfAsset model; model.primitives.resize(1);
	auto baseline = model.ResidentBytes(); REQUIRE(baseline);
	model.primitives[0].vertices.reserve(10); model.primitives[0].indices.reserve(12);
	auto geometry = model.ResidentBytes(); REQUIRE(geometry);
	CHECK(*geometry - *baseline == model.primitives[0].vertices.capacity() * sizeof(aether::MeshVertex) + model.primitives[0].indices.capacity() * sizeof(std::uint32_t));
	model.primitives[0].vertices.clear(); model.primitives[0].indices.clear();
	auto cleared = model.ResidentBytes(); REQUIRE(cleared); CHECK(*cleared == *geometry); // clear retains the allocations.
	std::vector<aether::MeshVertex>().swap(model.primitives[0].vertices); std::vector<std::uint32_t>().swap(model.primitives[0].indices);
	auto released = model.ResidentBytes(); REQUIRE(released); CHECK(*released == *baseline);
}

TEST_CASE("animation-only glTF bake writes name-based external clips")
{
	using namespace aether;
	ModelBakeFixture fixture;
	fixture.document["nodes"][0].erase("mesh");
	fixture.document.erase("meshes");
	fixture.document.erase("materials");
	fixture.WriteModel("first");

	const auto source = fixture.root / "assets/models/first.gltf";
	const auto bytes = io::file_util::ReadBinary(source);
	REQUIRE(bytes.has_value());
	const auto processed = assetpipeline::MeshProcessor::Process(*bytes, source, "assets/models/first.gltf", fixture.root);
	REQUIRE(processed.error.empty());
	CHECK(processed.meshData.empty());
	REQUIRE(processed.animFiles.size() == 1);
	const auto parsed = assets::ParseExternalAnimation(processed.animFiles.front().second);
	REQUIRE(parsed.has_value());
	REQUIRE_FALSE(parsed->channels.empty());
	CHECK(parsed->channels.front().boneName == "Body");

	const auto first = assetpipeline::BakeAllModels(fixture.root);
	CHECK(first.baked == 1);
	const auto output = fixture.root / "animations" / processed.animFiles.front().first;
	CHECK(std::filesystem::is_regular_file(output));
	CHECK(assetpipeline::BakeAllModels(fixture.root).upToDate == 1);
}

TEST_CASE("A clip that turns a bone called root does not turn the loader's own root node")
{
	using namespace aether;
	ModelBakeFixture fixture;
	auto& nodes = fixture.document["nodes"];
	nodes[0]["skin"] = 0;
	nlohmann::json joints = nlohmann::json::array();
	const auto bone = [&](const char* name, int parent, std::array<float, 3> offset)
	{
		const int index = static_cast<int>(nodes.size());
		nodes.push_back({{"name", name}, {"translation", offset}});
		if (parent >= 0)
		{
			nodes[static_cast<std::size_t>(parent)]["children"].push_back(index);
		}
		joints.push_back(index);
		return index;
	};
	const int root = bone("root", -1, {0, 0, 0});
	const int pelvis = bone("pelvis", root, {0, 1, 0});
	bone("Head", pelvis, {0, 0.6f, 0});
	for (const auto& [side, x]: {std::pair{"_l", 1.0f}, std::pair{"_r", -1.0f}})
	{
		const std::string suffix = side;
		const int upperArm = bone(("upperarm" + suffix).c_str(), pelvis, {0.2f * x, 0.4f, 0});
		bone(("hand" + suffix).c_str(), bone(("lowerarm" + suffix).c_str(), upperArm, {0.3f * x, 0, 0}), {0.3f * x, 0, 0});
		const int thigh = bone(("thigh" + suffix).c_str(), pelvis, {0.1f * x, -0.1f, 0});
		bone(("foot" + suffix).c_str(), bone(("calf" + suffix).c_str(), thigh, {0, -0.4f, 0}), {0, -0.5f, 0});
	}
	fixture.document["skins"] = {{{"joints", joints}}};
	fixture.document["scenes"][0]["nodes"] = {0, root};
	fixture.document["animations"][0]["channels"][0]["target"]["node"] = root;
	fixture.WriteModel("first");
	REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
	const auto mesh = ReadBakeBytes(fixture.root / "assets/models/first.mesh");
	REQUIRE(fixture.LoadMesh(mesh));

	const auto model = assets::GltfAsset::LoadFromMemory(mesh, "model_bake_fixture://assets/models/first.mesh");
	REQUIRE(model.has_value());
	REQUIRE(model->skins.size() == 1);
	REQUIRE(model->animations.size() == 1);
	REQUIRE(model->animations[0].channels.size() == 1);
	const auto node = model->animations[0].channels[0].nodeIndex;
	const auto& bones = model->skins[0].joints;
	CHECK(std::find(bones.begin(), bones.end(), node) != bones.end());
	CHECK(model->nodes[node].name == "root");
}

TEST_CASE("A turned and scaled armature keeps its place above the root joint")
{
	using namespace aether;
	// Armature > Hips > Head, with the triangle skinned to Hips. Exporters leave the mesh in the
	// armature's space (the bind matrices ignore it) or in the scene's (the bind matrices undo it).
	struct Case
	{
		glm::vec3 scale;
		bool meshInArmatureSpace;
	};
	for (const auto& [scale, meshInArmatureSpace]: {Case{{100, 100, 100}, true}, Case{{0.01f, 0.01f, 0.01f}, false}, Case{{-2, 2, 2}, true}})
	{
		CAPTURE(scale.x);
		const glm::quat turn(0.70710678f, -0.70710678f, 0.0f, 0.0f);
		const glm::mat4 armature = glm::translate(glm::mat4(1.0f), {5, 0, 0}) * glm::mat4_cast(turn) * glm::scale(glm::mat4(1.0f), scale);
		const glm::mat4 hips = glm::translate(glm::mat4(1.0f), {0, 0, 1});
		const glm::mat4 head = glm::translate(glm::mat4(1.0f), {0, 0, 2});
		const glm::mat4 bindSpace = meshInArmatureSpace ? glm::mat4(1.0f) : armature;
		const std::array<glm::mat4, 2> inverseBinds{glm::inverse(bindSpace * hips), glm::inverse(bindSpace * hips * head)};

		ModelBakeFixture fixture;
		std::array<std::byte, 48 + 12 + sizeof(inverseBinds)> skin{};
		const std::array<float, 12> weights{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
		std::memcpy(skin.data(), weights.data(), sizeof(weights)); // the joint indices after it stay 0
		std::memcpy(skin.data() + 60, inverseBinds.data(), sizeof(inverseBinds));
		std::ofstream(fixture.root / "assets/models/skin.bin", std::ios::binary).write(reinterpret_cast<const char*>(skin.data()), skin.size());
		auto& document = fixture.document;
		document["buffers"].push_back({{"uri", "skin.bin"}, {"byteLength", skin.size()}});
		document["bufferViews"].push_back({{"buffer", 1}, {"byteOffset", 0}, {"byteLength", 48}});
		document["bufferViews"].push_back({{"buffer", 1}, {"byteOffset", 48}, {"byteLength", 12}});
		document["bufferViews"].push_back({{"buffer", 1}, {"byteOffset", 60}, {"byteLength", sizeof(inverseBinds)}});
		document["accessors"].push_back({{"bufferView", 4}, {"componentType", 5126}, {"count", 3}, {"type", "VEC4"}});
		document["accessors"].push_back({{"bufferView", 5}, {"componentType", 5121}, {"count", 3}, {"type", "VEC4"}});
		document["accessors"].push_back({{"bufferView", 6}, {"componentType", 5126}, {"count", 2}, {"type", "MAT4"}});
		document["meshes"][0]["primitives"][0]["attributes"]["WEIGHTS_0"] = 4;
		document["meshes"][0]["primitives"][0]["attributes"]["JOINTS_0"] = 5;
		auto& nodes = document["nodes"];
		nodes[0]["skin"] = 0;
		nodes.push_back({{"name", "Armature"}, {"translation", {5, 0, 0}}, {"rotation", {turn.x, turn.y, turn.z, turn.w}}, {"scale", {scale.x, scale.y, scale.z}}, {"children", {2}}});
		nodes.push_back({{"name", "Hips"}, {"translation", {0, 0, 1}}, {"children", {3}}});
		nodes.push_back({{"name", "Head"}, {"translation", {0, 0, 2}}});
		document["scenes"][0]["nodes"] = {0, 1};
		document["skins"] = {{{"joints", {2, 3}}, {"inverseBindMatrices", 6}}};
		document["animations"][0]["channels"][0]["target"]["node"] = 2;
		fixture.WriteModel("first");
		REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
		const auto mesh = ReadBakeBytes(fixture.root / "assets/models/first.mesh");
		REQUIRE(fixture.LoadMesh(mesh));
		const auto model = assets::GltfAsset::LoadFromMemory(mesh, "model_bake_fixture://assets/models/first.mesh");
		REQUIRE(model.has_value());
		REQUIRE(model->skins.size() == 1);
		REQUIRE(model->skins[0].joints.size() == 2);
		REQUIRE(model->primitives.size() == 1);
		const auto joint = [&](std::string_view name) { return static_cast<std::size_t>(std::ranges::find(model->nodes, name, &assets::GltfNode::name) - model->nodes.begin()); };
		REQUIRE(joint("Head") < model->nodes.size());
		CHECK(model->nodes[joint("Hips")].parentIndex == 0); // still what locking the root acts on

		const float tolerance = 1e-4f * std::max(1.0f, std::abs(scale.x));
		const auto isNear = [&](const glm::vec3& a, const glm::vec3& b) { return glm::distance(a, b) < tolerance; };
		const auto check = [&](const Expected<assets::ModelPose>& pose, const glm::mat4& hipsLocal)
		{
			REQUIRE(pose.has_value());
			CHECK(isNear(glm::vec3(pose->nodeWorld[joint("Head")][3]), glm::vec3((armature * hipsLocal * head)[3])));
			for (const auto& vertex: model->primitives[0].vertices)
			{
				const glm::vec3 posed(pose->skins[0][vertex.jointIndices.x] * glm::vec4(vertex.position, 1.0f));
				const auto& corners = std::array<glm::vec3, 3>{glm::vec3{0}, {1, 0, 0}, {0, 1, 0}};
				CHECK(std::ranges::any_of(corners, [&](const glm::vec3& corner) { return isNear(posed, glm::vec3(armature * hipsLocal * inverseBinds[0] * glm::vec4(corner, 1.0f))); }));
			}
		};
		check(assets::EvaluateModelPose(*model), hips);
		check(assets::EvaluateModelPose(*model, 0u, 1.0f, false), hips * glm::mat4_cast(glm::quat(0.7071068f, 0.0f, 0.0f, 0.7071068f)));
	}
}

TEST_CASE("Model bake cache repairs every missing companion and header-valid mesh truncation")
{
	using namespace aether;
	ModelBakeFixture fixture;
	const auto processed = fixture.Process("first");
	REQUIRE_FALSE(processed.skelData.empty());
	REQUIRE_FALSE(processed.animsetData.empty());
	REQUIRE_FALSE(processed.animFiles.empty());
	REQUIRE_FALSE(processed.materialFiles.empty());
	REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
	CHECK(assetpipeline::BakeAllModels(fixture.root).upToDate == 1);
	for (const auto& path : {fixture.root / "assets/models/first.skel", fixture.root / "assets/models/first.animset",
	                         fixture.root / "animations" / processed.animFiles.front().first, fixture.root / processed.materialFiles.front().first})
	{
		REQUIRE(std::filesystem::remove(path));
		CHECK(assetpipeline::BakeAllModels(fixture.root).baked == 1);
		CHECK(std::filesystem::is_regular_file(path));
	}
	std::filesystem::resize_file(fixture.root / "assets/models/first.mesh", sizeof(MeshHeaderDisk));
	CHECK(assetpipeline::BakeAllModels(fixture.root).baked == 1);
	const auto repaired = io::file_util::ReadBinary(fixture.root / "assets/models/first.mesh");
	REQUIRE(repaired.has_value());
	CHECK(fixture.LoadMesh(*repaired));
}

TEST_CASE("Material paths by primitive match the materials a loaded model uses")
{
	using namespace aether;
	ModelBakeFixture fixture;
	const auto processed = fixture.Process("first");
	REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
	const auto mesh = ReadBakeBytes(fixture.root / "assets/models/first.mesh");
	REQUIRE(fixture.LoadMesh(mesh));

	const auto paths = assets::GltfAsset::MaterialPathsByPrimitive("model_bake_fixture://assets/models/first.mesh");
	REQUIRE(paths.size() == 1);
	CHECK(paths.front() == "model_bake_fixture://" + processed.materialFiles.front().first);

	// A cut-off file gives no paths rather than reading past its end.
	std::filesystem::resize_file(fixture.root / "assets/models/first.mesh", mesh.size() / 2);
	CHECK(assets::GltfAsset::MaterialPathsByPrimitive("model_bake_fixture://assets/models/first.mesh").empty());
	CHECK(assets::GltfAsset::MaterialPathsByPrimitive("model_bake_fixture://assets/models/none.mesh").empty());
}

TEST_CASE("Model bake cache detects source and dependency edits with preserved timestamps")
{
	using namespace aether;
	ModelBakeFixture fixture;
	REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
	const auto source = fixture.root / "assets/models/first.gltf";
	const auto sourceTime = std::filesystem::last_write_time(source);
	fixture.document["nodes"][0]["name"] = "Renamed";
	fixture.WriteModel("first");
	std::filesystem::last_write_time(source, sourceTime);
	CHECK(assetpipeline::BakeAllModels(fixture.root).baked == 1);
	const auto dependency = fixture.root / "assets/models/geometry.bin";
	const auto dependencyTime = std::filesystem::last_write_time(dependency);
	{
		std::fstream file(dependency, std::ios::binary | std::ios::in | std::ios::out);
		const float width = 2;
		file.seekp(12);
		file.write(reinterpret_cast<const char*>(&width), sizeof(width));
	}
	std::filesystem::last_write_time(dependency, dependencyTime);
	CHECK(assetpipeline::BakeAllModels(fixture.root).baked == 1);
	std::filesystem::remove(dependency);
	CHECK(assetpipeline::BakeAllModels(fixture.root).failed == 1);
}

TEST_CASE("Model bake behavior revision rebuilds legacy receipts without losing ownership")
{
	using namespace aether;
	for (const bool authoredOverride : {false, true})
	{
		CAPTURE(authoredOverride);
		ModelBakeFixture fixture;
		const auto model = fixture.root / "assets/models/first.gltf";
		const auto mesh = fixture.root / "assets/models/first.mesh";
		const auto uid = fixture.root / "assets/models/first.gltf.uid";
		const auto override = fixture.root / "materials/Shared.material.override.toml";
		std::ofstream(uid, std::ios::binary) << "a130ca21279447899830daa4b9b40151\n";
		if (authoredOverride)
		{
			std::filesystem::create_directories(override.parent_path());
			std::ofstream(override, std::ios::binary) << "[material]\nuvScroll = [0.055, 0.0]\n";
		}
		const auto firstBake = assetpipeline::BakeAllModels(fixture.root);
		REQUIRE(firstBake.failed == 0);
		REQUIRE(firstBake.baked == 1);
		REQUIRE(assetpipeline::HasCurrentModelBake(model, fixture.root));
		const auto sourceBefore = ReadBakeBytes(model);
		const auto meshBefore = ReadBakeBytes(mesh);
		const auto uidBefore = ReadBakeBytes(uid);
		const auto material = fixture.root / "assets/models/materials/Shared.material";
		const auto materialBefore = ReadBakeBytes(authoredOverride ? override : material);

		// Preserve all input/output fingerprints and ownership records: only the
		// old importer-behavior revision must make this byte-identical bake stale.
		const auto receipt = fixture.root / ".aether/model-bakes/assets/models/first.gltf.receipt";
		const auto receiptBytes = ReadBakeBytes(receipt);
		std::string legacy(reinterpret_cast<const char*>(receiptBytes.data()), receiptBytes.size());
		REQUIRE(legacy.starts_with("\"AE-MODEL-BAKE-"));
		const auto separator = legacy.find(':');
		REQUIRE(separator != std::string::npos);
		legacy.replace(1, separator - 1, "AE-MODEL-BAKE-1");
		std::ofstream(receipt, std::ios::binary | std::ios::trunc) << legacy;
		CHECK_FALSE(assetpipeline::HasCurrentModelBake(model, fixture.root));
		CHECK(ReadBakeBytes(model) == sourceBefore);
		CHECK(ReadBakeBytes(mesh) == meshBefore);

		const auto rebuilt = assetpipeline::BakeAllModels(fixture.root);
		CHECK(rebuilt.failed == 0);
		CHECK(rebuilt.baked == 1);
		CHECK(rebuilt.upToDate == 0);
		CHECK(assetpipeline::HasCurrentModelBake(model, fixture.root));
		CHECK(ReadBakeBytes(mesh) == meshBefore);
		CHECK(ReadBakeBytes(uid) == uidBefore);
		CHECK(ReadBakeBytes(authoredOverride ? override : material) == materialBefore);
		const auto currentReceipt = ReadBakeBytes(receipt);
		const auto stable = assetpipeline::BakeAllModels(fixture.root);
		CHECK(stable.failed == 0);
		CHECK(stable.baked == 0);
		CHECK(stable.upToDate == 1);
		CHECK(ReadBakeBytes(receipt) == currentReceipt);

		// An old receipt still proves ownership. If refresh silently discarded
		// that proof, the next legitimate generated-material edit would collide.
		fixture.document["materials"][0]["pbrMetallicRoughness"]["baseColorFactor"] = {0, 0, 1, 1};
		fixture.WriteModel("first");
		const auto changed = assetpipeline::BakeAllModels(fixture.root);
		CHECK(changed.failed == 0);
		CHECK(changed.baked == 1);
		CHECK(ReadBakeBytes(uid) == uidBefore);
		if (authoredOverride)
		{
			CHECK(ReadBakeBytes(override) == materialBefore);
		}
		else
		{
			CHECK(ReadBakeBytes(material) != materialBefore);
		}
	}
}

TEST_CASE("Generated material conflicts reject before altering either model in both import orders")
{
	using namespace aether;
	for (const bool blueFirst : {false, true})
	{
		ModelBakeFixture fixture;
		if (blueFirst)
		{
			fixture.document["materials"][0]["pbrMetallicRoughness"]["baseColorFactor"] = {0, 0, 1, 1};
			fixture.WriteModel("first");
		}
		const auto first = fixture.Process("first");
		REQUIRE(assetpipeline::WriteBakedOutputs(first, fixture.root / "assets/models/first.gltf", fixture.root).ok);
		const auto materialPath = fixture.root / first.materialFiles.front().first;
		const auto materialBefore = ReadBakeBytes(materialPath);
		fixture.document["materials"][0]["pbrMetallicRoughness"]["baseColorFactor"] = blueFirst ? nlohmann::json{1, 0, 0, 1} : nlohmann::json{0, 0, 1, 1};
		fixture.WriteModel("second");
		const auto second = fixture.Process("second");
		const auto write = assetpipeline::WriteBakedOutputs(second, fixture.root / "assets/models/second.gltf", fixture.root);
		CHECK_FALSE(write.ok);
		CHECK_FALSE(write.error.empty());
		CHECK_FALSE(std::filesystem::exists(fixture.root / "assets/models/second.mesh"));
		CHECK(ReadBakeBytes(materialPath) == materialBefore);
		CHECK(assetpipeline::BakeAllModels(fixture.root).failed == 1);
	}
}

TEST_CASE("Generated materials retain identical sharing and authored override paths")
{
	using namespace aether;
	ModelBakeFixture fixture;
	fixture.WriteModel("second");
	REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 2);
	CHECK(assetpipeline::BakeAllModels(fixture.root).upToDate == 2);
	const auto materialBefore = ReadBakeBytes(fixture.root / "assets/models/materials/Shared.material");
	fixture.document["materials"][0]["pbrMetallicRoughness"]["baseColorFactor"] = {0, 0, 1, 1};
	fixture.WriteModel("first");
	CHECK(assetpipeline::BakeAllModels(fixture.root).failed == 1);
	CHECK(ReadBakeBytes(fixture.root / "assets/models/materials/Shared.material") == materialBefore);
	std::filesystem::create_directories(fixture.root / "materials");
	std::ofstream(fixture.root / "materials/Shared.material.override.toml") << "[material]\nuvScroll = [0.055, 0.0]\n";
	const auto overridden = fixture.Process("first");
	CHECK(overridden.materialFiles.empty());
	CHECK(assetpipeline::BakeAllModels(fixture.root).failed == 0);
	CHECK(ReadBakeBytes(fixture.root / "assets/models/materials/Shared.material") == materialBefore);
}

TEST_CASE("An exclusive generated material can be regenerated after its source color changes")
{
	using namespace aether;
	ModelBakeFixture fixture;
	REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
	const auto path = fixture.root / "assets/models/materials/Shared.material";
	const auto before = ReadBakeBytes(path);
	fixture.document["materials"][0]["pbrMetallicRoughness"]["baseColorFactor"] = {0, 0, 1, 1};
	fixture.WriteModel("first");
	const auto rebuilt = assetpipeline::BakeAllModels(fixture.root);
	CHECK(rebuilt.baked == 1);
	CHECK(rebuilt.failed == 0);
	CHECK(ReadBakeBytes(path) != before);
}

TEST_CASE("A shared generated material upgrades to a new format unless it was edited")
{
	using namespace aether;
	for (const bool edited : {false, true})
	{
		CAPTURE(edited);
		ModelBakeFixture fixture;
		fixture.WriteModel("second");
		const auto materialPath = fixture.root / "assets/models/materials/Shared.material";
		for (const char* name : {"first", "second"})
		{
			auto old = fixture.Process(name);
			auto& bytes = old.materialFiles.front().second;
			const std::uint32_t version = MATL_VERSION - 1;
			std::memcpy(bytes.data() + offsetof(MaterialHeaderDisk, version), &version, sizeof(version));
			REQUIRE(assetpipeline::WriteBakedOutputs(old, fixture.root / "assets/models" / (std::string(name) + ".gltf"), fixture.root).ok);
		}
		if (edited)
		{
			std::ofstream(materialPath, std::ios::binary | std::ios::app) << "authored edit";
		}
		const auto before = ReadBakeBytes(materialPath);
		for (const char* name : {"first", "second"})
		{
			const auto current = fixture.Process(name);
			CHECK(assetpipeline::WriteBakedOutputs(current, fixture.root / "assets/models" / (std::string(name) + ".gltf"), fixture.root).ok != edited);
			CHECK((ReadBakeBytes(materialPath) == (edited ? before : current.materialFiles.front().second)));
		}
	}
}

TEST_CASE("Web 3D packing never skips a source behind an incomplete model cache")
{
	using namespace aether;
	ModelBakeFixture fixture;
	REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
	const auto baked = fixture.Process("first");
	std::filesystem::remove(fixture.root / "assets/models/first.skel");
	std::filesystem::resize_file(fixture.root / "assets/models/first.mesh", sizeof(MeshHeaderDisk));
	const auto packagePath = fixture.root.parent_path() / (fixture.root.filename().string() + ".pak");
	const auto packed = assetpipeline::PackDirectory(fixture.root, packagePath, {.target = "webgpu-3d-v1"});
	REQUIRE(packed.ok);
	const auto bytes = io::file_util::ReadBinary(packagePath);
	std::filesystem::remove(packagePath);
	REQUIRE(bytes.has_value());
	const auto package = io::MemoryPak::Open(*bytes, "webgpu-3d-v1");
	REQUIRE(package.has_value());
	CHECK(package->Read("assets/models/first.skel").has_value());
	const auto mesh = package->Read("assets/models/first.mesh");
	REQUIRE(mesh.has_value());
	CHECK(fixture.LoadMesh(*mesh));
}

TEST_CASE("Desktop packing ships a current bake as it stands and recooks an outdated one")
{
	using namespace aether;
	ModelBakeFixture fixture;
	std::filesystem::rename(fixture.root / "assets/models/first.gltf", fixture.root / "assets/models/first.GLTF");
	REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);

	assetpipeline::PakWriter current(0);
	current.AddDirectory(fixture.root);
	const auto packagePath = fixture.root / "out.pak";
	REQUIRE(current.Write(packagePath));
	const auto currentBytes = ReadBakeBytes(packagePath);
	const auto currentPackage = io::MemoryPak::Open(currentBytes, "desktop");
	REQUIRE(currentPackage.has_value());
	CHECK_FALSE(currentPackage->Read("assets/models/geometry.bin").has_value());
	CHECK(currentPackage->Read("assets/models/first.skel").has_value());
	CHECK(*currentPackage->Read("assets/models/first.mesh") == ReadBakeBytes(fixture.root / "assets/models/first.mesh"));

	{
		std::fstream file(fixture.root / "assets/models/geometry.bin", std::ios::binary | std::ios::in | std::ios::out);
		const float width = 2;
		file.seekp(12);
		file.write(reinterpret_cast<const char*>(&width), sizeof(width));
	}
	assetpipeline::PakWriter outdated(0);
	outdated.AddDirectory(fixture.root, packagePath);
	CHECK(outdated.FileCount() == current.FileCount() + 1); // the model source is back
	REQUIRE(outdated.Write(packagePath));
	const auto outdatedBytes = ReadBakeBytes(packagePath);
	const auto outdatedPackage = io::MemoryPak::Open(outdatedBytes, "desktop");
	REQUIRE(outdatedPackage.has_value());
	CHECK(*outdatedPackage->Read("assets/models/first.mesh") != ReadBakeBytes(fixture.root / "assets/models/first.mesh"));
}

TEST_CASE("Generated material ownership never claims legacy or hand edited bytes")
{
	using namespace aether;
	for (const bool legacy : {false, true})
	{
		ModelBakeFixture fixture;
		REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
		const auto meshPath = fixture.root / "assets/models/first.mesh";
		const auto materialPath = fixture.root / "assets/models/materials/Shared.material";
		if (legacy)
		{
			// Simulate upgrading an existing project whose generated bytes have no owner record.
			std::filesystem::remove_all(fixture.root / ".aether");
			REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
		}
		else
		{
			std::ofstream(materialPath, std::ios::binary | std::ios::app) << "authored edit";
		}
		const auto meshBefore = ReadBakeBytes(meshPath);
		const auto materialBefore = ReadBakeBytes(materialPath);
		fixture.document["materials"][0]["pbrMetallicRoughness"]["baseColorFactor"] = {0, 0, 1, 1};
		fixture.WriteModel("first");
		const auto result = assetpipeline::BakeAllModels(fixture.root);
		CHECK(result.failed == 1);
		REQUIRE(result.failures.size() == 1);
		CHECK(result.failures.front().find("material collision") != std::string::npos);
		CHECK(ReadBakeBytes(meshPath) == meshBefore);
		CHECK(ReadBakeBytes(materialPath) == materialBefore);
	}
}

TEST_CASE("Materials older than ownership records upgrade in place only when their content is unchanged")
{
	using namespace aether;
	for (const bool changed : {false, true})
	{
		ModelBakeFixture fixture;
		REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
		const auto materialPath = fixture.root / "assets/models/materials/Shared.material";
		const auto current = ReadBakeBytes(materialPath);
		// Version 2 ended before the shader and anime trailers.
		auto old = current;
		old.resize(current.size() - 3);
		const std::uint32_t version = 2;
		std::memcpy(old.data() + 4, &version, sizeof(version));
		if (changed)
		{
			const float red = 0.25f;
			std::memcpy(old.data() + offsetof(MaterialHeaderDisk, baseColorFactor), &red, sizeof(red));
		}
		std::ofstream(materialPath, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(old.data()), static_cast<std::streamsize>(old.size()));
		std::filesystem::remove_all(fixture.root / ".aether");
		const auto result = assetpipeline::BakeAllModels(fixture.root);
		CHECK(result.failed == (changed ? 1 : 0));
		CHECK(ReadBakeBytes(materialPath) == (changed ? old : current));
	}
}

TEST_CASE("Failed model companion writes cannot certify a partial bake")
{
	using namespace aether;
	ModelBakeFixture fixture;
	const auto processed = fixture.Process("first");
	std::filesystem::create_directory(fixture.root / "assets/models/first.skel");
	const auto write = assetpipeline::WriteBakedOutputs(processed, fixture.root / "assets/models/first.gltf", fixture.root);
	CHECK_FALSE(write.ok);
	CHECK_FALSE(assetpipeline::HasCurrentModelBake(fixture.root / "assets/models/first.gltf", fixture.root));
	std::filesystem::remove(fixture.root / "assets/models/first.skel");
	CHECK(assetpipeline::BakeAllModels(fixture.root).baked == 1);
	CHECK(assetpipeline::HasCurrentModelBake(fixture.root / "assets/models/first.gltf", fixture.root));
}

TEST_CASE("Model package incremental checks detect same timestamp geometry changes")
{
	using namespace aether;
	ModelBakeFixture fixture;
	const auto packagePath = fixture.root.parent_path() / (fixture.root.filename().string() + ".pak");
	REQUIRE(assetpipeline::PackDirectory(fixture.root, packagePath, {.target = "webgpu-2d-v1"}).ok);
	const auto before = ReadBakeBytes(packagePath);
	const auto dependency = fixture.root / "assets/models/geometry.bin";
	const auto time = std::filesystem::last_write_time(dependency);
	{
		std::fstream file(dependency, std::ios::binary | std::ios::in | std::ios::out);
		const float width = 2;
		file.seekp(12);
		file.write(reinterpret_cast<const char*>(&width), sizeof(width));
	}
	std::filesystem::last_write_time(dependency, time);
	REQUIRE(assetpipeline::PackDirectory(fixture.root, packagePath, {.target = "webgpu-2d-v1"}).ok);
	const auto after = ReadBakeBytes(packagePath);
	CHECK(after != before);
	for (const auto& suffix : {"", ".manifest", ".log"})
	{
		std::filesystem::remove(std::filesystem::path(packagePath.string() + suffix));
	}
}

TEST_CASE("Failed model companion replacement retains material ownership for retry")
{
	using namespace aether;
	ModelBakeFixture fixture;
	REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
	const auto materialPath = fixture.root / "assets/models/materials/Shared.material";
	const auto before = ReadBakeBytes(materialPath);
	fixture.document["materials"][0]["pbrMetallicRoughness"]["baseColorFactor"] = {0, 0, 1, 1};
	fixture.WriteModel("first");
	const auto skeletonPath = fixture.root / "assets/models/first.skel";
	REQUIRE(std::filesystem::remove(skeletonPath));
	std::filesystem::create_directory(skeletonPath);
	CHECK(assetpipeline::BakeAllModels(fixture.root).failed == 1);
	CHECK_FALSE(assetpipeline::HasCurrentModelBake(fixture.root / "assets/models/first.gltf", fixture.root));
	CHECK(ReadBakeBytes(materialPath) == before);
	std::filesystem::remove(skeletonPath);
	const auto retry = assetpipeline::BakeAllModels(fixture.root);
	CHECK(retry.failed == 0);
	CHECK(retry.baked == 1);
	CHECK(ReadBakeBytes(materialPath) != before);
	CHECK(assetpipeline::HasCurrentModelBake(fixture.root / "assets/models/first.gltf", fixture.root));
}

TEST_CASE("Model bake dependencies decode escaped external buffer URIs like cgltf")
{
	using namespace aether;
	ModelBakeFixture fixture;
	std::filesystem::rename(fixture.root / "assets/models/geometry.bin", fixture.root / "assets/models/mesh data.bin");
	fixture.document["buffers"][0]["uri"] = "mesh%20data.bin";
	fixture.WriteModel("first");
	REQUIRE_FALSE(fixture.Process("first").meshData.empty());
	const auto bake = assetpipeline::BakeAllModels(fixture.root);
	CHECK(bake.failed == 0);
	CHECK(bake.baked == 1);
	CHECK(assetpipeline::HasCurrentModelBake(fixture.root / "assets/models/first.gltf", fixture.root));
	std::filesystem::remove(fixture.root / "assets/models/mesh data.bin");
	CHECK_FALSE(assetpipeline::HasCurrentModelBake(fixture.root / "assets/models/first.gltf", fixture.root));
	CHECK(assetpipeline::BakeAllModels(fixture.root).failed == 1);
}

TEST_CASE("Model bake journal retains ownership after partial multi material replacement")
{
	using namespace aether;
	ModelBakeFixture fixture;
	fixture.document["materials"].push_back(fixture.document["materials"][0]);
	fixture.document["materials"][1]["name"] = "Other";
	fixture.document["meshes"][0]["primitives"].push_back(fixture.document["meshes"][0]["primitives"][0]);
	fixture.document["meshes"][0]["primitives"][1]["material"] = 1;
	fixture.WriteModel("first");
	REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
	const auto receipt = fixture.root / ".aether/model-bakes/assets/models/first.gltf.receipt";
	const auto pending = fixture.root / ".aether/model-bakes/pending/assets/models/first.gltf.receipt";
	const auto otherMaterial = fixture.root / "assets/models/materials/Other.material";
	const auto originalReceipt = ReadBakeBytes(receipt);
	const auto originalOther = ReadBakeBytes(otherMaterial);
	for (auto& material : fixture.document["materials"])
	{
		material["pbrMetallicRoughness"]["baseColorFactor"] = {0, 0, 1, 1};
	}
	fixture.WriteModel("first");
	REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
	// Recreate an interrupted promotion: first material has new bytes, second
	// retains old bytes, published receipt is old and pending journal is new.
	std::filesystem::create_directories(pending.parent_path());
	std::filesystem::copy_file(receipt, pending, std::filesystem::copy_options::overwrite_existing);
	std::ofstream(receipt, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(originalReceipt.data()), originalReceipt.size());
	std::ofstream(otherMaterial, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(originalOther.data()), originalOther.size());
	CHECK_FALSE(assetpipeline::HasCurrentModelBake(fixture.root / "assets/models/first.gltf", fixture.root));
	REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
	// Retrying must retain exclusive ownership of the already-written first
	// material, so another ordinary source edit remains regenerable.
	for (auto& material : fixture.document["materials"])
	{
		material["pbrMetallicRoughness"]["baseColorFactor"] = {0, 1, 0, 1};
	}
	fixture.WriteModel("first");
	CHECK(assetpipeline::BakeAllModels(fixture.root).baked == 1);
}

#ifdef _WIN32
TEST_CASE("Generated material ownership recognizes Windows case aliases shared by different models")
{
	using namespace aether;
	for (const bool lowerFirst : {false, true})
	{
		ModelBakeFixture fixture;
		fixture.document["materials"][0]["name"] = lowerFirst ? "shared" : "Shared";
		fixture.WriteModel("first");
		REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
		fixture.document["materials"][0]["name"] = lowerFirst ? "Shared" : "shared";
		fixture.WriteModel("second");
		REQUIRE(assetpipeline::BakeAllModels(fixture.root).baked == 1);
		const auto material = fixture.root / "assets/models/materials/Shared.material";
		const auto before = ReadBakeBytes(material);
		fixture.document["materials"][0]["name"] = lowerFirst ? "shared" : "Shared";
		fixture.document["materials"][0]["pbrMetallicRoughness"]["baseColorFactor"] = {0, 0, 1, 1};
		fixture.WriteModel("first");
		CHECK(assetpipeline::BakeAllModels(fixture.root).failed == 1);
		CHECK(ReadBakeBytes(material) == before);
	}
}

TEST_CASE("Generated material preflight rejects Windows case aliases within one model")
{
	using namespace aether;
	ModelBakeFixture fixture;
	fixture.document["materials"].push_back(fixture.document["materials"][0]);
	fixture.document["materials"][1]["name"] = "shared";
	fixture.document["materials"][1]["pbrMetallicRoughness"]["baseColorFactor"] = {0, 0, 1, 1};
	fixture.WriteModel("first");
	const auto processed = fixture.Process("first");
	const auto write = assetpipeline::WriteBakedOutputs(processed, fixture.root / "assets/models/first.gltf", fixture.root);
	CHECK_FALSE(write.ok);
	CHECK_FALSE(std::filesystem::exists(fixture.root / "assets/models/first.mesh"));
}
#endif

TEST_CASE("Cooked model logical identity survives geometry edits and named primitive reorder")
{
	using namespace aether;
	const auto root = std::filesystem::temp_directory_path() / ("ae-model-identity-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

	struct Cleanup
	{
		std::filesystem::path root;

		~Cleanup()
		{
			std::error_code ignored;
			std::filesystem::remove_all(root, ignored);
		}
	} cleanup{root};

	std::filesystem::create_directories(root);
	auto document = nlohmann::json::parse(R"({
		"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1]}],
		"nodes":[{"name":"Body","mesh":0},{"name":"Wheel","mesh":0}],
		"meshes":[{"name":"Triangle","primitives":[{"attributes":{"POSITION":0},"indices":1}]}],
		"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},{"bufferView":1,"componentType":5123,"count":3,"type":"SCALAR"}],
		"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":6}],
		"buffers":[{"uri":"geometry.bin","byteLength":44}]
	})");
	const auto bake = [&](float width)
	{
		std::array<std::byte, 44> binary{};
		const float positions[9] = {0, 0, 0, width, 0, 0, 0, 1, 0};
		const std::uint16_t indices[3] = {0, 1, 2};
		std::memcpy(binary.data(), positions, sizeof(positions));
		std::memcpy(binary.data() + 36, indices, sizeof(indices));
		std::ofstream(root / "geometry.bin", std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(binary.data()), binary.size());
		const auto text = document.dump();
		std::ofstream(root / "model.gltf", std::ios::binary | std::ios::trunc) << text;
		const auto packed = assetpipeline::MeshProcessor::Process({reinterpret_cast<const std::byte*>(text.data()), text.size()}, root / "model.gltf", "model.gltf", root);
		REQUIRE_FALSE(packed.meshData.empty());
		if (!std::filesystem::exists(root / "model.mesh"))
		{
			// Retain the first bake so the package must prefer the current source cook.
			std::ofstream(root / "model.mesh", std::ios::binary).write(reinterpret_cast<const char*>(packed.meshData.data()), packed.meshData.size());
		}
		const auto model = assets::GltfAsset::LoadFromMemory(packed.meshData, "model.mesh");
		REQUIRE(model.has_value());
		return *model;
	};
	const auto original = bake(1.0f);
	REQUIRE(original.primitives.size() == 2);
	const auto body = assets::GltfAsset::PrimitiveKey(original.primitives[0]);
	const auto wheel = assets::GltfAsset::PrimitiveKey(original.primitives[1]);
	REQUIRE(body != wheel);
	REQUIRE(body != "unidentified");
	REQUIRE(wheel != "unidentified");
	document["nodes"][0]["name"] = "Wheel";
	document["nodes"][1]["name"] = "Body";
	const auto reimported = bake(2.0f);
	REQUIRE(reimported.primitives.size() == 2);
	CHECK(assets::GltfAsset::PrimitiveKey(reimported.primitives[0]) == wheel);
	CHECK(assets::GltfAsset::PrimitiveKey(reimported.primitives[1]) == body);
	CHECK(assets::GltfAsset::GeometryPrimitiveKey(reimported.primitives[0]) != assets::GltfAsset::GeometryPrimitiveKey(original.primitives[1]));
	document["nodes"][0]["name"] = "Body";
	const auto twins = bake(2.0f);
	REQUIRE(twins.primitives.size() == 2);
	CHECK(assets::GltfAsset::PrimitiveKey(twins.primitives[0]) == body + "#1/2");
	CHECK(assets::GltfAsset::PrimitiveKey(twins.primitives[1]) == body + "#2/2");
	document["nodes"].erase(0);
	document["scenes"][0]["nodes"] = nlohmann::json::array({0});
	const auto removed = bake(2.0f);
	REQUIRE(removed.primitives.size() == 1);
	CHECK(assets::GltfAsset::PrimitiveKey(removed.primitives[0]) == body);
	CHECK(assets::GltfAsset::PrimitiveKey(removed.primitives[0]) != wheel);

	const auto packagePath = root / "export.pak";
	REQUIRE(assetpipeline::PackDirectory(root, packagePath, {.target = "webgpu-2d-v1"}).ok);
	const auto bytes = io::file_util::ReadBinary(packagePath);
	REQUIRE(bytes.has_value());
	const auto package = io::MemoryPak::Open(*bytes, "webgpu-2d-v1");
	REQUIRE(package.has_value());
	const auto packedMesh = package->Read("model.mesh");
	REQUIRE(packedMesh.has_value());
	const auto shipped = assets::GltfAsset::LoadFromMemory(*packedMesh, "model.mesh");
	REQUIRE(shipped.has_value());
	REQUIRE(shipped->primitives.size() == 1);
	CHECK(assets::GltfAsset::PrimitiveKey(shipped->primitives.front()) == body);
	CHECK(assets::GltfAsset::GeometryPrimitiveKey(shipped->primitives.front()) == assets::GltfAsset::GeometryPrimitiveKey(removed.primitives.front()));

	std::filesystem::create_directories(root / "first");
	std::filesystem::create_directories(root / "second");
	std::ofstream(root / "first/shared.spv", std::ios::binary) << "first shader";
	std::ofstream(root / "second/shared.spv", std::ios::binary) << "conflicting shader";
	assetpipeline::PakWriter conflicting;
	conflicting.AddDirectoryAs(root / "first", "shaders");
	conflicting.AddDirectoryAs(root / "second", "shaders");
	CHECK_FALSE(conflicting.Write(packagePath));
	const auto preserved = io::file_util::ReadBinary(packagePath);
	REQUIRE(preserved.has_value());
	CHECK(*preserved == *bytes);

	const auto materialDirectory = root / "override";
	std::filesystem::create_directory(materialDirectory);
	const MaterialHeaderDisk cachedMaterial{};
	std::ofstream(materialDirectory / "Body.material", std::ios::binary).write(reinterpret_cast<const char*>(&cachedMaterial), sizeof(cachedMaterial));
	std::ofstream(materialDirectory / "Body.material.override.toml", std::ios::binary) << "[material]\nuvScroll = [0.055, 0.0]\n";
	const auto materialPackagePath = root / "materials.pak";
	REQUIRE(assetpipeline::PackDirectory(materialDirectory, materialPackagePath, {}).ok);
	const auto materialBytes = io::file_util::ReadBinary(materialPackagePath);
	REQUIRE(materialBytes.has_value());
	const auto materialPackage = io::MemoryPak::Open(*materialBytes, "desktop");
	REQUIRE(materialPackage.has_value());
	const auto material = materialPackage->Read("Body.material");
	REQUIRE(material.has_value());
	REQUIRE(material->size() >= sizeof(MaterialHeaderDisk));
	MaterialHeaderDisk shippedMaterial{};
	std::memcpy(&shippedMaterial, material->data(), sizeof(shippedMaterial));
	CHECK(shippedMaterial.uvScroll[0] == doctest::Approx(0.055f));
}
