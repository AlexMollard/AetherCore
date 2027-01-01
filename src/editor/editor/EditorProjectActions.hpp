#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace aether::app
{
	struct EditorProjectContext;
}

namespace aether::editor
{
	struct EditorProjectActionResult
	{
		bool succeeded = false;
		std::string message;
		std::string remediation; // what to do about a failure; empty on success
		std::filesystem::path outputPath;
		std::filesystem::path reportPath;
		std::filesystem::path executable; // the published game; empty for the web
		std::vector<std::string> warnings;
	};

	struct VisualStudioInstallation
	{
		std::filesystem::path installPath;
		std::string displayName;
		int majorVersion = 0;
		bool supportsDotNet10 = false;
		bool hasDebuggerAutomation = false;
	};

	// Called before each step. Returning false stops there, and leaves the last good build as it was.
	using EditorProjectPublishProgress = std::function<bool(float completion, std::string_view stage)>;

	struct EditorProjectActions
	{
		std::function<void()> openLauncher;
		std::function<void()> reloadProject;
		std::function<EditorProjectActionResult(const app::EditorProjectContext&)> packProject;
		std::function<EditorProjectActionResult(const app::EditorProjectContext&, const EditorProjectPublishProgress&)> publishProject;
		std::function<EditorProjectActionResult(const app::EditorProjectContext&, const EditorProjectPublishProgress&)> publishWebProject;
		std::vector<VisualStudioInstallation> visualStudioInstallations;
		std::function<EditorProjectActionResult(const std::filesystem::path& visualStudioInstall)> debugScripts;
		std::function<EditorProjectActionResult()> rebuildEnginePak;
		std::function<EditorProjectActionResult()> recompileShaders;
	};
} // namespace aether::editor
