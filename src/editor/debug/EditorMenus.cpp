#include "layers/DebugLayer.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
#	ifndef WIN32_LEAN_AND_MEAN
#		define WIN32_LEAN_AND_MEAN
#	endif
#	include <Windows.h>
#	include <shellapi.h>
#endif

#include <imgui.h>

#include "Icons.hpp"
#include "PlayState.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/EditorShortcuts.hpp"
#include "debug/HierarchyPanel.hpp"
#include "debug/OpenInEditor.hpp"
#include "debug/ViewportPanel.hpp"
#include "debug/ViewportWidgets.hpp"
#include "debug/WorkflowLayouts.hpp"
#include "editor/EditorProjectActions.hpp"
#include "editor/RecentScenes.hpp"
#include "io/PlatformPaths.hpp"
#include "scene/SceneSerializer.hpp"
#include "scene/SceneSubsystem.hpp"
#include "scripting/CSharpScriptingSubsystem.hpp"
#include "utils/FuzzyMatch.hpp"

// The top bar: its menus, the search box and the layout switcher.
namespace aether::editor
{
	namespace ui = viewportui;

	namespace
	{
		constexpr const char* kRecentScenesKey = "editor.recent_scenes";
		constexpr const char* kLayoutKey = "editor.layout";

		// The columns of the All Windows menu, three to a row. A window in none of them is listed
		// under More.
		struct WindowGroup
		{
			const char* label;
			std::array<std::string_view, 4> windows;
		};
		constexpr std::array kWindowGroups{
		        WindowGroup{"Scene", {"Scene", "Inspector", "Viewport", "UI Canvas"}},
		        WindowGroup{"Files", {"File Explorer", "Project", "Kenney Browser", "Build"}},
		        WindowGroup{"Look", {"Material", "Textures", "Particles", "Post Processing"}},
		        WindowGroup{"2D", {"Sprite Slicer", "Sprite Animation", "Tile Palette", "Pixel Art"}},
		        WindowGroup{"Diagnose", {"Console", "Performance", "Render Graph", "Dev Tools"}},
		        WindowGroup{"Editor", {"Settings", "Theme", "Control Server"}},
		};

		void OpenPathInShell(const std::filesystem::path& path)
		{
#ifdef _WIN32
			ShellExecuteW(nullptr, L"open", path.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
			static_cast<void>(path);
#endif
		}

		// The docs folder as seen from a running editor. It runs out of a build tree during
		// development and out of an install directory otherwise, so walk up from the executable
		// the way the asset mounts do. Empty when there is none.
		std::filesystem::path FindDocsFile(const std::filesystem::path& leaf)
		{
			const std::filesystem::path exeDir = io::PlatformPaths::GetExecutableDir();
			const std::array<std::filesystem::path, 7> roots = {
			        exeDir / "docs",
			        exeDir / ".." / "docs",
			        exeDir / ".." / ".." / "docs",
			        exeDir / ".." / ".." / ".." / "docs",
			        exeDir / ".." / ".." / ".." / ".." / "docs",
			        exeDir / ".." / ".." / ".." / ".." / ".." / "docs",
			        std::filesystem::current_path() / "docs",
			};
			std::error_code ec;
			for (const std::filesystem::path& root: roots)
			{
				const std::filesystem::path candidate = leaf.empty() ? root : root / leaf;
				if (std::filesystem::exists(candidate, ec))
				{
					return candidate.lexically_normal();
				}
			}
			return {};
		}

		// Opens a file or folder in whatever Windows uses for it. Greyed out when it is not there.
		void OpenPathRow(const char* icon, const char* label, const std::filesystem::path& path)
		{
			std::error_code ec;
			const bool exists = !path.empty() && std::filesystem::exists(path, ec);
			if (ui::MenuRow(icon, label, {.enabled = exists}))
			{
				OpenPathInShell(path);
			}
			if (!exists && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			{
				ImGui::SetTooltip("Nothing there yet");
			}
		}

		std::string ProjectKey(const app::EditorProjectContext& project)
		{
			std::string key = io::PlatformPaths::PathToUtf8(project.root);
			std::ranges::replace(key, '\\', '/');
			return key;
		}

		bool BeginMenuColumns(const char* id, int count, float width)
		{
			ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(0.0f, 0.0f));
			if (!ImGui::BeginTable(id, count, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoSavedSettings | ImGuiTableFlags_NoPadOuterX | ImGuiTableFlags_NoPadInnerX))
			{
				ImGui::PopStyleVar();
				return false;
			}
			for (int i = 0; i < count; ++i)
			{
				ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, width);
			}
			return true;
		}

		void EndMenuColumns()
		{
			ImGui::EndTable();
			ImGui::PopStyleVar();
		}
	} // namespace

	std::string DebugLayer::CurrentLayout() const
	{
		return m_debugConfig.GetString(kLayoutKey, "Custom");
	}

	void DebugLayer::SetCurrentLayout(const std::string_view name)
	{
		m_debugConfig.Set(kLayoutKey, name);
	}

	void DebugLayer::RememberOpenScene(app::LayerContext& context)
	{
		const auto* scenes = context.TryGet<SceneSubsystem>();
		if (scenes == nullptr || !m_projects.HasCurrentProject() || scenes->GetCurrentScene().empty())
		{
			return;
		}
		RecentScene opened{ProjectKey(m_projects.CurrentProject()), scenes->GetCurrentScene()};
		if (opened == m_rememberedScene)
		{
			return;
		}
		m_rememberedScene = opened;
		m_debugConfig.Set(kRecentScenesKey, RememberRecentScene(m_debugConfig.GetString(kRecentScenesKey), std::move(opened)));
	}

	void DebugLayer::DrawMenuBar(app::LayerContext& context, const bool editable)
	{
		ImGui::PushStyleColor(ImGuiCol_MenuBarBg, chrome::kPanel);
		ImGui::PushStyleColor(ImGuiCol_Header, chrome::WithAlpha(chrome::kAccent, 0.36f));
		ImGui::PushStyleColor(ImGuiCol_HeaderHovered, chrome::WithAlpha(chrome::kAccent, 0.28f));
		ImGui::PushStyleColor(ImGuiCol_HeaderActive, chrome::WithAlpha(chrome::kAccent, 0.36f));
		if (ImGui::BeginMenuBar())
		{
			ui::TopMenu("File", [&] { DrawFileMenu(context, editable); });
			ui::TopMenu("Edit", [&] { DrawEditMenu(context, editable); });
			ui::TopMenu("Window", [&] { DrawWindowMenu(); });
			ui::TopMenu("View", [&] { m_viewportPanel->DrawViewMenu(context); });
			ui::TopMenu("Project", [&] { DrawProjectMenu(context); });
			ui::TopMenu("Help", [&] { DrawHelpMenu(); });
			DrawTopBarTools(context);
			ImGui::EndMenuBar();
		}
		ImGui::PopStyleColor(4);
	}

	void DebugLayer::DrawFileMenu(app::LayerContext& context, const bool editable)
	{
		// Everything that replaces the scene in memory goes through ConfirmDiscard.
		ui::SubMenu(ICON_FA_FILE, "New Scene", "", [&]
		{
			if (ui::MenuRow(ICON_FA_CUBES, "3D Scene"))
			{
				ConfirmDiscard(context, PendingNav::NewScene3D);
			}
			if (ui::MenuRow(ICON_FA_IMAGE, "2D Scene"))
			{
				ConfirmDiscard(context, PendingNav::NewScene2D);
			}
		});
		if (ui::MenuRow(ICON_FA_FOLDER_OPEN, "Open Scene..."))
		{
			ConfirmDiscard(context, PendingNav::OpenScene);
		}
		ui::SubMenu(ICON_FA_CLOCK, "Recent Scenes", "", [&]
		{
			constexpr int kMost = 8;
			const std::string project = ProjectKey(m_projects.CurrentProject());
			const std::vector<std::string> files = app::scene::ListSceneFiles();
			const auto* scenes = context.TryGet<SceneSubsystem>();
			const std::string current = scenes != nullptr ? scenes->GetCurrentScene() : std::string{};
			int shown = 0;
			for (const RecentScene& recent: ParseRecentScenes(m_debugConfig.GetString(kRecentScenesKey)))
			{
				if (shown == kMost || recent.root != project || recent.scene == current || !std::ranges::contains(files, recent.scene))
				{
					continue;
				}
				++shown;
				if (ui::MenuRow(ICON_FA_CUBE, recent.scene.c_str()))
				{
					m_pendingSceneName = recent.scene;
					ConfirmDiscard(context, PendingNav::OpenNamedScene);
				}
			}
			if (shown == 0)
			{
				ui::MenuRow("", "No other scenes yet", {.enabled = false});
			}
		});
		ui::MenuDivider();
		if (ui::MenuRow(ICON_FA_FLOPPY_DISK, "Save", {.enabled = editable, .shortcut = shortcuts::kSave.display}))
		{
			SaveCurrentScene(context);
		}
		if (ui::MenuRow("", "Save As...", {.enabled = editable, .shortcut = shortcuts::kSaveAs.display}))
		{
			m_hierarchyPanel->RequestSaveAsPopup();
		}
		ui::MenuDivider();
		if (ui::MenuRow(ICON_FA_GEAR, "Project Settings..."))
		{
			ShowPanel("Project");
		}
		if (ui::MenuRow(ICON_FA_ARROW_RIGHT, "Publish..."))
		{
			ShowPanel("Build");
		}
		ui::MenuDivider();
		if (ui::MenuRow(ICON_FA_TABLE_CELLS_LARGE, "Save and Return to Launcher"))
		{
			SaveAndReturnToLauncher(context);
		}
	}

	void DebugLayer::DrawEditMenu(app::LayerContext& context, const bool editable)
	{
		const std::string undo = std::string("Undo ") + std::string(m_undoStack.UndoLabel());
		const std::string redo = std::string("Redo ") + std::string(m_undoStack.RedoLabel());
		if (ui::MenuRow(ICON_FA_ROTATE_LEFT, undo.c_str(), {.enabled = editable && m_undoStack.UndoDepth() > 0, .shortcut = "Ctrl+Z"}))
		{
			ApplyHistoryStep(context, false);
		}
		if (ui::MenuRow(ICON_FA_ROTATE_RIGHT, redo.c_str(), {.enabled = editable && m_undoStack.RedoDepth() > 0, .shortcut = "Ctrl+Y"}))
		{
			ApplyHistoryStep(context, true);
		}
		ui::MenuDivider();

		const bool selected = m_selection.Primary().IsValid();
		const auto edit = [&](const char* icon, const char* label, const shortcuts::Binding& key, HierarchyPanel::Edit what, bool enabled, bool danger = false)
		{
			if (ui::MenuRow(icon, label, {.enabled = enabled, .shortcut = key.display, .danger = danger}))
			{
				m_hierarchyPanel->RequestEdit(what);
			}
		};
		edit(ICON_FA_SCISSORS, "Cut", shortcuts::kCut, HierarchyPanel::Edit::Cut, selected);
		edit(ICON_FA_COPY, "Copy", shortcuts::kCopy, HierarchyPanel::Edit::Copy, selected);
		edit(ICON_FA_PASTE, "Paste", shortcuts::kPaste, HierarchyPanel::Edit::Paste, true);
		edit(ICON_FA_CLONE, "Duplicate", shortcuts::kDuplicate, HierarchyPanel::Edit::Duplicate, selected);
		ui::MenuDivider();
		edit(ICON_FA_PEN, "Rename", shortcuts::kRename, HierarchyPanel::Edit::Rename, selected);
		edit(ICON_FA_OBJECT_GROUP, "Group Under New Parent", shortcuts::kGroup, HierarchyPanel::Edit::Group, selected);
		edit(ICON_FA_TRASH, "Delete", shortcuts::kDelete, HierarchyPanel::Edit::Delete, selected, true);
		ui::MenuDivider();
		if (ui::MenuRow(ICON_FA_MAGNIFYING_GLASS, "Command Palette", {.shortcut = shortcuts::kCommandPalette.display}))
		{
			m_openCommandPalette = true;
		}
	}

	void DebugLayer::WindowRow(DebugPanel& panel)
	{
		const std::string label(PanelLabel(panel.GetName()));
		if (!ui::MenuRow(PanelIcon(panel.GetName()), label.c_str(), {.checked = panel.IsVisible(), .filled = false}))
		{
			return;
		}
		panel.SetVisible(!panel.IsVisible());
		if (panel.IsVisible())
		{
			m_pendingFocusWindow = panel.GetName();
			RememberWindow(panel.GetName());
		}
	}

	void DebugLayer::DrawWindowMenu()
	{
		ui::MenuCaption("Open now");
		for (const auto& panel: m_panels)
		{
			if (panel->IsVisible())
			{
				WindowRow(*panel);
			}
		}
		ui::MenuDivider();
		ui::SubMenu(ICON_FA_LIST_UL, "All Windows", "", [this] { DrawAllWindows(); });
		ui::SubMenu(ICON_FA_TABLE_CELLS_LARGE, "Layouts", CurrentLayout().c_str(), [this] { DrawLayouts(); });
		if (ui::MenuRow("", "Reset Layout"))
		{
			ApplyWorkflowLayout(kWorkflowLayouts.front());
		}
	}

	void DebugLayer::DrawAllWindows()
	{
		constexpr int kColumns = 3;
		constexpr float kColumnWidth = 232.0f;
		if (ImGui::IsWindowAppearing())
		{
			m_windowQuery[0] = '\0';
			ImGui::SetKeyboardFocusHere();
		}
		ImGui::SetCursorPos(ImVec2(10.0f, ImGui::GetCursorPosY() + 5.0f));
		const bool entered = viewportui::SearchInput("##findWindow", "Find a window", m_windowQuery, sizeof(m_windowQuery), kColumnWidth * kColumns - 20.0f, ImGuiInputTextFlags_EnterReturnsTrue);
		ImGui::Dummy(ImVec2(0.0f, 4.0f));

		if (m_windowQuery[0] != '\0')
		{
			bool first = true;
			for (const auto& panel: m_panels)
			{
				if (!FuzzyMatch(m_windowQuery, PanelLabel(panel->GetName())))
				{
					continue;
				}
				if (first && entered)
				{
					panel->SetVisible(true);
					m_pendingFocusWindow = panel->GetName();
					ImGui::CloseCurrentPopup();
				}
				first = false;
				WindowRow(*panel);
			}
			if (first)
			{
				ui::MenuRow("", "No window has that name", {.enabled = false});
			}
			return;
		}

		if (!BeginMenuColumns("##windows", kColumns, kColumnWidth))
		{
			return;
		}
		for (const WindowGroup& group: kWindowGroups)
		{
			ImGui::TableNextColumn();
			ui::MenuCaption(group.label);
			for (const std::string_view name: group.windows)
			{
				if (DebugPanel* panel = name.empty() ? nullptr : FindPanelByName(name))
				{
					WindowRow(*panel);
				}
			}
		}
		bool more = false;
		for (const auto& panel: m_panels)
		{
			if (std::ranges::any_of(kWindowGroups, [&](const WindowGroup& group) { return std::ranges::contains(group.windows, panel->GetName()); }))
			{
				continue;
			}
			if (!more)
			{
				more = true;
				ImGui::TableNextColumn();
				ui::MenuCaption("More");
			}
			WindowRow(*panel);
		}
		EndMenuColumns();
	}

	void DebugLayer::DrawLayouts()
	{
		const std::string current = CurrentLayout();
		const auto group = [&](const char* caption, LayoutJob job)
		{
			ImGui::TableNextColumn();
			ui::MenuCaption(caption);
			for (const WorkflowLayoutDef& layout: kWorkflowLayouts)
			{
				if (layout.job != job)
				{
					continue;
				}
				if (ui::MenuRow(layout.icon, layout.name, {.checked = current == layout.name, .filled = false}))
				{
					ApplyWorkflowLayout(layout);
				}
				ImGui::SetItemTooltip("%s", layout.tooltip);
			}
		};
		if (!BeginMenuColumns("##layouts", 2, 250.0f))
		{
			return;
		}
		group("Build a scene", LayoutJob::Build);
		group("Work on the project", LayoutJob::Project);
		group("Make it look right", LayoutJob::Look);

		ImGui::TableNextColumn();
		ui::MenuCaption("Yours");
		ImGui::PushID("yours");
		for (const LayoutPreset& preset: m_layoutPresets)
		{
			if (ui::MenuRow(ICON_FA_FLOPPY_DISK, preset.name.c_str(), {.checked = current == preset.name, .filled = false}))
			{
				ApplyLayoutPreset(preset);
			}
		}
		if (ui::MenuRow(ICON_FA_PLUS, "Save Current As..."))
		{
			m_openSavePresetPopup = true;
		}
		if (!m_layoutPresets.empty())
		{
			ui::SubMenu(ICON_FA_TRASH, "Delete", "", [this]
			{
				std::string doomed;
				for (const LayoutPreset& preset: m_layoutPresets)
				{
					if (ui::MenuRow("", preset.name.c_str(), {.danger = true}))
					{
						doomed = preset.name;
					}
				}
				if (!doomed.empty())
				{
					DeleteLayoutPreset(doomed);
				}
			});
		}
		ImGui::PopID();
		EndMenuColumns();
	}

	void DebugLayer::OpenProjectScripts() const
	{
		const app::EditorProjectContext& project = m_projects.CurrentProject();
		std::error_code ec;
		const std::filesystem::path solution = project.root / "AetherGame.slnx";
		if (project.language == app::GameplayLanguage::CSharp && std::filesystem::exists(solution, ec))
		{
			OpenPathInShell(solution);
		}
		else
		{
			OpenInEditor(io::PlatformPaths::PathToUtf8(project.scriptsDir), 0);
		}
	}

	void DebugLayer::DrawProjectMenu(app::LayerContext& context)
	{
		const app::EditorProjectContext& project = m_projects.CurrentProject();
		auto* scripting = context.TryGet<app::scripting::CSharpScriptingSubsystem>();
		const bool csharp = project.language == app::GameplayLanguage::CSharp;
		if (ui::MenuRow(ICON_FA_CODE, "Reload C# Scripts", {.enabled = csharp && scripting != nullptr, .shortcut = shortcuts::kReloadScripts.display}))
		{
			scripting->RequestReload();
		}
		if (ui::MenuRow(ICON_FA_FILE_CODE, "Open Scripts in IDE"))
		{
			OpenProjectScripts();
		}
		const auto* actions = context.TryGet<EditorProjectActions>();
		if (csharp && actions != nullptr && actions->debugScripts && !actions->visualStudioInstallations.empty())
		{
			ui::SubMenu(ICON_FA_BUG, "Debug C# Scripts", "", [&]
			{
				for (const VisualStudioInstallation& studio: actions->visualStudioInstallations)
				{
					const bool usable = studio.supportsDotNet10 && studio.hasDebuggerAutomation;
					ImGui::PushID(&studio);
					if (ui::MenuRow("", studio.displayName.c_str(), {.enabled = usable}))
					{
						const EditorProjectActionResult result = actions->debugScripts(studio.installPath);
						ShowToast(result.message, !result.succeeded);
					}
					ImGui::PopID();
					ImGui::SetItemTooltip("%s%s", io::PlatformPaths::PathToUtf8(studio.installPath).c_str(), usable ? "" : !studio.supportsDotNet10 ? "\nCannot load .NET 10 projects" : "\nHas no debugger automation");
				}
			});
		}
		OpenPathRow(ICON_FA_FOLDER_OPEN, "Open Project Folder", project.root);

		// Windows the loaded project registered through IEditorWindow.
		const auto* api = scripting != nullptr ? scripting->Api() : nullptr;
		const int windowCount = (api != nullptr && api->GetEditorWindowCount != nullptr) ? api->GetEditorWindowCount() : 0;
		if (windowCount <= 0)
		{
			return;
		}
		ui::MenuDivider();
		ui::MenuCaption(("Windows from " + project.name).c_str());
		for (int i = 0; i < windowCount; ++i)
		{
			char title[128] = {};
			if (api->GetEditorWindowTitle != nullptr)
			{
				api->GetEditorWindowTitle(i, title, static_cast<std::int32_t>(sizeof(title)));
			}
			const bool visible = api->GetEditorWindowVisible != nullptr && api->GetEditorWindowVisible(i) != 0;
			ImGui::PushID(i);
			if (ui::MenuRow(ICON_FA_WINDOW_MAXIMIZE, title[0] != '\0' ? title : "(window)", {.checked = visible, .filled = false}) && api->SetEditorWindowVisible != nullptr)
			{
				api->SetEditorWindowVisible(i, visible ? 0 : 1);
			}
			ImGui::PopID();
		}
	}

	void DebugLayer::DrawHelpMenu()
	{
		if (ui::MenuRow(ICON_FA_KEYBOARD, "Keyboard Shortcuts", {.shortcut = shortcuts::kShortcuts.display}))
		{
			m_openShortcuts = true;
		}
		OpenPathRow(ICON_FA_CIRCLE_INFO, "Getting Started", FindDocsFile("getting-started.md"));
		OpenPathRow(ICON_FA_FOLDER_OPEN, "Documentation Folder", FindDocsFile({}));
		ui::MenuDivider();
		const std::filesystem::path userDir = io::PlatformPaths::GetUserConfigDir();
		OpenPathRow(ICON_FA_LIST_UL, "Open Log Folder", userDir / "logs");
		OpenPathRow(ICON_FA_TRIANGLE_EXCLAMATION, "Open Crash Reports", userDir / "crashes" / io::PlatformPaths::GetExecutableName());
	}

	void DebugLayer::DrawTopBarTools(app::LayerContext& context)
	{
		const ImVec2 start = ImGui::GetCursorScreenPos();
		const float barMin = ImGui::GetWindowPos().x;
		const float barWidth = ImGui::GetWindowWidth();
		const float height = ImGui::GetFrameHeight();

		const std::string layout = CurrentLayout();
		const float switcherWidth = ImGui::CalcTextSize(layout.c_str()).x + ImGui::CalcTextSize(ICON_FA_TABLE_CELLS_LARGE).x + 42.0f;
		float right = barMin + barWidth - switcherWidth - 6.0f;
		if (right < start.x)
		{
			return;
		}
		ImGui::SetCursorScreenPos(ImVec2(right, start.y));
		const bool pressed = ui::BarButton("Layout", ICON_FA_TABLE_CELLS_LARGE, layout.c_str(), {.icon = chrome::kAccent});
		ImGui::SetItemTooltip("Layout");
		const bool open = ui::BeginMenu("LayoutMenu", pressed, 500.0f);
		if (open)
		{
			DrawLayouts();
		}
		ui::EndMenu(open);

		if (const auto* playState = context.TryGet<app::PlayState>(); playState != nullptr && playState->IsCompiling())
		{
			const char* building = ICON_FA_HAMMER "  BUILD";
			right -= ImGui::CalcTextSize(building).x + 12.0f;
			ImGui::GetWindowDrawList()->AddText(ImVec2(right, start.y + ImGui::GetStyle().FramePadding.y), chrome::U32(chrome::kAccentHi), building);
		}

		// Centred on the window, and moved or left out when the menus leave too little room.
		constexpr float kWidest = 460.0f;
		constexpr float kNarrowest = 200.0f;
		const float room = right - start.x - 32.0f;
		if (room < kNarrowest)
		{
			return;
		}
		const float width = std::min(kWidest, room);
		const ImVec2 min(std::clamp(barMin + (barWidth - width) * 0.5f, start.x + 16.0f, right - 16.0f - width), start.y + 2.0f);
		const ImVec2 max(min.x + width, start.y + height - 2.0f);
		ImGui::SetCursorScreenPos(min);
		if (ImGui::InvisibleButton("Search", ImVec2(max.x - min.x, max.y - min.y)))
		{
			m_openCommandPalette = true;
		}
		const bool hovered = ImGui::IsItemHovered();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, chrome::U32(chrome::kBg), 4.0f);
		drawList->AddRect(min, max, chrome::U32(hovered ? chrome::WithAlpha(chrome::kAccent, 0.7f) : chrome::kStroke), 4.0f);
		const float textY = min.y + (max.y - min.y - ImGui::GetFontSize()) * 0.5f;
		const char* key = shortcuts::kCommandPalette.display;
		const float keyX = max.x - 10.0f - ImGui::CalcTextSize(key).x;
		drawList->PushClipRect(min, ImVec2(keyX - 8.0f, max.y), true);
		drawList->AddText(ImVec2(min.x + 10.0f, textY), chrome::U32(hovered ? chrome::kText : chrome::kMuted), ICON_FA_MAGNIFYING_GLASS "  Search actions, entities and files");
		drawList->PopClipRect();
		drawList->AddText(ImVec2(keyX, textY), chrome::U32(chrome::kFaint), key);
	}
} // namespace aether::editor
