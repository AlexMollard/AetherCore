#include <doctest/doctest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <nlohmann/json.hpp>

#include <BinaryFormats.hpp>

#include "AssetProcessor.hpp"
#include "BakeAll.hpp"
#include "BakeOutputs.hpp"
#include "MeshProcessor.hpp"
#include "assets/GltfAsset.hpp"
#include "utils/BinaryReader.hpp"

using namespace aether;
using nlohmann::json;
namespace fs = std::filesystem;

namespace
{
	// A 2x2 red PNG.
	constexpr const char* kPngBase64 = "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEElEQVR4nGP4z8AARAwQCgAf7gP9i18U1AAAAABJRU5ErkJggg==";

	// One unit triangle in the XY plane, facing +Z, on node 0. Tests edit `document` and add data.
	struct Model
	{
		json document = json::parse(R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"name":"Body","mesh":0}],
			"meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1}]}],"accessors":[],"bufferViews":[],"buffers":[{"byteLength":0}]})");
		std::string binary;

		Model()
		{
			Add<float>({0, 0, 0, 1, 0, 0, 0, 1, 0}, 5126, "VEC3");
			document["accessors"][0]["min"] = {0, 0, 0};
			document["accessors"][0]["max"] = {1, 1, 0};
			Add<std::uint32_t>({0, 1, 2}, 5125, "SCALAR");
		}

		template<typename T>
		int AddView(const std::vector<T>& values)
		{
			document["bufferViews"].push_back({{"buffer", 0}, {"byteOffset", binary.size()}, {"byteLength", values.size() * sizeof(T)}});
			binary.append(reinterpret_cast<const char*>(values.data()), values.size() * sizeof(T));
			return static_cast<int>(document["bufferViews"].size()) - 1;
		}

		template<typename T>
		int Add(const std::vector<T>& values, int componentType, const std::string& type)
		{
			const int width = type == "MAT4" ? 16 : type == "VEC4" ? 4 : type == "VEC3" ? 3 : type == "VEC2" ? 2 : 1;
			document["accessors"].push_back({{"bufferView", AddView(values)}, {"componentType", componentType}, {"count", values.size() / width}, {"type", type}});
			return static_cast<int>(document["accessors"].size()) - 1;
		}

		[[nodiscard]] std::vector<std::byte> Glb() const
		{
			json copy = document;
			copy["buffers"][0]["byteLength"] = binary.size();
			std::string text = copy.dump();
			text.resize((text.size() + 3) / 4 * 4, ' ');
			const auto word = [](std::size_t value)
			{
				const auto narrow = static_cast<std::uint32_t>(value);
				return std::string(reinterpret_cast<const char*>(&narrow), 4);
			};
			const std::string out = "glTF" + word(2) + word(28 + text.size() + binary.size()) + word(text.size()) + "JSON" + text + word(binary.size()) + std::string("BIN\0", 4) + binary;
			const auto* const bytes = reinterpret_cast<const std::byte*>(out.data());
			return {bytes, bytes + out.size()};
		}

		[[nodiscard]] assetpipeline::MeshProcessor::ProcessedResult Process(const fs::path& root = fs::temp_directory_path()) const
		{
			return assetpipeline::MeshProcessor::Process(Glb(), root / "assets/models/hero.glb", "assets/models/hero.glb", root);
		}
	};

	struct Mesh
	{
		std::vector<DiskMeshVertex> vertices;
		std::vector<std::uint32_t> indices;
		std::vector<SubMeshHeaderDisk> parts;

		[[nodiscard]] glm::vec3 Position(std::size_t corner) const { return glm::make_vec3(vertices[indices[corner]].position); }
		[[nodiscard]] glm::vec3 Facing(std::size_t triangle = 0) const
		{
			const glm::vec3 a = Position(triangle * 3);
			return glm::normalize(glm::cross(Position(triangle * 3 + 1) - a, Position(triangle * 3 + 2) - a));
		}
	};

	Mesh Read(const assetpipeline::MeshProcessor::ProcessedResult& result)
	{
		REQUIRE_MESSAGE(result.error.empty(), result.error);
		REQUIRE_FALSE(result.meshData.empty());
		BinaryReader reader(result.meshData);
		const auto header = reader.Read<MeshHeaderDisk>();
		Mesh mesh;
		for (std::uint32_t i = 0; i < header.vertexCount; ++i)
		{
			mesh.vertices.push_back(reader.Read<DiskMeshVertex>());
		}
		for (std::uint32_t i = 0; i < header.indexCount; ++i)
		{
			mesh.indices.push_back(header.indexType == 0 ? reader.Read<std::uint16_t>() : reader.Read<std::uint32_t>());
		}
		for (std::uint32_t i = 0; i < header.subMeshCount; ++i)
		{
			mesh.parts.push_back(reader.Read<SubMeshHeaderDisk>());
		}
		return mesh;
	}

	struct Bone
	{
		std::string name;
		std::int32_t parent = -1;
		glm::mat4 inverseBind{1.0f};
	};

	std::vector<Bone> ReadBones(const assetpipeline::MeshProcessor::ProcessedResult& result)
	{
		BinaryReader reader(result.skelData);
		const auto header = reader.Read<SkelHeaderDisk>();
		reader.Skip(header.nameLen);
		std::vector<Bone> bones(header.boneCount);
		for (Bone& bone: bones)
		{
			bone.name.resize(reader.Read<BoneEntryHeaderDisk>().nameLen);
			reader.ReadRaw(bone.name.data(), bone.name.size());
			bone.parent = reader.Read<std::int32_t>();
			reader.ReadRaw(&bone.inverseBind, sizeof(bone.inverseBind));
		}
		return bones;
	}

	void CheckNear(const glm::vec3& actual, const glm::vec3& expected)
	{
		INFO("actual " << actual.x << " " << actual.y << " " << actual.z << ", expected " << expected.x << " " << expected.y << " " << expected.z);
		CHECK(glm::distance(actual, expected) < 1e-4f);
	}
} // namespace

TEST_CASE("glTF sparse accessors keep their values")
{
	Model model;
	const int indices = model.AddView<std::uint32_t>({1});
	const int values = model.AddView<float>({5, 0, 0});
	model.document["accessors"][0]["sparse"] = {{"count", 1}, {"indices", {{"bufferView", indices}, {"componentType", 5125}}}, {"values", {{"bufferView", values}}}};
	Mesh mesh = Read(model.Process());
	CheckNear(mesh.Position(1), {5, 0, 0});
	CheckNear(mesh.Position(2), {0, 1, 0});

	// Without a base view every other value is zero.
	model.document["accessors"][0].erase("bufferView");
	mesh = Read(model.Process());
	CheckNear(mesh.Position(1), {5, 0, 0});
	CheckNear(mesh.Position(2), {0, 0, 0});
}

TEST_CASE("glTF features the importer lacks are named instead of baking an empty model")
{
	Model model;
	model.document["extensionsUsed"] = {"KHR_draco_mesh_compression"};
	model.document["extensionsRequired"] = {"KHR_draco_mesh_compression"};
	const auto result = model.Process();
	CHECK(result.meshData.empty());
	CHECK(result.error.find("Draco") != std::string::npos);
}

TEST_CASE("glTF strips and fans become triangles that face the same way")
{
	for (const int mode: {5, 6})
	{
		CAPTURE(mode);
		Model model;
		const int positions = mode == 5 ? model.Add<float>({0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0}, 5126, "VEC3") : model.Add<float>({0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0}, 5126, "VEC3");
		model.document["accessors"][positions]["min"] = {0, 0, 0};
		model.document["accessors"][positions]["max"] = {1, 1, 0};
		model.document["meshes"][0]["primitives"][0] = {{"attributes", {{"POSITION", positions}}}, {"mode", mode}};
		const Mesh mesh = Read(model.Process());
		REQUIRE(mesh.indices.size() == 6);
		CheckNear(mesh.Facing(0), {0, 0, 1});
		CheckNear(mesh.Facing(1), {0, 0, 1});
	}
}

TEST_CASE("A mirrored glTF node keeps its surface facing outwards")
{
	Model model;
	const int tangents = model.Add<float>({0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1}, 5126, "VEC4");
	model.document["meshes"][0]["primitives"][0]["attributes"]["TANGENT"] = tangents;
	model.document["nodes"][0]["scale"] = {-1, 1, 1};
	Mesh mesh = Read(model.Process());
	CheckNear(mesh.Facing(), {0, 0, 1});
	CheckNear(glm::normalize(glm::make_vec3(mesh.vertices[0].normal)), {0, 0, 1});
	CHECK(mesh.vertices[0].tangent[3] == -1.0f);

	// A quarter turn around Z takes the tangent with it.
	model.document["nodes"][0].erase("scale");
	model.document["nodes"][0]["rotation"] = {0, 0, 0.70710678, 0.70710678};
	mesh = Read(model.Process());
	CheckNear(glm::make_vec3(mesh.vertices[0].tangent), {-1, 0, 0});
	CHECK(mesh.vertices[0].tangent[3] == 1.0f);
}

TEST_CASE("Authored normals turn with their glTF node")
{
	Model model;
	model.document["meshes"][0]["primitives"][0]["attributes"]["NORMAL"] = model.Add<float>({0, 0, 1, 0, 0, 1, 0, 0, 1}, 5126, "VEC3");
	// A quarter turn around X tips the face from +Z to -Y; the uneven scale must not tilt it.
	model.document["nodes"][0]["rotation"] = {0.70710678, 0, 0, 0.70710678};
	model.document["nodes"][0]["scale"] = {1, 3, 2};
	const Mesh mesh = Read(model.Process());
	CheckNear(mesh.Facing(), {0, -1, 0});
	CheckNear(glm::normalize(glm::make_vec3(mesh.vertices[0].normal)), {0, -1, 0});
}

TEST_CASE("A rigid mesh on a skinned glTF character follows the joint it hangs from")
{
	// Armature (scaled) > Hips > Helper > Hand > Sword. Only Hips and Hand are joints.
	Model model;
	const int joints = model.Add<std::uint16_t>({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}, 5123, "VEC4");
	const int weights = model.Add<float>({1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}, 5126, "VEC4");
	const int inverseBinds = model.Add<float>({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -3, 0, 0, 1}, 5126, "MAT4");
	model.document["nodes"] = json::parse(R"([
		{"name":"Body","mesh":1,"skin":0},{"name":"Armature","scale":[100,100,100],"children":[2]},{"name":"Hips","children":[3]},
		{"name":"Helper","translation":[1,0,0],"children":[4]},{"name":"Hand","translation":[2,0,0],"children":[5]},
		{"name":"Sword","translation":[0,1,0],"mesh":0}])");
	model.document["scenes"][0]["nodes"] = {0, 1};
	model.document["meshes"].push_back({{"primitives", {{{"attributes", {{"POSITION", 0}, {"JOINTS_0", joints}, {"WEIGHTS_0", weights}}}, {"indices", 1}}}}});
	model.document["skins"] = {{{"joints", {2, 4}}, {"inverseBindMatrices", inverseBinds}}};

	const auto result = model.Process();
	const Mesh mesh = Read(result);
	const std::vector<Bone> bones = ReadBones(result);
	REQUIRE(bones.size() == 3);
	const auto bone = [&](const std::string& name)
	{
		const auto it = std::ranges::find(bones, name, &Bone::name);
		REQUIRE(it != bones.end());
		return static_cast<std::int32_t>(it - bones.begin());
	};
	const auto& hand = bones[static_cast<std::size_t>(bone("Hand"))];
	CHECK(hand.parent == bone("Helper"));
	CHECK(bones[static_cast<std::size_t>(hand.parent)].parent == bone("Hips"));

	REQUIRE(mesh.parts.size() == 2);
	const DiskMeshVertex& corner = mesh.vertices[mesh.indices[mesh.parts[1].firstIndex]];
	CHECK(corner.jointIndices[0] == static_cast<std::uint32_t>(bone("Hand")));
	CheckNear(glm::vec3(hand.inverseBind * glm::vec4(glm::make_vec3(corner.position), 1.0f)), {0, 1, 0});
}

TEST_CASE("glTF materials are matched by index, not by name")
{
	Model model;
	model.document["materials"] = {{{"name", "First"}}, {{"name", "Wood/Dark"}}};
	const json plain = model.document["meshes"][0]["primitives"][0];
	json dark = plain;
	dark["material"] = 1;
	model.document["meshes"][0]["primitives"] = {plain, dark};
	const auto result = model.Process();
	const Mesh mesh = Read(result);
	REQUIRE(mesh.parts.size() == 2);
	CHECK(mesh.parts[0].materialIndex == UINT32_MAX);
	CHECK(mesh.parts[1].materialIndex == 1);
	REQUIRE(result.materialFiles.size() == 2);
	CHECK(result.materialFiles[1].first == "assets/models/materials/Wood_Dark.material");
}

TEST_CASE("glTF images inside the file reach the pak with the material that uses them")
{
	Model model;
	model.document["materials"] = {{{"name", "Skin"}, {"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 0}}}}}}};
	model.document["textures"] = {{{"source", 0}}};
	model.document["images"] = {{{"uri", std::string("data:image/png;base64,") + kPngBase64}}};
	model.document["meshes"][0]["primitives"][0]["material"] = 0;
	const auto result = model.Process();
	REQUIRE_MESSAGE(result.error.empty(), result.error);
	REQUIRE(result.textureFiles.size() == 1);
	CHECK(result.textureFiles[0].first == "assets/models/textures/hero_embedded_0.png");

	const auto packed = assetpipeline::ProcessAsset(model.Glb(), "hero.glb", "assets/models/hero.glb", fs::temp_directory_path());
	REQUIRE_MESSAGE(packed.error.empty(), packed.error);
	for (const char* path: {"assets/models/textures/hero_embedded_0.texture", "assets/models/textures/hero_embedded_0.linear.texture"})
	{
		CAPTURE(path);
		CHECK(std::ranges::any_of(packed.extraFiles, [&](const auto& file) { return file.virtualPath == path && !file.data.empty(); }));
	}

	model.document["images"] = {{{"uri", "data:image/png;base64,@@@@"}}};
	CHECK_FALSE(model.Process().error.empty());

	model.document["images"] = {{{"uri", "My%20Tex.png"}}};
	const auto external = model.Process();
	const auto& material = external.materialFiles.at(0).second;
	CHECK(std::string(reinterpret_cast<const char*>(material.data()), material.size()).find("assets/models/My Tex.png") != std::string::npos);
}

TEST_CASE("glTF texture placement is baked into the UVs")
{
	// The example from the KHR_texture_transform text: the lower left quarter, turned clockwise.
	Model model;
	model.document["meshes"][0]["primitives"][0]["attributes"]["TEXCOORD_0"] = model.Add<float>({0, 0, 1, 0, 0, 1}, 5126, "VEC2");
	model.document["meshes"][0]["primitives"][0]["material"] = 0;
	model.document["materials"] = {{{"name", "Skin"}, {"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 0}, {"extensions", {{"KHR_texture_transform", {{"offset", {0, 1}}, {"rotation", 1.57079632679}, {"scale", {0.5, 0.5}}}}}}}}}}}};
	model.document["textures"] = {{{"source", 0}}};
	model.document["images"] = {{{"uri", "a.png"}}};
	const Mesh mesh = Read(model.Process());
	const auto uv = [&](std::size_t corner) { return glm::vec3(glm::make_vec2(mesh.vertices[mesh.indices[corner]].uv), 0.0f); };
	CheckNear(uv(0), {0, 1, 0});
	CheckNear(uv(1), {0, 0.5f, 0});
	CheckNear(uv(2), {0.5f, 1, 0});
}

TEST_CASE("glTF primitives sharing a vertex pool store only the vertices they draw")
{
	Model model;
	const int pool = model.Add<float>({0, 0, 0, 1, 0, 0, 0, 1, 0, 9, 0, 0, 10, 0, 0, 9, 1, 0}, 5126, "VEC3");
	model.document["accessors"][pool]["min"] = {0, 0, 0};
	model.document["accessors"][pool]["max"] = {10, 1, 0};
	const int second = model.Add<std::uint32_t>({3, 4, 5}, 5125, "SCALAR");
	model.document["meshes"][0]["primitives"] = {{{"attributes", {{"POSITION", pool}}}, {"indices", 1}}, {{"attributes", {{"POSITION", pool}}}, {"indices", second}}};
	const Mesh mesh = Read(model.Process());
	CHECK(mesh.vertices.size() == 6);
	CheckNear(mesh.Position(4), {10, 0, 0});
}

TEST_CASE("glTF vertices repeated for every triangle are stored once, unless morphs may part them")
{
	Model model;
	const int quad = model.Add<float>({0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 0, 0, 1, 1, 0, 0, 1, 0}, 5126, "VEC3");
	model.document["accessors"][quad]["min"] = {0, 0, 0};
	model.document["accessors"][quad]["max"] = {1, 1, 0};
	model.document["meshes"][0]["primitives"][0] = {{"attributes", {{"POSITION", quad}}}};
	Mesh mesh = Read(model.Process());
	CHECK(mesh.vertices.size() == 4);
	REQUIRE(mesh.indices.size() == 6);
	CheckNear(mesh.Position(3), {0, 0, 0});
	CheckNear(mesh.Position(5), {0, 1, 0});

	const int moves = model.Add<float>({0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 1}, 5126, "VEC3");
	model.document["accessors"][moves]["min"] = {0, 0, 0};
	model.document["accessors"][moves]["max"] = {0, 0, 1};
	model.document["meshes"][0]["primitives"][0]["targets"] = {{{"POSITION", moves}}};
	CHECK(Read(model.Process()).vertices.size() == 6);
}

TEST_CASE("A large glTF surface is baked in chunks, unless morphs move it")
{
	constexpr std::uint32_t kCells = 80;
	constexpr std::uint32_t kRow = kCells + 1;
	std::vector<float> positions;
	for (std::uint32_t v = 0; v < kRow * kRow; ++v)
	{
		positions.insert(positions.end(), {static_cast<float>(v % kRow), static_cast<float>(v / kRow), 0.0f});
	}
	std::vector<std::uint32_t> indices;
	for (std::uint32_t cell = 0; cell < kCells * kCells; ++cell)
	{
		const std::uint32_t a = (cell / kCells * kRow) + (cell % kCells);
		indices.insert(indices.end(), {a, a + 1, a + kRow + 1, a, a + kRow + 1, a + kRow});
	}
	Model model;
	const int surface = model.Add<float>(positions, 5126, "VEC3");
	model.document["accessors"][surface]["min"] = {0, 0, 0};
	model.document["accessors"][surface]["max"] = {kCells, kCells, 0};
	const int triangles = model.Add<std::uint32_t>(indices, 5125, "SCALAR");
	// A second, small part checks that each part gets its own chunks and LODs.
	model.document["meshes"][0]["primitives"] = {{{"attributes", {{"POSITION", surface}}}, {"indices", triangles}}, {{"attributes", {{"POSITION", 0}}}, {"indices", 1}}};

	const auto baked = model.Process();
	REQUIRE_MESSAGE(baked.error.empty(), baked.error);
	const auto asset = assets::GltfAsset::LoadFromMemory(baked.meshData, "grid.mesh");
	REQUIRE(asset.has_value());
	REQUIRE(asset->primitives.size() == 2);
	const auto& split = asset->primitives[0];
	CHECK(split.indices.size() == indices.size());
	REQUIRE(split.chunks.size() == 4);
	CHECK(split.lods.empty());
	CHECK(asset->primitives[1].chunks.empty());
	for (const MeshChunk& chunk: split.chunks)
	{
		CHECK(chunk.levels.size() > 1); // a flat grid simplifies well
		for (const MeshLod& level: chunk.levels)
		{
			for (std::uint32_t i = 0; i < level.indexCount; ++i)
			{
				const std::uint32_t vertex = split.lodIndices.at(level.firstIndex - split.indices.size() + i);
				REQUIRE(glm::distance(split.vertices.at(vertex).position, glm::vec3(chunk.sphere)) <= chunk.sphere.w + 0.001f);
			}
		}
	}

	const int moves = model.Add<float>(std::vector<float>(positions.size(), 1.0f), 5126, "VEC3");
	model.document["accessors"][moves]["min"] = {1, 1, 1};
	model.document["accessors"][moves]["max"] = {1, 1, 1};
	model.document["meshes"][0]["primitives"] = {{{"attributes", {{"POSITION", surface}}}, {"indices", triangles}, {"targets", {{{"POSITION", moves}}}}}};
	const auto morphed = model.Process();
	REQUIRE_MESSAGE(morphed.error.empty(), morphed.error);
	const auto face = assets::GltfAsset::LoadFromMemory(morphed.meshData, "face.mesh");
	REQUIRE(face.has_value());
	CHECK(face->primitives[0].chunks.empty());
}

TEST_CASE("Baking keeps an edited image and replaces one nobody touched")
{
	const fs::path root = fs::temp_directory_path() / "aegltf_images";
	fs::remove_all(root);
	fs::create_directories(root / "assets/models");
	const fs::path image = root / "assets/models/textures/hero_embedded_0.png";
	const auto put = [](const fs::path& path, std::span<const std::byte> bytes)
	{ std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())); };
	const auto read = [&]
	{
		std::ifstream in(image, std::ios::binary);
		return std::string{std::istreambuf_iterator<char>(in), {}};
	};
	const auto saveModel = [&](const std::string& base64)
	{
		Model model;
		model.document["images"] = {{{"uri", "data:image/png;base64," + base64}}};
		put(root / "assets/models/hero.glb", model.Glb());
	};
	const auto bake = [&]
	{
		auto result = assetpipeline::BakeAllModels(root);
		CHECK(result.failed == 0);
		return result;
	};

	saveModel("b25l"); // "one"
	CHECK(bake().baked == 1);
	CHECK(read() == "one");

	saveModel("dHdv"); // "two"
	CHECK(bake().warnings.empty());
	CHECK(read() == "two");

	// Publishing bakes first: an edit alone is no reason to bake again.
	put(image, std::as_bytes(std::span("mine", 4)));
	CHECK(bake().upToDate == 1);
	CHECK(read() == "mine");

	// The mesh has to be baked again, and the model's image is still the one that was edited.
	fs::remove(root / "assets/models/hero.mesh");
	auto result = bake();
	CHECK(result.baked == 1);
	CHECK(result.warnings.empty());
	CHECK(read() == "mine");

	// The artist changed the image in the model too, twice.
	for (const char* next: {"b25l", "c2l4"})
	{
		saveModel(next);
		result = bake();
		REQUIRE(result.warnings.size() == 1);
		CHECK(result.warnings[0].find("hero_embedded_0.png") != std::string::npos);
		CHECK(read() == "mine");
	}

	// A fresh checkout has the image but no record of who wrote it.
	fs::remove_all(root / ".aether");
	CHECK(bake().warnings.size() == 1);
	CHECK(read() == "mine");

	fs::remove(image);
	CHECK(bake().baked == 1);
	CHECK(read() == "six");
	CHECK(bake().upToDate == 1);
	fs::remove_all(root);
}

TEST_CASE("Same-named models cannot overwrite each other's clips")
{
	const fs::path root = fs::temp_directory_path() / "aegltf_clips";
	fs::remove_all(root);
	Model model;
	const int times = model.Add<float>({0, 1}, 5126, "SCALAR");
	model.document["accessors"][times]["min"] = {0};
	model.document["accessors"][times]["max"] = {1};
	const int moves = model.Add<float>({0, 0, 0, 1, 0, 0}, 5126, "VEC3");
	model.document["animations"] = {{{"channels", {{{"sampler", 0}, {"target", {{"node", 0}, {"path", "translation"}}}}}}, {"samplers", {{{"input", times}, {"output", moves}}}}}};

	const auto bake = [&](const std::string& folder)
	{
		const fs::path path = root / "assets/models" / folder / "hero.glb";
		fs::create_directories(path.parent_path());
		const auto bytes = model.Glb();
		std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		const auto result = assetpipeline::MeshProcessor::Process(bytes, path, "assets/models/" + folder + "/hero.glb", root);
		REQUIRE_MESSAGE(result.error.empty(), result.error);
		REQUIRE(result.animFiles.size() == 1);
		// The source clip has no name; the loader drops clips that reach it that way.
		BinaryReader reader(result.animFiles[0].second);
		CHECK(reader.Read<AnimHeaderDisk>().nameLen == 1);
		return assetpipeline::WriteBakedOutputs(result, path, root);
	};
	CHECK(bake("a").ok);
	CHECK(bake("b").ok); // the same clip may be shared

	model.document["nodes"][0]["translation"] = {0, 0, 1};
	reinterpret_cast<float*>(model.binary.data() + model.document["bufferViews"][moves]["byteOffset"].get<std::size_t>())[3] = 7.0f;
	const auto clash = bake("c");
	CHECK_FALSE(clash.ok);
	CHECK(clash.error.find("hero.glb") != std::string::npos);
	CHECK_FALSE(fs::exists(root / "assets/models/c/hero.mesh"));
	fs::remove_all(root);
}
