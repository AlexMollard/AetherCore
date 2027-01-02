#include <doctest/doctest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "AssetPipeline.hpp"
#include "DDSFormat.hpp"
#include "io/PakBackend.hpp"

using namespace aether;

namespace
{
	namespace fs = std::filesystem;

	void Write(const fs::path& path, std::string_view contents)
	{
		fs::create_directories(path.parent_path());
		std::ofstream(path, std::ios::binary).write(contents.data(), static_cast<std::streamsize>(contents.size()));
	}

	void WriteImage(const fs::path& path)
	{
		constexpr unsigned char kBmp[] = {
			'B', 'M', 62, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0,
			40, 0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0, 1, 0, 24, 0,
			0, 0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
			0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 255, 0, 0
		};
		Write(path, {reinterpret_cast<const char*>(kBmp), sizeof(kBmp)});
	}

	fs::path Project(std::string_view tag)
	{
		const fs::path root = fs::temp_directory_path() / ("aepak_usage_" + std::string(tag));
		fs::remove_all(root);
		for (const char* name: {"Hero", "bumps", "shared", "unused"})
		{
			WriteImage(root / "assets/textures" / (std::string(name) + ".bmp"));
		}
		return root;
	}

	io::PakBackend Pack(const fs::path& root)
	{
		const fs::path pak = root.string() + ".pak";
		const auto result = assetpipeline::PackDirectory(root, pak, {});
		REQUIRE_MESSAGE(result.ok, result.message);
		return io::PakBackend(pak);
	}

	bool HasDataCopy(const io::PakBackend& pak, const std::string& name)
	{
		return pak.Exists("assets/textures/" + name + ".linear.texture");
	}

	std::uint32_t Format(const io::PakBackend& pak, const std::string& name)
	{
		const auto bytes = pak.Read("assets/textures/" + name + ".texture");
		REQUIRE(bytes.has_value());
		constexpr std::size_t kOffset = sizeof(std::uint32_t) + sizeof(assetpipeline::DDSHeader);
		REQUIRE(bytes->size() >= kOffset + sizeof(assetpipeline::DDSHeaderDXT10));
		assetpipeline::DDSHeaderDXT10 header{};
		std::memcpy(&header, bytes->data() + kOffset, sizeof(header));
		return header.dxgiFormat;
	}
} // namespace

TEST_CASE("A pak keeps only the image versions its scenes and materials read")
{
	const auto root = Project("roles");
	Write(root / "assets/scenes/a.toml",
	      "[material]\n"
	      "albedo = \"project://assets/textures/hero.bmp\"\n"
	      "normal = \"../textures/bumps.bmp\"\n"
	      "occlusion_tex = \"assets/textures/shared.bmp\"\n"
	      "[sprite]\n"
	      "texture = \"project://assets/textures/shared.bmp\"\n"
	      // Listing a file is not reading it.
	      "[[assets]]\n"
	      "path = \"project://assets/textures/bumps.bmp\"\n"
	      "[[assets]]\n"
	      "path = \"project://assets/textures/unused.bmp\"\n");
	const auto pak = Pack(root);

	CHECK_FALSE(HasDataCopy(pak, "hero"));
	CHECK(Format(pak, "hero") == assetpipeline::DXGI_FORMAT_BC7_UNORM_SRGB);
	// Read as data only: the data version ships, under the name everything falls back to.
	CHECK_FALSE(HasDataCopy(pak, "bumps"));
	CHECK(Format(pak, "bumps") == assetpipeline::DXGI_FORMAT_BC7_UNORM);
	CHECK(HasDataCopy(pak, "shared"));
	CHECK(Format(pak, "shared") == assetpipeline::DXGI_FORMAT_BC7_UNORM_SRGB);
	// Nothing names it, so a script may ask for it either way.
	CHECK(HasDataCopy(pak, "unused"));
}

TEST_CASE("A pak keeps every image version when a file cannot be understood")
{
	const auto root = Project("unclear");
	Write(root / "assets/scenes/a.toml", "[material]\nalbedo = \"project://assets/textures/hero.bmp\"\n");
	SUBCASE("broken TOML")
	{
		Write(root / "assets/scenes/b.toml", "[material\n");
	}
	SUBCASE("unknown asset id")
	{
		Write(root / "assets/scenes/b.toml", "[material]\nnormal = \"uid://0123456789abcdef\"\n");
	}
	CHECK(HasDataCopy(Pack(root), "hero"));
}
