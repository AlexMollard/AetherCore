#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace aether::io
{
	class PlatformPaths
	{
	public:
		PlatformPaths() = delete;
		[[nodiscard]] static std::filesystem::path FindExecutable(std::string_view name);

		[[nodiscard]] static std::filesystem::path GetExecutableDir();

		[[nodiscard]] static std::string GetExecutableName();

		// Delivered products (BUILD_PROVENANCE.json or aether-product beside the exe)
		// and AETHER_ISOLATED_PRODUCT=1 ignore developer/environment bundle redirects.
		// A raw development build has no marker and keeps its usual development paths.
		[[nodiscard]] static bool IsIsolatedProduct();
		[[nodiscard]] static bool IsIsolatedProduct(const std::filesystem::path& executableDir, std::string_view forceFlag);

		// A game the publisher made. Its executable carries the game's name, which is what
		// keeps one game's settings and saves apart from another's.
		[[nodiscard]] static bool IsPublishedGame();

		// Established from an explicit --project argument before engine startup;
		// isolated mode never treats inherited project environment as this authority.
		static void SetExplicitProjectDirectory(const std::filesystem::path& directory);
		[[nodiscard]] static std::filesystem::path GetExplicitProjectDirectory();

		// True for a process an automated agent launched: AETHER_AGENT_SESSION is set to a
		// non-empty value other than "0", or an `agent-session` marker file sits next to the
		// executable (agent snapshots carry one). Such a process is muted and, in the editor,
		// neither writes nor offers scene recovery copies: the recovery folder is shared by
		// every editor on the project, so an agent's scratch edits would otherwise overwrite
		// the user's own recovery copy.
		[[nodiscard]] static bool IsAgentSession();

		// Which agent owns this process, for telling agent editors apart on screen:
		// AETHER_AGENT_NAME if set, else <Name> from an enclosing `editor-snap-<Name>`
		// snapshot folder. Empty when unknown or not an agent session.
		[[nodiscard]] static std::string AgentSessionName();

		[[nodiscard]] static std::filesystem::path ResolveToolExecutable(std::string_view envVar, std::string_view devHint, std::string_view fileName);

		// A file or directory the engine SHIPS - scene templates, prefab templates, the
		// managed SDK project. It sits in the source tree during development and inside
		// the executable's own bundle once packaged, and the same lookup has to answer
		// both without the caller knowing which kind of build it is running in.
		//
		// Same three-step policy as ResolveToolExecutable, for the same reason: an
		// environment override first so another checkout can win, then the build-injected
		// source path - absent from a packaged build, and during development the copy that
		// is actually being edited - then the staged copy beside the executable.
		//
		// Unlike ResolveToolExecutable this returns EMPTY when none of the three exist,
		// rather than a path that merely might. A missing template is something the caller
		// has to report ("no template to copy from"); handing back a plausible path only
		// moves the failure somewhere less legible.
		[[nodiscard]] static std::filesystem::path ResolveBundlePath(std::string_view envVar, std::string_view devHint, std::string_view bundleRelative);

		[[nodiscard]] static std::string ReadEnvironmentVariable(std::string_view name);

		// Filesystem paths use the native wide environment on Windows.
		[[nodiscard]] static std::filesystem::path ReadEnvironmentPath(std::string_view name);
		[[nodiscard]] static std::string PathToUtf8(const std::filesystem::path& path);

		// AETHER_USER_DATA_DIR selects an absolute isolated directory, including on
		// Windows. An invalid override disables persistence without using real user data.
		[[nodiscard]] static std::filesystem::path GetUserConfigDir();

		// Empty disables ImGui persistence; never fall back to imgui.ini in CWD.
		[[nodiscard]] static std::filesystem::path ResolveUserUiLayoutPath(const std::filesystem::path& userConfigDir, std::string_view executableName);

		// Where the user's own documents live, for content they author and keep - not the
		// config dir, which is machine state. Used as the default parent for new projects,
		// because the working directory is the engine build tree in a dev build and the
		// (often unwritable) install directory from a shortcut. Empty if undeterminable.
		[[nodiscard]] static std::filesystem::path GetUserDocumentsDir();

		static constexpr std::string_view kAppFolderName = "AetherCore";
	};
} // namespace aether::io
