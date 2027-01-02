#pragma once

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aether::scripting
{
	struct DotNetRuntimePaths;
}

namespace aether::editor
{
	// What broke, and what to do about it. Kept separate so the UI can show the fix without
	// the user having to infer it from the failure text.
	struct PublishIssue
	{
		std::string message;
		std::string remediation;
	};

	// Preserve distribution terms and exact bundled dependency notices during publish.
	[[nodiscard]] std::optional<PublishIssue> StagePublishedNotices(const std::filesystem::path& bundleDir, const std::filesystem::path& packageDir);
	[[nodiscard]] std::optional<PublishIssue> VerifyBundledManagedRuntime(const std::filesystem::path& bundleDir);

	// Whether a C# game can be given its own .NET: the one bundled with this editor, or else
	// the installed one this process is running on.
	[[nodiscard]] std::optional<PublishIssue> VerifyManagedRuntimeSource(const std::filesystem::path& bundleDir, const scripting::DotNetRuntimePaths& running);

	// Copies just the runtime in use into the package's dotnet folder, with its licence terms.
	[[nodiscard]] std::optional<PublishIssue> StageInstalledManagedRuntime(const scripting::DotNetRuntimePaths& running, const std::filesystem::path& packageDir);

	// The DLLs the executable needs to start, directly or through each other, that are neither
	// beside it nor part of Windows. Always empty on other platforms.
	[[nodiscard]] std::expected<std::vector<std::string>, PublishIssue> MissingRuntimeLibraries(const std::filesystem::path& executable);

	// Puts those DLLs beside the executable, from the copies installed on this PC. An installed
	// editor already carries them; one run from a build tree does not.
	[[nodiscard]] std::optional<PublishIssue> StageRuntimeLibraries(const std::filesystem::path& executable);

	// Build leftovers that are safe to delete from a package (the prune step removes them).
	[[nodiscard]] bool IsPrunablePublishedFile(const std::filesystem::path& path);

	// Source and project files that must never ship (verification rejects them).
	[[nodiscard]] bool IsForbiddenPublishedFile(const std::filesystem::path& path);

	// Aftermath is dev-only and Velopack updates the Launcher; a shipped runtime loads neither.
	[[nodiscard]] bool IsEditorOnlyRuntimeFile(const std::filesystem::path& path);

	// Packer sidecars have no runtime purpose and leak dev paths.
	[[nodiscard]] bool IsPakSidecarFile(const std::filesystem::path& path);

	// The different errors in a start check's output. A script that fails every frame repeats
	// its error each time, and the stack lines under it are in the start log.
	[[nodiscard]] std::vector<std::string> DistinctStartProblems(const std::string& text);

	// Every invariant a published package must satisfy. Returns nullopt when the package is
	// good. This always runs - a package that fails it is a failed publish, not a warning.
	[[nodiscard]] std::optional<PublishIssue> VerifyPublishedPackage(const std::filesystem::path& packageDir, std::string_view runtimeExeName);
} // namespace aether::editor
