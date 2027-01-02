#include <doctest/doctest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "KenneyImport.hpp"

using namespace aether::assetpipeline;
namespace fs = std::filesystem;

namespace
{
	void WriteText(const fs::path& path, const std::string& text)
	{
		fs::create_directories(path.parent_path());
		std::ofstream(path, std::ios::binary) << text;
	}

	std::string ReadText(const fs::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
	}

	void Append(std::string& out, std::uint32_t value, int bytes)
	{
		for (int i = 0; i < bytes; ++i)
		{
			out += static_cast<char>((value >> (8 * i)) & 0xFFu);
		}
	}

	std::uint32_t Crc32(const std::string& data)
	{
		std::uint32_t crc = 0xFFFFFFFFu;
		for (const char c: data)
		{
			crc ^= static_cast<std::uint8_t>(c);
			for (int bit = 0; bit < 8; ++bit)
			{
				crc = (crc >> 1) ^ ((crc & 1u) != 0u ? 0xEDB88320u : 0u);
			}
		}
		return ~crc;
	}

	// An uncompressed zip, enough for tar to read.
	std::string MakeZip(const std::vector<std::pair<std::string, std::string>>& files)
	{
		std::string out;
		std::string directory;
		for (const auto& [name, data]: files)
		{
			std::string common;
			Append(common, 20, 2);
			Append(common, 0, 8);
			Append(common, Crc32(data), 4);
			Append(common, static_cast<std::uint32_t>(data.size()), 4);
			Append(common, static_cast<std::uint32_t>(data.size()), 4);
			Append(common, static_cast<std::uint32_t>(name.size()), 2);
			Append(common, 0, 2);
			const auto offset = static_cast<std::uint32_t>(out.size());
			out += "PK\x03\x04" + common + name + data;
			directory += "PK\x01\x02";
			Append(directory, 20, 2);
			directory += common;
			Append(directory, 0, 2);
			Append(directory, 0, 2);
			Append(directory, 0, 2);
			Append(directory, 0, 4);
			Append(directory, offset, 4);
			directory += name;
		}
		const auto start = static_cast<std::uint32_t>(out.size());
		out += directory + "PK\x05\x06";
		Append(out, 0, 4);
		Append(out, static_cast<std::uint32_t>(files.size()), 2);
		Append(out, static_cast<std::uint32_t>(files.size()), 2);
		Append(out, static_cast<std::uint32_t>(directory.size()), 4);
		Append(out, start, 4);
		Append(out, 0, 2);
		return out;
	}

	std::string MakeGlb(const std::string& imageUri, float size = 1.0f)
	{
		const std::array<float, 9> positions{0, 0, 0, size, 0, 0, 0, size, 0};
		std::string bin(reinterpret_cast<const char*>(positions.data()), sizeof(positions));
		for (const std::uint32_t index: {0u, 1u, 2u})
		{
			Append(bin, index, 4);
		}
		const std::string extent = std::to_string(size);
		std::string json = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
		                   R"("meshes":[{"primitives":[{"attributes":{"POSITION":0},"indices":1,"material":0}]}],)"
		                   R"("materials":[{"name":"colormap","pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}],)"
		                   R"("textures":[{"source":0}],"images":[{"uri":")" +
		                   imageUri + R"("}],"buffers":[{"byteLength":48}],"bufferViews":[{"buffer":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":12}],)"
		                   R"("accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[)" +
		                   extent + "," + extent + R"(,0]},{"bufferView":1,"componentType":5125,"count":3,"type":"SCALAR"}]})";
		json.resize((json.size() + 3) / 4 * 4, ' ');
		std::string out = "glTF";
		Append(out, 2, 4);
		Append(out, static_cast<std::uint32_t>(12 + 8 + json.size() + 8 + bin.size()), 4);
		Append(out, static_cast<std::uint32_t>(json.size()), 4);
		out += "JSON" + json;
		Append(out, static_cast<std::uint32_t>(bin.size()), 4);
		out += std::string("BIN\0", 4) + bin;
		return out;
	}

	constexpr const char* kCatalog = "// PropDef[] is described here { not a list }\r\n"
	                                 "public static class PropSpawner\r\n"
	                                 "{\r\n"
	                                 "    public static readonly PropDef[] Catalog =\r\n"
	                                 "    {\r\n"
	                                 "        new(\"Brace }; prop\", Size: 1f), // closes } early?\r\n"
	                                 "        new(\"Last\", Size: 1f)\r\n"
	                                 "    };\r\n"
	                                 "    static void Later() { }\r\n"
	                                 "}\r\n";

	struct Fixture
	{
		fs::path root;
		kenney::ImportRequest request;

		explicit Fixture(const std::string& tag)
		      : root(fs::temp_directory_path() / ("aekenney test & " + tag))
		{
			fs::remove_all(root);
			WriteText(root / "project/ProjectSettings.toml", "[project]\n");
			WriteText(root / "project/scripts/PropSpawner.cs", kCatalog);
			WriteText(root / "project/assets/CREDITS.md", "# Credits\r\n\r\n## Kenney \xE2\x80\x94 Test Kit Extra (v1)\r\n- Files used:\r\n  - `other.glb`\r\n");
			WriteText(root / "cache/test-kit-1.0.zip", MakeZip({
			                                                   {"Models/box.glb", MakeGlb("Textures/colormap.png")},
			                                                   {"Models/big.glb", MakeGlb("Textures/colormap.png", 2.0f)},
			                                                   {"Models/escape.glb", MakeGlb("../../../../outside.png")},
			                                                   {"Models/lost.glb", MakeGlb("Textures/missing.png")},
			                                                   {"Models/broken.glb", "glTF but not really"},
			                                                   {"Models/Textures/colormap.png", "picture"},
			                                                   {"Fonts/broken.ttf", "not a font"},
			                                           }));
			request.pack = {.slug = "test-kit", .name = "Test Kit", .version = "1.0", .pageUrl = "https://example.invalid", .zipUrl = "https://example.invalid/kit.zip", .modelDir = "Models", .license = "CC0", .licenseUrl = "https://example.invalid", .author = "Kenney"};
			request.zipMemberPath = "Models/box.glb";
			request.projectRoot = root / "project";
			request.cacheDir = root / "cache";
			request.category = "Props";
			request.propName = "Box";
			request.displayName = "Box";
			request.mass = 2.0f;
		}
		~Fixture()
		{
			std::error_code ec;
			fs::remove_all(root, ec);
		}
		Fixture(const Fixture&) = delete;
		Fixture& operator=(const Fixture&) = delete;

		[[nodiscard]] std::string Catalog() const { return ReadText(request.projectRoot / "scripts/PropSpawner.cs"); }
		[[nodiscard]] std::string Credits() const { return ReadText(request.projectRoot / "assets/CREDITS.md"); }
		[[nodiscard]] bool CacheIsClean() const { return std::distance(fs::directory_iterator(request.cacheDir), {}) == 1; }
	};

	bool OnlyCrlf(const std::string& text)
	{
		for (std::size_t i = 0; i < text.size(); ++i)
		{
			if (text[i] == '\n' && (i == 0 || text[i - 1] != '\r'))
			{
				return false;
			}
		}
		return true;
	}
} // namespace

TEST_CASE("Kenney import adds a model once and keeps the files it edits valid")
{
	Fixture fixture("once");
	fixture.request.displayName = "Say \"hi\" \\ there";
	const auto first = kenney::ImportModel(fixture.request);
	REQUIRE_MESSAGE(first.ok, first.error);
	CHECK(first.bakedNow);
	CHECK(fs::exists(fixture.request.projectRoot / "assets/models/Props/Box.mesh"));
	CHECK(ReadText(fixture.request.projectRoot / "assets/models/Props/Textures/colormap.png") == "picture");

	const std::string catalog = fixture.Catalog();
	CHECK(first.catalogAppended);
	CHECK(OnlyCrlf(catalog));
	CHECK(catalog.find("new(\"Say \\\"hi\\\" \\\\ there\"") != std::string::npos);
	CHECK(catalog.find("new(\"Last\", Size: 1f),\r\n") != std::string::npos);
	CHECK(catalog.find("Props/Box.glb") < catalog.find("static void Later"));
	CHECK(catalog.find("Props/Box.glb") > catalog.find("\"Last\""));

	const std::string credits = fixture.Credits();
	CHECK(OnlyCrlf(credits));
	CHECK(credits.find("Test Kit (v1.0)") != std::string::npos);

	const auto second = kenney::ImportModel(fixture.request);
	REQUIRE_MESSAGE(second.ok, second.error);
	CHECK(second.modelAlreadyPresent);
	CHECK(second.textureAlreadyPresent);
	CHECK_FALSE(second.bakedNow);
	CHECK(fixture.Catalog() == catalog);
	CHECK(fixture.Credits() == credits);

	fixture.request.zipMemberPath = "Models/big.glb";
	fixture.request.propName = "Big";
	REQUIRE(kenney::ImportModel(fixture.request).ok);
	const std::string both = fixture.Credits();
	CHECK(OnlyCrlf(both));
	CHECK(both.find("big.glb") > both.find("box.glb"));
	CHECK(both.find("Test Kit (v1.0)") == both.rfind("Test Kit (v1.0)"));
	CHECK(fixture.CacheIsClean());
}

TEST_CASE("Kenney import refuses names and paths that leave the project")
{
	Fixture fixture("escape");
	const auto refused = [&](auto change)
	{
		kenney::ImportRequest request = fixture.request;
		change(request);
		const auto result = kenney::ImportModel(request);
		CHECK_FALSE(result.ok);
		CHECK_FALSE(result.error.empty());
	};
	for (const char* name: {"..", "../Box", "a\\b", "C:Box", "Box.", " Box", "Box\" & calc & \"", "Box`", "a\nb"})
	{
		CAPTURE(name);
		refused([&](auto& request) { request.propName = name; });
		refused([&](auto& request) { request.category = name; });
	}
	refused([](auto& request) { request.category = "Props/../.."; });
	refused([](auto& request) { request.category = "/Props"; });
	refused([](auto& request) { request.displayName = "two\nlines"; });
	refused([](auto& request) { request.mass = std::numeric_limits<float>::quiet_NaN(); });
	refused([](auto& request) { request.mass = -1.0f; });
	refused([](auto& request) { request.zipMemberPath = "../box.glb"; });
	refused([](auto& request) { request.zipMemberPath = "-C.glb"; });
	refused([](auto& request) { request.zipMemberPath = "Models/escape.glb"; });
	refused([](auto& request) { request.pack.version = "../../1.0"; });
	refused([&](auto& request) { request.projectRoot = fixture.root / "cache"; });

	CHECK_FALSE(fs::exists(fixture.request.projectRoot / "assets/models"));
	CHECK(fixture.Catalog() == kCatalog);
	CHECK(fixture.CacheIsClean());
}

TEST_CASE("A failed Kenney import leaves no files behind and never replaces another model")
{
	Fixture fixture("failed");
	const fs::path models = fixture.request.projectRoot / "assets/models/Props";
	for (const char* member: {"Models/lost.glb", "Models/broken.glb", "Models/absent.glb"})
	{
		CAPTURE(member);
		fixture.request.zipMemberPath = member;
		CHECK_FALSE(kenney::ImportModel(fixture.request).ok);
		CHECK_FALSE(fs::exists(models / "Box.glb"));
	}
	fixture.request.zipMemberPath = "Models/box.glb";

	// A model cut short by a crash must not be taken for the real one.
	WriteText(models / "Box.glb", "glTF");
	CHECK_FALSE(kenney::ImportModel(fixture.request).ok);
	CHECK(ReadText(models / "Box.glb") == "glTF");
	CHECK_FALSE(fs::exists(models / "Textures/colormap.png"));
	fs::remove(models / "Box.glb");

	WriteText(models / "Textures/colormap.png", "another picture");
	CHECK_FALSE(kenney::ImportModel(fixture.request).ok);
	CHECK(ReadText(models / "Textures/colormap.png") == "another picture");
	CHECK_FALSE(fs::exists(models / "Box.glb"));
	fs::remove(models / "Textures/colormap.png");

	// A stale bake is redone even though its .mesh exists.
	WriteText(models / "Box.mesh", "old");
	const auto result = kenney::ImportModel(fixture.request);
	REQUIRE_MESSAGE(result.ok, result.error);
	CHECK(result.bakedNow);
	CHECK(ReadText(models / "Box.mesh") != "old");
}

TEST_CASE("A Kenney font that cannot be baked is not added to the project")
{
	Fixture fixture("font");
	kenney::FontImportRequest request;
	request.pack = fixture.request.pack;
	request.projectRoot = fixture.request.projectRoot;
	request.cacheDir = fixture.request.cacheDir;
	request.zipMemberPath = "Fonts/broken.ttf";
	request.fontName = "Icons";
	CHECK_FALSE(kenney::ImportFont(request).ok);
	request.fontName = "../Icons";
	CHECK_FALSE(kenney::ImportFont(request).ok);
	CHECK_FALSE(fs::exists(fixture.request.projectRoot / "assets/fonts"));
	CHECK(fixture.CacheIsClean());
}

TEST_CASE("Kenney import says so when it cannot register a prop")
{
	Fixture fixture("no-catalog");
	WriteText(fixture.request.projectRoot / "scripts/PropSpawner.cs", "class PropSpawner { }\n");
	const auto result = kenney::ImportModel(fixture.request);
	REQUIRE_MESSAGE(result.ok, result.error);
	CHECK_FALSE(result.catalogAppended);
	CHECK_FALSE(result.warnings.empty());
	CHECK(fixture.Catalog() == "class PropSpawner { }\n");
}
