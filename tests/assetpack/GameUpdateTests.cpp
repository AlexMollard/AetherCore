#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "AssetPipeline.hpp"
#include "GameUpdate.hpp"
#include "io/PakBackend.hpp"

using namespace aether;

namespace
{
	namespace fs = std::filesystem;
	using Files = std::map<std::string, std::string>;

	struct Releases
	{
		fs::path root = fs::temp_directory_path() / "aepak_update";

		Releases()
		{
			fs::remove_all(root);
			fs::create_directories(root);
		}

		~Releases()
		{
			std::error_code ec;
			fs::remove_all(root, ec);
		}

		fs::path Publish(const std::string& name, const Files& packed, const Files& loose = {}) const
		{
			const fs::path source = root / (name + "-source");
			for (const auto& [path, contents]: packed)
			{
				Put(source / path, contents);
			}
			const fs::path game = root / name;
			fs::create_directories(game / "data");
			REQUIRE(assetpipeline::PackDirectory(source, game / "data/project.pak", {}).ok);
			fs::remove(game / "data/project.pak.manifest");
			fs::remove(game / "data/project.pak.log");
			for (const auto& [path, contents]: loose)
			{
				Put(game / path, contents);
			}
			return game;
		}

		static void Put(const fs::path& path, const std::string& contents)
		{
			fs::create_directories(path.parent_path());
			std::ofstream(path, std::ios::binary) << contents;
		}

		static std::string Get(const fs::path& path)
		{
			std::ifstream in(path, std::ios::binary);
			return {std::istreambuf_iterator<char>(in), {}};
		}

		// What a player does with an update.
		static void Install(const fs::path& update, const fs::path& game)
		{
			fs::copy(update, game, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
		}
	};

	std::string Read(const io::PakBackend& pak, const std::string& path)
	{
		const auto bytes = pak.Read(path);
		return bytes ? std::string(reinterpret_cast<const char*>(bytes->data()), bytes->size()) : "<missing>";
	}

	void CheckSameGame(const fs::path& updated, const fs::path& published)
	{
		const io::PakBackend left(updated / "data/project.pak");
		const io::PakBackend right(published / "data/project.pak");
		const auto names = left.Glob("**/*", {});
		const auto expected = right.Glob("**/*", {});
		REQUIRE(names.has_value());
		REQUIRE(expected.has_value());
		CHECK(*names == *expected);
		for (const std::string& name: *expected)
		{
			CAPTURE(name);
			CHECK(Read(left, name) == Read(right, name));
			CHECK(left.ContentStamp(name) == right.ContentStamp(name));
		}
	}
} // namespace

TEST_CASE("An update turns every earlier release into the new one")
{
	const Releases games;
	const std::string big(200'000, 'b');
	const fs::path first = games.Publish("1.0", {{"same.txt", big}, {"changed.txt", "one"}, {"Spelling.txt", "s"}, {"old/gone.txt", "gone"}}, {{"Game.exe", "exe 1"}, {"data/engine.dll", "dll"}});
	const fs::path second = games.Publish("1.1", {{"same.txt", big}, {"changed.txt", "two"}, {"Spelling.txt", "s"}, {"only-in-1.1.txt", "x"}}, {{"Game.exe", "exe 2"}, {"data/engine.dll", "dll"}});
	const fs::path third = games.Publish("1.2", {{"same.txt", big}, {"changed.txt", "three"}, {"spelling.txt", "s"}, {"empty.txt", ""}, {"new/a.txt", "twin"}, {"new/b.txt", "twin"}}, {{"Game.exe", "exe 1"}, {"data/engine.dll", "dll"}, {"publish-report.txt", "r"}});

	const fs::path toSecond = games.root / "update-1.1";
	REQUIRE(assetpipeline::MakeGameUpdate(second, toSecond, std::vector{first}).ok);
	const fs::path toThird = games.root / "update-1.2";
	const auto update = assetpipeline::MakeGameUpdate(third, toThird, std::vector{first, second});
	REQUIRE_MESSAGE(update.ok, update.message);

	CHECK_FALSE(fs::exists(toThird / "data/project.pak"));
	CHECK_FALSE(fs::exists(toThird / "data/engine.dll"));
	CHECK_FALSE(fs::exists(toThird / "publish-report.txt"));
	CHECK(fs::exists(toThird / "Game.exe")); // the same as in 1.0, but not as in 1.1

	const fs::path skipped = games.root / "player-who-skipped-1.1";
	fs::copy(first, skipped, fs::copy_options::recursive);
	Releases::Install(toThird, skipped);
	CheckSameGame(skipped, third);

	const fs::path updated = games.root / "player-with-every-update";
	fs::copy(first, updated, fs::copy_options::recursive);
	Releases::Install(toSecond, updated);
	CheckSameGame(updated, second);
	Releases::Install(toThird, updated);
	CheckSameGame(updated, third);
	CHECK(Releases::Get(updated / "Game.exe") == "exe 1");

	const io::PakBackend pak(updated / "data/project.pak");
	CHECK_FALSE(pak.Exists("old/gone.txt"));
	CHECK_FALSE(pak.Exists("old"));
	CHECK(pak.Exists("new"));
}

TEST_CASE("A patch for another release is left out")
{
	const Releases games;
	const fs::path first = games.Publish("1.0", {{"a.txt", "one"}});
	const fs::path second = games.Publish("1.1", {{"a.txt", "two"}});
	const fs::path update = games.root / "update";
	REQUIRE(assetpipeline::MakeGameUpdate(second, update, std::vector{first}).ok);

	const fs::path other = games.Publish("2.0", {{"a.txt", "three"}});
	Releases::Install(update, other);
	CHECK(Read(io::PakBackend(other / "data/project.pak"), "a.txt") == "three");
}

TEST_CASE("A damaged patch is an error, never the old file")
{
	const Releases games;
	const fs::path first = games.Publish("1.0", {{"a.txt", "one"}});
	const fs::path second = games.Publish("1.1", {{"a.txt", "two"}});
	const fs::path update = games.root / "update";
	REQUIRE(assetpipeline::MakeGameUpdate(second, update, std::vector{first}).ok);
	Releases::Install(update, first);

	const fs::path patch = first / "data/project.patch.pak";
	const std::string good = Releases::Get(patch);
	std::string bad = good;
	bad[bad.rfind("two")] ^= 1;
	Releases::Put(patch, bad);
	CHECK(Read(io::PakBackend(first / "data/project.pak"), "a.txt") == "<missing>");

	Releases::Put(patch, good.substr(0, good.size() - 1));
	CHECK_THROWS(io::PakBackend(first / "data/project.pak"));
}

TEST_CASE("An update is refused where it would damage something")
{
	const Releases games;
	const fs::path first = games.Publish("1.0", {{"a.txt", "one"}});
	const fs::path second = games.Publish("1.1", {{"a.txt", "two"}});
	const std::vector releases{first};

	CHECK_FALSE(assetpipeline::MakeGameUpdate(second, second / "update", releases).ok);
	CHECK_FALSE(assetpipeline::MakeGameUpdate(second, first, releases).ok);
	CHECK_FALSE(assetpipeline::MakeGameUpdate(games.root / "nothing", games.root / "update", releases).ok);
	CHECK_FALSE(assetpipeline::MakeGameUpdate(second, games.root / "update", {}).ok);

	Releases::Put(games.root / "used/keep.txt", "mine");
	CHECK_FALSE(assetpipeline::MakeGameUpdate(second, games.root / "used", releases).ok);
	CHECK(Releases::Get(games.root / "used/keep.txt") == "mine");
}
