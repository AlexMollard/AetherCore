#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "UnusedAssets.hpp"

using namespace aether::assetpipeline;

namespace
{
	namespace fs = std::filesystem;

	struct Game
	{
		fs::path root = fs::temp_directory_path() / "aepak_unused";
		std::map<std::string, std::string> files;

		explicit Game(std::string_view script = {})
		{
			fs::remove_all(root);
			fs::create_directories(root / "scripts" / "obj");
			std::ofstream(root / "ProjectSettings.toml") << "[app]\nstartupscene = 'Title'\n";
			std::ofstream(root / "scripts" / "Game.cs") << script;
			std::ofstream(root / "scripts" / "obj" / "Old.cs") << "\"leftover\"";
		}

		~Game()
		{
			std::error_code ec;
			fs::remove_all(root, ec);
		}

		[[nodiscard]] std::vector<std::string> Unused() const
		{
			std::vector<PackedFile> packed;
			for (const auto& [path, contents]: files)
			{
				packed.push_back({path, contents.size()});
			}
			std::vector<std::string> out;
			for (const UnusedAsset& asset: FindUnusedAssets(root, packed, [&](std::size_t index)
			{
				const std::string& text = files.at(std::string(packed[index].path));
				std::vector<std::byte> bytes(text.size());
				std::memcpy(bytes.data(), text.data(), text.size());
				return bytes;
			}))
			{
				out.push_back(asset.path);
			}
			std::ranges::sort(out);
			return out;
		}
	};
} // namespace

TEST_CASE("An asset counts as used only when the game can reach it")
{
	Game game("Scene.Load(\"Level\" + n); Audio.Play($\"project://audio/{set}/hit.wav\"); Assets.List(\"project://icons/*.png\"); Load(Root + \"Portrait.png\");");
	game.files = {
	        {"scenes/Title.scene.toml", "[[entities]]\nmodel = 'project://models/Hero.glb'\n[[assets]]\npath = 'project://art/listed.png'\n"},
	        {"scenes/Level1.scene.toml", "prefab = 'Coin'"},
	        {"scenes/Old.scene.toml", "image = 'project://art/old.png'"},
	        {"prefabs/Coin.prefab.toml", "image = '../art/./coin.png'"},
	        {"models/Hero.mesh", std::string("\x17\0Materials\\Skin.material/\0Materials\\Hair.material*\0", 52)},
	        {"models/Materials/Hair.material", "x"},
	        {"models/Materials/Skin.material", std::string("\0\x04\0project://art/skin.png", 25)},
	        {"art/skin.texture", "x"},
	        {"art/coin.texture", "x"},
	        {"art/listed.texture", "x"},
	        {"art/old.texture", "x"},
	        {"art/leftover.texture", "x"},
	        {"audio/stone/hit.wav", "x"},
	        {"icons/a.texture", "x"},
	        {"faces/portrait.texture", "x"},
	        {"fonts/OFL.txt", "x"},
	        {"__aetherpak/manifest.txt", "x"},
	};

	CHECK(game.Unused() == std::vector<std::string>{"art/leftover.texture", "art/listed.texture", "art/old.texture", "scenes/Old.scene.toml"});
}

TEST_CASE("Stray bytes in a used file do not stop the search for unused assets")
{
	Game game;
	game.files = {
	        {"scenes/Title.scene.toml", "map = 'maps/world.tilemap'"},
	        {"maps/world.tilemap", "\xff\xfe./\xc3(/../\x01../../../art/a.png\x01"},
	        {"art/a.texture", "x"},
	        {"art/b.texture", "x"},
	};
	CHECK(game.Unused() == std::vector<std::string>{"art/b.texture"});
}
