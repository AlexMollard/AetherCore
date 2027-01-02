#include "AetherCore.hpp"
#include "debug/FileExplorerPanel.hpp"
#include "debug/AddToScene.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/ViewportWidgets.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <format>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
#	ifndef WIN32_LEAN_AND_MEAN
#		define WIN32_LEAN_AND_MEAN
#	endif
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	include <windows.h>

#	include <shellapi.h>
#endif

#include <imgui.h>

#include "animation/AnimationGraph.hpp"
#include "animation/Timeline.hpp"
#include "assets/AssetManager.hpp"
#include "assets/AssetCatalog.hpp"
#include "assets/AssetDatabase.hpp"
#include "assets/AssetSubsystem.hpp"
#include "scene/SceneSerializer.hpp"
#include "io/FileSystem.hpp"
#include "EditorDragDrop.hpp"
#include "debug/EditorShortcuts.hpp"
#include "Icons.hpp"
#include "debug/OpenInEditor.hpp"
#include "SceneSelection.hpp"
#include "editor/ModelImport.hpp"
#include "scene/World.hpp"
#include "scene/SceneSubsystem.hpp"
#include "utils/Logger.hpp"
#include "editor/EditorProjectContext.hpp"
#include "editor/ModelBake.hpp"
#include "editor/ScriptProblems.hpp"
#include "gpu/ResourceRegistry.hpp"
#include "utils/TomlConfig.hpp"
#include "imgui/ImguiSubsystem.hpp"
#include "io/FileUtil.hpp"
#include "material/MaterialSerializer.hpp"
#include "layers/AppLayer.hpp"
#include "material/TextureRegistry.hpp"
#include "mesh/PrimitiveMeshes.hpp"
#include "rendering/ModelPreviewService.hpp"
#include "rendering/RenderingSubsystem.hpp"
#include "utils/Profiler.hpp"

namespace aether::editor
{
	namespace
	{
		// Frames an asset is given to become resident before its thumbnail settles for what
	// it can get. Generous: a cold texture can take a while, and the cost of waiting is
	// an icon, while the cost of giving up early is a permanently wrong thumbnail.
	constexpr int kMaxThumbnailRetries = 600;
	// How long to wait for the bake pass to report it drew a slot before giving up on it.
	constexpr int kBakeTimeoutFrames = 240;
	constexpr double kAutoRescanSeconds = 4.0;
		constexpr int kMaxScanDepth = 24;

		std::string ToUtf8Path(const std::filesystem::path& path)
		{
			const auto bytes = path.generic_u8string();
			return std::string(bytes.begin(), bytes.end());
		}

		bool IsSubpath(const std::filesystem::path& relativePath)
		{
			const std::string generic = relativePath.generic_string();
			return !generic.empty() && !relativePath.is_absolute() && generic != "." && !generic.starts_with("../") && generic != "..";
		}

		template<std::size_t N>
		void CopyToPayload(char (&dst)[N], const std::string& src)
		{
			std::snprintf(dst, N, "%s", src.c_str());
		}

		dragdrop::FileKind InferFileKind(const std::filesystem::path& path)
		{
			return dragdrop::ClassifyFile(path);
		}

		dragdrop::FileKind FromSelectionKind(SceneSelection::AssetKind kind)
		{
			switch (kind)
			{
				case SceneSelection::AssetKind::Model:
					return dragdrop::FileKind::Model;
				case SceneSelection::AssetKind::Material:
					return dragdrop::FileKind::Material;
				case SceneSelection::AssetKind::Texture:
					return dragdrop::FileKind::Texture;
				case SceneSelection::AssetKind::Script:
					return dragdrop::FileKind::Script;
				case SceneSelection::AssetKind::Prefab:
					return dragdrop::FileKind::Prefab;
				case SceneSelection::AssetKind::Scene:
					return dragdrop::FileKind::Scene;
				case SceneSelection::AssetKind::None:
				case SceneSelection::AssetKind::File:
				default:
					return dragdrop::FileKind::Unknown;
			}
		}

		// (semantic identity in a quiet tint, never generic-editor primaries).
		const char* KindIcon(dragdrop::FileKind kind, bool isScript)
		{
			if (isScript)
			{
				return ICON_FA_CODE;
			}
			switch (kind)
			{
				case dragdrop::FileKind::Model:
					return ICON_FA_CUBE;
				case dragdrop::FileKind::Texture:
					return ICON_FA_IMAGE;
				case dragdrop::FileKind::Prefab:
					return ICON_FA_BOX_OPEN;
				case dragdrop::FileKind::Scene:
					return ICON_FA_FILM;
				case dragdrop::FileKind::Material:
					return ICON_FA_PALETTE;
				case dragdrop::FileKind::Script:
					return ICON_FA_CODE;
				case dragdrop::FileKind::Shader:
					return ICON_FA_WAND_MAGIC_SPARKLES;
				case dragdrop::FileKind::MaterialGraph:
				case dragdrop::FileKind::Unknown:
				default:
					return ICON_FA_FILE;
			}
		}

		ImVec4 KindTint(dragdrop::FileKind kind, bool isScript)
		{
			if (isScript)
			{
				return chrome::kMuted;
			}
			switch (kind)
			{
				case dragdrop::FileKind::Model:
				case dragdrop::FileKind::Prefab:
					return ImVec4(0.42f, 0.68f, 0.94f, 1.0f);
				case dragdrop::FileKind::Texture:
					return chrome::kSuccess;
				case dragdrop::FileKind::Material:
				case dragdrop::FileKind::MaterialGraph:
				case dragdrop::FileKind::Scene:
					return chrome::kAccentHi;
				case dragdrop::FileKind::Script:
				case dragdrop::FileKind::Shader:
					return chrome::kMuted;
				case dragdrop::FileKind::Unknown:
				default:
					return chrome::kFaint;
			}
		}

		bool IsClip(const std::string_view name)
		{
			return name.ends_with(".anim") || name.ends_with(".spriteanim.toml");
		}

		const char* EntryIcon(const auto& entry)
		{
			return IsClip(entry.name) ? ICON_FA_FILM : entry.name.ends_with(".animgraph.toml") ? ICON_FA_DIAGRAM_PROJECT : entry.name.ends_with(".timeline.toml") ? ICON_FA_TIMELINE : KindIcon(entry.kind, entry.kind == dragdrop::FileKind::Script);
		}

		ImVec4 EntryTint(const auto& entry)
		{
			return IsClip(entry.name) ? chrome::kMuted : KindTint(entry.kind, entry.kind == dragdrop::FileKind::Script);
		}

		int ScriptProblemsIn(const app::LayerContext& context, const auto& entry)
		{
			const auto* problems = entry.kind == dragdrop::FileKind::Script && !entry.isDirectory ? context.TryGet<ScriptProblems>() : nullptr;
			return problems != nullptr ? problems->CountIn(entry.path) : 0;
		}

		// How many problems a script has, in a pill that ends at `right`. Returns its width.
		float ProblemPill(ImDrawList* drawList, const ImVec2 right, const int count)
		{
			const std::string text = std::to_string(count);
			const float size = ImGui::GetFontSize() * 0.86f;
			const float half = std::floor(size * 0.5f) + 2.0f;
			const float textWidth = chrome::MeasureSized(size, text.c_str()).x;
			const float width = std::max(textWidth + 12.0f, half * 2.0f);
			drawList->AddRectFilled(ImVec2(right.x - width, right.y - half), ImVec2(right.x, right.y + half), chrome::U32(chrome::WithAlpha(chrome::kError, 0.28f)), half);
			chrome::TextSized(drawList, size, ImVec2(right.x - (width + textWidth) * 0.5f, std::floor(right.y - size * 0.5f)), chrome::kError, text.c_str());
			return width;
		}

		bool IsTextPreviewable(const std::filesystem::path& path)
		{
			std::string ext = path.extension().generic_string();
			std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return ext == ".cs" || ext == ".toml" || ext == ".md" || ext == ".txt" || ext == ".json" || ext == ".xml" || ext == ".csproj" || ext == ".slang" || ext == ".slangh" || ext == ".hlsl" || ext == ".glsl" || ext == ".ini";
		}

		const char* KindLabel(dragdrop::FileKind kind)
		{
			switch (kind)
			{
				case dragdrop::FileKind::Model:
					return "MODEL";
				case dragdrop::FileKind::Script:
					return "SCRIPT";
				case dragdrop::FileKind::Texture:
					return "TEXTURE";
				case dragdrop::FileKind::Prefab:
					return "PREFAB";
				case dragdrop::FileKind::Scene:
					return "SCENE";
				case dragdrop::FileKind::Material:
					return "MATERIAL";
				case dragdrop::FileKind::Shader:
					return "SHADER";
				case dragdrop::FileKind::MaterialGraph:
				case dragdrop::FileKind::Unknown:
				default:
					return "FILE";
			}
		}

		std::string FormatSize(std::uint64_t bytes)
		{
			char buf[32];
			if (bytes < 1024ull)
			{
				std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
			}
			else if (bytes < 1024ull * 1024ull)
			{
				std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
			}
			else
			{
				std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
			}
			return buf;
		}

		// Build output, and the dot-folders and dot-files that tools keep for themselves.
		bool IsIgnoredName(const std::string& name)
		{
			return name == "bin" || name == "obj" || name.starts_with('.');
		}

		// One spacing step for the whole panel: around the panes, inside a tile, between rows.
		constexpr float kGap = 8.0f;

		// Tree and list rows share a height, so the two panes line up.
		float RowHeight()
		{
			return ImGui::GetFontSize() + kGap;
		}

		// A row's name, cut with an ellipsis where the row runs out.
		void DrawRowName(ImDrawList* drawList, const float x, const float y, const float maxX, const std::string& name)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, chrome::kText);
			ImGui::RenderTextEllipsis(drawList, ImVec2(x, y), ImVec2(maxX, y + ImGui::GetFontSize() + 2.0f), maxX, name.c_str(), name.c_str() + name.size(), nullptr);
			ImGui::PopStyleColor();
		}

		// Every icon button in the toolbar, so the search field can be sized to leave room for them.
		ImVec2 ToolbarIconSize()
		{
			const float height = ImGui::GetFrameHeight();
			return {height * 1.2f, height};
		}

		void OpenInOS(const std::filesystem::path& path)
		{
#ifdef _WIN32
			ShellExecuteA(nullptr, "open", path.string().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
			std::system(("xdg-open \"" + path.string() + "\" &").c_str());
#endif
		}

		void ShowInOSExplorer(const std::filesystem::path& path)
		{
#ifdef _WIN32
			const std::string args = "/select,\"" + path.string() + "\"";
			ShellExecuteA(nullptr, "open", "explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
#else
			std::system(("xdg-open \"" + path.parent_path().string() + "\" &").c_str());
#endif
		}

		std::string TrimCopy(std::string_view text)
		{
			size_t first = 0;
			while (first < text.size() && std::isspace(static_cast<unsigned char>(text[first])) != 0)
			{
				++first;
			}
			size_t last = text.size();
			while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1])) != 0)
			{
				--last;
			}
			return std::string(text.substr(first, last - first));
		}

		bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needleLower)
		{
			if (needleLower.empty())
			{
				return true;
			}
			if (haystack.size() < needleLower.size())
			{
				return false;
			}
			for (std::size_t i = 0; i + needleLower.size() <= haystack.size(); ++i)
			{
				std::size_t j = 0;
				for (; j < needleLower.size(); ++j)
				{
					if (static_cast<char>(std::tolower(static_cast<unsigned char>(haystack[i + j]))) != needleLower[j])
					{
						break;
					}
				}
				if (j == needleLower.size())
				{
					return true;
				}
			}
			return false;
		}

		bool IsValidCSharpIdentifier(std::string_view name)
		{
			if (name.empty())
			{
				return false;
			}
			const auto isAlpha = [](char c)
			{
				return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_';
			};
			const auto isAlnum = [](char c)
			{
				return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
			};
			if (!isAlpha(name.front()) || !std::all_of(name.begin() + 1, name.end(), isAlnum))
			{
				return false;
			}
			constexpr std::string_view kKeywords[] = {"abstract",
			        "as",
			        "base",
			        "bool",
			        "break",
			        "byte",
			        "case",
			        "catch",
			        "char",
			        "checked",
			        "class",
			        "const",
			        "continue",
			        "decimal",
			        "default",
			        "delegate",
			        "do",
			        "double",
			        "else",
			        "enum",
			        "event",
			        "explicit",
			        "extern",
			        "false",
			        "finally",
			        "fixed",
			        "float",
			        "for",
			        "foreach",
			        "goto",
			        "if",
			        "implicit",
			        "in",
			        "int",
			        "interface",
			        "internal",
			        "is",
			        "lock",
			        "long",
			        "namespace",
			        "new",
			        "null",
			        "object",
			        "operator",
			        "out",
			        "override",
			        "params",
			        "private",
			        "protected",
			        "public",
			        "readonly",
			        "record",
			        "ref",
			        "return",
			        "sbyte",
			        "sealed",
			        "short",
			        "sizeof",
			        "stackalloc",
			        "static",
			        "string",
			        "struct",
			        "switch",
			        "this",
			        "throw",
			        "true",
			        "try",
			        "typeof",
			        "uint",
			        "ulong",
			        "unchecked",
			        "unsafe",
			        "ushort",
			        "using",
			        "virtual",
			        "void",
			        "volatile",
			        "while"};
			return std::find(std::begin(kKeywords), std::end(kKeywords), name) == std::end(kKeywords);
		}

		std::string BuildScriptTemplate(std::string_view typeName)
		{
			std::string src;
			src += "using AetherCore;\n\n";
			src += "namespace AetherGame;\n\n";
			src += "public sealed class ";
			src += typeName;
			src += " : EntityScript\n";
			src += "{\n";
			src += "\tpublic override void OnAttach()\n";
			src += "\t{\n";
			src += "\t}\n\n";
			src += "\tpublic override void OnUpdate(float deltaTime)\n";
			src += "\t{\n";
			src += "\t}\n";
			src += "}\n";
			return src;
		}

		bool CreateGameScriptFile(const std::filesystem::path& scriptDir, std::string_view typeName, std::string& error)
		{
			if (!io::file_util::CreateDirectories(scriptDir))
			{
				error = "Could not create the script directory.";
				return false;
			}

			const std::filesystem::path outPath = scriptDir / (std::string(typeName) + ".cs");
			if (io::file_util::Exists(outPath))
			{
				error = "A script file with that name already exists.";
				return false;
			}

			if (!io::file_util::WriteText(outPath, BuildScriptTemplate(typeName)))
			{
				error = "Could not write the script file.";
				return false;
			}
			return true;
		}

		void DrawPayloadPreview(const char* icon, const char* title, const char* detail, ImU32 iconColor)
		{
			const ImVec2 padding(10.0f, 7.0f);
			const ImVec2 gap(7.0f, 0.0f);
			const ImVec2 mouse = ImGui::GetMousePos();
			const ImVec2 iconSize = ImGui::CalcTextSize(icon);
			const ImVec2 titleSize = ImGui::CalcTextSize(title);
			const ImVec2 detailSize = detail != nullptr && detail[0] != '\0' ? ImGui::CalcTextSize(detail) : ImVec2(0.0f, 0.0f);
			const bool hasDetail = detailSize.x > 0.0f;
			const float lineGap = hasDetail ? 3.0f : 0.0f;
			const float textHeight = titleSize.y + (hasDetail ? detailSize.y + lineGap : 0.0f);
			const float height = std::max(ImGui::GetFrameHeight(), textHeight) + padding.y * 2.0f;
			const float textWidth = std::max(titleSize.x, detailSize.x);
			const float width = padding.x * 2.0f + iconSize.x + gap.x + textWidth;
			const ImVec2 min(mouse.x + 16.0f, mouse.y + 18.0f);
			const ImVec2 max(min.x + width, min.y + height);
			const ImVec2 textPos(min.x + padding.x, min.y + (height - textHeight) * 0.5f);
			const float titleX = textPos.x + iconSize.x + gap.x;

			ImDrawList* drawList = ImGui::GetForegroundDrawList();
			drawList->AddRectFilled(ImVec2(min.x + 2.0f, min.y + 3.0f), ImVec2(max.x + 2.0f, max.y + 3.0f), IM_COL32(0, 0, 0, 95), 5.0f);
			drawList->AddRectFilled(min, max, chrome::U32(chrome::kDragGhostBg), 5.0f);
			drawList->AddRect(min, max, chrome::U32(chrome::kDragGhostBorder), 5.0f, 0, 1.0f);
			drawList->AddText(textPos, iconColor, icon);
			drawList->AddText(ImVec2(titleX, textPos.y), ImGui::GetColorU32(ImGuiCol_Text), title);
			if (hasDetail)
			{
				drawList->AddText(ImVec2(titleX, textPos.y + titleSize.y + lineGap), ImGui::GetColorU32(ImGuiCol_TextDisabled), detail);
			}
		}
	} // namespace

	void FileExplorerPanel::OnAttach(app::LayerContext& context)
	{
		RefreshRoot(context);
	}

	void FileExplorerPanel::OnDetach(app::LayerContext& context)
	{
		ReleaseThumbnails(context);
	}

	void FileExplorerPanel::RefreshRoot(app::LayerContext& context)
	{
		const auto* project = context.TryGet<app::EditorProjectContext>();
		if (project == nullptr || !project->IsLoaded())
		{
			m_root.clear();
			m_scriptRoot.clear();
			m_projectName.clear();
			m_rootAvailable = false;
			m_tree = Entry{};
			ReleaseThumbnails(context);
			m_currentDir.clear();
			return;
		}

		m_root = project->root;
		m_scriptRoot = project->scriptsDir;
		m_projectName = project->name.empty() ? project->root.filename().generic_string() : project->name;
		std::error_code ec;
		m_rootAvailable = std::filesystem::exists(m_root, ec) && std::filesystem::is_directory(m_root, ec);
		m_createDir = m_root;
		ReleaseThumbnails(context);
		m_currentDir = m_root;
		m_treeDirty = true;
	}

	void FileExplorerPanel::RescanTree()
	{
		AE_PROFILE_ZONE();
		// Anything still running on the worker walked the tree before whatever made this
		// synchronous rescan necessary; its result is stale the moment this one lands.
		++m_scanGeneration;
		ApplyScan(ScanProject(m_root, m_projectName, m_rootAvailable));
	}

	void FileExplorerPanel::ApplyScan(ScanResult&& result)
	{
		m_tree = std::move(result.tree);
		m_fileCount = result.fileCount;
		m_dirCount = result.dirCount;
		m_scanError = std::move(result.error);
		m_lastScanTime = ImGui::GetTime();
		m_treeDirty = false;
	}

	FileExplorerPanel::ScanResult FileExplorerPanel::ScanProject(const std::filesystem::path& root, const std::string& name, const bool rootAvailable)
	{
		AE_PROFILE_ZONE();
		ScanResult result;
		result.tree.path = root;
		result.tree.name = name;
		result.tree.isDirectory = true;
		if (rootAvailable)
		{
			ScanDirectory(root, root, result.tree, 0, result);
		}
		return result;
	}

	void FileExplorerPanel::ScanDirectory(const std::filesystem::path& dir, const std::filesystem::path& root, Entry& out, const int depth, ScanResult& result)
	{
		if (depth > kMaxScanDepth)
		{
			return;
		}

		std::error_code ec;
		std::vector<std::filesystem::directory_entry> dirs;
		std::vector<std::filesystem::directory_entry> files;
		for (const auto& entry: std::filesystem::directory_iterator(dir, std::filesystem::directory_options::skip_permission_denied, ec))
		{
			if (ec)
			{
				break;
			}
			std::error_code typeEc;
			if (entry.is_directory(typeEc))
			{
				if (!IsIgnoredName(entry.path().filename().generic_string()))
				{
					dirs.push_back(entry);
				}
			}
			else if (entry.is_regular_file(typeEc) && entry.path().extension() != ".uid" && !IsIgnoredName(entry.path().filename().generic_string()) && entry.path().filename() != "asset-catalog.toml")
			{
				files.push_back(entry);
			}
		}
		if (ec)
		{
			result.error = "Some entries could not be read (" + ec.message() + ").";
		}

		const auto byNameNoCase = [](const auto& a, const auto& b)
		{
			const std::string an = a.path().filename().generic_string();
			const std::string bn = b.path().filename().generic_string();
			return std::lexicographical_compare(an.begin(), an.end(), bn.begin(), bn.end(), [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) < std::tolower(static_cast<unsigned char>(y)); });
		};
		std::sort(dirs.begin(), dirs.end(), byNameNoCase);
		std::sort(files.begin(), files.end(), byNameNoCase);

		out.children.reserve(dirs.size() + files.size());
		for (const auto& child: dirs)
		{
			Entry e;
			e.path = child.path();
			e.name = child.path().filename().generic_string();
			e.isDirectory = true;
			++result.dirCount;
			ScanDirectory(child.path(), root, e, depth + 1, result);
			out.children.push_back(std::move(e));
		}
		for (const auto& file: files)
		{
			Entry e;
			e.path = file.path();
			e.name = file.path().filename().generic_string();
			e.kind = InferFileKind(e.path);
			std::error_code sizeEc;
			e.sizeBytes = file.file_size(sizeEc);
			std::error_code timeEc;
			if (const auto written = file.last_write_time(timeEc); !timeEc)
			{
				e.writeTime = written.time_since_epoch().count();
			}

			e.payloadPath = ToUtf8Path(e.path);
			if (e.kind != dragdrop::FileKind::Script && !root.empty())
			{
				// e.path descends from root by construction, so the lexical form is exact.
				// std::filesystem::relative canonicalises both paths with several syscalls per
				// file, which made each rescan of a ~23k-file project take ~1.6 s.
				const std::filesystem::path relative = e.path.lexically_relative(root);
				if (!relative.empty() && IsSubpath(relative))
				{
					e.payloadPath = "project://" + relative.generic_string();
				}
			}
			++result.fileCount;
			out.children.push_back(std::move(e));
		}
	}

	void FileExplorerPanel::BeginRename(const Entry& entry)
	{
		m_renameTarget = entry.path;
		std::snprintf(m_renameBuf, sizeof(m_renameBuf), "%s", entry.name.c_str());
		m_renameFocusPending = true;
	}

	namespace
	{
		// Whole quoted paths only, so a reference to "Rock_Wet" is not counted as one to
		// "Rock" - the same rule the rewrite uses, kept here so the two cannot disagree.
		int CountQuotedRefs(const std::string& text, const std::string& vfs)
		{
			if (vfs.empty())
			{
				return 0;
			}
			int found = 0;
			for (std::size_t at = text.find(vfs); at != std::string::npos; at = text.find(vfs, at + vfs.size()))
			{
				const std::size_t after = at + vfs.size();
				if (after < text.size() && (text[after] == '\'' || text[after] == '"'))
				{
					++found;
				}
			}
			return found;
		}
	} // namespace

	std::string FileExplorerPanel::VfsPathFor(const std::filesystem::path& path) const
	{
		std::error_code ec;
		const std::filesystem::path rel = std::filesystem::relative(path, m_root, ec);
		if (ec || rel.empty() || rel.generic_string().starts_with(".."))
		{
			return {};
		}
		return "project://" + rel.generic_string();
	}

	namespace
	{
		// The project files that name any of these paths, one entry per mention. Empty when the
		// catalog cannot answer. Touches no panel state, so it can run on a worker.
		std::optional<std::vector<std::filesystem::path>> ReferencingDocuments(const std::filesystem::path& root, const std::vector<std::string>& paths)
		{
			std::vector<std::filesystem::path> documents;
			if (paths.empty())
			{
				return documents;
			}
			if (const auto catalog = AssetCatalog::Load(root))
			{
				for (const auto& path: paths)
				{
					const auto locations = catalog->References(catalog->Reference(path));
					if (!locations)
					{
						return std::nullopt;
					}
					for (const auto& reference: *locations)
					{
						documents.push_back(root / reference.document);
					}
				}
				return documents;
			}
			std::error_code ec;
			for (const auto& entry: std::filesystem::recursive_directory_iterator(root, ec))
			{
				if (ec)
				{
					break;
				}
				if (!entry.is_regular_file(ec) || entry.path().extension() != ".toml")
				{
					continue;
				}
				const auto text = io::file_util::ReadText(entry.path());
				if (!text)
				{
					continue;
				}
				for (const std::string& vfs: paths)
				{
					documents.insert(documents.end(), static_cast<std::size_t>(CountQuotedRefs(*text, vfs)), entry.path());
				}
			}
			return documents;
		}

		std::string Plural(const std::size_t count, const char* one, const char* many)
		{
			return std::to_string(count) + " " + (count == 1 ? one : many);
		}

		// "used by 1 material and 2 scenes", for the line under the files.
		std::string DescribeUse(const std::filesystem::path& root, const std::string& vfs)
		{
			const auto documents = ReferencingDocuments(root, {vfs});
			if (!documents)
			{
				return {};
			}
			const std::set<std::filesystem::path> unique(documents->begin(), documents->end());
			if (unique.empty())
			{
				return "no scene or material uses it";
			}
			std::array<std::size_t, 4> counts{};
			for (const auto& document: unique)
			{
				switch (InferFileKind(document))
				{
					case dragdrop::FileKind::Material:
					case dragdrop::FileKind::MaterialGraph:
						++counts[0];
						break;
					case dragdrop::FileKind::Scene:
						++counts[1];
						break;
					case dragdrop::FileKind::Prefab:
						++counts[2];
						break;
					default:
						++counts[3];
						break;
				}
			}
			constexpr std::array<std::pair<const char*, const char*>, 4> names{{{"material", "materials"}, {"scene", "scenes"}, {"prefab", "prefabs"}, {"other file", "other files"}}};
			std::string text;
			for (std::size_t i = 0; i < counts.size(); ++i)
			{
				if (counts[i] > 0)
				{
					text += (text.empty() ? "used by " : ", ") + Plural(counts[i], names[i].first, names[i].second);
				}
			}
			return text;
		}
	} // namespace

	int FileExplorerPanel::CountAssetReferences(const std::filesystem::path& target, const bool isDirectory) const
	{
		std::vector<std::string> paths;
		std::error_code ec;
		if (isDirectory)
		{
			for (const auto& entry: std::filesystem::recursive_directory_iterator(target, ec))
			{
				if (ec)
				{
					break;
				}
				if (entry.is_regular_file(ec))
				{
					if (std::string vfs = VfsPathFor(entry.path()); !vfs.empty())
					{
						paths.push_back(std::move(vfs));
					}
				}
			}
		}
		else if (std::string vfs = VfsPathFor(target); !vfs.empty())
		{
			paths.push_back(std::move(vfs));
		}
		const auto documents = ReferencingDocuments(m_root, paths);
		if (!documents)
		{
			return -1;
		}
		// A file inside the doomed directory referring to a sibling is going away too.
		return static_cast<int>(std::ranges::count_if(*documents, [&](const auto& document) { return !isDirectory || !IsSubpath(document.lexically_relative(target)); }));
	}

	bool FileExplorerPanel::RelocateAsset(app::LayerContext& context, const std::filesystem::path& oldPath, const std::filesystem::path& newPath)
	{
		auto catalog = AssetCatalog::Load(m_root);
		if (!catalog)
		{
			// Gameplay source files do not participate in asset identities, including in
			// legacy projects that have not migrated their assets yet.
			const auto isScript = [](const std::filesystem::path& path)
			{
				return path.extension() == ".cs" || path.extension() == ".rs";
			};
			std::error_code ec;
			const auto root = std::filesystem::weakly_canonical(m_root, ec);
			const auto source = ec ? std::filesystem::path{} : std::filesystem::weakly_canonical(oldPath, ec);
			const auto target = ec ? std::filesystem::path{} : std::filesystem::weakly_canonical(newPath, ec);
			// Nor does an empty folder, such as one just made and waiting for its name.
			const bool script = isScript(oldPath) && isScript(newPath) && std::filesystem::is_regular_file(source, ec) && !ec;
			const bool emptyFolder = !ec && std::filesystem::is_directory(source, ec) && !ec && std::filesystem::is_empty(source, ec) && !ec;
			if (!ec && (script || emptyFolder) && IsSubpath(source.lexically_relative(root)) && IsSubpath(target.lexically_relative(root)) && !std::filesystem::is_symlink(oldPath, ec) && !ec
			        && !std::filesystem::exists(target, ec) && !ec)
			{
				std::filesystem::rename(source, target, ec);
				if (!ec)
				{
					return true;
				}
				m_opError = (script ? "Could not move script: " : "Could not move folder: ") + ec.message();
				return false;
			}
			if (std::error_code missing; !std::filesystem::exists(m_root / "asset-catalog.toml", missing) && !missing)
			{
				m_opError = "Assets here cannot be moved or renamed until the project has asset IDs. Run: AssetPacker migrate-assets <project folder> --apply";
				return false;
			}
			m_opError = "Could not read this project's asset catalog: " + catalog.error().message;
			return false;
		}
		const auto result = catalog->Move(oldPath.lexically_relative(m_root), newPath.lexically_relative(m_root));
		if (!result)
		{
			m_opError = result.error().message;
			return false;
		}
		const auto refreshed = io::FileSystem::ReloadAssetCatalog();
		if (!refreshed)
		{
			m_opError = "Asset moved, but the live catalog could not reload: " + refreshed.error().message;
			return false;
		}
		const auto oldVfs = VfsPathFor(oldPath);
		const auto newVfs = VfsPathFor(newPath);
		app::scene::RetargetWorldAssetPaths(context.Get<World>(), oldVfs, newVfs);
		context.Get<AssetSubsystem>().GetTextureRegistry().RetargetPaths(oldVfs, newVfs);
		context.Get<AssetDatabase>().RetargetPaths(oldVfs, newVfs);
		auto& sceneState = context.Get<SceneSubsystem>();
		const auto& current = sceneState.GetCurrentScene();
		const auto currentVfs = current.contains("://") ? current : VfsPathFor(std::filesystem::path(app::scene::ScenesDirectory()) / (current + ".scene.toml"));
		if (currentVfs == oldVfs || (currentVfs.starts_with(oldVfs) && currentVfs.size() > oldVfs.size() && currentVfs[oldVfs.size()] == '/'))
		{
			sceneState.SetCurrentScene(io::FileSystem::AssetReference(newVfs + currentVfs.substr(oldVfs.size())));
		}
		return true;
	}

	bool FileExplorerPanel::ApplyRename(app::LayerContext& context, const std::filesystem::path& target, std::string_view newName)
	{
		const std::string trimmed = TrimCopy(newName);
		if (trimmed.empty() || trimmed.contains('/') || trimmed.contains('\\'))
		{
			m_opError = "Enter a plain file name (no path separators).";
			return false;
		}
		const std::filesystem::path newPath = target.parent_path() / trimmed;
		if (newPath == target)
		{
			return true;
		}
		std::error_code ec;
		if (std::filesystem::exists(newPath, ec))
		{
			m_opError = "Something with that name already exists.";
			return false;
		}
		if (!RelocateAsset(context, target, newPath))
		{
			return false;
		}
		m_opError.clear();
		m_selectedPath = ToUtf8Path(newPath);
		m_treeDirty = true;
		return true;
	}

	bool FileExplorerPanel::IsSelected(const std::string& path) const
	{
		return std::find(m_selectedPaths.begin(), m_selectedPaths.end(), path) != m_selectedPaths.end();
	}

	std::vector<std::string> FileExplorerPanel::VisibleOrder() const
	{
		std::vector<std::string> order;
		const Entry* dir = nullptr;
		const auto find = [&](const auto& self, const Entry& node) -> const Entry*
		{
			if (node.isDirectory && node.path == m_currentDir)
			{
				return &node;
			}
			for (const Entry& child: node.children)
			{
				if (!child.isDirectory)
				{
					continue;
				}
				if (const Entry* hit = self(self, child))
				{
					return hit;
				}
			}
			return nullptr;
		};
		dir = find(find, m_tree);
		if (dir == nullptr)
		{
			return order;
		}
		// The same ordering the grid draws with, so a shift-range covers what the eye sees
		// between the two clicks and the arrow keys move the way the tiles are laid out.
		for (const Entry* child: SortedChildren(*dir))
		{
			// Above the pictures, folders are buttons and not part of the grid.
			if (m_viewMode == ViewMode::List || !child->isDirectory)
			{
				order.push_back(ToUtf8Path(child->path));
			}
		}
		return order;
	}

	void FileExplorerPanel::ClickSelect(const Entry& entry, const bool ctrl, const bool shift)
	{
		const std::string path = ToUtf8Path(entry.path);
		if (shift && !m_selectedPath.empty())
		{
			const std::vector<std::string> order = VisibleOrder();
			const auto from = std::find(order.begin(), order.end(), m_selectedPath);
			const auto to = std::find(order.begin(), order.end(), path);
			if (from != order.end() && to != order.end())
			{
				auto first = from;
				auto last = to;
				if (first > last)
				{
					std::swap(first, last);
				}
				m_selectedPaths.assign(first, last + 1);
				return;
			}
		}
		if (ctrl)
		{
			if (const auto it = std::find(m_selectedPaths.begin(), m_selectedPaths.end(), path); it != m_selectedPaths.end())
			{
				m_selectedPaths.erase(it);
				return;
			}
			m_selectedPaths.push_back(path);
			return;
		}
		m_selectedPaths.assign(1, path);
	}

	std::filesystem::path FileExplorerPanel::PhysicalPathFor(const std::string_view vfsPath) const
	{
		constexpr std::string_view kPrefix = "project://";
		if (!vfsPath.starts_with(kPrefix) || m_root.empty())
		{
			return {};
		}
		return m_root / std::filesystem::path(std::string(vfsPath.substr(kPrefix.size())));
	}

	bool FileExplorerPanel::MoveEntry(app::LayerContext& context, const std::filesystem::path& source, const std::filesystem::path& destDir)
	{
		m_opError.clear();
		if (source.empty() || destDir.empty())
		{
			return false;
		}
		std::error_code ec;
		if (!std::filesystem::exists(source, ec))
		{
			m_opError = "That file is no longer there.";
			return false;
		}
		if (source.parent_path() == destDir)
		{
			// Already where it was dropped: not an error, just nothing to do.
			return false;
		}
		// A folder cannot be moved inside itself, which would otherwise detach the whole
		// subtree from the project.
		if (std::filesystem::is_directory(source, ec))
		{
			const std::filesystem::path rel = std::filesystem::relative(destDir, source, ec);
			if (!ec && IsSubpath(rel))
			{
				m_opError = "A folder cannot be moved into itself.";
				return false;
			}
		}
		const std::filesystem::path target = destDir / source.filename();
		if (std::filesystem::exists(target, ec))
		{
			m_opError = target.filename().generic_string() + " already exists there.";
			return false;
		}
		if (!RelocateAsset(context, source, target))
		{
			return false;
		}
		if (m_selectedPath == ToUtf8Path(source))
		{
			m_selectedPath = ToUtf8Path(target);
			m_createDir = target.parent_path();
		}
		m_treeDirty = true;
		return true;
	}

	bool FileExplorerPanel::AcceptFileDropIntoFolder(app::LayerContext& context, const std::filesystem::path& destDir)
	{
		if (!ImGui::BeginDragDropTarget())
		{
			return false;
		}
		bool moved = false;
		if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(dragdrop::kFilePayload); payload != nullptr && payload->DataSize == sizeof(dragdrop::FilePayload))
		{
			const auto* file = static_cast<const dragdrop::FilePayload*>(payload->Data);
			const std::filesystem::path dragged = PhysicalPathFor(file->path);
			// Dragging one of several selected assets moves all of them, which is what the
			// highlight promises. Dragging an unselected one moves just that one.
			if (!dragged.empty() && IsSelected(ToUtf8Path(dragged)) && m_selectedPaths.size() > 1)
			{
				for (const std::string& path: m_selectedPaths)
				{
					moved = MoveEntry(context, std::filesystem::u8path(path), destDir) || moved;
				}
				m_selectedPaths.clear();
			}
			else
			{
				moved = MoveEntry(context, dragged, destDir);
			}
		}
		else if (const ImGuiPayload* scriptPayload = ImGui::AcceptDragDropPayload(dragdrop::kScriptPayload); scriptPayload != nullptr && scriptPayload->DataSize == sizeof(dragdrop::ScriptPayload))
		{
			// A script's payload already carries its physical path, because a script is
			// dragged to be attached rather than to be resolved through the VFS.
			const auto* script = static_cast<const dragdrop::ScriptPayload*>(scriptPayload->Data);
			moved = MoveEntry(context, std::filesystem::u8path(script->sourcePath), destDir);
		}
		ImGui::EndDragDropTarget();
		if (moved)
		{
			// Thumbnails are keyed by path, so the moved asset's entry is now stale.
			ReleaseThumbnails(context);
		}
		return moved;
	}

	bool FileExplorerPanel::DuplicateEntry(const std::filesystem::path& target)
	{
		const std::filesystem::path parent = target.parent_path();
		const std::string stem = target.stem().generic_string();
		const std::string ext = target.extension().generic_string();
		std::filesystem::path copyPath;
		for (int i = 1; i <= 32; ++i)
		{
			const std::string suffix = (i == 1) ? " Copy" : (" Copy " + std::to_string(i));
			std::string copyName = stem;
			copyName += suffix;
			copyName += ext;
			copyPath = parent / copyName;
			std::error_code existsEc;
			if (!std::filesystem::exists(copyPath, existsEc))
			{
				break;
			}
			copyPath.clear();
		}
		if (copyPath.empty())
		{
			m_opError = "Too many copies already exist.";
			return false;
		}
		std::error_code ec;
		std::filesystem::copy_file(target, copyPath, ec);
		if (ec)
		{
			m_opError = "Duplicate failed (" + ec.message() + ").";
			return false;
		}
		m_opError.clear();
		m_selectedPath = ToUtf8Path(copyPath);
		m_treeDirty = true;
		return true;
	}

	void FileExplorerPanel::BeginDelete(const Entry& entry)
	{
		m_deleteTargets.clear();
		const std::string path = ToUtf8Path(entry.path);

		// Deleting one of several selected removes all of them, matching what a drag does.
		// Deleting an unselected one removes just it.
		if (IsSelected(path) && m_selectedPaths.size() > 1)
		{
			for (const std::string& selected: m_selectedPaths)
			{
				if (const Entry* found = FindEntryByPath(selected))
				{
					m_deleteTargets.push_back({found->path, found->isDirectory});
				}
			}
		}
		if (m_deleteTargets.empty())
		{
			m_deleteTargets.push_back({entry.path, entry.isDirectory});
		}

		// Counted once, when the dialog opens: each of these walks every project file.
		m_deleteReferenceCount = 0;
		for (const DeleteTarget& target: m_deleteTargets)
		{
			const int count = CountAssetReferences(target.path, target.isDirectory);
			if (count < 0)
			{
				m_opError = "Cannot validate asset references; repair the project index before deleting.";
				m_deleteTargets.clear();
				return;
			}
			m_deleteReferenceCount += count;
		}
		m_openDeletePopup = true;
	}

	bool FileExplorerPanel::DeleteEntry(const std::filesystem::path& target, const bool isDirectory)
	{
		// Try the recycle bin first. A confirmed delete is still a delete the user can regret,
		// and every other application on the machine leaves it recoverable; a permanent
		// remove_all on a folder took the whole subtree with no way back.
		if (io::file_util::MoveToTrash(target))
		{
			m_opError.clear();
			if (m_selectedPath == ToUtf8Path(target))
			{
				m_selectedPath.clear();
			}
			m_treeDirty = true;
			return true;
		}

		// No trash on this platform, or the shell refused. Fall back to the permanent delete
		// rather than leaving the file there after the user confirmed.
		std::error_code ec;
		if (isDirectory)
		{
			std::filesystem::remove_all(target, ec);
		}
		else
		{
			std::filesystem::remove(target, ec);
		}
		if (ec)
		{
			m_opError = "Delete failed (" + ec.message() + ").";
			return false;
		}
		m_opError.clear();
		if (m_selectedPath == ToUtf8Path(target))
		{
			m_selectedPath.clear();
		}
		m_treeDirty = true;
		return true;
	}

	void FileExplorerPanel::LoadSettings(TomlConfig& config, app::LayerContext& context)
	{
		(void) context;
		// The open FOLDER is deliberately not restored: it is a project path, and these
		// settings outlive the project they were written in.
		m_viewMode = config.GetFloat("fileexplorer.viewmode", 0.0f) >= 0.5f ? ViewMode::List : ViewMode::Grid;
		m_tileSize = std::clamp(config.GetFloat("fileexplorer.picturesize", m_tileSize), 40.0f, 160.0f);
		const int sort = std::clamp(static_cast<int>(config.GetFloat("fileexplorer.sortmode", 0.0f)), 0, static_cast<int>(SortMode::Modified));
		m_sortMode = static_cast<SortMode>(sort);
		m_sortDescending = config.GetBool("fileexplorer.sortdescending", m_sortDescending);
	}

	void FileExplorerPanel::SaveSettings(TomlConfig& config, app::LayerContext& context) const
	{
		(void) context;
		config.Set("fileexplorer.viewmode", m_viewMode == ViewMode::List ? 1.0f : 0.0f);
		config.Set("fileexplorer.picturesize", m_tileSize);
		config.Set("fileexplorer.sortmode", static_cast<float>(static_cast<int>(m_sortMode)));
		config.Set("fileexplorer.sortdescending", m_sortDescending);
	}

	void FileExplorerPanel::OnImGui(app::LayerContext& context)
	{
		AE_PROFILE_ZONE();

		if (const auto* project = context.TryGet<app::EditorProjectContext>(); project == nullptr || !project->IsLoaded() || project->root != m_root)
		{
			RefreshRoot(context);
		}

		BeginWindow();

		if (!m_rootAvailable)
		{
			chrome::EmptyState(ICON_FA_FOLDER_OPEN, "No project open");
			ImGui::End();
			return;
		}

		if (auto* selection = context.TryGet<SceneSelection>(); selection != nullptr && selection->HasAsset())
		{
			const auto& asset = selection->SelectedAsset();
			if (asset.path != m_lastAdoptedAsset)
			{
				m_lastAdoptedAsset = asset.path;
				if (asset.path != m_selectedPath && asset.path != m_selectedPayloadPath)
				{
					m_selectedPath = asset.path;
					m_selectedPayloadPath = asset.path;
					m_selectedKind = FromSelectionKind(asset.kind);
					m_selectedIsDirectory = false;
				}
			}
		}

		// Another panel asking us to show a folder. Consuming it here (rather than each panel
		// opening the OS file manager) is what keeps this the only asset browser.
		if (auto* selection = context.TryGet<SceneSelection>(); selection != nullptr)
		{
			if (std::string reveal = selection->ConsumeRevealRequest(); !reveal.empty())
			{
				const std::filesystem::path revealPath = reveal.starts_with("project://") ? PhysicalPathFor(reveal) : std::filesystem::u8path(reveal);
				std::error_code revealEc;
				if (std::filesystem::exists(revealPath, revealEc))
				{
					const bool isFile = !std::filesystem::is_directory(revealPath, revealEc);
					m_treeDirty = true;
					RescanTree();
					m_search[0] = '\0';
					OpenDirectory(context, isFile ? revealPath.parent_path() : revealPath);
					if (const Entry* entry = isFile ? FindEntryByPath(ToUtf8Path(revealPath)) : nullptr)
					{
						m_selectedPath = ToUtf8Path(entry->path);
						m_selectedPayloadPath = entry->payloadPath;
						m_selectedKind = entry->kind;
						m_selectedIsDirectory = false;
						m_selectedPaths.assign(1, m_selectedPath);
					}
				}
			}
		}

		// Staleness rescan: walk on a worker and swap the tree in on a later frame. Walking a
		// large project here stalled the whole editor every kAutoRescanSeconds.
		if (m_pendingScan.valid())
		{
			if (m_pendingScan.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
			{
				ScanResult result = m_pendingScan.get();
				if (m_pendingScanGeneration == m_scanGeneration && !m_treeDirty)
				{
					ApplyScan(std::move(result));
				}
			}
		}
		else if (!m_treeDirty && ImGui::GetTime() - m_lastScanTime > kAutoRescanSeconds)
		{
			m_pendingScanGeneration = m_scanGeneration;
			m_pendingScan = std::async(std::launch::async, &FileExplorerPanel::ScanProject, m_root, m_projectName, m_rootAvailable);
		}
		if (m_treeDirty)
		{
			RescanTree();
			if (!m_renameAfterScan.empty())
			{
				if (const Entry* fresh = FindEntryByPath(ToUtf8Path(m_renameAfterScan)))
				{
					BeginRename(*fresh);
					OpenDirectory(context, m_renameAfterScan.parent_path());
					m_selectedPath = ToUtf8Path(m_renameAfterScan);
					m_selectedPaths.assign(1, m_selectedPath);
				}
				m_renameAfterScan.clear();
			}
		}

		m_thumbnailLoadsThisFrame = 0;

		DrawToolbar(context);
		const bool searching = m_search[0] != '\0';
		if (!searching)
		{
			DrawBreadcrumb(context);
		}
		DrawTypeChips();
		ImGui::Separator();

		if (!m_opError.empty() || !m_scanError.empty())
		{
			ImGui::TextColored(chrome::kError, "%s", !m_opError.empty() ? m_opError.c_str() : m_scanError.c_str());
		}

		ImGui::PushStyleColor(ImGuiCol_Header, chrome::kSelectionBg);
		ImGui::PushStyleColor(ImGuiCol_HeaderHovered, chrome::kHoverBg);
		ImGui::PushStyleColor(ImGuiCol_HeaderActive, chrome::WithAlpha(chrome::kAccent, 0.35f));

		ImGui::BeginChild("##feRows", ImVec2(0.0f, -(ImGui::GetFontSize() + kGap * 2.0f)));
		if (searching)
		{
			DrawSearchResults(context, m_tree);
		}
		else
		{
			DrawFolderContents(context);
			HandleContentsSelectionGestures(context);
			HandleContentsShortcuts(context);
		}
		ImGui::EndChild();
		DrawContentsStatus();
		ImGui::PopStyleColor(3);

		PumpMaterialThumbnailBakes(context);

		DrawPendingPopups(context);
		ImGui::End();
	}

	void FileExplorerPanel::DrawToolbar(app::LayerContext& context)
	{
		(void) context;
		if (m_openNewPopup)
		{
			ImGui::OpenPopup("##feNew");
			m_openNewPopup = false;
		}
		if (chrome::OutlineButton(ICON_FA_PLUS " New"))
		{
			if (m_createDir.empty())
			{
				m_createDir = m_root;
			}
			ImGui::OpenPopup("##feNew");
		}
		ImGui::SetItemTooltip("Create a script, material or folder in the open folder");
		const bool creating = viewportui::BeginMenu("##feNew", false, 180.0f);
		if (creating)
		{
			DrawCreateMenuItems(m_createDir.empty() ? m_root : m_createDir);
		}
		viewportui::EndMenu(creating);

		ImGui::SameLine();
		const ImVec2 iconSize = ToolbarIconSize();
		const float searchButtonsWidth = 2.0f * (iconSize.x + ImGui::GetStyle().ItemSpacing.x);
		// Too narrow for one row: the search and its buttons move down instead of clipping.
		if (ImGui::GetContentRegionAvail().x < 60.0f + searchButtonsWidth)
		{
			ImGui::NewLine();
		}
		viewportui::SearchInput("##feSearch", "Search the whole project", m_search, sizeof(m_search), std::max(60.0f, ImGui::GetContentRegionAvail().x - searchButtonsWidth));

		ImGui::SameLine();
		const bool grid = m_viewMode == ViewMode::Grid;
		if (chrome::GhostIconButton(grid ? ICON_FA_LIST : ICON_FA_TABLE_CELLS_LARGE, "##feView", iconSize))
		{
			m_viewMode = grid ? ViewMode::List : ViewMode::Grid;
		}
		ImGui::SetItemTooltip(grid ? "Switch to list view" : "Switch to grid view");
		ImGui::SameLine();
		DrawSortMenu();
	}

	// Draws the inline rename input when `entry` is the active rename target. Returns
	// true when it consumed the row (the caller pushed an ID and must PopID + return).
	bool FileExplorerPanel::DrawActiveRename(app::LayerContext& context, const Entry& entry)
	{
		if (m_renameTarget != entry.path)
		{
			return false;
		}
		if (m_renameFocusPending)
		{
			ImGui::SetKeyboardFocusHere();
			m_renameFocusPending = false;
		}
		if (ImGui::InputText("##feRename", m_renameBuf, sizeof(m_renameBuf), ImGuiInputTextFlags_EnterReturnsTrue))
		{
			ApplyRename(context, m_renameTarget, m_renameBuf);
			m_renameTarget.clear();
		}
		if (ImGui::IsKeyPressed(ImGuiKey_Escape) || (!ImGui::IsItemActive() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsItemHovered()))
		{
			m_renameTarget.clear();
		}
		return true;
	}

	void FileExplorerPanel::DrawFileRow(app::LayerContext& context, const Entry& entry)
	{
		ImGui::PushID(ToUtf8Path(entry.path).c_str());

		ImGui::SetNextItemWidth(-1.0f);
		if (DrawActiveRename(context, entry))
		{
			ImGui::PopID();
			return;
		}

		const bool selected = IsSelected(ToUtf8Path(entry.path));
		ImGui::Selectable("##feRow", selected, ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_AllowOverlap, ImVec2(0.0f, RowHeight()));

		{
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const ImVec2 rowMin = ImGui::GetItemRectMin();
			const ImVec2 rowMax = ImGui::GetItemRectMax();
			const float textY = rowMin.y + (rowMax.y - rowMin.y - ImGui::GetFontSize()) * 0.5f;
			const float iconX = rowMin.x + kGap;
			const float nameX = iconX + ImGui::GetFontSize() * 1.5f;
			const char* icon = entry.isDirectory ? ICON_FA_FOLDER : EntryIcon(entry);
			const int problems = ScriptProblemsIn(context, entry);
			const ImVec4 tint = entry.isDirectory ? chrome::WithAlpha(chrome::kAccent, 0.9f) : problems > 0 ? chrome::kError : EntryTint(entry);
			drawList->AddText(ImVec2(iconX, textY), chrome::U32(tint), icon);
			const std::string trailing = problems > 0 ? std::string() : entry.isDirectory ? FolderCountText(entry) : FormatSize(entry.sizeBytes);
			const float trailingW = problems > 0 ? ProblemPill(drawList, ImVec2(rowMax.x - kGap, (rowMin.y + rowMax.y) * 0.5f), problems) : chrome::MeasureSized(12.0f, trailing.c_str()).x;
			chrome::TextSized(drawList, 12.0f, ImVec2(rowMax.x - trailingW - kGap, textY + 1.0f), chrome::kFaint, trailing.c_str());
			DrawRowName(drawList, nameX, textY, rowMax.x - trailingW - kGap * 2.0f, entry.name);
			if (selected)
			{
				drawList->AddRectFilled(rowMin, ImVec2(rowMin.x + 3.0f, rowMax.y), chrome::U32(chrome::kSelectionBar));
			}
		}

		if (entry.isDirectory)
		{
			// Same gestures the grid gives a folder, so the two views behave alike.
			if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
			{
				const ImGuiIO& io = ImGui::GetIO();
				ClickSelect(entry, io.KeyCtrl, io.KeyShift);
				m_selectedPath = ToUtf8Path(entry.path);
				m_selectedIsDirectory = true;
				m_createDir = entry.path;
			}
			if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
			{
				m_pendingOpenDir = entry.path;
			}
			AcceptFileDropIntoFolder(context, entry.path);
			DrawRowContextMenu(context, entry);
			ImGui::PopID();
			return;
		}

		ApplyEntryInteractions(context, entry);
		ImGui::PopID();
	}

	void FileExplorerPanel::ApplyEntryInteractions(app::LayerContext& context, const Entry& entry)
	{
		const bool isScript = entry.kind == dragdrop::FileKind::Script;

		if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
		{
			const ImGuiIO& io = ImGui::GetIO();
			ClickSelect(entry, io.KeyCtrl, io.KeyShift);
			m_selectedPath = ToUtf8Path(entry.path);
			m_selectedPayloadPath = entry.payloadPath;
			m_selectedKind = entry.kind;
			m_selectedIsDirectory = false;
			m_createDir = entry.path.parent_path();
			if (auto* selection = context.TryGet<SceneSelection>())
			{
				selection->SelectAsset(ToSelectionKind(entry.kind), isScript ? ToUtf8Path(entry.path) : entry.payloadPath, entry.name);
			}
		}
		if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
		{
			if (isScript)
			{
				OpenInEditor(ToUtf8Path(entry.path), 0);
			}
			else
			{
				OpenInOS(entry.path);
			}
		}

		if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip))
		{
			if (isScript)
			{
				dragdrop::ScriptPayload payload{};
				CopyToPayload(payload.typeName, entry.path.stem().generic_string());
				CopyToPayload(payload.sourcePath, ToUtf8Path(entry.path));
				ImGui::SetDragDropPayload(dragdrop::kScriptPayload, &payload, sizeof(payload));
				DrawPayloadPreview(ICON_FA_CODE, payload.typeName, payload.sourcePath, chrome::U32(chrome::kAccentHi));
			}
			else
			{
				dragdrop::FilePayload payload{};
				payload.kind = entry.kind;
				CopyToPayload(payload.path, entry.payloadPath);
				CopyToPayload(payload.displayName, entry.name);
				ImGui::SetDragDropPayload(dragdrop::kFilePayload, &payload, sizeof(payload));
				DrawPayloadPreview(KindIcon(entry.kind, false), entry.name.c_str(), payload.path, chrome::U32(KindTint(entry.kind, false)));
			}
			ImGui::EndDragDropSource();
		}

		DrawRowContextMenu(context, entry);
	}

	FileExplorerPanel::Entry* FileExplorerPanel::FindDirectory(Entry& node, const std::filesystem::path& dir)
	{
		if (node.isDirectory && node.path == dir)
		{
			return &node;
		}
		for (Entry& child: node.children)
		{
			if (!child.isDirectory)
			{
				continue;
			}
			if (Entry* found = FindDirectory(child, dir))
			{
				return found;
			}
		}
		return nullptr;
	}

	void FileExplorerPanel::OpenDirectory(app::LayerContext& context, const std::filesystem::path& dir)
	{
		if (m_currentDir == dir)
		{
			return;
		}
		// Thumbnails are scoped to the folder on screen. Keeping every folder ever visited
		// would grow without bound in a big project, and a folder's worth reloads cheaply.
		ReleaseThumbnails(context);
		m_currentDir = dir;
		m_createDir = dir;
		m_selectedPaths.clear();
	}

	void FileExplorerPanel::DrawFolderButton(app::LayerContext& context, const Entry& entry, const bool first)
	{
		const float iconWidth = ImGui::CalcTextSize(ICON_FA_FOLDER).x;
		const float width = kGap * 3.0f + iconWidth + ImGui::CalcTextSize(entry.name.c_str()).x;
		if (!first)
		{
			chrome::SameLineOrWrap(width, kGap * 0.75f);
		}

		const std::string path = ToUtf8Path(entry.path);
		ImGui::PushID(path.c_str());
		ImGui::SetNextItemWidth(std::max(width, ImGui::GetFontSize() * 9.0f));
		if (DrawActiveRename(context, entry))
		{
			ImGui::PopID();
			return;
		}
		app::NameNextWidget(entry.name);
		if (ImGui::InvisibleButton("##folder",ImVec2(width, ImGui::GetFrameHeight() + 2.0f)))
		{
			if (ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift)
			{
				ClickSelect(entry, true, false);
				m_selectedPath = path;
				m_selectedIsDirectory = true;
			}
			else
			{
				m_pendingOpenDir = entry.path;
			}
		}
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();
		const float textY = min.y + (max.y - min.y - ImGui::GetFontSize()) * 0.5f;
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, chrome::U32(IsSelected(path) ? chrome::kSelectionBg : chrome::kPanelHi), 4.0f);
		if (ImGui::IsItemHovered())
		{
			drawList->AddRectFilled(min, max, chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.16f)), 4.0f);
		}
		drawList->AddRect(min, max, chrome::U32(chrome::kStroke), 4.0f);
		drawList->AddText(ImVec2(min.x + kGap, textY), chrome::U32(chrome::WithAlpha(chrome::kAccent, entry.children.empty() ? 0.45f : 1.0f)), ICON_FA_FOLDER);
		drawList->AddText(ImVec2(min.x + kGap * 2.0f + iconWidth, textY), chrome::U32(chrome::kText), entry.name.c_str());
		ImGui::SetItemTooltip("%s", FolderCountText(entry).c_str());
		AcceptFileDropIntoFolder(context, entry.path);
		DrawRowContextMenu(context, entry);
		ImGui::PopID();
	}

	void FileExplorerPanel::DrawBreadcrumb(app::LayerContext& context)
	{
		// The path back to the project root, each step clickable, so getting out of a deep
		// folder does not mean hunting for it again in the tree.
		std::vector<std::filesystem::path> crumbs;
		for (std::filesystem::path p = m_currentDir; !p.empty(); p = p.parent_path())
		{
			crumbs.push_back(p);
			if (p == m_root || p.parent_path() == p)
			{
				break;
			}
		}
		std::reverse(crumbs.begin(), crumbs.end());

		const auto label = [&](const std::size_t i)
		{
			return crumbs[i] == m_root ? m_projectName : crumbs[i].filename().generic_string();
		};
		const float arrow = ImGui::GetFontSize() * 0.66f;
		const auto crumbWidth = [&](const std::string& text)
		{
			return ImGui::CalcTextSize(text.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.0f + arrow;
		};
		std::filesystem::path open;
		// The folder icon is the project itself, so its name is only spelled out at the top.
		if (chrome::GhostIconButton(ICON_FA_FOLDER, "##feRoot", ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()), chrome::kAccent))
		{
			open = m_root;
		}
		ImGui::SetItemTooltip("%s", m_projectName.c_str());
		AcceptFileDropIntoFolder(context, m_root);
		ImGui::SameLine(0.0f, 0.0f);

		// The open folder is the end of the path, so a narrow panel drops steps from the front.
		const std::size_t top = crumbs.size() > 1 ? 1 : 0;
		std::size_t first = crumbs.size() - 1;
		float room = ImGui::GetContentRegionAvail().x - crumbWidth(label(first)) - crumbWidth("\xE2\x80\xA6");
		while (first > top && room >= crumbWidth(label(first - 1)))
		{
			--first;
			room -= crumbWidth(label(first));
		}

		const auto separator = [arrow]()
		{
			ImGui::SameLine(0.0f, 0.0f);
			const ImVec2 at = ImGui::GetCursorScreenPos();
			chrome::TextSized(ImGui::GetWindowDrawList(), arrow, ImVec2(at.x, at.y + (ImGui::GetFrameHeight() - arrow) * 0.5f), chrome::kFaint, ICON_FA_CHEVRON_RIGHT);
			ImGui::Dummy(ImVec2(arrow, ImGui::GetFrameHeight()));
			ImGui::SameLine(0.0f, 0.0f);
		};
		if (first > top)
		{
			if (chrome::GhostButton("\xE2\x80\xA6", ImVec2(0.0f, 0.0f), chrome::kMuted))
			{
				open = crumbs[first - 1];
			}
			separator();
		}
		for (std::size_t i = first; i < crumbs.size(); ++i)
		{
			if (i > first)
			{
				separator();
			}
			ImGui::PushID(static_cast<int>(i));
			const bool last = i + 1 == crumbs.size();
			if (chrome::GhostButton(label(i).c_str(), ImVec2(0.0f, 0.0f), last ? chrome::kText : chrome::kMuted))
			{
				open = crumbs[i];
			}
			AcceptFileDropIntoFolder(context, crumbs[i]);
			ImGui::PopID();
		}
		if (!open.empty())
		{
			OpenDirectory(context, open);
		}
	}

	const FileExplorerPanel::Thumbnail* FileExplorerPanel::ThumbnailFor(app::LayerContext& context, const Entry& entry)
	{
		const bool isTexture = entry.kind == dragdrop::FileKind::Texture;
		const bool isMaterial = entry.kind == dragdrop::FileKind::Material;
		const bool isModel = entry.kind == dragdrop::FileKind::Model;
		if (!isTexture && !isMaterial && !isModel)
		{
			return nullptr;
		}
		if (isModel)
		{
			// A model has nothing to resolve here - it is rendered by the baker, not sampled
			// from a file. The entry exists so the bake pump has somewhere to record its slot.
			const std::string modelKey = ToUtf8Path(entry.path);
			Thumbnail& modelThumb = m_thumbnails[modelKey];
			if (modelThumb.stamp != entry.writeTime)
			{
				InvalidateThumbnail(context, modelThumb);
				modelThumb.stamp = entry.writeTime;
				modelThumb.resolved = true;
			}
			return &modelThumb;
		}
		const std::string key = ToUtf8Path(entry.path);
		if (const auto it = m_thumbnails.find(key); it != m_thumbnails.end())
		{
			if (it->second.stamp == entry.writeTime)
			{
				return &it->second;
			}
			// The asset changed on disk - saving a material, recompiling its graph - so what
			// was built from the old contents is stale.
			InvalidateThumbnail(context, it->second);
		}

		// Budgeted: a folder of hundreds of assets fills in over several frames rather than
		// decoding all of them on the frame it is opened.
		constexpr int kMaxLoadsPerFrame = 4;
		if (m_thumbnailLoadsThisFrame >= kMaxLoadsPerFrame)
		{
			return nullptr;
		}

		auto* assets = context.TryGet<AssetManager>();
		auto* imgui = context.TryGet<aether::ImguiSubsystem>();
		if (assets == nullptr || imgui == nullptr)
		{
			return nullptr;
		}
		++m_thumbnailLoadsThisFrame;

		Thumbnail& thumb = m_thumbnails[key];
		InvalidateThumbnail(context, thumb);
		thumb.resolved = true;
		thumb.stamp = entry.writeTime;
		std::string texturePath = entry.payloadPath.empty() ? key : entry.payloadPath;

		if (isMaterial)
		{
			// A material shows the surface it actually describes: its albedo map, or failing
			// that its base colour. A palette glyph on every material tells you nothing about
			// which material it is.
			texturePath.clear();
			// Load also reads the cooked form that a model import writes.
			if (const auto spec = MaterialSerializer::Load(VfsPathFor(entry.path)); spec.has_value())
			{
				texturePath = spec->albedoPath;
				const glm::vec4 base = spec->material.baseColorFactor;
				thumb.swatch = IM_COL32(static_cast<int>(std::clamp(base.x, 0.0f, 1.0f) * 255.0f),
				        static_cast<int>(std::clamp(base.y, 0.0f, 1.0f) * 255.0f),
				        static_cast<int>(std::clamp(base.z, 0.0f, 1.0f) * 255.0f),
				        255);
				thumb.hasSwatch = true;
			}
			// The importer writes texture names relative to the material's own folder, not as
			// virtual paths. Acquire asserts on anything without a scheme, so resolve those
			// against the material's directory and drop whatever still is not addressable.
			if (!texturePath.empty() && texturePath.find("://") == std::string::npos)
			{
				texturePath = VfsPathFor(entry.path.parent_path() / texturePath);
			}
			if (texturePath.empty() || texturePath.find("://") == std::string::npos)
			{
				return &thumb;
			}
		}

		auto& textures = assets->GetTextureRegistry();
		thumb.texture = textures.Acquire(texturePath);
		const std::uint32_t slot = textures.ResolveSlot(thumb.texture);
		const std::uint32_t fallbackSlot = textures.ResolveSlot(textures.DefaultHandle());
		if (!thumb.texture.IsValid() || slot == 0xFFFFFFFFu || slot == fallbackSlot)
		{
			if (thumb.texture.IsValid())
			{
				textures.Release(thumb.texture);
				thumb.texture = {};
			}
			if (thumb.retries < kMaxThumbnailRetries)
			{
				// Not resident yet. Clearing the stamp is what makes the next frame try again
				// instead of treating this empty entry as the answer.
				++thumb.retries;
				thumb.stamp = 0;
				thumb.resolved = false;
			}
			return &thumb;
		}
		thumb.retries = 0;
		for (const gpu::DebugTextureInfo& info: gpu::ResourceRegistry::ListDebugTextures())
		{
			if (info.hasBindlessSampled && info.bindlessSampledSlot == slot && info.view != nullptr)
			{
				const ImTextureID id = imgui->RegisterTexture(info.view, gpu::ImageLayout::ShaderReadOnly);
				if (id != ImTextureID_Invalid)
				{
					thumb.imguiId = static_cast<std::uint64_t>(id);
					thumb.size = ImVec2(static_cast<float>(std::max(info.extent.width, 1u)), static_cast<float>(std::max(info.extent.height, 1u)));
				}
				break;
			}
		}
		if (thumb.imguiId == 0)
		{
			textures.Release(thumb.texture);
			thumb.texture = {};
		}
		return &thumb;
	}
	void FileExplorerPanel::PumpMaterialThumbnailBakes(app::LayerContext& context)
	{
		auto* rendering = context.TryGet<aether::RenderingSubsystem>();
		auto* assets = context.TryGet<AssetManager>();
		auto* imgui = context.TryGet<aether::ImguiSubsystem>();
		auto* primitives = context.TryGet<PrimitiveMeshes>();
		if (rendering == nullptr || assets == nullptr || imgui == nullptr || primitives == nullptr)
		{
			return;
		}
		// A thumbnail bake advances one frame at a time and finishes only when the render pass
		// reports it drew the slot, so an idle-throttled editor starves it: at 10 fps each
		// thumbnail takes ten times as long, and the 240-frame give-up becomes 24 seconds
		// instead of 2. Hold the editor awake for as long as one is outstanding.
		const auto keepAwake = [&context]()
		{
			if (auto* engine = context.TryGet<AetherCore>())
			{
				engine->RequestActivity();
			}
		};
		if (!m_bakeInFlight.empty())
		{
			keepAwake();
		}

		ModelPreviewService& baker = rendering->GetMaterialThumbnailBaker();
		if (m_atlasImGuiId == 0 && baker.GetColorView() != nullptr)
		{
			const ImTextureID id = imgui->RegisterTexture(baker.GetColorView(), gpu::ImageLayout::ShaderReadOnly);
			if (id != ImTextureID_Invalid)
			{
				m_atlasImGuiId = static_cast<std::uint64_t>(id);
				m_atlasColumns = static_cast<int>(baker.GetAtlasColumns());
			}
		}

		// A bake takes one frame: the sphere is submitted here and drawn later in the same
		// frame, so its image is only readable once that frame has gone through the graph.
		if (!m_bakeInFlight.empty())
		{
			const auto it = m_thumbnails.find(m_bakeInFlight);
			const int slot = it != m_thumbnails.end() ? it->second.atlasSlot : -1;
			// Wait for the PASS to say it drew THIS request, not just this slot NUMBER.
			// Counting frames is not enough: a frame where the preview had nothing to
			// submit draws nothing, and showing the slot anyway displays undefined memory
			// as a black square. Matching the slot number alone is not enough either: slot
			// numbers are reused across unrelated bakes once ReleaseThumbnails resets
			// m_nextAtlasSlot, and LastDrawnSlot() answers "was slot N EVER drawn", not "was
			// slot N drawn FOR THIS REQUEST" - traced (by code reading) as the mechanism
			// behind a model tile showing a completely different, earlier-baked model's
			// content under its own correct filename (see ModelPreviewService::SetBakeSlot's
			// own comment). LastDrawnGeneration() is what actually answers that.
			if (slot >= 0 && baker.LastDrawnSlot() == slot && baker.LastDrawnGeneration() == m_bakeInFlightGeneration)
			{
				it->second.bakeReady = true;
				// Idle until the next material is picked, so nothing is drawn over it.
				(void) baker.SetBakeSlot(-1);
				m_bakeInFlight.clear();
			}
			else if (ImGui::GetFrameCount() > m_bakeStartedFrame + kBakeTimeoutFrames)
			{
				// It never drew. Leave bakeReady false so the tile keeps its icon or colour
				// rather than showing whatever happens to be in that square.
				(void) baker.SetBakeSlot(-1);
				m_bakeInFlight.clear();
			}
			else
			{
				return;
			}
		}

		const Entry* dir = FindDirectory(m_tree, m_currentDir);
		if (dir == nullptr)
		{
			return;
		}
		constexpr int kMaxDeferredPerFrame = 2;
		int deferred = 0;
		for (const Entry& child: dir->children)
		{
			const bool bakeableModel = child.kind == dragdrop::FileKind::Model && !BakedMeshFor(child).empty();
			if (child.isDirectory || (child.kind != dragdrop::FileKind::Material && !bakeableModel))
			{
				continue;
			}
			const std::string key = ToUtf8Path(child.path);
			const auto it = m_thumbnails.find(key);
			if (it == m_thumbnails.end() || it->second.bakeAttempted)
			{
				continue;
			}
			Thumbnail& thumb = it->second;
			thumb.bakeAttempted = true;

			// The atlas is finite. Past the last slot the remaining materials keep their
			// albedo or colour, which is a graceful stop rather than recycling a slot out
			// from under a tile that is on screen.
			if (thumb.atlasSlot < 0 && m_nextAtlasSlot >= static_cast<int>(baker.GetSlotCount()))
			{
				return;
			}
			if (bakeableModel)
			{
				// Shown first, then captured once its textures are up - the same rule the
				// materials follow, for the same reason.
				std::string modelError;
				if (!baker.ShowModel(*assets, BakedMeshFor(child), modelError))
				{
					m_opError = modelError;
					continue;
				}
				if (!baker.TexturesResident(assets->GetTextureRegistry()) && thumb.retries < kMaxThumbnailRetries)
				{
					++thumb.retries;
					thumb.bakeAttempted = false;
					if (++deferred >= kMaxDeferredPerFrame)
					{
						return;
					}
					continue;
				}
				thumb.retries = 0;
				if (thumb.atlasSlot < 0)
				{
					thumb.atlasSlot = m_nextAtlasSlot++;
				}
				m_bakeInFlightGeneration = baker.SetBakeSlot(thumb.atlasSlot);
				m_bakeInFlight = key;
				m_bakeStartedFrame = ImGui::GetFrameCount();
				return;
			}

			const std::string vfs = child.payloadPath.empty() ? VfsPathFor(child.path) : child.payloadPath;
			if (vfs.empty())
			{
				return;
			}
			const auto material = assets->LoadMaterialPreset(vfs);
			if (!material)
			{
				return;
			}
			// Baking before the material's albedo is resident produces a plain default-looking
			// sphere, and a one-shot bake would keep that forever - which is why editing and
			// saving the material was the only way to get a correct thumbnail.
			auto& bakeTextures = assets->GetTextureRegistry();
			const std::uint32_t fallbackSlot = bakeTextures.ResolveSlot(bakeTextures.DefaultHandle());
			const auto pending = [&](const TextureHandle h) { return h.IsValid() && bakeTextures.ResolveSlot(h) == fallbackSlot; };
			const bool texturesPending = pending(material->albedoTex) || pending(material->normalTex) || pending(material->metallicRoughnessTex)
			        || pending(material->occlusionTex) || pending(material->emissiveTex);
			if (texturesPending && thumb.retries < kMaxThumbnailRetries)
			{
				// Leave bakeAttempted false so a later frame tries again. Acquiring here is
				// what keeps the upload moving, so retrying is also what makes it finish.
				//
				// `continue`, NOT return: one material waiting on a slow texture must not hold
				// up every other thumbnail in the folder behind it.
				++thumb.retries;
				thumb.bakeAttempted = false;
				for (const TextureHandle h: {material->albedoTex, material->normalTex, material->metallicRoughnessTex, material->occlusionTex, material->emissiveTex})
				{
					if (h.IsValid())
					{
						bakeTextures.Release(h);
					}
				}
				if (++deferred >= kMaxDeferredPerFrame)
				{
					// Each deferral re-reads and re-parses the material, so only a couple are
					// worth doing per frame while the uploads catch up.
					return;
				}
				continue;
			}
			thumb.retries = 0;

			std::string error;
			if (!baker.ShowMaterialOnMesh(*assets, primitives->Get(PrimitiveMesh::Sphere), *material, error))
			{
				return;
			}
			if (thumb.atlasSlot < 0)
			{
				thumb.atlasSlot = m_nextAtlasSlot++;
			}
			m_bakeInFlightGeneration = baker.SetBakeSlot(thumb.atlasSlot);
			m_bakeInFlight = key;
			m_bakeStartedFrame = ImGui::GetFrameCount();
			// This frame started it; without this the editor could idle before the next one.
			keepAwake();

			// ShowMaterialOnMesh takes its own references; these are this function's.
			auto& textures = assets->GetTextureRegistry();
			for (const TextureHandle h: {material->albedoTex, material->normalTex, material->metallicRoughnessTex, material->occlusionTex, material->emissiveTex})
			{
				if (h.IsValid())
				{
					textures.Release(h);
				}
			}
			return;
		}
	}

	void FileExplorerPanel::InvalidateThumbnail(app::LayerContext& context, Thumbnail& thumb)
	{
		if (thumb.imguiId != 0)
		{
			if (auto* imgui = context.TryGet<aether::ImguiSubsystem>())
			{
				imgui->UnregisterTexture(static_cast<ImTextureID>(thumb.imguiId));
			}
			thumb.imguiId = 0;
		}
		if (thumb.texture.IsValid())
		{
			if (auto* assets = context.TryGet<AssetManager>())
			{
				assets->GetTextureRegistry().Release(thumb.texture);
			}
			thumb.texture = {};
		}
		thumb.hasSwatch = false;
		thumb.swatch = 0;
		thumb.resolved = false;
		// atlasSlot survives on purpose: the re-bake draws over the same square.
		thumb.bakeAttempted = false;
		thumb.bakeReady = false;
	}

	std::string FileExplorerPanel::FolderCountText(const Entry& entry)
	{
		// A folder has no size, so its item count takes that column instead. Empty says so in
		// words: a blank where a number belongs reads as missing information.
		const std::size_t count = entry.children.size();
		if (count == 0)
		{
			return "empty";
		}
		return std::to_string(count) + (count == 1 ? " item" : " items");
	}

	std::string FileExplorerPanel::BakedMeshFor(const Entry& entry) const
	{
		if (entry.kind != dragdrop::FileKind::Model)
		{
			return {};
		}
		const std::string ext = entry.path.extension().generic_string();
		if (ext == ".mesh")
		{
			return entry.payloadPath.empty() ? VfsPathFor(entry.path) : entry.payloadPath;
		}
		// A raw glTF is only renderable once baked. Use the sibling .mesh when the importer has
		// already produced one, and otherwise leave the tile with its icon: opening a folder
		// must never kick off a model bake.
		const std::filesystem::path baked = entry.path.parent_path() / (entry.path.stem().generic_string() + ".mesh");
		std::error_code ec;
		if (!std::filesystem::exists(baked, ec))
		{
			return {};
		}
		return VfsPathFor(baked);
	}

	void FileExplorerPanel::ReleaseThumbnails(app::LayerContext& context)
	{
		auto* assets = context.TryGet<AssetManager>();
		auto* imgui = context.TryGet<aether::ImguiSubsystem>();
		for (auto& [key, thumb]: m_thumbnails)
		{
			(void) key;
			if (thumb.imguiId != 0 && imgui != nullptr)
			{
				imgui->UnregisterTexture(static_cast<ImTextureID>(thumb.imguiId));
			}
			if (thumb.texture.IsValid() && assets != nullptr)
			{
				assets->GetTextureRegistry().Release(thumb.texture);
			}
		}
		m_thumbnails.clear();
		// Every slot is free again once the thumbnails referencing them are gone.
		m_nextAtlasSlot = 0;
		if (auto* rendering = context.TryGet<aether::RenderingSubsystem>())
		{
			(void) rendering->GetMaterialThumbnailBaker().SetBakeSlot(-1);
		}
		m_bakeInFlight.clear();
	}

	void FileExplorerPanel::DrawFileTile(app::LayerContext& context, const Entry& entry, const float cellWidth)
	{
		constexpr float kPad = 5.0f;
		const float nameSize = ImGui::GetFontSize() * 0.92f;
		const ImVec2 tile(cellWidth, kPad * 2.0f + m_tileSize + nameSize + kGap);
		ImGui::PushID(ToUtf8Path(entry.path).c_str());

		// The grid needs the rename field too. Only the list row drew it, so renaming from
		// the context menu (or F2) in the default view set a target that nothing rendered -
		// the rename simply never appeared.
		if (m_renameTarget == entry.path)
		{
			// Stands in the cell exactly as the tile did, so the grid does not shift.
			const ImVec2 cell = ImGui::GetCursorScreenPos();
			ImGui::BeginGroup();
			ImGui::Dummy(tile);
			ImGui::SetCursorScreenPos(ImVec2(cell.x + 2.0f, cell.y + m_tileSize + kPad));
			ImGui::PushItemWidth(cellWidth - 4.0f);
			const bool handled = DrawActiveRename(context, entry);
			ImGui::PopItemWidth();
			ImGui::EndGroup();
			if (handled)
			{
				ImGui::PopID();
				return;
			}
		}

		const bool isScript = entry.kind == dragdrop::FileKind::Script;
		const bool selected = IsSelected(ToUtf8Path(entry.path));
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		app::NameNextWidget(entry.name);
		ImGui::InvisibleButton("##tile", tile);
		m_frameTiles.emplace_back(ToUtf8Path(entry.path), ImRect(origin, ImVec2(origin.x + tile.x, origin.y + tile.y)));

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const ImVec2 tileMax(origin.x + tile.x, origin.y + tile.y);
		const ImVec2 artMin(origin.x + kPad, origin.y + kPad);
		const ImVec2 artMax(tileMax.x - kPad, artMin.y + m_tileSize);
		const ImVec2 art(artMax.x - artMin.x, artMax.y - artMin.y);

		if (selected || ImGui::IsItemHovered())
		{
			drawList->AddRectFilled(origin, tileMax, chrome::U32(selected ? chrome::kSelectionBg : chrome::kHoverBg), 4.0f);
		}

		const Thumbnail* thumb = ThumbnailFor(context, entry);
		const auto drawKindIcon = [&](const char* icon, const ImVec4& tint, const float scale)
		{
			const float iconSize = m_tileSize * scale;
			const ImVec2 iconExtent = chrome::MeasureSized(iconSize, icon);
			chrome::TextSized(drawList, iconSize, ImVec2(artMin.x + (art.x - iconExtent.x) * 0.5f, artMin.y + (art.y - iconExtent.y) * 0.5f), tint, icon);
		};

		if (thumb != nullptr && thumb->bakeReady && thumb->atlasSlot >= 0 && m_atlasImGuiId != 0)
		{
			const float cols = static_cast<float>(m_atlasColumns);
			const float col = static_cast<float>(thumb->atlasSlot % m_atlasColumns);
			const float row = static_cast<float>(thumb->atlasSlot / m_atlasColumns);
			const ImVec2 uv0(col / cols, row / cols);
			const ImVec2 uv1((col + 1.0f) / cols, (row + 1.0f) / cols);
			const float side = std::min(art.x, art.y);
			const ImVec2 min(artMin.x + (art.x - side) * 0.5f, artMin.y + (art.y - side) * 0.5f);
			drawList->AddRectFilled(artMin, artMax, chrome::U32(chrome::kPanelHi), 3.0f);
			drawList->AddImage(static_cast<ImTextureID>(m_atlasImGuiId), min, ImVec2(min.x + side, min.y + side), uv0, uv1);
		}
		else if (thumb != nullptr && thumb->imguiId != 0)
		{
			// Dark art with a transparent background would vanish into the panel.
			drawList->AddRectFilled(artMin, artMax, chrome::U32(chrome::kPictureBacking), 3.0f);
			// Surfaces fill the tile. Small art is shown whole: cropping a sprite hides what it is.
			const bool whole = std::max(thumb->size.x, thumb->size.y) <= 256.0f;
			const ImVec2 scale(art.x / thumb->size.x, art.y / thumb->size.y);
			const float zoom = whole ? std::min(scale.x, scale.y) : std::max(scale.x, scale.y);
			const ImVec2 half(std::min(thumb->size.x * zoom, art.x) * 0.5f, std::min(thumb->size.y * zoom, art.y) * 0.5f);
			const ImVec2 centre(artMin.x + art.x * 0.5f, artMin.y + art.y * 0.5f);
			const ImVec2 uv(half.x / (thumb->size.x * zoom), half.y / (thumb->size.y * zoom));
			drawList->AddImageRounded(static_cast<ImTextureID>(thumb->imguiId), ImVec2(centre.x - half.x, centre.y - half.y), ImVec2(centre.x + half.x, centre.y + half.y), ImVec2(0.5f - uv.x, 0.5f - uv.y), ImVec2(0.5f + uv.x, 0.5f + uv.y), IM_COL32_WHITE, 3.0f);
		}
		else if (thumb != nullptr && thumb->hasSwatch)
		{
			// A material with no map: its base colour fills the tile, with the kind icon on
			// top so it still reads as a material rather than a coloured square.
			drawList->AddRectFilled(artMin, artMax, thumb->swatch, 4.0f);
			drawList->AddRect(artMin, artMax, chrome::U32(chrome::WithAlpha(chrome::kText, 0.25f)), 4.0f, 0, 1.0f);
			drawKindIcon(KindIcon(entry.kind, isScript), chrome::WithAlpha(chrome::kText, 0.55f), 0.3f);
		}
		else
		{
			drawList->AddRectFilled(artMin, artMax, chrome::U32(chrome::kPanelHi), 3.0f);
			const int problems = ScriptProblemsIn(context, entry);
			drawKindIcon(EntryIcon(entry), problems > 0 ? chrome::kError : EntryTint(entry), 0.42f);
			if (problems > 0)
			{
				ProblemPill(drawList, ImVec2(artMax.x - 4.0f, artMin.y + 13.0f), problems);
			}
		}

		// A grid tile is far narrower than a filename, and hard-clipping made
		// "X.material.toml" and "X.materialgraph.toml" render identically. Dropping the
		// middle keeps both the head and the tail that tell them apart.
		const float nameRoom = art.x;
		std::string label = entry.name;
		if (entry.kind == dragdrop::FileKind::Texture || isScript)
		{
			label.erase(label.find_last_of('.'));
		}
		// ".toml" is on every material and every graph, so it is the first thing to go: it
		// costs five characters and distinguishes nothing. What is left ("...material" vs
		// "...materialgraph") is exactly what tells two neighbouring files apart.
		if (label.size() > 5 && label.compare(label.size() - 5, 5, ".toml") == 0)
		{
			label.erase(label.size() - 5);
		}
		if (chrome::MeasureSized(nameSize, label.c_str()).x > nameRoom && label.size() > 4)
		{
			std::size_t head = label.size();
			while (head > 2)
			{
				--head;
				const std::size_t tail = head / 2;
				std::string candidate = label.substr(0, head - tail) + "\xE2\x80\xA6" + label.substr(label.size() - tail);
				if (chrome::MeasureSized(nameSize, candidate.c_str()).x <= nameRoom)
				{
					label = candidate;
					break;
				}
			}
		}
		chrome::TextSized(drawList, nameSize, ImVec2(artMin.x, artMax.y + kGap * 0.5f), selected ? chrome::kText : chrome::kMuted, label.c_str());

		ImGui::SetItemTooltip("%s\n%s", entry.name.c_str(), FormatSize(entry.sizeBytes).c_str());
		ApplyEntryInteractions(context, entry);
		ImGui::PopID();
	}
	const FileExplorerPanel::Entry* FileExplorerPanel::FindEntryByPath(const std::string& path) const
	{
		const auto walk = [&](const auto& self, const Entry& node) -> const Entry*
		{
			for (const Entry& child: node.children)
			{
				if (ToUtf8Path(child.path) == path)
				{
					return &child;
				}
				if (child.isDirectory)
				{
					if (const Entry* hit = self(self, child))
					{
						return hit;
					}
				}
			}
			return nullptr;
		};
		return walk(walk, m_tree);
	}

	void FileExplorerPanel::SelectOnly(app::LayerContext& context, const Entry& entry)
	{
		m_selectedPath = ToUtf8Path(entry.path);
		m_selectedPaths.assign(1, m_selectedPath);
		m_selectedPayloadPath = entry.payloadPath;
		m_selectedKind = entry.kind;
		m_selectedIsDirectory = entry.isDirectory;
		m_createDir = entry.isDirectory ? entry.path : entry.path.parent_path();
		if (!entry.isDirectory)
		{
			if (auto* selection = context.TryGet<SceneSelection>())
			{
				const bool isScript = entry.kind == dragdrop::FileKind::Script;
				selection->SelectAsset(ToSelectionKind(entry.kind), isScript ? m_selectedPath : entry.payloadPath, entry.name);
			}
		}
	}

	std::vector<FileExplorerPanel::FoundFile> FileExplorerPanel::FindFiles(app::LayerContext& context, const std::string_view query, const std::size_t most)
	{
		// Kept fresh here too: with this window closed nothing else scans the project.
		if (const auto* project = context.TryGet<app::EditorProjectContext>(); project == nullptr || !project->IsLoaded() || project->root != m_root)
		{
			RefreshRoot(context);
		}
		if (m_treeDirty || (!IsVisible() && ImGui::GetTime() - m_lastScanTime > kAutoRescanSeconds))
		{
			RescanTree();
		}

		struct Hit
		{
			const Entry* entry;
			TextMatch match;
		};
		std::vector<Hit> hits;
		const auto walk = [&](const auto& self, const Entry& node) -> void
		{
			for (const Entry& child: node.children)
			{
				if (child.isDirectory)
				{
					self(self, child);
				}
				else if (const auto match = MatchText(query, child.name); match && match->length > 0)
				{
					hits.push_back({&child, *match});
				}
			}
		};
		walk(walk, m_tree);
		const std::size_t shown = std::min(hits.size(), most);
		std::ranges::partial_sort(hits, hits.begin() + static_cast<std::ptrdiff_t>(shown), std::ranges::greater{}, [](const Hit& hit) { return hit.match.score; });

		std::vector<FoundFile> found;
		for (const Hit& hit: std::span(hits).first(shown))
		{
			std::string folder;
			for (const std::filesystem::path& part: hit.entry->path.parent_path().lexically_relative(m_root))
			{
				if (part != "." && part != "assets")
				{
					folder += (folder.empty() ? "" : " / ") + ToUtf8Path(part);
				}
			}
			const bool isScript = hit.entry->kind == dragdrop::FileKind::Script;
			found.push_back({hit.entry->path, hit.entry->name, std::move(folder), KindIcon(hit.entry->kind, isScript), KindTint(hit.entry->kind, isScript), hit.match});
		}
		return found;
	}

	void FileExplorerPanel::Reveal(app::LayerContext& context, const std::filesystem::path& path)
	{
		SetVisible(true);
		m_search[0] = '\0';
		OpenDirectory(context, path.parent_path());
		if (const Entry* entry = FindEntryByPath(ToUtf8Path(path)))
		{
			SelectOnly(context, *entry);
		}
	}

	void FileExplorerPanel::HandleContentsSelectionGestures(app::LayerContext& context)
	{
		(void) context;
		if (!ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
		{
			// Still finish a band that started here even if the cursor has left the pane.
			if (!m_marqueeActive)
			{
				return;
			}
		}

		const ImGuiIO& io = ImGui::GetIO();
		const bool overTile = ImGui::IsAnyItemHovered();

		// Press on empty space: start a band, and drop the previous selection unless the user
		// is adding to it. Clicking off a selection used to leave everything highlighted, so
		// there was no way to select nothing.
		if (!m_marqueeActive && !overTile && ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		{
			m_marqueeActive = true;
			m_marqueeAnchor = io.MousePos;
			if (!io.KeyCtrl && !io.KeyShift)
			{
				m_selectedPaths.clear();
				m_selectedPath.clear();
			}
		}

		if (!m_marqueeActive)
		{
			return;
		}

		const ImVec2 cursor = io.MousePos;
		const ImRect band(std::min(m_marqueeAnchor.x, cursor.x),
		        std::min(m_marqueeAnchor.y, cursor.y),
		        std::max(m_marqueeAnchor.x, cursor.x),
		        std::max(m_marqueeAnchor.y, cursor.y));

		// Only once it is a drag rather than a click, so a plain click on empty space just
		// clears the selection without flashing a band.
		const bool dragging = ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0f);
		if (dragging)
		{
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			drawList->AddRectFilled(band.Min, band.Max, chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.16f)));
			drawList->AddRect(band.Min, band.Max, chrome::U32(chrome::kAccent));

			// Rebuilt every frame from the band, so shrinking it deselects again.
			std::vector<std::string> covered;
			for (const auto& [path, rect]: m_frameTiles)
			{
				if (rect.Overlaps(band))
				{
					covered.push_back(path);
				}
			}
			m_selectedPaths = covered;
			if (!covered.empty())
			{
				m_selectedPath = covered.back();
			}
		}

		if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
		{
			m_marqueeActive = false;
		}
	}

	void FileExplorerPanel::HandleContentsShortcuts(app::LayerContext& context)
	{
		// Only while this panel has the keyboard and nothing is being typed into - a rename
		// field or the search box must keep its own Delete and Enter.
		const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
		// Recorded even when a rename field is open: the scene must not act on Delete just
		// because this panel declined it.
		m_ownsEditingKeys = focused;
		if (!focused || ImGui::GetIO().WantTextInput || !m_renameTarget.empty())
		{
			return;
		}

		const std::vector<std::string> order = VisibleOrder();
		if (!order.empty())
		{
			const auto at = std::find(order.begin(), order.end(), m_selectedPath);
			int index = at == order.end() ? -1 : static_cast<int>(at - order.begin());
			const int columns = m_viewMode == ViewMode::Grid ? std::max(1, m_gridColumns) : 1;
			int moved = index;
			if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) && m_viewMode == ViewMode::Grid)
			{
				moved = index + 1;
			}
			else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) && m_viewMode == ViewMode::Grid)
			{
				moved = index - 1;
			}
			else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
			{
				moved = index + columns;
			}
			else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
			{
				moved = index - columns;
			}
			// From nothing selected, any arrow starts at the first entry.
			if (index < 0 && moved != index)
			{
				moved = 0;
			}
			if (moved != index && moved >= 0 && moved < static_cast<int>(order.size()))
			{
				if (const Entry* entry = FindEntryByPath(order[static_cast<std::size_t>(moved)]))
				{
					SelectOnly(context, *entry);
				}
			}
		}

		const ImGuiIO& shortcutIo = ImGui::GetIO();
		if (shortcutIo.KeyCtrl && ImGui::IsKeyPressed(shortcuts::kAssetsSelectAll.key))
		{
			// Everything the folder is showing, in the order it is shown.
			m_selectedPaths = order;
			if (!m_selectedPaths.empty())
			{
				m_selectedPath = m_selectedPaths.back();
			}
			return;
		}
		if (shortcutIo.KeyCtrl && ImGui::IsKeyPressed(shortcuts::kAssetsDuplicate.key))
		{
			// Every selected file, matching what delete and drag already do. Folders are
			// skipped: DuplicateEntry copies a file, and silently doing nothing for a folder
			// is better than half-copying one.
			bool duplicated = false;
			for (const std::string& path: m_selectedPaths)
			{
				if (const Entry* found = FindEntryByPath(path); found != nullptr && !found->isDirectory)
				{
					duplicated = DuplicateEntry(found->path) || duplicated;
				}
			}
			if (duplicated)
			{
				m_treeDirty = true;
			}
			return;
		}

		if (m_selectedPath.empty())
		{
			return;
		}
		const Entry* selected = FindEntryByPath(m_selectedPath);
		if (selected == nullptr)
		{
			return;
		}

		if (ImGui::IsKeyPressed(shortcuts::kAssetsRename.key))
		{
			BeginRename(*selected);
		}
		else if (ImGui::IsKeyPressed(shortcuts::kAssetsDelete.key))
		{
			// Straight to the same confirmation the menu opens, reference count and all -
			// never a silent delete on a keypress.
			BeginDelete(*selected);
		}
		else if (ImGui::IsKeyPressed(shortcuts::kAssetsOpen.key) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter))
		{
			if (selected->isDirectory)
			{
				m_pendingOpenDir = selected->path;
			}
			else if (selected->kind == dragdrop::FileKind::Script)
			{
				OpenInEditor(ToUtf8Path(selected->path), 0);
			}
			else
			{
				OpenInOS(selected->path);
			}
		}
		else if (ImGui::IsKeyPressed(shortcuts::kAssetsUp.key) && m_currentDir != m_root)
		{
			m_pendingOpenDir = m_currentDir.parent_path();
		}
	}

	std::vector<const FileExplorerPanel::Entry*> FileExplorerPanel::SortedChildren(const Entry& dir) const
	{
		std::vector<const Entry*> ordered;
		ordered.reserve(dir.children.size());
		for (const Entry& child: dir.children)
		{
			if (!PassesFilter(child))
			{
				continue;
			}
			ordered.push_back(&child);
		}

		const auto lowerName = [](const Entry& e)
		{
			std::string out = e.name;
			std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return out;
		};

		std::stable_sort(ordered.begin(),
		        ordered.end(),
		        [&](const Entry* a, const Entry* b)
		        {
			        // Folders first, always, and never reversed: they are how you move around,
			        // and burying them at the bottom of a descending size order helps nobody.
			        if (a->isDirectory != b->isDirectory)
			        {
				        return a->isDirectory;
			        }

			        bool less = false;
			        switch (m_sortMode)
			        {
				        case SortMode::Type:
					        // Kind first, then name inside a kind - a type sort that leaves each
					        // group in arbitrary order is barely a sort.
					        if (a->kind != b->kind)
					        {
						        less = static_cast<int>(a->kind) < static_cast<int>(b->kind);
						        break;
					        }
					        less = lowerName(*a) < lowerName(*b);
					        break;
				        case SortMode::Size:
					        if (a->sizeBytes != b->sizeBytes)
					        {
						        less = a->sizeBytes < b->sizeBytes;
						        break;
					        }
					        less = lowerName(*a) < lowerName(*b);
					        break;
				        case SortMode::Modified:
					        if (a->writeTime != b->writeTime)
					        {
						        less = a->writeTime < b->writeTime;
						        break;
					        }
					        less = lowerName(*a) < lowerName(*b);
					        break;
				        case SortMode::Name:
				        default:
					        less = lowerName(*a) < lowerName(*b);
					        break;
			        }
			        return m_sortDescending ? !less : less;
		        });
		return ordered;
	}

	bool FileExplorerPanel::PassesFilter(const Entry& entry) const
	{
		// Folders are never filtered out: hiding the way out of a folder is a trap.
		if (entry.isDirectory)
		{
			return true;
		}
		switch (m_typeFilter)
		{
			case TypeFilter::All:
				return true;
			case TypeFilter::Textures:
				return entry.kind == dragdrop::FileKind::Texture;
			case TypeFilter::Materials:
				return entry.kind == dragdrop::FileKind::Material || entry.kind == dragdrop::FileKind::MaterialGraph;
			case TypeFilter::Models:
				return entry.kind == dragdrop::FileKind::Model;
			case TypeFilter::Clips:
				return IsClip(entry.name);
			case TypeFilter::Scripts:
				return entry.kind == dragdrop::FileKind::Script;
		}
		return true;
	}

	void FileExplorerPanel::DrawTypeChips()
	{
		const struct
		{
			TypeFilter filter;
			const char* icon;
			ImVec4 tint;
			const char* label;
		} chips[] = {
		        {TypeFilter::Textures, ICON_FA_IMAGE, KindTint(dragdrop::FileKind::Texture, false), "Textures"},
		        {TypeFilter::Materials, ICON_FA_PALETTE, KindTint(dragdrop::FileKind::Material, false), "Materials"},
		        {TypeFilter::Models, ICON_FA_CUBE, KindTint(dragdrop::FileKind::Model, false), "Models"},
		        {TypeFilter::Clips, ICON_FA_FILM, chrome::kMuted, "Clips"},
		        {TypeFilter::Scripts, ICON_FA_CODE, chrome::kMuted, "Scripts"},
		};
		const float size = ImGui::GetFontSize() * 0.92f;
		for (const auto& chip: chips)
		{
			const float icon = chrome::MeasureSized(size, chip.icon).x;
			const float width = icon + chrome::MeasureSized(size, chip.label).x + 19.0f;
			if (&chip != chips)
			{
				chrome::SameLineOrWrap(width, 5.0f);
			}
			const bool on = m_typeFilter == chip.filter;
			if (ImGui::InvisibleButton(chip.label, ImVec2(width, size + kGap)))
			{
				m_typeFilter = on ? TypeFilter::All : chip.filter;
			}
			const ImVec2 min = ImGui::GetItemRectMin();
			const ImVec2 max = ImGui::GetItemRectMax();
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			if (on || ImGui::IsItemHovered())
			{
				drawList->AddRectFilled(min, max, chrome::U32(chrome::WithAlpha(chrome::kAccent, on ? 0.30f : 0.12f)), 3.0f);
			}
			drawList->AddRect(min, max, chrome::U32(on ? chrome::kAccent : chrome::kStroke), 3.0f);
			chrome::TextSized(drawList, size, ImVec2(min.x + 7.0f, min.y + kGap * 0.5f), chip.tint, chip.icon);
			chrome::TextSized(drawList, size, ImVec2(min.x + 12.0f + icon, min.y + kGap * 0.5f), on ? chrome::kText : chrome::kMuted, chip.label);
		}
	}

	void FileExplorerPanel::DrawContentsStatus()
	{
		ImGui::Separator();
		const std::string count = m_shownCount == m_folderFileCount ? Plural(static_cast<std::size_t>(m_shownCount), "file", "files") : std::format("{} of {}", m_shownCount, m_folderFileCount);

		std::string name;
		std::string detail;
		if (m_selectedPaths.size() > 1)
		{
			name = std::format("{} selected", m_selectedPaths.size());
			detail = m_selectedBytes > 0 ? FormatSize(m_selectedBytes) : "";
		}
		else if (m_selectedPaths.size() == 1)
		{
			const std::filesystem::path path = std::filesystem::u8path(m_selectedPaths.front());
			name = ToUtf8Path(path.filename());
			detail = m_selectedIsDirectory ? "" : UseOf(path);
		}

		const float countWidth = ImGui::CalcTextSize(count.c_str()).x;
		const ImVec2 at = ImGui::GetCursorScreenPos();
		const float right = at.x + ImGui::GetContentRegionAvail().x;
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const float nameEnd = std::min(at.x + ImGui::CalcTextSize(name.c_str()).x + 1.0f, right - countWidth - kGap * 2.0f);
		DrawRowName(drawList, at.x, at.y, nameEnd, name);
		if (const float size = ImGui::GetFontSize() * 0.92f; nameEnd + kGap + chrome::MeasureSized(size, detail.c_str()).x < right - countWidth - kGap)
		{
			chrome::TextSized(drawList, size, ImVec2(nameEnd + kGap, at.y + 1.0f), chrome::kMuted, detail.c_str());
		}
		ImGui::SetCursorScreenPos(ImVec2(right - countWidth, at.y));
		ImGui::TextDisabled("%s", count.c_str());
		ImGui::SetItemTooltip("%d files and %d folders in the project", m_fileCount, m_dirCount);
	}

	std::string FileExplorerPanel::UseOf(const std::filesystem::path& path)
	{
		if (m_useJob.valid() && m_useJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
		{
			m_useText = m_useJob.get();
		}
		if (m_usePath == path)
		{
			return m_useJob.valid() ? std::string{} : m_useText;
		}
		// Finding out reads every scene and material, so a worker does it, one file at a time.
		const dragdrop::FileKind kind = InferFileKind(path);
		if (!m_useJob.valid())
		{
			m_usePath = path;
			m_useText.clear();
			if (const std::string vfs = VfsPathFor(path); !vfs.empty() && kind != dragdrop::FileKind::Script && kind != dragdrop::FileKind::Scene && kind != dragdrop::FileKind::Unknown)
			{
				m_useJob = std::async(std::launch::async, DescribeUse, m_root, vfs);
			}
		}
		return {};
	}

	void FileExplorerPanel::DrawSortMenu()
	{
		const bool pressed = chrome::GhostButton(ICON_FA_ARROW_DOWN_SHORT_WIDE "##feSort", ToolbarIconSize());
		ImGui::SetItemTooltip("Sort the folder");
		const bool open = viewportui::BeginMenu("##feSortMenu", pressed, 190.0f);
		if (open)
		{
			viewportui::MenuCaption("Sort by");
			const struct
			{
				SortMode mode;
				const char* icon;
				const char* label;
			} modes[] = {
			        {SortMode::Name, ICON_FA_FONT, "Name"},
			        {SortMode::Type, ICON_FA_SHAPES, "Type"},
			        {SortMode::Size, ICON_FA_WEIGHT_HANGING, "Size"},
			        {SortMode::Modified, ICON_FA_CLOCK, "Date modified"},
			};
			for (const auto& mode: modes)
			{
				if (viewportui::MenuRow(mode.icon, mode.label, {.checked = m_sortMode == mode.mode}))
				{
					m_sortMode = mode.mode;
				}
			}
			viewportui::MenuDivider();
			if (viewportui::MenuRow(ICON_FA_ARROW_DOWN, "Largest, newest or last first", {.checked = m_sortDescending, .keepOpen = true}))
			{
				m_sortDescending = !m_sortDescending;
			}
		}
		viewportui::EndMenu(open);
	}

	void FileExplorerPanel::DrawFolderContents(app::LayerContext& context)
	{
		Entry* dir = FindDirectory(m_tree, m_currentDir);
		if (dir == nullptr)
		{
			// The folder went away underneath us (deleted, or the project changed).
			OpenDirectory(context, m_root);
			dir = FindDirectory(m_tree, m_currentDir);
		}
		if (dir == nullptr)
		{
			ImGui::TextDisabled("This folder is no longer available.");
			return;
		}

		// NOT cleared here. A request can also come from the keyboard, which is handled after
		// this function has run, and clearing on entry wiped it before it could ever apply.
		// The apply below is the only place that should clear it.
		m_frameTiles.clear();
		int shown = 0;
		if (m_viewMode == ViewMode::Grid)
		{
			if (ImGui::IsWindowHovered() && ImGui::GetIO().KeyCtrl && ImGui::GetIO().MouseWheel != 0.0f)
			{
				m_tileSize = std::clamp(m_tileSize + ImGui::GetIO().MouseWheel * 8.0f, 40.0f, 160.0f);
			}
			const std::vector<const Entry*> children = SortedChildren(*dir);
			const auto files = std::ranges::find_if(children, [](const Entry* child) { return !child->isDirectory; });
			for (auto it = children.begin(); it != files; ++it)
			{
				DrawFolderButton(context, **it, it == children.begin());
			}
			if (files != children.begin())
			{
				ImGui::Dummy(ImVec2(0.0f, 1.0f));
			}

			// What is left over is shared out, so a row always reaches the edge of the pane.
			const float avail = ImGui::GetContentRegionAvail().x;
			const int columns = std::max(1, static_cast<int>(avail / (m_tileSize * 1.5f)));
			m_gridColumns = columns;
			const float cellWidth = std::floor(avail / static_cast<float>(columns));
			ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 2.0f));
			for (auto it = files; it != children.end(); ++it)
			{
				if ((it - files) % columns != 0)
				{
					ImGui::SameLine();
				}
				DrawFileTile(context, **it, cellWidth);
				++shown;
			}
			ImGui::PopStyleVar();
		}
		else
		{
			// Folders included. The list used to draw files only, so switching view made every
			// folder vanish and read as though the browser had jumped somewhere else.
			ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
			for (const Entry* child: SortedChildren(*dir))
			{
				DrawFileRow(context, *child);
				shown += child->isDirectory ? 0 : 1;
			}
			ImGui::PopStyleVar();
		}

		m_shownCount = shown;
		m_selectedBytes = 0;
		for (const std::string& path: m_selectedPaths)
		{
			if (const Entry* found = FindEntryByPath(path); found != nullptr && !found->isDirectory)
			{
				m_selectedBytes += found->sizeBytes;
			}
		}
		m_folderFileCount = static_cast<int>(std::ranges::count_if(dir->children, [](const Entry& child) { return !child.isDirectory; }));
		if (dir->children.empty())
		{
			ImGui::TextDisabled("This folder is empty. Right-click to create something.");
		}
		else if (shown == 0 && m_folderFileCount > 0)
		{
			ImGui::TextDisabled("Nothing of this type in this folder.");
			if (ImGui::TextLink(("Show " + Plural(static_cast<std::size_t>(m_folderFileCount), "other file", "other files")).c_str()))
			{
				m_typeFilter = TypeFilter::All;
			}
		}

		// Right-click anywhere the tiles are not: create in the folder being looked at, which
		// is where you already are rather than a toolbar at the other end of the panel.
		if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
		{
			m_createHerePos = ImGui::GetMousePos();
			ImGui::OpenPopup("##feCreateHere");
		}
		ImGui::PushStyleColor(ImGuiCol_PopupBg, chrome::kPanel);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 5.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		ImGui::SetNextWindowPos(m_createHerePos, ImGuiCond_Appearing);
		const bool creating = ImGui::BeginPopup("##feCreateHere");
		if (creating)
		{
			viewportui::MenuCaption("New here");
			DrawCreateMenuItems(m_currentDir);
			viewportui::MenuDivider();
			if (viewportui::MenuRow(ICON_FA_FOLDER_OPEN, "Show in Explorer"))
			{
				OpenInOS(m_currentDir);
			}
			if (viewportui::MenuRow(ICON_FA_ROTATE, "Refresh"))
			{
				m_treeDirty = true;
			}
		}
		viewportui::EndMenu(creating);
		if (!m_pendingOpenDir.empty())
		{
			OpenDirectory(context, m_pendingOpenDir);
			m_pendingOpenDir.clear();
		}
	}

	void FileExplorerPanel::DrawSearchResults(app::LayerContext& context, const Entry& entry)
	{
		std::string needle = TrimCopy(m_search);
		std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

		int matches = 0;
		int total = 0;
		const auto walk = [&](const auto& self, const Entry& node) -> void
		{
			for (const Entry& child: node.children)
			{
				if (child.isDirectory)
				{
					self(self, child);
					continue;
				}
				++total;
				if (!PassesFilter(child) || !ContainsCaseInsensitive(child.name, needle))
				{
					continue;
				}
				++matches;
				DrawFileRow(context, child);
				std::error_code relEc;
				const std::filesystem::path rel = std::filesystem::relative(child.path.parent_path(), m_root, relEc);
				if (!relEc)
				{
					ImGui::Indent(ImGui::GetFontSize() * 1.5f);
					ImGui::PushStyleColor(ImGuiCol_Text, chrome::kFaint);
					ImGui::TextUnformatted(IsSubpath(rel) ? rel.generic_string().c_str() : "/");
					ImGui::PopStyleColor();
					ImGui::Unindent(ImGui::GetFontSize() * 1.5f);
				}
			}
		};
		walk(walk, entry);
		m_shownCount = matches;
		m_folderFileCount = total;

		if (matches == 0)
		{
			ImGui::TextDisabled("No files match '%s'.", m_search);
		}
	}

	bool FileExplorerPanel::DrawRowContextMenu(app::LayerContext& context, const Entry& entry)
	{
		bool mutated = false;
		const bool open = viewportui::BeginContextMenu("##fectx");
		if (open)
		{
			m_selectedPath = ToUtf8Path(entry.path);
			if (!IsSelected(m_selectedPath))
			{
				m_selectedPaths.assign(1, m_selectedPath);
				m_selectedIsDirectory = entry.isDirectory;
			}
			if (entry.kind == dragdrop::FileKind::Model)
			{
				if (viewportui::MenuRow(ICON_FA_PLUS, "Add to scene"))
				{
					AddModelToScene(context, ToUtf8Path(entry.path.stem()), entry.payloadPath.starts_with("project://") ? entry.payloadPath : ToUtf8Path(entry.path));
				}
				viewportui::MenuDivider();
			}
			const bool script = entry.kind == dragdrop::FileKind::Script;
			if (viewportui::MenuRow(script ? ICON_FA_CODE : ICON_FA_ARROW_UP_RIGHT_FROM_SQUARE, script ? "Open in code editor" : "Open", {.shortcut = entry.isDirectory ? "" : shortcuts::kAssetsOpen.display}))
			{
				if (entry.isDirectory)
				{
					m_pendingOpenDir = entry.path;
				}
				else if (script)
				{
					OpenInEditor(ToUtf8Path(entry.path), 0);
				}
				else
				{
					OpenInOS(entry.path);
				}
			}
			if (viewportui::MenuRow(ICON_FA_FOLDER_OPEN, "Show in Explorer"))
			{
				ShowInOSExplorer(entry.path);
			}
			if (viewportui::MenuRow(ICON_FA_COPY, "Copy path"))
			{
				ImGui::SetClipboardText(ToUtf8Path(entry.path).c_str());
			}
			if (!entry.isDirectory && entry.payloadPath.starts_with("project://") && viewportui::MenuRow(ICON_FA_LINK, "Copy project:// path"))
			{
				ImGui::SetClipboardText(entry.payloadPath.c_str());
			}
			viewportui::MenuDivider();
			if (viewportui::MenuRow(ICON_FA_PEN, "Rename", {.shortcut = shortcuts::kAssetsRename.display}))
			{
				BeginRename(entry);
			}
			if (!entry.isDirectory && viewportui::MenuRow(ICON_FA_CLONE, "Duplicate", {.shortcut = shortcuts::kAssetsDuplicate.display}))
			{
				mutated = DuplicateEntry(entry.path);
				m_treeDirty = m_treeDirty || mutated;
			}
			if (entry.isDirectory && viewportui::MenuRow(ICON_FA_PLUS, "New inside"))
			{
				m_createDir = entry.path;
				m_openNewPopup = true;
			}
			viewportui::MenuDivider();
			if (viewportui::MenuRow(ICON_FA_TRASH, "Delete", {.shortcut = shortcuts::kAssetsDelete.display, .danger = true}))
			{
				BeginDelete(entry);
			}
		}
		viewportui::EndMenu(open);
		return mutated;
	}

	void FileExplorerPanel::DrawCreateMenuItems(const std::filesystem::path& dir)
	{
		// A script always goes to the project's scripts directory, wherever you right-clicked,
		// so the menu says where rather than quietly putting it somewhere else.
		const std::filesystem::path scriptDir = m_scriptRoot.empty() ? m_root / "scripts" : m_scriptRoot;
		if (viewportui::MenuRow(ICON_FA_CODE, "C# script"))
		{
			CreateAsset(NewAssetKind::Script, scriptDir);
		}
		if (!m_scriptRoot.empty())
		{
			std::error_code ec;
			const std::filesystem::path rel = std::filesystem::relative(scriptDir, m_root, ec);
			if (!ec && IsSubpath(rel))
			{
				ImGui::SetItemTooltip("Created in %s", rel.generic_string().c_str());
			}
		}
		if (viewportui::MenuRow(ICON_FA_PALETTE, "Material"))
		{
			CreateAsset(NewAssetKind::Material, dir);
		}
		if (viewportui::MenuRow(ICON_FA_DIAGRAM_PROJECT, "Animation graph"))
		{
			CreateAsset(NewAssetKind::AnimationGraph, dir);
		}
		if (viewportui::MenuRow(ICON_FA_TIMELINE, "Timeline"))
		{
			CreateAsset(NewAssetKind::Timeline, dir);
		}
		if (viewportui::MenuRow(ICON_FA_FOLDER, "Folder"))
		{
			CreateAsset(NewAssetKind::Folder, dir);
		}
	}

	bool FileExplorerPanel::CreateAsset(const NewAssetKind kind, const std::filesystem::path& dir)
	{
		m_opError.clear();
		if (dir.empty())
		{
			return false;
		}

		// A default name, then the row goes straight into rename so it is named in place -
		// the same gesture as renaming anything else, instead of a dialog that has to be
		// filled in before anything exists.
		const auto uniquePath = [&](const std::string& stem, const std::string& extension)
		{
			for (int suffix = 0; suffix < 1000; ++suffix)
			{
				const std::string name = suffix == 0 ? stem : stem + std::to_string(suffix);
				const std::filesystem::path candidate = dir / (name + extension);
				std::error_code ec;
				if (!std::filesystem::exists(candidate, ec))
				{
					return candidate;
				}
			}
			return dir / (stem + extension);
		};

		std::filesystem::path created;
		switch (kind)
		{
			case NewAssetKind::Script:
			{
				const std::filesystem::path path = uniquePath("NewScript", ".cs");
				std::string error;
				if (!CreateGameScriptFile(dir, path.stem().generic_string(), error))
				{
					m_opError = error;
					return false;
				}
				created = path;
				break;
			}
			case NewAssetKind::Material:
			{
				const std::filesystem::path path = uniquePath("NewMaterial", ".material.toml");
				// Written through the same serializer the inspector saves with, so a new
				// material and an edited one are the same file shape.
				if (!io::file_util::WriteText(path, MaterialSerializer::ToToml(MaterialPresetSpec{})))
				{
					m_opError = "Could not create the material.";
					return false;
				}
				created = path;
				break;
			}
			case NewAssetKind::AnimationGraph:
			{
				const std::filesystem::path path = uniquePath("NewAnimationGraph", ".animgraph.toml");
				if (!io::file_util::WriteText(path, AnimationGraph{}.ToToml()))
				{
					m_opError = "Could not create the animation graph.";
					return false;
				}
				created = path;
				break;
			}
			case NewAssetKind::Timeline:
			{
				const std::filesystem::path path = uniquePath("NewTimeline", ".timeline.toml");
				if (!io::file_util::WriteText(path, Timeline{}.ToToml()))
				{
					m_opError = "Could not create the timeline.";
					return false;
				}
				created = path;
				break;
			}
			case NewAssetKind::Folder:
			{
				const std::filesystem::path path = uniquePath("NewFolder", "");
				if (!io::file_util::CreateDirectories(path))
				{
					m_opError = "Could not create the folder.";
					return false;
				}
				created = path;
				break;
			}
		}

		m_treeDirty = true;
		// Renaming has to wait for the rescan: the row does not exist yet.
		m_renameAfterScan = created;
		return true;
	}

	void FileExplorerPanel::DrawPendingPopups(app::LayerContext& context)
	{
		(void) context;
		if (m_openDeletePopup)
		{
			ImGui::OpenPopup("Delete?");
			m_openDeletePopup = false;
		}
		if (ImGui::BeginPopupModal("Delete?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
		if (m_deleteTargets.empty())
			{
				ImGui::CloseCurrentPopup();
				ImGui::EndPopup();
				return;
			}
			if (m_deleteTargets.size() == 1)
			{
				const DeleteTarget& only = m_deleteTargets.front();
				ImGui::Text("Delete '%s'%s?", only.path.filename().generic_string().c_str(), only.isDirectory ? " and everything in it" : "");
			}
			else
			{
				ImGui::Text("Delete these %zu items?", m_deleteTargets.size());
				// Named, not just counted: a number is not enough to check before something
				// that cannot be undone.
				ImGui::Spacing();
				for (std::size_t i = 0; i < m_deleteTargets.size() && i < 8; ++i)
				{
					const DeleteTarget& target = m_deleteTargets[i];
					ImGui::BulletText("%s%s", target.path.filename().generic_string().c_str(), target.isDirectory ? "/" : "");
				}
				if (m_deleteTargets.size() > 8)
				{
					ImGui::TextDisabled("   and %zu more", m_deleteTargets.size() - 8);
				}
				ImGui::Spacing();
			}
			// Says what actually happens. Claiming a delete cannot be undone when it goes to the
			// recycle bin makes people hesitate over something reversible - and the one time it
			// really is permanent, they have learned to discount the warning.
			if (io::file_util::HasTrashSupport())
			{
				ImGui::TextDisabled("Moved to the %s, so you can restore it from there.", std::string(io::file_util::TrashDisplayName()).c_str());
			}
			else
			{
				ImGui::TextDisabled("This cannot be undone.");
			}
			if (m_deleteReferenceCount > 0)
			{
				// Unlike a rename, a delete has nowhere to repoint these: whatever used the
				// asset silently falls back to defaults, with only a log line to say why.
				ImGui::Spacing();
				ImGui::PushStyleColor(ImGuiCol_Text, chrome::C(colors::Orange));
				ImGui::TextWrapped("%s  %d reference%s to this still exist and will break.", ICON_FA_TRIANGLE_EXCLAMATION, m_deleteReferenceCount, m_deleteReferenceCount == 1 ? "" : "s");
				ImGui::PopStyleColor();
			}
			ImGui::Spacing();
			ImGui::PushStyleColor(ImGuiCol_Button, chrome::WithAlpha(chrome::kError, 0.22f));
			ImGui::PushStyleColor(ImGuiCol_ButtonHovered, chrome::WithAlpha(chrome::kError, 0.65f));
			ImGui::PushStyleColor(ImGuiCol_ButtonActive, chrome::kError);
			ImGui::PushStyleColor(ImGuiCol_Text, chrome::kText);
			if (ImGui::Button(ICON_FA_TRASH " Delete", ImVec2(120.0f, 0.0f)))
			{
				for (const DeleteTarget& target: m_deleteTargets)
				{
					DeleteEntry(target.path, target.isDirectory);
				}
				m_deleteTargets.clear();
				m_selectedPaths.clear();
				m_selectedPath.clear();
				ImGui::CloseCurrentPopup();
			}
			ImGui::PopStyleColor(4);
			ImGui::SameLine();
			if (chrome::GhostButton("Cancel", ImVec2(120.0f, 0.0f)))
			{
				m_deleteTargets.clear();
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
		}
	}

} // namespace aether::editor
