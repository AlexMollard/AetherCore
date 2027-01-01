#include <doctest/doctest.h>

#include <filesystem>
#include <string>

#include "editor/EditorProjectContext.hpp"
#include "editor/publish/PublishIcon.hpp"
#include "editor/publish/PublishPlan.hpp"

using namespace aether;

namespace
{
	app::EditorProjectContext MakeProject(const std::string& name)
	{
		app::EditorProjectContext project;
		project.root = std::filesystem::path("D:/work") / name;
		project.name = name;
		project.projectFile = project.root / "ProjectSettings.toml";
		project.scenesDir = project.root / "scenes";
		project.scriptsDir = project.root / "scripts";
		project.loaded = true;
		return project;
	}

	editor::PublishEnvironment MakeEnv()
	{
		editor::PublishEnvironment env;
		env.bundleDir = "D:/build/src/app/Debug";
		env.runtimeExeName = "AetherGame.exe";
		env.platformName = "Windows";
		env.configName = "Debug";
		env.shippableConfig = false;
		return env;
	}
} // namespace

TEST_CASE("MakePublishPlan derives the output directory from the project and platform") {
    const editor::PublishPlan plan = editor::MakePublishPlan(MakeProject("Whisper"), MakeEnv());

    CHECK(plan.outputDir == std::filesystem::path("D:/work/Whisper/Builds/Windows/Whisper"));
    CHECK(plan.productName == "Whisper");
    CHECK(plan.bundleExeName == "AetherGame.exe");
    CHECK(plan.runtimeExeName == "Whisper.exe");
    CHECK(plan.bundleDir == std::filesystem::path("D:/build/src/app/Debug"));
}

TEST_CASE("MakePublishPlan sanitises a project name that is not a valid path segment") {
    const editor::PublishPlan plan = editor::MakePublishPlan(MakeProject("My: Game?/v2"), MakeEnv());

    CHECK(plan.productName == "My_ Game__v2");
    CHECK(plan.outputDir.filename() == "My_ Game__v2");
    CHECK(plan.title == "My: Game?/v2");
    CHECK(editor::MakePublishPlan(MakeProject("Mr. Gap"), MakeEnv()).runtimeExeName == "Mr. Gap.exe");
}

TEST_CASE("ResizeIcon averages colour by opacity") {
    // Left half opaque red, right half transparent green: the green must not show.
    const std::vector<std::uint8_t> picture{255, 0, 0, 255, 0, 255, 0, 0, 255, 0, 0, 255, 0, 255, 0, 0};

    CHECK(editor::ResizeIcon(picture, 2, 1) == std::vector<std::uint8_t>{255, 0, 0, 127});
    CHECK(editor::ResizeIcon(picture, 2, 2) == std::vector<std::uint8_t>{255, 0, 0, 255, 0, 0, 0, 0, 255, 0, 0, 255, 0, 0, 0, 0});
    CHECK(editor::ResizeIcon(picture, 2, 4).size() == 4 * 4 * 4);
}

TEST_CASE("MakePublishPlan falls back when the project name is empty or all separators") {
    app::EditorProjectContext project = MakeProject("Whisper");
    project.name = "///";

    const editor::PublishPlan plan = editor::MakePublishPlan(project, MakeEnv());

    CHECK(plan.productName == "AetherGame");
}

TEST_CASE("MakePublishPlan carries the build configuration through for labelling") {
    editor::PublishEnvironment env = MakeEnv();
    env.configName = "Release";
    env.shippableConfig = true;

    const editor::PublishPlan plan = editor::MakePublishPlan(MakeProject("Whisper"), env);

    CHECK(plan.configName == "Release");
    CHECK(plan.shippableConfig);
}

TEST_CASE("SanitizePublishSegment strips trailing dots and spaces that Windows rejects") {
    CHECK(editor::SanitizePublishSegment("Game. ", "fallback") == "Game");
    CHECK(editor::SanitizePublishSegment("   ", "fallback") == "fallback");
}

TEST_CASE("Web publish target is independent of the editor host and config") {
    const auto plan = editor::MakePublishPlan(MakeProject("BrowserGame"), MakeEnv(), editor::PublishTarget::Web);
    CHECK(plan.target == editor::PublishTarget::Web);
    CHECK(plan.profile == "webgpu-2d-v1");
    CHECK(plan.platformName == "Web");
    CHECK(plan.configName == "Release");
    CHECK(plan.outputDir == std::filesystem::path("D:/work/BrowserGame/Builds/Web/BrowserGame"));
}
