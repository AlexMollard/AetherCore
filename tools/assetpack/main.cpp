#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "AssetPipeline.hpp"
#include "BakeAll.hpp"
#include "BakeOutputs.hpp"
#include "FontProcessor.hpp"
#include "GameUpdate.hpp"
#include "KenneyImport.hpp"
#include "MaterialImporter.hpp"
#include "MeshProcessor.hpp"
#include "assets/AssetCatalog.hpp"

using namespace aether::assetpipeline;

namespace fs = std::filesystem;

struct Args
{
	bool project = false;
	bool importMaterials = false;
	std::string target = "desktop";
	int compressionLevel = 3;
	fs::path sourceDir;
	fs::path outputPath;
};

static std::optional<Args> ParseArgs(int argc, char* argv[])
{
	Args args;
	int argOffset = 1;

	while (argOffset < argc)
	{
		const std::string arg = argv[argOffset];

		if (arg == "--target")
		{
			if (argOffset + 1 >= argc)
			{
				return std::nullopt;
			}
			args.target = argv[argOffset + 1];
			if (args.target != "desktop" && args.target != "webgpu-2d-v1" && args.target != "webgpu-3d-v1")
			{
				std::cerr << "Unknown asset target\n";
				return std::nullopt;
			}
			argOffset += 2;
		}
		else if (arg == "--import-materials")
		{
			args.importMaterials = true;
			++argOffset;
		}
		else if (arg == "--project" || arg == "pack-project")
		{
			args.project = true;
			++argOffset;
		}
		else if (arg == "--compress-level")
		{
			if (argOffset + 1 >= argc)
			{
				std::cerr << "AssetPacker: --compress-level requires a value (0-22)\n";
				return std::nullopt;
			}
			const std::string val = argv[argOffset + 1];
			auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), args.compressionLevel);
			if (ec != std::errc{} || ptr != val.data() + val.size() || args.compressionLevel < 0 || args.compressionLevel > 22)
			{
				std::cerr << "AssetPacker: invalid compression level '" << val << "'\n";
				return std::nullopt;
			}
			argOffset += 2;
		}
		else if (arg == "import-materials")
		{
			if (argc < argOffset + 2)
			{
				std::cerr << "Usage: AssetPacker import-materials <source-dir>\n";
				return std::nullopt;
			}
			const int result = MaterialImporter::ImportDirectory(fs::path(argv[argOffset + 1]));
			std::exit((result < 0) ? 1 : 0);
		}
		else if (arg == "bake-font")
		{
			if (argc < argOffset + 3)
			{
				std::cerr << "Usage: AssetPacker bake-font <ttf> <outDir> [--axis <tag>=<value>]... [--name <stem>]\n";
				return std::nullopt;
			}
			const fs::path ttfPath(argv[argOffset + 1]);
			const fs::path outDir(argv[argOffset + 2]);
			FontProcessor::BakeOptions options;
			for (int i = argOffset + 3; i < argc; ++i)
			{
				const std::string_view option = argv[i];
				FontProcessor::AxisSetting axis;
				if (option == "--axis" && i + 1 < argc && FontProcessor::ParseAxisSetting(argv[i + 1], axis))
				{
					options.axes.push_back(std::move(axis));
					++i;
				}
				else if (option == "--name" && i + 1 < argc && argv[i + 1][0] != '\0')
				{
					options.outputStem = argv[++i];
				}
				else
				{
					std::cerr << "AssetPacker: bake-font: bad option '" << option << "' (expected --axis <tag>=<value> or --name <stem>)\n";
					std::exit(1);
				}
			}
			const FontProcessor::BakeResult result = FontProcessor::BakeFont(ttfPath, outDir, options);
			if (!result.success)
			{
				std::cerr << "AssetPacker: bake-font failed: " << result.error << "\n";
				std::exit(1);
			}
			std::cout << "AssetPacker: baked '" << ttfPath.generic_string() << "' -> " << result.glyphCount << " glyphs, " << result.curveCount << " curves, " << result.textureWidth << "x" << result.textureHeight << " curve texture\n";
			std::exit(0);
		}
		else
		{
			break;
		}
	}

	if (argc != argOffset + 2)
	{
		std::cerr << "Usage: AssetPacker [--project] [--import-materials] [--compress-level N] [--target desktop|webgpu-2d-v1|webgpu-3d-v1] <source-dir> <output.pak>\n";
		std::cerr << "       AssetPacker import-materials <source-dir>\n";
		std::cerr << "       AssetPacker bake-font <ttf> <outDir> [--axis <tag>=<value>]... [--name <stem>]\n";
		std::cerr << "       AssetPacker bake <gltf-or-glb-path> <project-root>\n";
		std::cerr << "       AssetPacker bake-all <project-root>\n";
		std::cerr << "       AssetPacker make-update <new-game-dir> <update-dir> <first-release-dir> [<later-release-dir>]...\n";
		std::cerr << "       AssetPacker migrate-assets <project-root> [--apply]\n";
		std::cerr << "       AssetPacker move-asset <project-root> <source-relative> <destination-relative>\n";
		std::cerr << "       AssetPacker asset-references <project-root> <uid-or-project-path>\n";
		std::cerr << "       AssetPacker kenney list-packs|list-models|import ... (see 'AssetPacker kenney' with no args)\n";
		return std::nullopt;
	}

	args.sourceDir = fs::path(argv[argOffset]);
	args.outputPath = fs::path(argv[argOffset + 1]);

	return args;
}

namespace kenney = aether::assetpipeline::kenney;

namespace
{
	void PrintKenneyUsage()
	{
		std::cerr << "Usage: AssetPacker kenney list-packs <manifest.toml>\n";
		std::cerr << "       AssetPacker kenney list-models <manifest.toml> <slug> <cacheDir>\n";
		std::cerr << "       AssetPacker kenney import <manifest.toml> <slug> <zipMemberPath> <projectRoot> <category> <propName> <displayName> <mass> [--no-catalog] [cacheDir]\n";
		std::cerr << "       AssetPacker kenney import-pack <manifest.toml> <slug> <projectRoot> [--category=X] [--filter=X] [--mass=X] [--no-catalog] [cacheDir]\n";
		std::cerr << "       AssetPacker kenney import-font <manifest.toml> <slug> <ttfZipMemberPath> <charMapZipMemberPath|-> <projectRoot> <fontName> [cacheDir]\n";
	}

	bool ParseMass(const std::string& text, float& mass)
	{
		try
		{
			std::size_t used = 0;
			mass = std::stof(text, &used);
			return used == text.size();
		}
		catch (const std::exception&)
		{
			return false;
		}
	}

	// MeshProcessor/MaterialImporter print human-readable progress straight to stdout (e.g.
	// "+ auto-generated .material for 'x'") - fine for AssetPacker's normal pack command run in
	// a terminal, but the kenney contract is exactly one JSON line there, so it goes to stderr.
	struct StdoutToStderr
	{
		std::streambuf* const previous = std::cout.rdbuf(std::cerr.rdbuf());
		StdoutToStderr() = default;
		~StdoutToStderr() { std::cout.rdbuf(previous); }
		StdoutToStderr(const StdoutToStderr&) = delete;
		StdoutToStderr& operator=(const StdoutToStderr&) = delete;
	};

	// One JSON object (or array) per invocation on stdout, via nlohmann::json - the
	// established convention for structured data in this codebase (the Editor's own
	// ControlServer methods and undo commands all speak nlohmann::json; a hand-rolled
	// delimited text format would be a second, competing convention for no reason once the
	// library is already a dependency). The AetherCore MCP's Python wrapper parses this
	// directly with `json.loads`; the Editor panel skips this CLI boundary entirely and
	// calls the KenneyImport functions in-process, so JSON never touches that path.
	int RunKenneyCommand(int argc, char* argv[], int argOffset)
	{
		if (argc < argOffset + 1)
		{
			PrintKenneyUsage();
			return 1;
		}
		const std::string sub = argv[argOffset];
		++argOffset;

		if (sub == "list-packs")
		{
			if (argc < argOffset + 1)
			{
				PrintKenneyUsage();
				return 1;
			}
			std::string error;
			const auto packs = kenney::LoadManifest(fs::path(argv[argOffset]), error);
			if (!error.empty())
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", error}}.dump() << "\n";
				return 1;
			}
			nlohmann::json arr = nlohmann::json::array();
			for (const auto& p: packs)
			{
				arr.push_back({
				        {"slug", p.slug},
				        {"name", p.name},
				        {"version", p.version},
				        {"license", p.license},
				        {"licenseUrl", p.licenseUrl},
				        {"author", p.author},
				        {"pageUrl", p.pageUrl},
				        {"modelDir", p.modelDir},
				        {"previewImageUrl", p.previewImageUrl},
				});
			}
			std::cout << nlohmann::json{{"ok", true}, {"packs", arr}}.dump() << "\n";
			return 0;
		}

		if (sub == "list-models")
		{
			if (argc < argOffset + 3)
			{
				PrintKenneyUsage();
				return 1;
			}
			std::string error;
			const auto packs = kenney::LoadManifest(fs::path(argv[argOffset]), error);
			if (!error.empty())
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", error}}.dump() << "\n";
				return 1;
			}
			const auto pack = kenney::FindPack(packs, argv[argOffset + 1]);
			if (!pack)
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", "unknown pack slug '" + std::string(argv[argOffset + 1]) + "'"}}.dump() << "\n";
				return 1;
			}
			const kenney::CacheResult cache = kenney::EnsurePackCached(*pack, fs::path(argv[argOffset + 2]));
			if (!cache.ok)
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", cache.error}}.dump() << "\n";
				return 1;
			}
			const auto entries = kenney::ListPackModels(cache.zipPath, pack->modelDir, error);
			if (!error.empty())
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", error}}.dump() << "\n";
				return 1;
			}
			nlohmann::json arr = nlohmann::json::array();
			for (const auto& e: entries)
			{
				arr.push_back({{"zipMemberPath", e.zipMemberPath}, {"fileName", e.fileName}});
			}
			std::cout << nlohmann::json{{"ok", true}, {"packCached", cache.wasAlreadyCached}, {"models", arr}}.dump() << "\n";
			return 0;
		}

		if (sub == "import")
		{
			if (argc < argOffset + 8)
			{
				PrintKenneyUsage();
				return 1;
			}
			std::string error;
			const auto packs = kenney::LoadManifest(fs::path(argv[argOffset]), error);
			if (!error.empty())
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", error}}.dump() << "\n";
				return 1;
			}
			const auto pack = kenney::FindPack(packs, argv[argOffset + 1]);
			if (!pack)
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", "unknown pack slug '" + std::string(argv[argOffset + 1]) + "'"}}.dump() << "\n";
				return 1;
			}

			kenney::ImportRequest request;
			request.pack = *pack;
			request.zipMemberPath = argv[argOffset + 2];
			request.projectRoot = fs::path(argv[argOffset + 3]);
			request.category = argv[argOffset + 4];
			request.propName = argv[argOffset + 5];
			request.displayName = argv[argOffset + 6];
			if (!ParseMass(argv[argOffset + 7], request.mass))
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", "invalid mass '" + std::string(argv[argOffset + 7]) + "'"}}.dump() << "\n";
				return 1;
			}
			request.cacheDir = fs::path(".temp/kenney-cache");
			for (int i = argOffset + 8; i < argc; ++i)
			{
				const std::string arg = argv[i];
				if (arg == "--no-catalog")
				{
					request.registerInCatalog = false;
				}
				else
				{
					request.cacheDir = fs::path(arg);
				}
			}

			const kenney::ImportResult result = [&]
			{
				const StdoutToStderr redirect;
				return kenney::ImportModel(request);
			}();
			if (!result.ok)
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", result.error}}.dump() << "\n";
				return 1;
			}
			const nlohmann::json out = {
			        {"ok", true},
			        {"modelPath", result.modelPath.generic_string()},
			        {"modelAlreadyPresent", result.modelAlreadyPresent},
			        {"texturePath", result.texturePath.generic_string()},
			        {"textureAlreadyPresent", result.textureAlreadyPresent},
			        {"bakedNow", result.bakedNow},
			        {"nativeSize", {result.nativeSize.x, result.nativeSize.y, result.nativeSize.z}},
			        {"creditsLine", result.creditsLine},
			        {"creditsAppended", result.creditsAppended},
			        {"creditsAlreadyPresent", result.creditsAlreadyPresent},
			        {"catalogEntry", result.catalogEntry},
			        {"catalogAppended", result.catalogAppended},
			        {"catalogAlreadyPresent", result.catalogAlreadyPresent},
			        {"catalogSkipped", result.catalogSkipped},
			        {"warnings", result.warnings},
			};
			std::cout << out.dump() << "\n";
			return 0;
		}

		if (sub == "import-pack")
		{
			if (argc < argOffset + 3)
			{
				PrintKenneyUsage();
				return 1;
			}
			std::string error;
			const auto packs = kenney::LoadManifest(fs::path(argv[argOffset]), error);
			if (!error.empty())
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", error}}.dump() << "\n";
				return 1;
			}
			const auto pack = kenney::FindPack(packs, argv[argOffset + 1]);
			if (!pack)
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", "unknown pack slug '" + std::string(argv[argOffset + 1]) + "'"}}.dump() << "\n";
				return 1;
			}

			kenney::BulkImportRequest request;
			request.pack = *pack;
			request.projectRoot = fs::path(argv[argOffset + 2]);
			request.cacheDir = fs::path(".temp/kenney-cache");
			for (int i = argOffset + 3; i < argc; ++i)
			{
				const std::string arg = argv[i];
				if (arg == "--no-catalog")
				{
					request.registerInCatalog = false;
				}
				else if (arg.rfind("--category=", 0) == 0)
				{
					request.category = arg.substr(std::strlen("--category="));
				}
				else if (arg.rfind("--filter=", 0) == 0)
				{
					request.filter = arg.substr(std::strlen("--filter="));
				}
				else if (arg.rfind("--mass=", 0) == 0)
				{
					if (!ParseMass(arg.substr(std::strlen("--mass=")), request.mass))
					{
						std::cout << nlohmann::json{{"ok", false}, {"error", "invalid --mass value in '" + arg + "'"}}.dump() << "\n";
						return 1;
					}
				}
				else
				{
					request.cacheDir = fs::path(arg);
				}
			}

			const kenney::BulkImportResult result = [&]
			{
				const StdoutToStderr redirect;
				return kenney::ImportModels(request);
			}();
			if (!result.ok)
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", result.error}}.dump() << "\n";
				return 1;
			}
			nlohmann::json modelPaths = nlohmann::json::array();
			for (const auto& p: result.modelPaths)
			{
				modelPaths.push_back(p.generic_string());
			}
			const nlohmann::json out = {
			        {"ok", true},
			        {"cancelled", result.cancelled},
			        {"matched", result.matched},
			        {"imported", result.imported},
			        {"alreadyPresent", result.alreadyPresent},
			        {"failed", result.failed},
			        {"failures", result.failures},
			        {"warnings", result.warnings},
			        {"modelPaths", modelPaths},
			};
			std::cout << out.dump() << "\n";
			return 0;
		}

		if (sub == "import-font")
		{
			if (argc < argOffset + 6)
			{
				PrintKenneyUsage();
				return 1;
			}
			std::string error;
			const auto packs = kenney::LoadManifest(fs::path(argv[argOffset]), error);
			if (!error.empty())
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", error}}.dump() << "\n";
				return 1;
			}
			const auto pack = kenney::FindPack(packs, argv[argOffset + 1]);
			if (!pack)
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", "unknown pack slug '" + std::string(argv[argOffset + 1]) + "'"}}.dump() << "\n";
				return 1;
			}

			kenney::FontImportRequest request;
			request.pack = *pack;
			request.zipMemberPath = argv[argOffset + 2];
			const std::string charMapArg = argv[argOffset + 3];
			request.charMapZipMemberPath = charMapArg == "-" ? std::string() : charMapArg;
			request.projectRoot = fs::path(argv[argOffset + 4]);
			request.fontName = argv[argOffset + 5];
			request.cacheDir = argc > argOffset + 6 ? fs::path(argv[argOffset + 6]) : fs::path(".temp/kenney-cache");

			const kenney::FontImportResult result = kenney::ImportFont(request);
			if (!result.ok)
			{
				std::cout << nlohmann::json{{"ok", false}, {"error", result.error}}.dump() << "\n";
				return 1;
			}
			const nlohmann::json out = {
			        {"ok", true},
			        {"fontPath", result.fontPath.generic_string()},
			        {"fontAlreadyPresent", result.fontAlreadyPresent},
			        {"charMapPath", result.charMapPath.generic_string()},
			        {"curvesPath", result.curvesPath.generic_string()},
			        {"bakedNow", result.bakedNow},
			        {"glyphCount", result.glyphCount},
			        {"creditsLine", result.creditsLine},
			        {"creditsAppended", result.creditsAppended},
			        {"creditsAlreadyPresent", result.creditsAlreadyPresent},
			        {"warnings", result.warnings},
			};
			std::cout << out.dump() << "\n";
			return 0;
		}

		PrintKenneyUsage();
		return 1;
	}
} // namespace

static int RunBakeCommand(int argc, char* argv[])
{
	if (argc < 4)
	{
		std::cerr << "Usage: AssetPacker bake <gltf-or-glb-path> <project-root>\n";
		return 1;
	}
	const fs::path modelPath = argv[2];
	const fs::path projectRoot = argv[3];
	ByteBuffer raw;
	if (!ReadWholeFile(modelPath, raw))
	{
		std::cerr << "AssetPacker bake: cannot read '" << modelPath.string() << "'\n";
		return 1;
	}
	const fs::path rel = fs::relative(modelPath, projectRoot);
	const auto result = MeshProcessor::Process(std::span<const std::byte>(raw.data(), raw.size()), modelPath, rel.generic_string(), projectRoot);
	if (!result.error.empty())
	{
		std::cerr << "AssetPacker bake: " << result.error << "\n";
		return 1;
	}
	if (result.meshData.empty() && result.animFiles.empty())
	{
		std::cerr << "AssetPacker bake: no mesh geometry or animations produced from '" << modelPath.string() << "'\n";
		return 1;
	}
	// Same output writer the Kenney importer uses (BakeOutputs.hpp) - tracked-write with
	// rollback-on-partial-failure, so a bake that dies partway never leaves a stale ".mesh
	// exists" signal for the next EnsureModelBaked/bake call to trust.
	const BakeWriteResult write = WriteBakedOutputs(result, modelPath, projectRoot);
	if (!write.ok)
	{
		std::cerr << "AssetPacker bake: " << write.error << "\n";
		return 1;
	}
	if (!result.meshData.empty())
	{
		std::cout << "wrote " << write.meshPath.string() << "\n";
	}
	for (const auto& [name, bytes] : result.animFiles)
	{
		if (!bytes.empty())
		{
			std::cout << "wrote " << (projectRoot / "animations" / name).string() << "\n";
		}
	}
	for (const std::string& w: write.warnings)
	{
		std::cerr << "AssetPacker bake: warning: " << w << "\n";
	}
	return 0;
}

// Thin CLI wrapper over the shared aether::assetpipeline::BakeAllModels walk (BakeAll.hpp) -
// PublishSteps.cpp's publish-time bake step uses the exact same function, so the CLI and a
// publish share one definition of "what needs baking" and one freshness check.
//
// Idempotent (a second run with no source changes bakes nothing) and quiet on a no-op run
// (no per-file output unless something is actually baked) but never silent: exactly one
// summary line is always printed, so a build step wiring this in has something to show for
// having run. Non-zero exit only on a genuine read/write failure - a source that legitimately
// produces no mesh (e.g. an animation-only glTF) is reported but does not fail the run, same
// reasoning Publish already used for this ambiguity.
static int RunBakeAllCommand(int argc, char* argv[])
{
	if (argc < 3)
	{
		std::cerr << "Usage: AssetPacker bake-all <project-root>\n";
		return 1;
	}
	const fs::path projectRoot = argv[2];
	const auto result = BakeAllModels(projectRoot);

	for (const std::string& baked: result.bakedModels)
	{
		std::cout << "AssetPacker bake-all: baked '" << baked << "'\n";
	}
	for (const std::string& skip: result.skippedModels)
	{
		std::cerr << "AssetPacker bake-all: skipped " << skip << "\n";
	}
	for (const std::string& warning: result.warnings)
	{
		std::cerr << "AssetPacker bake-all: warning: " << warning << "\n";
	}
	for (const std::string& failure: result.failures)
	{
		std::cerr << "AssetPacker bake-all: failed " << failure << "\n";
	}

	std::cout << "AssetPacker bake-all: " << result.baked << " baked, " << result.upToDate << " up to date";
	if (result.skipped > 0)
	{
		std::cout << ", " << result.skipped << " skipped (no mesh data)";
	}
	if (result.failed > 0)
	{
		std::cout << ", " << result.failed << " failed";
	}
	std::cout << "\n";
	return result.failed > 0 ? 1 : 0;
}

int main(int argc, char* argv[])
{
	if (argc >= 2 && std::string_view(argv[1]) == "migrate-assets")
	{
		if (argc < 3 || argc > 4 || (argc == 4 && std::string_view(argv[3]) != "--apply"))
		{
			std::cerr << "Usage: AssetPacker migrate-assets <project-root> [--apply]\n";
			return 1;
		}
		const bool apply = argc == 4;
		if (apply)
		{
			const auto baked = BakeAllModels(fs::path(argv[2]));
			if (baked.failed != 0)
			{
				for (const auto& failure: baked.failures)
				{
					std::cerr << "Asset migration bake failed: " << failure << "\n";
				}
				return 1;
			}
		}
		const auto report = aether::AssetCatalog::Migrate(fs::path(argv[2]), apply);
		if (!report)
		{
			std::cerr << "Asset migration failed: " << report.error().message << "\n";
			return 1;
		}
		for (const auto& change: report->changes)
		{
			std::cout << change << "\n";
		}
		if (apply && !report->backupDirectory.empty())
		{
			std::cout << "Backup: " << report->backupDirectory.generic_string() << "\n";
		}
		std::cout << (apply ? "Migration applied\n" : "Preview only; use --apply to migrate\n");
		return 0;
	}
	if (argc >= 2 && std::string_view(argv[1]) == "make-update")
	{
		if (argc < 5)
		{
			std::cerr << "Usage: AssetPacker make-update <new-game-dir> <update-dir> <first-release-dir> [<later-release-dir>]...\n";
			return 1;
		}
		const std::vector<fs::path> releases(argv + 4, argv + argc);
		const GameUpdateResult update = MakeGameUpdate(fs::path(argv[2]), fs::path(argv[3]), releases);
		(update.ok ? std::cout : std::cerr) << update.message << "\n";
		return update.ok ? 0 : 1;
	}
	if (argc >= 2 && std::string_view(argv[1]) == "move-asset")
	{
		if (argc != 5)
		{
			std::cerr << "Usage: AssetPacker move-asset <project-root> <source-relative> <destination-relative>\n";
			return 1;
		}
		auto catalog = aether::AssetCatalog::Load(fs::path(argv[2]));
		if (!catalog)
		{
			std::cerr << "Cannot load asset identities: " << catalog.error().message << "\n";
			return 1;
		}
		const auto moved = catalog->Move(fs::path(argv[3]), fs::path(argv[4]));
		if (!moved)
		{
			std::cerr << "Asset move failed: " << moved.error().message << "\n";
			return 1;
		}
		std::cout << "Moved " << argv[3] << " -> " << argv[4] << "\n";
		return 0;
	}
	if (argc >= 2 && std::string_view(argv[1]) == "asset-references")
	{
		if (argc != 4)
		{
			std::cerr << "Usage: AssetPacker asset-references <project-root> <uid-or-project-path>\n";
			return 1;
		}
		const auto catalog = aether::AssetCatalog::Load(fs::path(argv[2]));
		if (!catalog)
		{
			std::cerr << catalog.error().message << "\n";
			return 1;
		}
		const auto references = catalog->References(argv[3]);
		if (!references)
		{
			std::cerr << references.error().message << "\n";
			return 1;
		}
		nlohmann::json result = nlohmann::json::array();
		for (const auto& reference: *references)
		{
			result.push_back({{"document", reference.document}, {"field", reference.field}, {"uid", reference.uid}});
		}
		std::cout << result.dump(2) << "\n";
		return 0;
	}
	if (argc >= 2 && std::string(argv[1]) == "kenney")
	{
		return RunKenneyCommand(argc, argv, 2);
	}
	if (argc >= 2 && std::string(argv[1]) == "bake")
	{
		return RunBakeCommand(argc, argv);
	}
	if (argc >= 2 && std::string(argv[1]) == "bake-all")
	{
		return RunBakeAllCommand(argc, argv);
	}
	const auto args = ParseArgs(argc, argv);
	if (!args)
	{
		return 1;
	}

	const PackOptions options{
	        .compressionLevel = args->compressionLevel,
	        .importMaterials = args->importMaterials,
	        .projectLayout = args->project,
	        .target = args->target,
	};
	const PackResult result = args->project ? PackProject(args->sourceDir, args->outputPath, options) : PackDirectory(args->sourceDir, args->outputPath, options);
	if (!result.ok)
	{
		std::cerr << "AssetPacker: " << result.message << "\n";
		return 1;
	}
	return 0;
}
