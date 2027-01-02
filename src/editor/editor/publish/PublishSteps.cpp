#include "editor/publish/PublishSteps.hpp"
#include "io/FileUtil.hpp"

#include "BakeAll.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <system_error>

#include "AssetPipeline.hpp"
#include "ProjectCli.hpp"
#include "scripting/DotNetHost.hpp"
#include "EngineContentPaths.hpp"
#include "RuntimeProjectSettings.hpp"
#include "GameplayPrerequisites.hpp"
#include "scripting/RustGameplayBuild.hpp"
#include "scripting/RustGameplayHost.hpp"
#include "scripting/SceneContext.hpp"
#include "scene/World.hpp"
#include "editor/ShaderCompiler.hpp"
#include "editor/publish/PublishIcon.hpp"
#include "editor/publish/PublishPlan.hpp"
#include "editor/publish/PublishReport.hpp"
#include "editor/publish/PublishVerify.hpp"
#include "io/Process.hpp"
#include "io/PlatformPaths.hpp"
#include "project/ProjectStartupScene.hpp"
#include "scene/SceneWorkflow.hpp"
#include "utils/EngineSettings.hpp"
#include "utils/LogCategory.hpp"
#include "utils/Logger.hpp"

// io/Process.hpp drags in Windows.h, whose CopyFile macro rewrites every call to
// io::file_util::CopyFile into CopyFileA. Same fix as ProjectCommon.cpp.
#ifdef CopyFile
#	undef CopyFile
#endif

namespace aether::editor
{
	namespace
	{
		constexpr std::string_view kEngineBugRemediation = "This is an engine bug - report it.";

		std::string Utf8(const std::filesystem::path& path)
		{
			const auto value = path.generic_u8string();
			return {value.begin(), value.end()};
		}

		std::string LowerAscii(std::string value)
		{
			std::ranges::transform(value, value.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return value;
		}

		StepResult Failed(std::string message, std::string remediation)
		{
			return {.ok = false, .message = std::move(message), .remediation = std::move(remediation)};
		}

		// Beside the package being made, and removed with it when publishing ends.
		std::filesystem::path ScratchDirectory(const PublishPlan& plan)
		{
			return std::filesystem::absolute(plan.outputDir.parent_path() / "scratch");
		}

		std::string FirstLineWith(const std::string& text, std::string_view needle)
		{
			const auto at = text.find(needle);
			if (at == std::string::npos)
			{
				return {};
			}
			const auto previous = text.rfind('\n', at);
			const auto begin = previous == std::string::npos ? 0 : previous + 1;
			return text.substr(begin, text.find_first_of("\r\n", at) - begin);
		}

		bool CopyOne(const std::filesystem::path& from, const std::filesystem::path& to, std::string& error)
		{
			if (!io::file_util::Exists(from))
			{
				error = "Missing from the editor bundle: " + from.generic_string();
				return false;
			}
			if (auto dirResult = io::file_util::CreateDirectories(to.parent_path()); !dirResult)
			{
				error = dirResult.error().message;
				return false;
			}
			if (auto result = io::file_util::CopyFile(from, to); !result)
			{
				error = result.error().message;
				return false;
			}
			return true;
		}

		bool CopyTree(const std::filesystem::path& from, const std::filesystem::path& to, std::string& error)
		{
			std::error_code ec;
			if (!std::filesystem::is_directory(from, ec))
			{
				error = "Missing from the editor bundle: " + from.generic_string();
				return false;
			}
			if (auto dirResult = io::file_util::CreateDirectories(to); !dirResult)
			{
				error = dirResult.error().message;
				return false;
			}
			for (const auto& entry: std::filesystem::recursive_directory_iterator(from, ec))
			{
				if (ec)
				{
					error = ec.message();
					return false;
				}
				const std::filesystem::path rel = std::filesystem::relative(entry.path(), from, ec);
				if (ec)
				{
					error = ec.message();
					return false;
				}
				if (entry.is_directory(ec))
				{
					if (auto dirResult = io::file_util::CreateDirectories(to / rel); !dirResult)
					{
						error = dirResult.error().message;
						return false;
					}
					continue;
				}
				if (!entry.is_regular_file(ec))
				{
					continue;
				}
				// Never carry build leftovers into the package; the prune step would only have
				// to delete them again, and a missed one fails verification.
				if (IsPrunablePublishedFile(entry.path()) || IsPakSidecarFile(entry.path()))
				{
					continue;
				}
				if (!CopyOne(entry.path(), to / rel, error))
				{
					return false;
				}
			}
			return true;
		}

		// ── Steps ──────────────────────────────────────────────────────────────────

		StepResult ValidateProject(const PublishPlan& plan, PublishContext&, const PublishToolchain&)
		{
			if (auto gameplay = app::ValidateProjectGameplaySelection(plan.projectRoot, plan.language); !gameplay)
			{
				return Failed(gameplay.error().message, "Reopen the project after correcting its gameplay language and manifests.");
			}
			if (plan.language == app::GameplayLanguage::Rust)
			{
				const auto prerequisites = app::BuildGameplayPrerequisiteReport(plan.language, app::InspectGameplayPrerequisites(plan.language));
				if (prerequisites.status == scripting::AgentJobStatus::Failed) { return Failed(prerequisites.diagnostics.front().message, "Repair the Rust toolchain and engine SDK, then publish again."); }
			}
			if (plan.projectRoot.empty() || !io::file_util::Exists(plan.projectFile))
			{
				return Failed("No project is open, or its ProjectSettings.toml is missing.", "Open a project from the launcher, then publish again.");
			}

			const std::string startupScene = app::ReadProjectStartupScene(plan.projectFile);
			std::string error;
			if (!app::ValidateProjectStartupScene(plan.scenesDir, startupScene, error, plan.projectRoot))
			{
				return Failed(std::move(error), "Set a startup scene in the Project panel, or with the star in the Scenes list.");
			}
			return {};
		}

		// Every model under the project's assets/models/ tree, baked so the pak carries the
		// .mesh the runtime actually reads. This used to scan scene/prefab .toml files for
		// "project://...glb" references (EnsureModelBaked, existence-only) - blind to
		// anything referenced only from a script (e.g. PropSpawner.cs's spawn catalogue
		// array), which is exactly how models shipped with no baked mesh at all this
		// session. Now shares aether::assetpipeline::BakeAllModels (tools/assetpack/BakeAll.hpp)
		// with the `AssetPacker bake-all` CLI subcommand: one directory walk with no
		// reference-format blind spot, one real mtime freshness check (including a glTF's
		// EXTERNAL buffer/image dependencies, not just the model file itself).
		StepResult BakeReferencedModels(const PublishPlan& plan, PublishContext& context, const PublishToolchain&)
		{
			const assetpipeline::BakeAllResult result = assetpipeline::BakeAllModels(plan.projectRoot);
			context.warnings.insert(context.warnings.end(), result.warnings.begin(), result.warnings.end());
			for (const std::string& skip: result.skippedModels)
			{
				AE_WARN(LogCategory::App, "Publish: skipped {}", skip);
			}
			// Unlike a legitimately meshless source, a read/write failure is a real error:
			// silently shipping a package missing a model's mesh is exactly the failure mode
			// this whole step exists to prevent, so this fails the publish rather than
			// downgrading to a warning the way the old .toml scan had to (it could not tell
			// a genuinely broken model from an animation-only one, so it never failed on
			// either; BakeAllModels keeps that same non-fatal treatment for "no mesh data",
			// but a read/write failure is unambiguous).
			for (const std::string& failure: result.failures)
			{
				AE_WARN(LogCategory::App, "Publish: {}", failure);
			}

			std::string summary = result.baked == 0 ? "No models baked." : "Baked " + std::to_string(result.baked) + " model(s).";
			if (result.skipped > 0)
			{
				summary += " Skipped " + std::to_string(result.skipped) + " with no mesh data.";
			}
			if (result.failed > 0)
			{
				return Failed(summary + " " + std::to_string(result.failed) + " model(s) failed to bake.", "Check the model file(s) named in the log above, then publish again.");
			}
			return {.ok = true, .message = std::move(summary)};
		}

		StepResult PackProjectAssets(const PublishPlan& plan, PublishContext& context, const PublishToolchain&)
		{
			std::filesystem::path shaderSpirvDir;
			if (CanCompileShaders() || io::PlatformPaths::IsIsolatedProduct())
			{
				const std::filesystem::path intermediateShaderDir = ProjectShaderIntermediateDir(plan.projectRoot);
				std::error_code ec;
				std::filesystem::remove_all(intermediateShaderDir, ec);
				if (ec)
				{
					return Failed("Could not clean shader intermediates: " + ec.message(), "Close anything using the project's Builds folder and publish again.");
				}
				const ShaderCompileResult shaderResult = CompileProject(plan.projectRoot);
				if (!shaderResult.ok)
				{
					return Failed("Project shader compile failed: " + shaderResult.message, "Fix the shader error above, then publish again.");
				}
				shaderSpirvDir = intermediateShaderDir;
			}

			// Cook fresh scene/prefab binaries so the pak ships the fast binary form.
			std::vector<std::string> unreadable;
			app::scene::CookProjectBinaries(&unreadable);
			if (!unreadable.empty())
			{
				std::string names;
				for (const std::string& name: unreadable)
				{
					names += (names.empty() ? "" : ", ") + name;
				}
				return Failed("Could not prepare " + names + ".", "Open each one in the editor and save it again, or delete it if the game does not use it.");
			}

			const std::filesystem::path outputPak = plan.outputDir / "data" / "project.pak";
			if (auto dirResult = io::file_util::CreateDirectories(outputPak.parent_path()); !dirResult)
			{
				return Failed("Could not create the package data folder: " + dirResult.error().message, "Check write permissions on the Builds folder.");
			}
			const assetpipeline::PackResult packResult = assetpipeline::PackProject(plan.projectRoot, outputPak, {.compressionLevel = assetpipeline::kPublishCompressionLevel, .importMaterials = true, .projectLayout = true, .shaderSpirvDir = shaderSpirvDir});
			if (!packResult.ok)
			{
				return Failed("Could not pack the project: " + packResult.message, "Check the project's assets for the file named above.");
			}
			context.packedProjectPak = outputPak;
			context.unusedAssets = packResult.unusedAssets;
			return {};
		}

		// One staging step with an explicit payload list. This replaces the two divergent
		// paths the old publisher had (a prebuilt package template, or a partial copy from
		// the executable directory), which shipped different payloads depending on a toggle.
		StepResult StageRuntime(const PublishPlan& plan, PublishContext& context, const PublishToolchain&)
		{
			std::string error;
			const scripting::DotNetHost* const host = scripting::DotNetHost::Active();
			const scripting::DotNetRuntimePaths running = host != nullptr ? host->Runtime() : scripting::DotNetRuntimePaths{};
			const bool bundledDotNet = !VerifyBundledManagedRuntime(plan.bundleDir).has_value();
			if (plan.language == app::GameplayLanguage::CSharp)
			{
				if (auto issue = VerifyManagedRuntimeSource(plan.bundleDir, running))
				{
					return Failed(std::move(issue->message), std::move(issue->remediation));
				}
			}
			if (auto issue = StagePublishedNotices(plan.bundleDir, plan.outputDir))
			{
				return Failed(std::move(issue->message), std::move(issue->remediation));
			}
			if (!CopyOne(plan.bundleDir / plan.bundleExeName, plan.outputDir / plan.runtimeExeName, error))
			{
				return Failed("Could not stage the game runtime: " + error, "Rebuild the editor - CMake builds the runtime alongside it.");
			}
			if (const auto icon = plan.projectRoot / kProjectIconPath; io::file_util::Exists(icon))
			{
				const auto scratch = ScratchDirectory(plan);
				if (!ApplyExecutableIcon(plan.outputDir / plan.runtimeExeName, icon, scratch, error))
				{
					context.warnings.push_back("The game keeps the engine's icon: " + std::string(kProjectIconPath) + " could not be used, " + error + ".");
				}
			}
			if (!plan.shippableConfig)
			{
				context.warnings.push_back("This is a " + plan.configName + " build, for testing. Publish from a Release build of the engine to hand the game out.");
			}

			// Native dependencies sit beside the executable. The ones only the editor side uses
			// are skipped rather than staged and pruned later.
			std::error_code ec;
			for (const auto& entry: std::filesystem::directory_iterator(plan.bundleDir, ec))
			{
				if (ec)
				{
					return Failed("Could not read the editor bundle: " + ec.message(), std::string(kEngineBugRemediation));
				}
				if (!entry.is_regular_file(ec))
				{
					continue;
				}
				const std::string ext = LowerAscii(entry.path().extension().generic_string());
				if (ext != ".dll" && ext != ".so" && ext != ".dylib")
				{
					continue;
				}
				if (IsEditorOnlyRuntimeFile(entry.path()))
				{
					continue;
				}
				if (!CopyOne(entry.path(), plan.outputDir / entry.path().filename(), error))
				{
					return Failed("Could not stage a runtime library: " + error, std::string(kEngineBugRemediation));
				}
			}
			if (auto issue = StageRuntimeLibraries(plan.outputDir / plan.runtimeExeName))
			{
				return Failed(std::move(issue->message), std::move(issue->remediation));
			}

			const std::filesystem::path bundleData = plan.bundleDir / "data";
			const std::filesystem::path packageData = plan.outputDir / "data";
			if (plan.language == app::GameplayLanguage::CSharp && bundledDotNet && !CopyTree(plan.bundleDir / "dotnet", plan.outputDir / "dotnet", error))
			{
				return Failed("Could not stage the bundled .NET runtime: " + error, "Check the bundled runtime and output permissions, then publish again.");
			}
			if (plan.language == app::GameplayLanguage::CSharp && !bundledDotNet)
			{
				if (auto issue = StageInstalledManagedRuntime(running, plan.outputDir))
				{
					return Failed(std::move(issue->message), std::move(issue->remediation));
				}
			}
			if (!CopyOne(bundleData / "engine.pak", packageData / "engine.pak", error)
			        || !CopyOne(bundleData / "config" / "EngineSettings.toml", packageData / "config" / "EngineSettings.toml", error)
			        || (plan.language == app::GameplayLanguage::CSharp && !CopyTree(bundleData / "scripts" / "managed", packageData / "scripts" / "managed", error)))
			{
				return Failed("Could not stage the shipped data payload: " + error, "Rebuild the editor so its data folder is complete, then publish again.");
			}
			return {};
		}

		StepResult BakeSettings(const PublishPlan& plan, PublishContext&, const PublishToolchain&)
		{
			const std::filesystem::path settingsPath = plan.outputDir / "data" / "config" / "EngineSettings.toml";
			LoadedEngineSettings loaded = EngineSettingsIO::LoadLayered(settingsPath.string(), plan.projectFile);
			loaded.base.app.startupScene = app::ReadProjectStartupScene(plan.projectFile);

			// Never bake a scene the project does not have: a published game has no editor to
			// fall back on, so a dangling name is an empty world with no way to notice.
			std::string error;
			if (!app::ValidateProjectStartupScene(plan.scenesDir, loaded.base.app.startupScene, error, plan.projectRoot))
			{
				return Failed(std::move(error), "Set a startup scene in the Project panel, then publish again.");
			}

			// A shipped runtime has no Play button, so it must boot straight into the scene.
			loaded.base.app.autoplay = true;
			if (loaded.base.window.title.empty())
			{
				loaded.base.window.title = plan.title;
			}

			if (auto writeResult = io::file_util::WriteText(settingsPath, EngineSettingsIO::Serialize(loaded.base)); !writeResult)
			{
				return Failed("Could not write the published settings: " + writeResult.error().message, "Check write permissions on the Builds folder.");
			}
			AE_INFO(LogCategory::App, "Baked published settings (startup scene '{}')", loaded.base.app.startupScene);
			return {};
		}

		StepResult BuildScripts(const PublishPlan& plan, PublishContext&, const PublishToolchain& toolchain)
		{
			if (plan.language == app::GameplayLanguage::Rust)
			{
				const auto built = app::scripting::BuildRustGameplay({.manifest = plan.scriptsDir / "Cargo.toml", .artifactsDir = plan.projectRoot / "Builds" / "Intermediate" / "rust-publish", .outputDir = plan.outputDir / "data" / "scripts" / "rust", .release = plan.configName == "Release" || plan.configName == "MinSizeRel"});
				if (!built.Succeeded()) { return Failed(built.report.diagnostics.back().message, "Fix the Cargo diagnostics and publish again."); }
				World validationWorld;
				app::scripting::SceneContext validationContext{.world = &validationWorld};
				app::scripting::RustGameplayHost validationHost;
				if (const auto loaded = validationHost.Load(built.module, validationWorld, &validationContext); !loaded) { return Failed(loaded.error().message, "The Rust library must pass gameplay ABI registration before publishing."); }
				return {};
			}
			const std::filesystem::path scriptsProject = plan.scriptsDir / "AetherGame.csproj";
			if (!io::file_util::Exists(scriptsProject))
			{
				return {}; // A project without scripts is fine.
			}
			// Compiled in-process by the same Roslyn path the editor uses for Play, so a
			// publish needs no .NET SDK either - and so a game cannot be built by a different
			// compiler than the one that was being played a moment earlier.
			scripting::DotNetHost* const host = scripting::DotNetHost::Active();
			const scripting::ManagedScriptApi* const api = (host != nullptr && host->IsAvailable()) ? &host->Api() : nullptr;
			if (api == nullptr || api->CompileScripts == nullptr)
			{
				return Failed("The project has C# scripts, but the C# host is not running, so they cannot be compiled.", "Reopen the project and publish again.");
			}

			// Publishing must not delete a live editor's retained output or an async
			// startup compile still writing under the sibling managed directory.
			const std::filesystem::path artifactsDir = plan.projectRoot / "Builds" / "Intermediate" / "managed-publish";
			std::error_code ec;
			std::filesystem::remove_all(artifactsDir, ec);
			if (ec)
			{
				return Failed("Could not clean script build intermediates: " + ec.message(), "Close anything using the project's Builds folder and publish again.");
			}

			const std::filesystem::path outputDll = artifactsDir / "bin" / "AetherGame" / "release" / "AetherGame.dll";
			std::string diagnostics(64 * 1024, char{0});
			const int rc = api->CompileScripts(Utf8(plan.scriptsDir).c_str(),
			        Utf8(outputDll).c_str(),
			        Utf8(plan.outputDir / "data" / "scripts" / "managed").c_str(),
			        1, // optimized, and without symbols: this is what ships
			        diagnostics.data(),
			        static_cast<std::int32_t>(diagnostics.size()));
			diagnostics.resize(std::strlen(diagnostics.c_str()));

			if (rc != 0)
			{
				const std::filesystem::path publishLog = plan.projectRoot / "Builds" / "publish-scripts.log";
				(void) io::file_util::WriteText(publishLog, diagnostics);
				return Failed("The project's C# scripts failed to compile. " + FirstLineWith(diagnostics, "error CS"), "See " + Utf8(publishLog) + " for the compiler output.");
			}

			std::string error;
			if (!CopyTree(artifactsDir / "bin" / "AetherGame" / "release", plan.outputDir / "data" / "scripts" / "managed", error))
			{
				return Failed("Could not stage the built C# scripts: " + error, "Check write permissions on the Builds folder.");
			}
			return {};
		}

		StepResult PruneDevFiles(const PublishPlan& plan, PublishContext&, const PublishToolchain&)
		{
			std::error_code ec;
			for (const auto& entry: std::filesystem::recursive_directory_iterator(plan.outputDir, ec))
			{
				if (ec)
				{
					return Failed("Could not inspect the package: " + ec.message(), "Close anything using the Builds folder and publish again.");
				}
				if (!entry.is_regular_file(ec))
				{
					continue;
				}
				if (IsPrunablePublishedFile(entry.path()) || IsPakSidecarFile(entry.path()))
				{
					std::filesystem::remove(entry.path(), ec);
					if (ec)
					{
						return Failed("Could not remove a dev-only file: " + ec.message(), "Close anything using the Builds folder and publish again.");
					}
				}
			}
			return {};
		}

		StepResult VerifyPackage(const PublishPlan& plan, PublishContext&, const PublishToolchain&)
		{
			if (auto issue = VerifyPublishedPackage(plan.outputDir, plan.runtimeExeName))
			{
				return Failed(std::move(issue->message), std::move(issue->remediation));
			}
			return {};
		}

		// Every file can be in place and the game still not open, so open it: hidden and muted,
		// away from the player's own saves.
		StepResult StartGame(const PublishPlan& plan, PublishContext& context, const PublishToolchain&)
		{
			const auto scratch = ScratchDirectory(plan);
			const auto log = plan.projectRoot / "Builds" / "publish-start.log";
			if (auto made = io::file_util::CreateDirectories(scratch); !made)
			{
				return Failed("Could not make a folder to test the game in: " + made.error().message, "Check write permissions on the Builds folder.");
			}
			const std::vector<std::string> arguments{"--start-check", Utf8(scratch)};
			constexpr int kTimeoutMs = 120000;
			const int code = io::RunProcessArguments(std::filesystem::absolute(plan.outputDir / plan.runtimeExeName), arguments, std::filesystem::absolute(plan.outputDir), log, kTimeoutMs);
			const auto problems = io::file_util::ReadText(scratch / "start-check.txt");
			if (code == app::kExitNoDisplay)
			{
				context.warnings.push_back("The game could not be tried out here: " + problems.value_or("no graphics") + ". A locked PC causes this; if yours is unlocked, run the game yourself before you share it.");
				return {};
			}
			if (code != 0)
			{
				const std::string what = code == io::kProcessTimedOut ? "did not start within two minutes" : code == io::kProcessLaunchFailed ? "could not be launched" : "stopped while starting (exit code " + std::to_string(code) + ")";
				return Failed("The published game " + what + ".", "See " + Utf8(log) + " for what it said.");
			}
			if (!problems)
			{
				context.warnings.emplace_back("The game closed by itself within its first second.");
				return {};
			}
			for (const std::string& problem: DistinctStartProblems(*problems))
			{
				context.warnings.push_back("In the game: " + problem);
			}
			return {};
		}

		StepResult WriteReport(const PublishPlan& plan, PublishContext& context, const PublishToolchain&)
		{
			const PublishReport report = BuildPublishReport(plan, context.warnings, context.unusedAssets);
			context.reportSummary = report.ok ? report.summary : "Published " + plan.productName + ".";
			if (report.ok)
			{
				// Best effort: a missing report never fails a good package.
				if (auto writeResult = io::file_util::WriteText(plan.outputDir / "publish-report.txt", report.text); !writeResult)
				{
					AE_WARN(LogCategory::App, "Could not write publish-report.txt: {}", writeResult.error().message);
				}
			}
			return {};
		}
	} // namespace

	PublishToolchain MakePublishToolchain()
	{
		PublishToolchain toolchain;
#ifdef AETHER_MANAGED_CONFIG
		toolchain.managedConfig = AETHER_MANAGED_CONFIG;
#endif
#ifdef AETHER_MANAGED_CONFIGDIR
		toolchain.managedConfigDir = AETHER_MANAGED_CONFIGDIR;
#endif
		toolchain.managedSdkProject = app::EngineManagedSdkProject();
		return toolchain;
	}

	std::span<const PublishStep> PublishStepList()
	{
		static constexpr PublishStep kSteps[] = {
		        {"Validating project", &ValidateProject},
		        {"Baking models", &BakeReferencedModels},
		        {"Packing project assets", &PackProjectAssets},
		        {"Staging game runtime", &StageRuntime},
		        {"Baking game settings", &BakeSettings},
		        {"Building game scripts", &BuildScripts},
		        {"Removing dev files", &PruneDevFiles},
		        {"Verifying package", &VerifyPackage},
		        {"Starting the game", &StartGame},
		        {"Writing report", &WriteReport},
		};
		return kSteps;
	}
} // namespace aether::editor
