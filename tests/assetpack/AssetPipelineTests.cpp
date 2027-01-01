#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "AssetPipeline.hpp"
#include "PakWriter.hpp"
#include "assets/TileMapAsset.hpp"
#include "io/PakBackend.hpp"

using namespace aether;

namespace
{
	std::filesystem::path MakeTempDir(const std::string& tag)
	{
		const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("aepak_test_" + tag);
		std::filesystem::remove_all(dir);
		std::filesystem::create_directories(dir);
		return dir;
	}

	void WriteFile(const std::filesystem::path& path, const std::string& contents)
	{
		std::filesystem::create_directories(path.parent_path());
		std::ofstream out(path, std::ios::binary);
		out << contents;
	}
}

TEST_CASE("PackProject ships tilemap .tiles assets with their current on-disk bytes")
{
	// Regression guard for the tilemap-publish bug: the pack must include the .tiles
	// asset and ship exactly what is on disk (which the save/publish flush writes).
	const std::filesystem::path projectRoot = MakeTempDir("proj_tiles");
	WriteFile(projectRoot / "ProjectSettings.toml", "[project]\nversion = 1\nname = \"Test\"\n");

	aether::TileMapAsset map;
	map.layers.emplace_back();
	map.SetCell(0, {3, 4}, aether::tilecell::Make(0));
	const std::filesystem::path tilesPath = projectRoot / "assets" / "tiles" / "level.atlm";
	std::filesystem::create_directories(tilesPath.parent_path());
	REQUIRE(map.Save(tilesPath).has_value());

	const std::filesystem::path pak = std::filesystem::temp_directory_path() / "aepak_test_tiles.pak";
	std::filesystem::remove(pak);
	const assetpipeline::PackResult result = assetpipeline::PackProject(projectRoot, pak, {.projectLayout = true});
	REQUIRE(result.ok);

	io::PakBackend backend(pak);
	REQUIRE(backend.Exists("assets/tiles/level.atlm"));

	const auto packed = backend.Read("assets/tiles/level.atlm");
	REQUIRE(packed.has_value());
	std::ifstream in(tilesPath, std::ios::binary);
	const std::vector<char> onDisk((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	REQUIRE(packed->size() == onDisk.size());
	CHECK(std::equal(onDisk.begin(), onDisk.end(), reinterpret_cast<const char*>(packed->data())));
}

TEST_CASE("PackDirectory round-trips plain files through PakBackend")
{
	const std::filesystem::path src = MakeTempDir("roundtrip_src");
	WriteFile(src / "hello.txt", "hello world");
	WriteFile(src / "nested" / "data.bytes", std::string(4096, 'x'));

	const std::filesystem::path pak = std::filesystem::temp_directory_path() / "aepak_test_roundtrip.pak";
	std::filesystem::remove(pak);

	const assetpipeline::PackResult result = assetpipeline::PackDirectory(src, pak, {});
	REQUIRE(result.ok);
	CHECK(std::filesystem::exists(pak));

	io::PakBackend backend(pak);
	CHECK(backend.Exists("hello.txt"));
	CHECK(backend.Exists("nested/data.bytes"));

	const auto bytes = backend.Read("hello.txt");
	REQUIRE(bytes.has_value());
	const std::string text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
	CHECK(text == "hello world");
}

TEST_CASE("A published pack leaves the developer's own project files out")
{
	const std::filesystem::path src = MakeTempDir("private_src");
	for (const char* name: {".mcp.json", ".gitignore", "CLAUDE.md", "AetherGame.slnx", ".claude/settings.json", "tests/coin.json", "tools/make.py"})
	{
		WriteFile(src / name, "private");
	}
	for (const char* name: {"assets/data/tests/level.json", "assets/story.md", "levels.json"})
	{
		WriteFile(src / name, "shipped");
	}
	assetpipeline::PakWriter writer(/*compressionLevel=*/0);
	writer.AddDirectory(src);
	CHECK(writer.FileCount() == 3);
}

TEST_CASE("PakWriter::AddDirectoryAs packs a directory's files under a virtual prefix")
{
	const std::filesystem::path shaderDir = MakeTempDir("adddiras_shaders");
	WriteFile(shaderDir / "testcustom.spv", "fake-spirv-bytes");
	WriteFile(shaderDir / "nested" / "other.spv", "fake-spirv-bytes-2");
	WriteFile(shaderDir / "testcustom.slangc.log", "slangc build log, must not ship");

	assetpipeline::PakWriter writer(/*compressionLevel=*/0);
	writer.AddDirectoryAs(shaderDir, "shaders");
	CHECK(writer.FileCount() == 2);

	const std::filesystem::path pak = std::filesystem::temp_directory_path() / "aepak_test_adddiras.pak";
	std::filesystem::remove(pak);
	REQUIRE(writer.Write(pak));

	io::PakBackend backend(pak);
	CHECK(backend.Exists("shaders/testcustom.spv"));
	CHECK(backend.Exists("shaders/nested/other.spv"));
	CHECK_FALSE(backend.Exists("testcustom.spv"));
	CHECK_FALSE(backend.Exists("shaders/testcustom.slangc.log"));

	const auto bytes = backend.Read("shaders/testcustom.spv");
	REQUIRE(bytes.has_value());
	const std::string text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
	CHECK(text == "fake-spirv-bytes");
}

TEST_CASE("PackProject with shaderSpirvDir packs compiled shaders into the same pak's shaders/ prefix, excluding .slang sources")
{
	const std::filesystem::path projectRoot = MakeTempDir("shaderpack_project");
	WriteFile(projectRoot / "ProjectSettings.toml", "[project]\nversion = 1\nname = \"Test\"\n");
	WriteFile(projectRoot / "assets" / "shaders" / "testcustom.slang", "// slang source, should not be packed");
	WriteFile(projectRoot / "assets" / "readme.txt", "regular project asset");

	const std::filesystem::path shaderSpirvDir = MakeTempDir("shaderpack_spirv");
	WriteFile(shaderSpirvDir / "testcustom.spv", "compiled-spirv-bytes");

	const std::filesystem::path pak = std::filesystem::temp_directory_path() / "aepak_test_shaderpack.pak";
	std::filesystem::remove(pak);

	const assetpipeline::PackResult result = assetpipeline::PackProject(projectRoot, pak, {.projectLayout = true, .shaderSpirvDir = shaderSpirvDir});
	REQUIRE(result.ok);

	io::PakBackend backend(pak);
	CHECK(backend.Exists("shaders/testcustom.spv"));
	CHECK(backend.Exists("assets/readme.txt"));
	CHECK_FALSE(backend.Exists("assets/shaders/testcustom.slang"));

	const auto bytes = backend.Read("shaders/testcustom.spv");
	REQUIRE(bytes.has_value());
	const std::string text(reinterpret_cast<const char*>(bytes->data()), bytes->size());
	CHECK(text == "compiled-spirv-bytes");
}

namespace
{
	std::string PackedText(const std::filesystem::path& pak, const std::string& path)
	{
		const auto bytes = io::PakBackend(pak).Read(path);
		return bytes ? std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size()) : std::string("<missing>");
	}

	// A 64x64 one-colour BMP: its texture compresses to almost nothing.
	std::string FlatBmp()
	{
		std::string bmp(54 + 64 * 64 * 3, '\x40');
		const std::uint32_t header[] = {static_cast<std::uint32_t>(bmp.size()), 0, 54, 40, 64, 64, 1 | (24 << 16), 0, 0, 0, 0, 0, 0};
		bmp.replace(0, 2, "BM");
		std::memcpy(bmp.data() + 2, header, sizeof(header));
		return bmp;
	}
}

TEST_CASE("A failed pack names the files at fault and never passes for a finished one")
{
	const auto src = MakeTempDir("failed_src");
	const auto pak = MakeTempDir("failed_out") / "game.pak";
	WriteFile(src / "story.txt", "old");
	REQUIRE(assetpipeline::PackDirectory(src, pak, {}).ok);

	WriteFile(src / "story.txt", "new");
	WriteFile(src / "art/broken.png", "not an image");
	WriteFile(src / "art/photo.webp", "not supported");
	WriteFile(src / "rock.material/properties.toml", "[material\n");
	const auto failed = assetpipeline::PackDirectory(src, pak, {});
	CHECK_FALSE(failed.ok);
	CHECK(failed.message.find("art/broken.png: ") != std::string::npos);
	CHECK(failed.message.find("art/photo.webp: WebP") != std::string::npos);
	CHECK(failed.message.find("rock.material/properties.toml: TOML error on line 1") != std::string::npos);
	CHECK(PackedText(pak, "story.txt") == "old");

	std::filesystem::remove_all(src / "art");
	std::filesystem::remove_all(src / "rock.material");
	REQUIRE(assetpipeline::PackDirectory(src, pak, {}).ok);
	CHECK(PackedText(pak, "story.txt") == "new");
}

TEST_CASE("An incremental pack notices a new size, a new time and a new compression level")
{
	const auto src = MakeTempDir("fresh_src");
	const auto pak = MakeTempDir("fresh_out") / "game.pak";
	const auto file = src / "story.txt";
	WriteFile(file, "aaaa");
	const auto time = std::filesystem::last_write_time(file);
	REQUIRE(assetpipeline::PackDirectory(src, pak, {}).ok);

	WriteFile(file, "bbbbb");
	std::filesystem::last_write_time(file, time);
	REQUIRE(assetpipeline::PackDirectory(src, pak, {}).ok);
	CHECK(PackedText(pak, "story.txt") == "bbbbb");

	WriteFile(file, "ccccc");
	std::filesystem::last_write_time(file, time + std::chrono::milliseconds(1));
	REQUIRE(assetpipeline::PackDirectory(src, pak, {}).ok);
	CHECK(PackedText(pak, "story.txt") == "ccccc");

	const auto packedAt = std::filesystem::last_write_time(pak);
	std::filesystem::last_write_time(pak, packedAt - std::chrono::hours(1));
	REQUIRE(assetpipeline::PackDirectory(src, pak, {}).ok);
	CHECK(std::filesystem::last_write_time(pak) < packedAt);
	REQUIRE(assetpipeline::PackDirectory(src, pak, {.compressionLevel = 9}).ok);
	CHECK(std::filesystem::last_write_time(pak) >= packedAt);
}

TEST_CASE("Desktop textures are compressed inside the pak")
{
	const auto src = MakeTempDir("texture_src");
	const auto pak = MakeTempDir("texture_out") / "game.pak";
	const std::string bmp = FlatBmp();
	WriteFile(src / "flat.png", bmp); // the decoder goes by content, the packer's old shortcut by extension
	REQUIRE(assetpipeline::PackDirectory(src, pak, {}).ok);
	const auto texture = io::PakBackend(pak).Read("flat.texture");
	REQUIRE(texture.has_value());
	CHECK(texture->size() > 4096);
	CHECK(std::filesystem::file_size(pak) < texture->size());
}

TEST_CASE("A pack keeps a game's own .bin files and leaves out its own output and outdated scene cooks")
{
	const auto src = MakeTempDir("bins_src");
	const auto pak = src / "out/game.pak";
	WriteFile(src / "data/levels.bin", "levels");
	for (const char* name: {"fresh", "stale"})
	{
		WriteFile(src / "scenes" / (std::string(name) + ".scene.toml"), "source");
		WriteFile(src / "scenes" / (std::string(name) + ".scene.bin"), "cooked");
	}
	const auto now = std::filesystem::last_write_time(src / "data/levels.bin");
	std::filesystem::last_write_time(src / "scenes/fresh.scene.toml", now - std::chrono::hours(1));
	std::filesystem::last_write_time(src / "scenes/stale.scene.bin", now - std::chrono::hours(1));
	for (int pass = 0; pass < 2; ++pass)
	{
		REQUIRE(assetpipeline::PackDirectory(src, pak, {.compressionLevel = pass}).ok);
		const io::PakBackend backend(pak);
		CHECK(backend.Exists("data/levels.bin"));
		CHECK(backend.Exists("scenes/fresh.scene.bin"));
		CHECK_FALSE(backend.Exists("scenes/stale.scene.bin"));
		CHECK(backend.Exists("scenes/stale.scene.toml"));
		CHECK_FALSE(backend.Exists("out/game.pak"));
		CHECK_FALSE(backend.Exists("out/game.pak.manifest"));
		CHECK_FALSE(backend.Exists("out/game.pak.log"));
	}
}

TEST_CASE("A pak can be written to a bare file name")
{
	const auto src = MakeTempDir("bare_src");
	const auto out = MakeTempDir("bare_out");
	WriteFile(src / "story.txt", "text");
	const auto previous = std::filesystem::current_path();
	std::filesystem::current_path(out);
	const auto result = assetpipeline::PackDirectory(src, "game.pak", {});
	std::filesystem::current_path(previous);
	CHECK(result.ok);
	CHECK(std::filesystem::exists(out / "game.pak"));
}

TEST_CASE("PackProject fails cleanly when the descriptor is missing")
{
	const std::filesystem::path src = MakeTempDir("noproj");
	WriteFile(src / "a.txt", "a");

	const std::filesystem::path pak = std::filesystem::temp_directory_path() / "aepak_test_noproj.pak";
	const assetpipeline::PackResult result = assetpipeline::PackProject(src, pak, {.projectLayout = true});
	CHECK_FALSE(result.ok);
	CHECK(result.message.find("descriptor is missing") != std::string::npos);
}
