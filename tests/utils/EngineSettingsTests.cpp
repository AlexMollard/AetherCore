#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <chrono>

#include "io/FileUtil.hpp"
#include "io/PlatformPaths.hpp"
#include "AetherCore.hpp" // ParseWindowMode
#include "utils/EngineSettings.hpp"

using namespace aether;

TEST_CASE("Apply overlays only the keys present in the document") {
    EngineSettings s;
    EngineSettingsIO::Apply("[graphics]\nfxaa = true\n", s);

    CHECK(s.graphics.fxaa == true);
    CHECK(s.graphics.vsync == true);
    CHECK(s.graphics.asyncCompute == true);
    CHECK(s.window.width == 2560);
}

TEST_CASE("Apply merges layers in order: later documents win") {
    EngineSettings s;
    EngineSettingsIO::Apply("[window]\nwidth = 1920\nheight = 1080\n", s);
    EngineSettingsIO::Apply("[window]\nwidth = 3840\n", s);

    CHECK(s.window.width == 3840);
    CHECK(s.window.height == 1080);
}

TEST_CASE("Sanitize resets invalid dimensions to defaults and clamps targetFps") {
    EngineSettings s;
    s.window.width = 0;
    s.window.height = -4;
    s.app.targetFps = -30.0f;

    EngineSettingsIO::Sanitize(s);

    CHECK(s.window.width == 2560);
    CHECK(s.window.height == 1440);
    // Negative is meaningless, and clamps to uncapped rather than to the default.
    CHECK(s.app.targetFps == doctest::Approx(0.0f));
}

TEST_CASE("Serialize round-trips through Apply for every field (no save/load drift)") {
    EngineSettings original;
    original.window.width = 2560;
    original.window.height = 1440;
    original.graphics.vsync = false;
    original.graphics.fxaa = true;
    original.graphics.asyncCompute = false;
    original.app.targetFps = 144.0f;
    original.app.startupScene = "level_two";
    original.app.autoplay = true;

    const std::string toml = EngineSettingsIO::Serialize(original);
    EngineSettings rebuilt;
    EngineSettingsIO::Apply(toml, rebuilt);

    CHECK(rebuilt.window.width == original.window.width);
    CHECK(rebuilt.window.height == original.window.height);
    CHECK(rebuilt.graphics.vsync == original.graphics.vsync);
    CHECK(rebuilt.graphics.fxaa == original.graphics.fxaa);
    CHECK(rebuilt.graphics.asyncCompute == original.graphics.asyncCompute);
    CHECK(rebuilt.app.targetFps == doctest::Approx(original.app.targetFps));
    CHECK(rebuilt.app.startupScene == original.app.startupScene);
    CHECK(rebuilt.app.autoplay == original.app.autoplay);
}

TEST_CASE("SerializeOverrides emits only user-homed keys that differ from the base") {
    EngineSettings base;
    EngineSettings current = base;
    // Both are overrides, but they belong to different files now: renderScale describes
    // this machine, fxaa describes the game. Only the first may enter the per-user file.
    current.graphics.renderScale = 0.5f;
    current.window.width = 3840;
    current.graphics.fxaa = false;

    const std::string toml = EngineSettingsIO::SerializeOverrides(current, base);

    CHECK(toml.find("renderScale") != std::string::npos);
    CHECK(toml.find("width = 3840") != std::string::npos);
    // Project-homed even though it changed: writing it here is what stopped an authored
    // look from ever reaching a published build, which reads shipped+project only.
    CHECK(toml.find("fxaa") == std::string::npos);
    // Unchanged keys must NOT be written, so they keep tracking shipped defaults.
    CHECK(toml.find("vsync") == std::string::npos);
    CHECK(toml.find("height") == std::string::npos);
}

TEST_CASE("SerializeOverrides round-trips: applying the delta onto base reproduces current") {
    EngineSettings base;
    EngineSettings current = base;
    current.graphics.vsync = false;
    current.graphics.renderScale = 0.75f;
    current.window.width = 3440;
    current.window.height = 1440;
    current.app.targetFps = 120.0f;
    // Project-homed, so none of these belong in the per-user delta.
    current.graphics.fxaa = true;
    current.app.startupScene = "arena";
    current.app.autoplay = true;

    const std::string delta = EngineSettingsIO::SerializeOverrides(current, base);

    EngineSettings rebuilt = base;
    EngineSettingsIO::Apply(delta, rebuilt);

    CHECK(rebuilt.graphics.vsync == current.graphics.vsync);
    CHECK(rebuilt.graphics.renderScale == doctest::Approx(current.graphics.renderScale));
    CHECK(rebuilt.window.width == current.window.width);
    CHECK(rebuilt.window.height == current.window.height);
    CHECK(rebuilt.app.targetFps == doctest::Approx(current.app.targetFps));
    // Every USER-homed field round-trips. The project-homed ones deliberately do not: they
    // are project data and never enter the per-user layer, which is what lets a published
    // build - which reads shipped+project and ignores the user file - see them at all.
    CHECK(rebuilt.graphics.fxaa == base.graphics.fxaa);
    CHECK(rebuilt.app.startupScene == base.app.startupScene);
    CHECK(rebuilt.app.autoplay == base.app.autoplay);
}

TEST_CASE("SerializeOverrides with no changes writes no key lines") {
    EngineSettings base;
    EngineSettings current = base;

    const std::string toml = EngineSettingsIO::SerializeOverrides(current, base);

    CHECK(toml.find('[') == std::string::npos);
}

TEST_CASE("Full cascade: user value overrides shipped which overrides compiled default") {
    EngineSettings s;
    CHECK(s.graphics.vsync == true);

    EngineSettingsIO::Apply("[graphics]\nvsync = false\n", s);
    CHECK(s.graphics.vsync == false);

    EngineSettingsIO::Apply("[graphics]\nvsync = true\n", s);
    CHECK(s.graphics.vsync == true);
}

TEST_CASE("imguiViewports defaults on and round-trips through Apply") {
    EngineSettings s;
    CHECK(s.graphics.imguiViewports == true);

    EngineSettingsIO::Apply("[graphics]\nimguiViewports = false\n", s);
    CHECK(s.graphics.imguiViewports == false);

    const std::string toml = EngineSettingsIO::Serialize(s);
    EngineSettings rebuilt;
    EngineSettingsIO::Apply(toml, rebuilt);
    CHECK(rebuilt.graphics.imguiViewports == false);
}

TEST_CASE("uiScale defaults to 1 and Sanitize clamps to [0.5, 3.0]") {
    EngineSettings s;
    CHECK(s.graphics.uiScale == doctest::Approx(1.0f));

    EngineSettingsIO::Apply("[graphics]\nuiScale = 2.0\n", s);
    CHECK(s.graphics.uiScale == doctest::Approx(2.0f));

    s.graphics.uiScale = 10.0f;
    EngineSettingsIO::Sanitize(s);
    CHECK(s.graphics.uiScale == doctest::Approx(3.0f));

    s.graphics.uiScale = 0.1f;
    EngineSettingsIO::Sanitize(s);
    CHECK(s.graphics.uiScale == doctest::Approx(0.5f));
}

TEST_CASE("SerializeOverrides never writes the startup scene into the per-user file") {
    EngineSettings base;
    EngineSettings current = base;
    current.app.startupScene = "Title";
    current.graphics.renderScale = 0.5f;

    const std::string toml = EngineSettingsIO::SerializeOverrides(current, base);

    // The startup scene is project data: it belongs in ProjectSettings.toml so it reaches
    // published builds and every machine. A per-user copy would boot the right scene on
    // the machine that set it and an empty world everywhere else.
    CHECK(toml.find("startupScene") == std::string::npos);
    CHECK(toml.find("Title") == std::string::npos);
    // Something unrelated still has to come through, or the check above would pass
    // just as well on an empty document. It has to be a USER-homed key: an authored one
    // like fxaa is now excluded from this file for the same reason the startup scene is.
    CHECK(toml.find("renderScale") != std::string::npos);
}

TEST_CASE("A user-layer document cannot set the startup scene") {
    EngineSettings s;
    s.app.startupScene = "Title";

    EngineSettingsIO::Apply("[app]\nstartupScene = \"Stale\"\n[graphics]\nfxaa = true\n", s, SettingsScope::UserOverridable);

    // A stale machine-local override must never mask what the project says.
    CHECK(s.app.startupScene == "Title");
    CHECK(s.graphics.fxaa == true);
}

TEST_CASE("Project and shipped layers still set the startup scene") {
    EngineSettings s;
    EngineSettingsIO::Apply("[app]\nstartupscene = \"Arena\"\n", s);

    CHECK(s.app.startupScene == "Arena");
}

TEST_CASE("LoadLayered applies the project file as a layer and includes it in base") {
    const auto projectPath =
        std::filesystem::temp_directory_path() / "aethercore_projectsettings_xyztest.toml";
    REQUIRE(io::file_util::WriteText(projectPath, "[window]\nwidth = 1600\n[graphics]\nvsync = false\n").has_value());

    // Use shipped/user filenames that will NOT resolve on disk, so only compiled
    const auto loaded = EngineSettingsIO::LoadLayered(
        "nonexistent_shipped_xyztest.toml", projectPath, "nonexistent_user_xyztest.toml");

    CHECK(loaded.values.window.width == 1600);
    CHECK(loaded.base.window.width == 1600);
    CHECK(loaded.values.graphics.vsync == false);
    CHECK(loaded.values.window.height == 1440);

    std::error_code ec;
    std::filesystem::remove(projectPath, ec);
}

TEST_CASE("Startup settings load and diagnostics preserve Unicode package paths")
{
	auto root = std::filesystem::temp_directory_path() / std::filesystem::path(u8"aether-settings-\u03a9-\u5305-");
	root += std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
	struct Cleanup
	{
		std::filesystem::path root;
		~Cleanup() { std::error_code ec; std::filesystem::remove_all(root, ec); }
	} cleanup{root};
	const auto shipped = root / "data/config/EngineSettings.toml";
	REQUIRE(io::file_util::CreateDirectories(shipped.parent_path()));
	REQUIRE(io::file_util::WriteText(shipped, "[window]\nwidth = 1820\n"));
	const auto utf8 = io::PlatformPaths::PathToUtf8(shipped);
	CHECK(EngineSettingsIO::ResolvePath(utf8) == shipped);
	LoadedEngineSettings loaded;
	CHECK_NOTHROW(loaded = EngineSettingsIO::LoadLayered(utf8, {}, "nonexistent_user_unicode_test.toml"));
	CHECK(loaded.shipped.window.width == 1820);
	CHECK(loaded.values.window.width == 1820);
	// The missing-shipped-file diagnostic must also preserve the same native path.
	CHECK_NOTHROW(EngineSettingsIO::LoadLayered(io::PlatformPaths::PathToUtf8(root / "missing.toml"), {}, "nonexistent_user_unicode_test.toml"));
}

// MAILBOX does not block the producer, so an uncapped loop renders as fast as the hardware
// allows - measured at 3700 fps on a 2D game presenting 60. That is handled by the DEFAULT
// cap rather than by rewriting the value: an explicit 0 means uncapped and is honoured, which
// is the contract every other setting keeps and what the advertised minimum promises.
TEST_CASE("The default frame cap keeps the low-latency present mode off a melted GPU") {
    const EngineSettings settings;

    CHECK(settings.graphics.lowLatencyPresent);
    CHECK(settings.app.targetFps == doctest::Approx(kDefaultTargetFps));
}

TEST_CASE("An explicit uncapped frame rate is honoured, not rewritten") {
    EngineSettings settings;
    settings.graphics.vsync = true;
    settings.graphics.lowLatencyPresent = true;
    settings.app.targetFps = 0.0f;

    EngineSettingsIO::Sanitize(settings);

    CHECK(settings.app.targetFps == doctest::Approx(0.0f));
}

TEST_CASE("An explicit frame cap survives the low-latency present mode") {
    EngineSettings settings;
    settings.graphics.vsync = true;
    settings.graphics.lowLatencyPresent = true;
    settings.app.targetFps = 240.0f;

    EngineSettingsIO::Sanitize(settings);

    CHECK(settings.app.targetFps == doctest::Approx(240.0f));
}

// FIFO already blocks on the vsync, so an uncapped loop there is self-limiting and must be
// left alone - a cap would be a behaviour change for every existing project.
TEST_CASE("The default present mode is left uncapped") {
    EngineSettings settings;
    settings.graphics.vsync = true;
    settings.graphics.lowLatencyPresent = false;
    settings.app.targetFps = 0.0f;

    EngineSettingsIO::Sanitize(settings);

    CHECK(settings.app.targetFps == doctest::Approx(0.0f));
}

TEST_CASE("Producer run-ahead is clamped to the resource slots that exist") {
    EngineSettings settings;

    settings.graphics.framesInFlight = 0;
    EngineSettingsIO::Sanitize(settings);
    CHECK(settings.graphics.framesInFlight == 1);

    settings.graphics.framesInFlight = 99;
    EngineSettingsIO::Sanitize(settings);
    CHECK(settings.graphics.framesInFlight == 3);
}

// Render scale goes BOTH ways: below 1 to render small and upscale for performance, above
// 1 to render large and downsample, which is supersampling. It used to be capped at 1, so
// the only antialiasing a shipped game could reach was FXAA - the editor viewport had been
// getting supersampling for free the whole time by rendering at window resolution into a
// smaller panel.
TEST_CASE("Render scale allows supersampling as well as downscaling") {
    EngineSettings s;

    s.graphics.renderScale = 2.0f;
    EngineSettingsIO::Sanitize(s);
    CHECK(s.graphics.renderScale == doctest::Approx(2.0f));

    s.graphics.renderScale = 1.5f;
    EngineSettingsIO::Sanitize(s);
    CHECK(s.graphics.renderScale == doctest::Approx(1.5f));

    // Still bounded at both ends: 4x the pixels is the most this will hand out, and a
    // scale small enough to be unreadable is not a performance option.
    s.graphics.renderScale = 9.0f;
    EngineSettingsIO::Sanitize(s);
    CHECK(s.graphics.renderScale == doctest::Approx(2.0f));

    s.graphics.renderScale = 0.01f;
    EngineSettingsIO::Sanitize(s);
    CHECK(s.graphics.renderScale == doctest::Approx(0.25f));

    // The metadata drives the settings UI, so a value the loader accepts must be one the
    // slider can reach.
    const aether::SettingInfo& info = SettingMetadata("graphics.renderScale");
    CHECK(info.maxValue == doctest::Approx(2.0));
    CHECK(info.minValue == doctest::Approx(0.25));
}

// A typo must not hand someone an undecorated window covering their screen.
TEST_CASE("An unrecognised window mode falls back to windowed") {
    CHECK(ParseWindowMode("borderless") == Window::Mode::Borderless);
    CHECK(ParseWindowMode("fullscreen") == Window::Mode::Fullscreen);
    CHECK(ParseWindowMode("windowed") == Window::Mode::Windowed);
    CHECK(ParseWindowMode("Borderless") == Window::Mode::Windowed); // case-sensitive by design
    CHECK(ParseWindowMode("") == Window::Mode::Windowed);
    CHECK(ParseWindowMode("bordrless") == Window::Mode::Windowed);
}

// The two directions are written separately, so they can disagree: a mode that formats to
// a string the parser does not recognise would silently save as "windowed" and undo the
// user's choice on the next launch. Round-tripping every mode is what stops that.
TEST_CASE("Every window mode survives a round trip through its name") {
    for (const Window::Mode mode: {Window::Mode::Windowed, Window::Mode::Borderless, Window::Mode::Fullscreen})
    {
        CHECK(ParseWindowMode(WindowModeToString(mode)) == mode);
    }

    // And the names are the ones the settings UI offers, not a private spelling.
    const aether::SettingInfo& info = SettingMetadata("window.mode");
    for (const Window::Mode mode: {Window::Mode::Windowed, Window::Mode::Borderless, Window::Mode::Fullscreen})
    {
        CHECK(std::ranges::find(info.choices, WindowModeToString(mode)) != info.choices.end());
    }
}

// Setting a value by key, from text, is what a control endpoint and a config importer both
// need: they have a string and no idea whether the key holds a bool, an int, a float or a
// string. The metadata already declares the closed sets and the ranges, so honouring them
// here is what stops a value the loader would reject from being stored and saved.
TEST_CASE("Setting a value by key parses, validates and clamps") {
    EngineSettings s;

    SUBCASE("each type parses from its text form") {
        CHECK(SetSettingValueFromString(s, "graphics.vsync", "false"));
        CHECK(s.graphics.vsync == false);
        CHECK(SetSettingValueFromString(s, "graphics.vsync", "1"));
        CHECK(s.graphics.vsync == true);

        CHECK(SetSettingValueFromString(s, "window.width", "1920"));
        CHECK(s.window.width == 1920);

        CHECK(SetSettingValueFromString(s, "graphics.renderScale", "0.5"));
        CHECK(s.graphics.renderScale == doctest::Approx(0.5f));

        CHECK(SetSettingValueFromString(s, "window.mode", "borderless"));
        CHECK(s.window.mode == "borderless");
    }

    SUBCASE("a value outside a closed set is refused, leaving the old one") {
        REQUIRE(SetSettingValueFromString(s, "window.mode", "fullscreen"));
        CHECK_FALSE(SetSettingValueFromString(s, "window.mode", "nonsense"));
        CHECK(s.window.mode == "fullscreen");
    }

    SUBCASE("a number outside its range is clamped, as the loader would clamp it") {
        CHECK(SetSettingValueFromString(s, "graphics.renderScale", "9.0"));
        CHECK(s.graphics.renderScale == doctest::Approx(2.0f));
        CHECK(SetSettingValueFromString(s, "graphics.renderScale", "0.01"));
        CHECK(s.graphics.renderScale == doctest::Approx(0.25f));
    }

    SUBCASE("text that is not a number at all is refused") {
        const int before = s.window.width;
        CHECK_FALSE(SetSettingValueFromString(s, "window.width", "wide"));
        CHECK(s.window.width == before);
    }

    SUBCASE("an unknown key is refused") {
        CHECK_FALSE(SetSettingValueFromString(s, "graphics.notAThing", "1"));
    }
}

TEST_CASE("Reading a value by key round-trips through its text form") {
    EngineSettings s;
    REQUIRE(SetSettingValueFromString(s, "window.mode", "borderless"));
    REQUIRE(SetSettingValueFromString(s, "graphics.vsync", "false"));

    std::string text;
    REQUIRE(GetSettingValueAsString(s, "window.mode", text));
    CHECK(text == "borderless");
    REQUIRE(GetSettingValueAsString(s, "graphics.vsync", text));
    CHECK(text == "false");

    CHECK_FALSE(GetSettingValueAsString(s, "graphics.notAThing", text));

    // Whatever the reader prints, the writer must accept - otherwise a value cannot survive
    // being shown and set back, which is exactly what a settings UI does.
    EngineSettings target;
    ForEachSettingField(s,
            [&](std::string_view key, const auto&)
            {
                std::string value;
                REQUIRE(GetSettingValueAsString(s, key, value));
                CHECK(SetSettingValueFromString(target, key, value));
            });
}

namespace
{
	// A project file holds far more than settings, and the writer has to preserve all of it.
	// These fixtures stand in for that: a name, paths, an existing graphics key.
	std::filesystem::path WriteTempProject(const std::string& name, const std::string& body)
	{
		const auto path = std::filesystem::temp_directory_path() / ("aether_projsettings_" + name + ".toml");
		REQUIRE(aether::io::file_util::WriteText(path, body).has_value());
		return path;
	}
} // namespace

TEST_CASE("SaveProjectOverrides writes authored keys and leaves the rest of the project alone") {
	const auto path = WriteTempProject("basic", R"([project]
name = "Demo"

[paths]
scenes = "scenes"

[graphics]
fxaa = false
)");

	EngineSettings shippedBase;
	EngineSettings current = shippedBase;
	current.graphics.gradeSaturation = 0.25f; // authored: belongs to the project
	current.graphics.renderScale = 0.5f;      // machine-local: must NOT go here

	std::string error;
	CHECK(EngineSettingsIO::SaveProjectOverrides(current, shippedBase, path, error));
	CHECK(error.empty());

	const auto text = aether::io::file_util::ReadText(path);
	REQUIRE(text.has_value());

	CHECK(text->find("gradesaturation") != std::string::npos);
	// A machine's own settings never enter a file that ships.
	CHECK(text->find("renderscale") == std::string::npos);
	// Everything the project already said about itself survives the merge.
	CHECK(text->find("Demo") != std::string::npos);
	CHECK(text->find("scenes") != std::string::npos);

	std::error_code ec;
	std::filesystem::remove(path, ec);
}

TEST_CASE("SaveProjectOverrides drops a key that is back at the engine default") {
	const auto path = WriteTempProject("revert", R"([graphics]
gradesaturation = 0.25

[project]
name = "Demo"
)");

	EngineSettings shippedBase;
	EngineSettings current = shippedBase; // saturation back at its default

	std::string error;
	CHECK(EngineSettingsIO::SaveProjectOverrides(current, shippedBase, path, error));

	const auto text = aether::io::file_util::ReadText(path);
	REQUIRE(text.has_value());
	// Reverting a setting removes it rather than pinning the default, so the project keeps
	// tracking the engine instead of freezing today's value forever.
	CHECK(text->find("gradesaturation") == std::string::npos);
	CHECK(text->find("Demo") != std::string::npos);

	std::error_code ec;
	std::filesystem::remove(path, ec);
}

TEST_CASE("SaveProjectOverrides leaves an unchanged project file exactly as written") {
	const std::string body = "# Mine.\r\n\r\n[graphics]\r\nfxaa = true # pinned\r\nbloomStrength = 1\r\n\r\n[network]\r\n# rendezvoushost = \"later\"\r\n";
	const auto path = WriteTempProject("untouched", body);
	EngineSettings shippedBase;
	EngineSettings current = shippedBase;
	EngineSettingsIO::Apply(body, current);
	shippedBase.graphics.fxaa = current.graphics.fxaa; // written out although it is the default

	std::string error;
	REQUIRE(EngineSettingsIO::SaveProjectOverrides(current, shippedBase, path, error));
	CHECK(aether::io::file_util::ReadText(path).value() == body);

	std::error_code ec;
	std::filesystem::remove(path, ec);
}

TEST_CASE("SaveProjectOverrides changes only the lines whose settings changed") {
	const auto path = WriteTempProject("comments",
	        "# Caf\xC3\xA9 notes.\n[project]\nname = \"D\xC3\xA9mo\"\n\n# Look.\n[graphics]\nbloomStrength = 0.5 # soft\n# Gone soon.\ngradesaturation = 0.25\n\n[network]\n# later\n");
	EngineSettings shippedBase;
	EngineSettings current = shippedBase;
	current.graphics.bloomStrength = 0.75f;
	current.graphics.filmGrain = 0.125f;
	current.cursor.custom = !shippedBase.cursor.custom;

	std::string error;
	REQUIRE(EngineSettingsIO::SaveProjectOverrides(current, shippedBase, path, error));
	const std::string custom = current.cursor.custom ? "true" : "false";
	CHECK(aether::io::file_util::ReadText(path).value()
	        == "# Caf\xC3\xA9 notes.\n[project]\nname = \"D\xC3\xA9mo\"\n\n# Look.\n[graphics]\nbloomStrength = 0.75 # soft\n# Gone soon.\nfilmgrain = 0.125\n\n[network]\n# later\n\n[cursor]\ncustom = "
	                + custom + "\n");

	std::error_code ec;
	std::filesystem::remove(path, ec);
}

TEST_CASE("SaveProjectOverrides refuses to overwrite a project file it cannot parse") {
	const auto path = WriteTempProject("broken", R"([project
name = oops
)");

	EngineSettings shippedBase;
	EngineSettings current = shippedBase;
	current.graphics.gradeSaturation = 0.25f;

	std::string error;
	// Refusing is the whole point: writing would replace a project's paths, name and startup
	// scene with a couple of graphics keys because the file happened to be malformed.
	CHECK(EngineSettingsIO::SaveProjectOverrides(current, shippedBase, path, error) == false);
	CHECK(!error.empty());

	const auto text = aether::io::file_util::ReadText(path);
	REQUIRE(text.has_value());
	CHECK(text->find("oops") != std::string::npos);

	std::error_code ec;
	std::filesystem::remove(path, ec);
}

// The relay carries a player's game traffic through a third party, unlike the one-shot
// STUN lookup, so it must never be on by anything a project ships - only a deliberate
// choice by whoever configures the engine. See docs/multiplayer-relay.md.
TEST_CASE("TURN relay fields default to empty and off; STUN keeps a usable public default") {
    const EngineSettings s;

    CHECK(s.network.turnHost.empty());
    CHECK(s.network.turnUsername.empty());
    CHECK(s.network.turnPassword.empty());
    CHECK(s.network.allowRelay == false);

    CHECK_FALSE(s.network.stunHost.empty());
    CHECK(s.network.stunPort == 19302);
}

TEST_CASE("Relay settings round-trip through Serialize/Apply like every other field") {
    EngineSettings original;
    original.network.stunHost = "stun.example.com";
    original.network.stunPort = 3478;
    original.network.turnHost = "turn.example.com";
    original.network.turnPort = 3479;
    original.network.turnUsername = "player1";
    original.network.turnPassword = "s3cret";
    original.network.allowRelay = true;

    const std::string toml = EngineSettingsIO::Serialize(original);
    EngineSettings rebuilt;
    EngineSettingsIO::Apply(toml, rebuilt);

    CHECK(rebuilt.network.stunHost == original.network.stunHost);
    CHECK(rebuilt.network.stunPort == original.network.stunPort);
    CHECK(rebuilt.network.turnHost == original.network.turnHost);
    CHECK(rebuilt.network.turnPort == original.network.turnPort);
    CHECK(rebuilt.network.turnUsername == original.network.turnUsername);
    CHECK(rebuilt.network.turnPassword == original.network.turnPassword);
    CHECK(rebuilt.network.allowRelay == original.network.allowRelay);
}

// Relay config describes the machine running the engine - a player's own coturn box or a
// friend's - not the game project, so (unlike app.startupScene) a per-user layer must be
// able to set it.
TEST_CASE("A user-layer document can set the TURN relay, unlike project-only keys") {
    EngineSettings s;

    EngineSettingsIO::Apply("[network]\nturnHost = \"turn.example.com\"\nturnPort = 3478\nturnUsername = \"me\"\nturnPassword = \"pw\"\nallowRelay = true\n", s, SettingsScope::UserOverridable);

    CHECK(s.network.turnHost == "turn.example.com");
    CHECK(s.network.turnPort == 3478);
    CHECK(s.network.turnUsername == "me");
    CHECK(s.network.turnPassword == "pw");
    CHECK(s.network.allowRelay == true);

    // And it lands in the per-user override file, alongside the other machine-local keys.
    EngineSettings base;
    const std::string overrides = EngineSettingsIO::SerializeOverrides(s, base);
    CHECK(overrides.find("turnHost") != std::string::npos);
    CHECK(overrides.find("allowRelay") != std::string::npos);
}
