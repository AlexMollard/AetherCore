#include "editor/publish/PublishVerify.hpp"

#include <algorithm>
#include <cctype>
#include <exception>
#include <initializer_list>
#include <sstream>
#include <system_error>
#include <vector>

#include "io/FileUtil.hpp"
#include "ProjectScripting.hpp"
#include "RuntimeProjectSettings.hpp"
#include "io/PakBackend.hpp"
#include "scene/SceneSerializer.hpp"
#include "scripting/DotNetHost.hpp"
#include "utils/EngineSettings.hpp"
#include "utils/LogCategory.hpp"
#include "utils/Logger.hpp"

#ifdef _WIN32
#	ifndef WIN32_LEAN_AND_MEAN
#		define WIN32_LEAN_AND_MEAN
#	endif
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	include <Windows.h>
#endif

namespace aether::editor
{
	namespace
	{
		std::string LowerAscii(std::string value)
		{
			std::ranges::transform(value, value.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return value;
		}

		std::string EditorExecutableName()
		{
#ifdef AETHER_EDITOR_EXE_NAME
			return AETHER_EDITOR_EXE_NAME;
#elif defined(_WIN32)
			return "Editor.exe";
#else
			return "Editor";
#endif
		}

		std::vector<std::filesystem::path> RequiredGameplayFiles(app::GameplayLanguage language)
		{
			if (language == app::GameplayLanguage::Rust)
			{
				return {app::ResolveRuntimeGameplayModule({}, language)};
			}
			return {
			        "data/scripts/managed/AetherCore.dll",
			        "data/scripts/managed/AetherCore.Interop.dll",
			        "data/scripts/managed/AetherCore.Interop.deps.json",
			        "data/scripts/managed/AetherCore.Interop.runtimeconfig.json",
			        "data/scripts/managed/AetherGame.dll",
			        "data/scripts/managed/AetherGame.deps.json",
			};
		}

#ifdef _WIN32
		std::filesystem::path SystemDirectory()
		{
			wchar_t directory[MAX_PATH]{};
			const UINT written = GetSystemDirectoryW(directory, MAX_PATH);
			return written < MAX_PATH ? std::filesystem::path(directory) : std::filesystem::path{};
		}

		// The Visual C++ runtime installs into System32 too, but it does not come with Windows.
		// The "1" keeps out Windows' own msvcp60.dll and msvcp_win.dll.
		bool IsVisualCppRuntime(const std::string& lowerName)
		{
			return lowerName == "ucrtbased.dll" || std::ranges::any_of(std::initializer_list<std::string_view>{"concrt1", "msvcp1", "vccorlib1", "vcomp1", "vcruntime1"}, [&](const std::string_view prefix) { return lowerName.starts_with(prefix); });
		}

		// Load-time imports only: a delay-loaded DLL is not needed to start.
		std::optional<std::vector<std::string>> ImportedLibraries(const std::filesystem::path& binary)
		{
			auto path = std::filesystem::absolute(binary);
			const HMODULE module = LoadLibraryExW(path.make_preferred().c_str(), nullptr, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
			if (module == nullptr)
			{
				return std::nullopt;
			}
			// Windows marks a module mapped this way in the low bits of its handle.
			const auto* base = reinterpret_cast<const std::byte*>(reinterpret_cast<std::uintptr_t>(module) & ~std::uintptr_t{3});
			const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
			std::optional<std::vector<std::string>> names;
			if (headers->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
			{
				names.emplace();
				if (const DWORD imports = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress; imports != 0)
				{
					for (const auto* entry = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + imports); entry->Name != 0; ++entry)
					{
						names->emplace_back(reinterpret_cast<const char*>(base + entry->Name));
					}
				}
			}
			FreeLibrary(module);
			return names;
		}
#endif

		std::optional<PublishIssue> VerifyShaders(const std::filesystem::path& enginePak)
		{
			try
			{
				const io::PakBackend pak(enginePak);
				const auto shaders = pak.Glob("shaders/**/*.spv", {});
				if (!shaders.has_value() || shaders->empty())
				{
					return PublishIssue{.message = "The published engine.pak contains no compiled shaders.", .remediation = "Run Recompile Shaders, then publish again."};
				}
			}
			catch (const std::exception& ex)
			{
				return PublishIssue{.message = "Could not read the published engine.pak: " + std::string(ex.what()), .remediation = "Rebuild the editor so its engine.pak is regenerated, then publish again."};
			}
			return std::nullopt;
		}

		std::optional<PublishIssue> VerifyStartupScene(const std::filesystem::path& packageDir)
		{
			const std::filesystem::path settingsPath = packageDir / "data" / "config" / "EngineSettings.toml";
			auto text = io::file_util::ReadText(settingsPath);
			if (!text)
			{
				return PublishIssue{.message = "Could not read the published settings file.", .remediation = "Publish again; if it persists, check write permissions on the Builds folder."};
			}

			EngineSettings settings{};
			EngineSettingsIO::Apply(*text, settings);
			if (settings.app.startupScene.empty())
			{
				return PublishIssue{.message = "The published settings have no startup scene.", .remediation = "Set a startup scene in the Project panel, then publish again."};
			}
			if (!settings.app.autoplay)
			{
				return PublishIssue{.message = "The published settings have autoplay disabled, so the game would boot in edit mode.", .remediation = "This is an engine bug - the publish bake must force autoplay. Report it."};
			}

			const std::filesystem::path projectPak = packageDir / "data" / "project.pak";
			try
			{
				const io::PakBackend pak(projectPak);
				const std::string sceneVirtualPath = "scenes/" + settings.app.startupScene + ".scene.toml";
				if (!pak.Exists(sceneVirtualPath))
				{
					return PublishIssue{.message = "Startup scene '" + settings.app.startupScene + "' is not in the published project.pak.", .remediation = "Confirm the scene exists in the project's scenes folder, then publish again."};
				}
				const auto bytes = pak.Read(sceneVirtualPath);
				if (!bytes)
				{
					return PublishIssue{.message = "Could not read startup scene '" + settings.app.startupScene + "' from the published project.pak: " + bytes.error().message,
					        .remediation = "Publish again to rebuild the package; check its source assets if the error persists."};
				}
				const std::string_view sceneToml(reinterpret_cast<const char*>(bytes->data()), bytes->size());
				if (app::scene::SceneTextHasNoCameraSource(sceneToml))
				{
					// Non-fatal: a script may create a camera at runtime.
					AE_WARN(LogCategory::App, "Published startup scene '{}' has no main camera.", settings.app.startupScene);
				}
			}
			catch (const std::exception& ex)
			{
				return PublishIssue{.message = "Could not read the published project.pak: " + std::string(ex.what()), .remediation = "Publish again to rebuild it."};
			}
			return std::nullopt;
		}
	} // namespace

	std::optional<PublishIssue> StagePublishedNotices(const std::filesystem::path& bundleDir, const std::filesystem::path& packageDir)
	{
		std::error_code ec;
		std::filesystem::create_directories(packageDir, ec);
		for (const char* file: {"THIRD_PARTY_NOTICES.txt", "DISTRIBUTION.md"})
		{
			if (ec || !std::filesystem::copy_file(bundleDir / file, packageDir / file, std::filesystem::copy_options::overwrite_existing, ec))
			{
				return PublishIssue{.message = "Could not stage distribution notice " + std::string(file) + ": " + ec.message(), .remediation = "Rebuild the editor so its bundle includes distribution notices."};
			}
		}
		if (std::filesystem::exists(bundleDir / "notices", ec))
		{
			std::filesystem::copy(bundleDir / "notices", packageDir / "notices", std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing, ec);
		}
		if (ec)
		{
			return PublishIssue{.message = "Could not stage dependency notice files: " + ec.message(), .remediation = "Check the editor bundle notices folder and output permissions."};
		}
		if (auto written = io::file_util::WriteTextAtomic(packageDir / "aether-product", "AetherCore delivered product v1\n"); !written)
		{
			return PublishIssue{.message = "Could not write the delivered-product marker: " + written.error().message, .remediation = "Check output permissions and publish again."};
		}
		return std::nullopt;
	}

	std::optional<PublishIssue> VerifyBundledManagedRuntime(const std::filesystem::path& bundleDir)
	{
		const auto hasVersion = [](const std::filesystem::path& directory, const std::initializer_list<std::string_view> requiredFiles)
		{
			std::error_code ec;
			if (!std::filesystem::is_directory(directory, ec))
			{
				return false;
			}
			const std::filesystem::directory_iterator end;
			for (std::filesystem::directory_iterator it(directory, ec); !ec && it != end; it.increment(ec))
			{
				std::error_code entryEc;
				if (!it->is_directory(entryEc))
				{
					continue;
				}
				bool complete = true;
				for (const auto fileName: requiredFiles)
				{
					std::error_code fileEc;
					if (!std::filesystem::is_regular_file(it->path() / fileName, fileEc))
					{
						complete = false;
						break;
					}
				}
				if (complete)
				{
					return true;
				}
			}
			return false;
		};
#ifdef _WIN32
		constexpr std::string_view kHostFxr = "hostfxr.dll";
		constexpr std::string_view kCoreClr = "coreclr.dll";
		constexpr std::string_view kHostPolicy = "hostpolicy.dll";
#elif defined(__APPLE__)
		constexpr std::string_view kHostFxr = "libhostfxr.dylib";
		constexpr std::string_view kCoreClr = "libcoreclr.dylib";
		constexpr std::string_view kHostPolicy = "libhostpolicy.dylib";
#else
		constexpr std::string_view kHostFxr = "libhostfxr.so";
		constexpr std::string_view kCoreClr = "libcoreclr.so";
		constexpr std::string_view kHostPolicy = "libhostpolicy.so";
#endif
		const auto runtime = bundleDir / "dotnet/shared/Microsoft.NETCore.App";
		if (!hasVersion(bundleDir / "dotnet/host/fxr", {kHostFxr}) || !hasVersion(runtime, {kCoreClr, kHostPolicy, "System.Private.CoreLib.dll"}))
		{
			return PublishIssue{.message = "C# delivered products require a complete bundled .NET runtime under dotnet/host/fxr and dotnet/shared/Microsoft.NETCore.App; system runtime fallback is unavailable.",
			        .remediation = "Install the .NET 10 runtime (dotnet.microsoft.com), reopen the project and publish again, or use an engine distribution that has its own."};
		}
		return std::nullopt;
	}

	std::optional<PublishIssue> VerifyManagedRuntimeSource(const std::filesystem::path& bundleDir, const scripting::DotNetRuntimePaths& running)
	{
		auto issue = VerifyBundledManagedRuntime(bundleDir);
		return issue && !running.runtime.empty() ? std::nullopt : issue;
	}

	std::optional<PublishIssue> StageInstalledManagedRuntime(const scripting::DotNetRuntimePaths& running, const std::filesystem::path& packageDir)
	{
		const auto dotnet = packageDir / "dotnet";
		const auto notices = packageDir / "notices/managed/dotnet";
		std::error_code ec;
		const auto copy = [&ec](const std::filesystem::path& from, const std::filesystem::path& to)
		{
			if (!ec)
			{
				std::filesystem::create_directories(to.parent_path(), ec);
			}
			if (!ec)
			{
				std::filesystem::copy(from, to, std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing, ec);
			}
		};
		copy(running.hostFxr, dotnet / "host/fxr" / running.hostFxr.filename());
		copy(running.runtime, dotnet / "shared/Microsoft.NETCore.App" / running.runtime.filename());
		for (const char* terms: {"LICENSE.txt", "ThirdPartyNotices.txt"})
		{
			copy(running.root / terms, dotnet / terms);
			copy(running.root / terms, notices / terms);
		}
		if (ec)
		{
			return PublishIssue{.message = "Could not copy the .NET runtime from " + running.root.generic_string() + ": " + ec.message(), .remediation = "Repair that .NET installation and check there is room on the disk, then publish again."};
		}
		const std::string inventory = R"({
  "schemaVersion": 1,
  "status": "inventory-generated-not-legal-clearance",
  "files": [
    { "component": "bundled-dotnet", "file": "notices/managed/dotnet/LICENSE.txt" },
    { "component": "bundled-dotnet", "file": "notices/managed/dotnet/ThirdPartyNotices.txt" }
  ]
}
)";
		if (auto written = io::file_util::WriteText(packageDir / "notices/managed-inventory.json", inventory); !written)
		{
			return PublishIssue{.message = "Could not write the .NET notice list: " + written.error().message, .remediation = "Check write permissions on the Builds folder."};
		}
		return std::nullopt;
	}

	std::expected<std::vector<std::string>, PublishIssue> MissingRuntimeLibraries(const std::filesystem::path& executable)
	{
		std::vector<std::string> missing;
#ifdef _WIN32
		const auto system = SystemDirectory();
		std::vector<std::filesystem::path> binaries{executable};
		std::vector<std::string> seen;
		for (std::size_t i = 0; i < binaries.size(); ++i)
		{
			const auto imports = ImportedLibraries(binaries[i]);
			if (!imports)
			{
				return std::unexpected(PublishIssue{.message = "Could not read which DLLs " + binaries[i].filename().generic_string() + " needs; it is not a working 64-bit Windows program.", .remediation = "Rebuild the editor, then publish again."});
			}
			for (const std::string& name: *imports)
			{
				const std::string lower = LowerAscii(name);
				if (std::ranges::find(seen, lower) != seen.end())
				{
					continue;
				}
				seen.push_back(lower);
				if (const auto beside = executable.parent_path() / name; io::file_util::Exists(beside))
				{
					binaries.push_back(beside);
				}
				else if (!lower.starts_with("api-ms-") && !lower.starts_with("ext-ms-") && (IsVisualCppRuntime(lower) || !io::file_util::Exists(system / name)))
				{
					missing.push_back(name);
				}
			}
		}
#else
		static_cast<void>(executable);
#endif
		return missing;
	}

	std::optional<PublishIssue> StageRuntimeLibraries(const std::filesystem::path& executable)
	{
#ifdef _WIN32
		// A copied DLL can need others, so look again until nothing is missing.
		for (;;)
		{
			const auto missing = MissingRuntimeLibraries(executable);
			if (!missing)
			{
				return missing.error();
			}
			if (missing->empty())
			{
				return std::nullopt;
			}
			for (const std::string& name: *missing)
			{
				std::error_code ec;
				if (!std::filesystem::copy_file(SystemDirectory() / name, executable.parent_path() / name, ec))
				{
					return PublishIssue{.message = "The game needs " + name + ", which could not be copied from Windows' System32 folder: " + ec.message(), .remediation = "Install the latest Visual C++ Redistributable (x64) from Microsoft, then publish again."};
				}
			}
		}
#else
		static_cast<void>(executable);
		return std::nullopt;
#endif
	}

	bool IsPrunablePublishedFile(const std::filesystem::path& path)
	{
		// The C# compiler. The editor ships it so that a machine with no .NET SDK can build
		// a project's scripts, but a game only ever LOADS the assembly it was given - it has
		// nothing to compile, and Roslyn is ten megabytes in every copy that goes out.
		if (LowerAscii(path.stem().generic_string()).starts_with("microsoft.codeanalysis") && LowerAscii(path.extension().generic_string()) == ".dll")
		{
			return true;
		}

		const std::string ext = LowerAscii(path.extension().generic_string());
		return ext == ".pdb" || ext == ".lib" || ext == ".exp" || ext == ".ilk";
	}

	bool IsForbiddenPublishedFile(const std::filesystem::path& path)
	{
		const std::string ext = LowerAscii(path.extension().generic_string());
		const std::string name = LowerAscii(path.filename().generic_string());
		return ext == ".cs" || ext == ".csproj" || ext == ".vcxproj" || ext == ".rs" || ext == ".rlib" || ext == ".rmeta" || name == "cargo.toml" || name == "cargo.lock";
	}

	bool IsEditorOnlyRuntimeFile(const std::filesystem::path& path)
	{
		const std::string name = LowerAscii(path.filename().generic_string());
		return name.starts_with("gfsdk_aftermath") || name.starts_with("velopack_libc");
	}

	bool IsPakSidecarFile(const std::filesystem::path& path)
	{
		const std::string name = LowerAscii(path.filename().generic_string());
		return name.ends_with(".pak.log") || name.ends_with(".pak.manifest");
	}

	std::vector<std::string> DistinctStartProblems(const std::string& text)
	{
		std::vector<std::string> problems;
		std::istringstream lines(text);
		for (std::string line; std::getline(lines, line);)
		{
			if (line.ends_with('\r'))
			{
				line.pop_back();
			}
			if (!line.empty() && !line.starts_with("   at ") && std::ranges::find(problems, line) == problems.end())
			{
				problems.push_back(line);
			}
		}
		return problems;
	}

	std::optional<PublishIssue> VerifyPublishedPackage(const std::filesystem::path& packageDir, const std::string_view runtimeExeName)
	{
		std::vector<std::filesystem::path> commonFiles{std::filesystem::path(runtimeExeName), "data/config/EngineSettings.toml", "data/engine.pak", "data/project.pak", "THIRD_PARTY_NOTICES.txt", "DISTRIBUTION.md", "aether-product"};
		if (io::file_util::Exists(packageDir / "dotnet"))
		{
			commonFiles.emplace_back("notices/managed-inventory.json");
			commonFiles.emplace_back("dotnet/LICENSE.txt");
			commonFiles.emplace_back("dotnet/ThirdPartyNotices.txt");
		}
		for (const std::filesystem::path& rel: commonFiles)
		{
			if (!io::file_util::Exists(packageDir / rel))
			{
				return PublishIssue{.message = "The published build is missing " + rel.generic_string() + ".", .remediation = "Publish again; if it persists, rebuild the editor so its bundle is complete."};
			}
		}

		const auto scripting = app::ReadProjectScriptingSettings(packageDir / "data/config/EngineSettings.toml");
		if (!scripting)
		{
			return PublishIssue{.message = "The published scripting settings are invalid: " + scripting.error().message, .remediation = "Select a supported project scripting language, then publish again."};
		}
		if (scripting->language == app::GameplayLanguage::CSharp)
		{
			if (auto issue = VerifyBundledManagedRuntime(packageDir))
			{
				return issue;
			}
		}
		for (const auto& rel: RequiredGameplayFiles(scripting->language))
		{
			if (!io::file_util::Exists(packageDir / rel))
			{
				return PublishIssue{.message = "The published build is missing " + rel.generic_string() + ".", .remediation = "Rebuild the selected gameplay module, then publish again."};
			}
		}

		const std::string editorExe = EditorExecutableName();
		if (editorExe != runtimeExeName && io::file_util::Exists(packageDir / editorExe))
		{
			return PublishIssue{.message = "The published build contains the editor executable (" + editorExe + ").", .remediation = "This is an engine bug - staging must copy only the runtime. Report it."};
		}

		std::error_code ec;
		for (const auto& entry: std::filesystem::recursive_directory_iterator(packageDir, ec))
		{
			if (ec)
			{
				return PublishIssue{.message = "Could not inspect the published folder: " + ec.message(), .remediation = "Close anything using the Builds folder and publish again."};
			}
			if (!entry.is_regular_file(ec))
			{
				continue;
			}
			const std::filesystem::path& path = entry.path();
			if (IsForbiddenPublishedFile(path) || IsPrunablePublishedFile(path))
			{
				return PublishIssue{.message = "The published build contains a dev/source file: " + path.filename().generic_string() + ".", .remediation = "This is an engine bug - the prune step should have removed it. Report it."};
			}
			if (IsEditorOnlyRuntimeFile(path))
			{
				return PublishIssue{.message = "The published build contains " + path.filename().generic_string() + ", which games do not use.", .remediation = "This is an engine bug - staging must skip it. Report it."};
			}
			if (IsPakSidecarFile(path))
			{
				return PublishIssue{.message = "The published build contains a packer sidecar: " + path.filename().generic_string() + ".", .remediation = "This is an engine bug - the prune step should have removed it. Report it."};
			}
		}

		const auto missingLibraries = MissingRuntimeLibraries(packageDir / std::filesystem::path(runtimeExeName));
		if (!missingLibraries)
		{
			return missingLibraries.error();
		}
		if (!missingLibraries->empty())
		{
			std::string names;
			for (const std::string& name: *missingLibraries)
			{
				names += (names.empty() ? "" : ", ") + name;
			}
			return PublishIssue{.message = "The published build is missing DLLs the game needs to start: " + names + ".", .remediation = "Publish again; if it persists, install the latest Visual C++ Redistributable (x64) from Microsoft."};
		}

		if (auto issue = VerifyShaders(packageDir / "data" / "engine.pak"))
		{
			return issue;
		}
		return VerifyStartupScene(packageDir);
	}
} // namespace aether::editor
