#include "ProjectInspection.hpp"

#include <algorithm>
#include <fstream>
#include <set>

#include "EngineContentPaths.hpp"
#include "project/ProjectStartupScene.hpp"
#include "scene/SceneSerializer.hpp"

namespace aether::app::project
{
	namespace
	{
		using Json = nlohmann::json;
		// Match the existing native prepared-document admission, independently of
		// the much smaller authored-detail response budget.
		constexpr std::size_t kSceneSourceByteLimit = 4 * 1024 * 1024;
		constexpr std::size_t kSceneDetailByteLimit = 256 * 1024;

		struct DetailBudget
		{
			std::size_t remaining = kSceneDetailByteLimit;

			bool Spend(std::size_t bytes)
			{
				if (bytes > remaining)
				{
					return false;
				}
				remaining -= bytes;
				return true;
			}

			bool Text(std::string_view text)
			{
				// JSON quotes, escapes and conservative pretty-print separators. Stop
				// before copying a huge authored identity into a JSON allocation.
				std::size_t bytes = 34;
				for (const unsigned char character : text)
				{
					bytes += character < 0x20 ? 6 : character == '"' || character == '\\' ? 2 : 1;
					if (bytes > remaining)
					{
						return false;
					}
				}
				return Spend(bytes);
			}
		};

		std::string Utf8(const std::filesystem::path& path)
		{
			const auto value = path.generic_u8string();
			return {value.begin(), value.end()};
		}

		Json File(const std::filesystem::path& path)
		{
			std::error_code error;
			return {{"path", Utf8(path)}, {"exists", !path.empty() && std::filesystem::is_regular_file(path, error)}};
		}
	} // namespace

	ProjectInspection InspectProject(const EditorProjectContext& project, std::string_view sceneName, std::stop_token stop)
	{
		ProjectInspection result;
		auto& inventory = result.inventory;
		const auto issue = [&](std::string code, std::string message, const std::filesystem::path& path)
		{
			result.diagnostics.push_back({std::move(code), aether::scripting::AgentDiagnosticSeverity::Error, std::move(message), aether::scripting::AgentSourceLocation{Utf8(path)}});
		};
		inventory = {{"schemaVersion", 1},
		        {"scope", "authored-project"},
		        {"runtimeVerified", false},
		        {"compilerInvoked", false},
		        {"project", Utf8(project.root)},
		        {"name", project.name},
		        {"language", GameplayLanguageName(project.language)},
		        {"kind", project.kind == ProjectKind::Scene2D ? "2d" : "3d"},
		        {"paths", {{"descriptor", Utf8(project.projectFile)}, {"assets", Utf8(project.assetsDir)}, {"scenes", Utf8(project.scenesDir)}, {"prefabs", Utf8(project.prefabsDir)}, {"scripts", Utf8(project.scriptsDir)}}}};
		if (stop.stop_requested())
		{
			result.cancelled = true;
			return result;
		}
		const auto buildEntry = project.scriptsDir / (project.language == GameplayLanguage::Rust ? "Cargo.toml" : "AetherGame.csproj");
		inventory["gameplay"] = {{"buildEntry", File(buildEntry)}, {"sdk", File(project.language == GameplayLanguage::Rust ? EngineRustGameplaySdkManifest() : EngineManagedSdkProject())}, {"toolchainChecked", false}, {"scriptTypesReflected", false}};
		if (!inventory["gameplay"]["buildEntry"]["exists"].get<bool>())
		{
			issue("GAMEPLAY_INSPECT_BUILD_ENTRY", "Gameplay build entry is missing; restore it before building", buildEntry);
		}
		const auto startup = ReadProjectStartupScene(project.projectFile);
		inventory["startupScene"] = {{"name", startup}, {"exists", ProjectHasScene(project.scenesDir, startup, project.root)}};
		if (!inventory["startupScene"]["exists"].get<bool>())
		{
			issue("GAMEPLAY_INSPECT_STARTUP", "Set app.startupscene to an existing authored scene", project.projectFile);
		}

		constexpr std::size_t kSceneLimit = 512;
		constexpr std::string_view kSuffix = ".scene.toml";
		std::set<std::string> scenes;
		std::size_t total = 0;
		std::error_code error;
		auto iterator = std::filesystem::recursive_directory_iterator(project.scenesDir, error);
		const auto end = std::filesystem::recursive_directory_iterator{};
		while (!error && iterator != end)
		{
			if (stop.stop_requested())
			{
				result.cancelled = true;
				return result;
			}
			if (iterator->is_regular_file(error))
			{
				const auto relative = Utf8(iterator->path().lexically_relative(project.scenesDir));
				if (relative.ends_with(kSuffix))
				{
					++total;
					scenes.insert(relative);
					if (scenes.size() > kSceneLimit)
					{
						scenes.erase(std::prev(scenes.end()));
					}
				}
			}
			if (!error)
			{
				iterator.increment(error);
			}
		}
		if (error)
		{
			issue("GAMEPLAY_INSPECT_SCENES", "Could not enumerate authored scenes: " + error.message(), project.scenesDir);
		}
		inventory["scenes"] = {{"entries", Json::array()}, {"total", total}, {"truncated", total > scenes.size()}, {"limit", kSceneLimit}};
		for (const auto& path: scenes)
		{
			const auto name = path.substr(0, path.size() - kSuffix.size());
			inventory["scenes"]["entries"].push_back({{"name", name}, {"path", Utf8(project.scenesDir / std::filesystem::u8path(path))}, {"loadableByName", scene::IsValidAssetName(name)}});
		}
		if (!sceneName.empty())
		{
			const auto scenePath = ProjectScenePath(project.scenesDir, sceneName, project.root);
			if (!scenePath)
			{
				issue("GAMEPLAY_INSPECT_SCENE_NAME", "Scene must be a valid scene name or project scene reference", project.scenesDir);
				return result;
			}
			const auto& path = *scenePath;
			const auto bytes = std::filesystem::file_size(path, error);
			if (error || bytes > kSceneSourceByteLimit)
			{
				issue("GAMEPLAY_INSPECT_SCENE", "Scene must be readable authored TOML of at most 4 MiB", path);
				return result;
			}
			// Bound the read itself, including when a scene is edited after file_size.
			std::ifstream stream(path, std::ios::binary);
			std::string text(kSceneSourceByteLimit + 1, '\0');
			stream.read(text.data(), static_cast<std::streamsize>(text.size()));
			text.resize(static_cast<std::size_t>(stream.gcount()));
			if (stream.bad() || !stream.eof() || text.size() > kSceneSourceByteLimit)
			{
				issue("GAMEPLAY_INSPECT_SCENE", "Scene must be readable authored TOML of at most 4 MiB", path);
				return result;
			}
			const auto parsed = scene::ParseToml(text);
			if (!parsed)
			{
				issue("GAMEPLAY_INSPECT_SCENE", "Cannot parse authored scene TOML", path);
				return result;
			}
			constexpr std::size_t kEntityLimit = 200;
			DetailBudget budget;
			const auto pathText = Utf8(path);
			if (!budget.Spend(4096) || !budget.Text(sceneName) || !budget.Text(pathText))
			{
				issue("GAMEPLAY_INSPECT_SCENE", "Scene reference exceeds the inspection detail budget", path);
				return result;
			}
			auto& detail = inventory["scene"];
			detail = {{"name", sceneName},
			        {"path", pathText},
			        {"totalEntities", parsed->entities.size()},
			        {"truncated", parsed->entities.size() > kEntityLimit},
			        {"limit", kEntityLimit},
			        {"entities", Json::array()},
			        {"includes", Json::array()},
			        {"totalIncludes", parsed->includes.size()},
			        {"serializedByteLimit", kSceneDetailByteLimit},
			        {"byteBudgetTruncated", false},
			        {"prefabInstanceCount", parsed->prefabInstances.size()},
			        {"dependenciesExpanded", false}};
			for (std::size_t index = 0; index < parsed->entities.size() && detail["entities"].size() < kEntityLimit; ++index)
			{
				if (stop.stop_requested())
				{
					result.cancelled = true;
					return result;
				}
				const auto& entity = parsed->entities[index];
				auto candidate = budget;
				bool fits = candidate.Spend(512) && candidate.Text(entity.name);
				for (const auto& script : entity.scripts)
				{
					if (!fits)
					{
						break;
					}
					fits = candidate.Spend(256) && candidate.Text(script.type);
					for (const auto& [name, value] : script.properties)
					{
						if (!fits || !(fits = candidate.Text(name)))
						{
							break;
						}
					}
				}
				if (!fits)
				{
					detail["byteBudgetTruncated"] = true;
					continue;
				}
				budget = candidate;
				Json entry = {{"index", index}, {"node", entity.nodeId}, {"name", entity.name}, {"parentIndex", entity.parentIndex}, {"disabled", entity.disabled}, {"scripts", Json::array()}};
				for (const auto& script: entity.scripts)
				{
					Json properties = Json::array();
					for (const auto& [name, value]: script.properties)
					{
						properties.push_back(name);
					}
					entry["scripts"].push_back({{"type", script.type}, {"authoredPropertyNames", properties}});
				}
				if (entity.hasTransform)
				{
					entry["position"] = {entity.position.x, entity.position.y, entity.position.z};
				}
				detail["entities"].push_back(std::move(entry));
			}
			for (const auto& include : parsed->includes)
			{
				if (stop.stop_requested())
				{
					result.cancelled = true;
					return result;
				}
				if (!budget.Text(include))
				{
					detail["byteBudgetTruncated"] = true;
					continue;
				}
				detail["includes"].push_back(include);
			}
			detail["truncated"] = detail["entities"].size() < parsed->entities.size() || detail["includes"].size() < parsed->includes.size();
		}
		result.cancelled = stop.stop_requested();
		return result;
	}
} // namespace aether::app::project
