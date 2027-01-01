#include "debug/ProjectPanel.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/EditorWindowActions.hpp"
#include "debug/InspectorWidgets.hpp"
#include "debug/StartupScene.hpp"
#include "debug/ViewportWidgets.hpp"

#include <algorithm>
#include <cfloat>
#include <filesystem>
#include <string>
#include <system_error>

#include <imgui.h>

#ifdef _WIN32
#	include <Windows.h>
#	include <shellapi.h>
#endif

#include "Icons.hpp"
#include "PlayState.hpp"
#include "io/FileUtil.hpp"
#include "io/PlatformPaths.hpp"
#include "layers/AppLayer.hpp"
#include "scene/SceneSerializer.hpp"
#include "scene/SceneSubsystem.hpp"
#include "utils/Profiler.hpp"

namespace aether::editor
{
	namespace
	{
		std::string DisplayPath(const std::filesystem::path& path)
		{
			return io::PlatformPaths::PathToUtf8(path.lexically_normal());
		}

		void OpenFolderInShell(const std::filesystem::path& path)
		{
#ifdef _WIN32
			ShellExecuteW(nullptr, L"open", path.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
			static_cast<void>(path);
#endif
		}

		// The end of a path is the part that says which folder it is, so folders are dropped
		// from the front until the rest fits.
		std::string ShortenPath(const std::string& path, const float width)
		{
			std::string shown = path;
			std::size_t cut = 0;
			while (ImGui::CalcTextSize(shown.c_str()).x > width)
			{
				cut = path.find_first_of("\\/", cut + 1);
				if (cut == std::string::npos)
				{
					break;
				}
				shown = "..." + path.substr(cut);
			}
			return shown;
		}
	} // namespace

	void ProjectPanel::Refresh(const app::EditorProjectContext& project)
	{
		if (project.root != m_lastRoot)
		{
			m_error.clear();
		}
		m_lastRoot = project.root;
		m_refreshAt = ImGui::GetTime() + 1.0;
		m_sceneNames = app::scene::ListSceneFiles();
		std::ranges::sort(m_sceneNames);
		m_startupScene = app::ReadProjectStartupScene(project.projectFile);
		m_missingFolders.clear();
		// Only these are a problem when absent. Folders for models, prefabs and the like are
		// made when there is something to put in them.
		for (const std::filesystem::path& path: {project.assetsDir, project.scenesDir, project.scriptsDir})
		{
			std::error_code ec;
			if (!std::filesystem::is_directory(path, ec))
			{
				m_missingFolders.push_back(path.lexically_relative(project.root).generic_string());
			}
		}
	}

	void ProjectPanel::CreateMissingFolders(const app::EditorProjectContext& project)
	{
		m_error.clear();
		for (const std::filesystem::path& path: {project.assetsDir, project.scenesDir, project.scriptsDir})
		{
			if (auto result = io::file_util::CreateDirectories(path); !result)
			{
				m_error = "Could not create " + DisplayPath(path) + ": " + result.error().message;
				break;
			}
		}
		Refresh(project);
	}

	void ProjectPanel::DrawPath(const app::EditorProjectContext& project)
	{
		const std::string path = DisplayPath(project.root);
		const float square = ImGui::GetFrameHeight();
		const float buttons = square * 2.0f + 6.0f;
		ImGui::AlignTextToFramePadding();
		ImGui::TextDisabled("%s", ShortenPath(path, ImGui::GetContentRegionAvail().x - buttons - 12.0f).c_str());
		ImGui::SetItemTooltip("%s", path.c_str());
		ImGui::SameLine(ImGui::GetContentRegionMax().x - buttons);
		if (chrome::GhostIconButton(ICON_FA_COPY, "##copyPath", ImVec2(square, square)))
		{
			ImGui::SetClipboardText(path.c_str());
		}
		ImGui::SetItemTooltip("Copy the path");
		ImGui::SameLine(0.0f, 6.0f);
		if (chrome::GhostIconButton(ICON_FA_FOLDER_OPEN, "##openRoot", ImVec2(square, square)))
		{
			OpenFolderInShell(project.root);
		}
		ImGui::SetItemTooltip("Open this folder");
	}

	void ProjectPanel::DrawJobs(app::LayerContext& context)
	{
		const auto* actions = context.TryGet<EditorProjectActions>();
		const auto* windows = context.TryGet<EditorWindowActions>();
		const float gap = 6.0f;
		const ImVec2 size((ImGui::GetContentRegionAvail().x - gap) * 0.5f, ImGui::GetFontSize() + 16.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, gap));
		if (chrome::TileButton(ICON_FA_FILE_CODE, "Open scripts", size) && windows != nullptr && windows->openScripts)
		{
			windows->openScripts();
		}
		ImGui::SameLine();
		if (chrome::TileButton(ICON_FA_ROTATE, "Reload project", size) && actions != nullptr && actions->reloadProject)
		{
			actions->reloadProject();
			m_refreshAt = 0.0;
		}
		if (chrome::TileButton(ICON_FA_GEAR, "Settings", size) && windows != nullptr && windows->focusWindow)
		{
			windows->focusWindow("Settings");
		}
		ImGui::SameLine();
		if (chrome::TileButton(ICON_FA_TABLE_CELLS_LARGE, "Back to launcher", size) && actions != nullptr && actions->openLauncher)
		{
			actions->openLauncher();
		}
		ImGui::PopStyleVar();
		ImGui::Dummy(ImVec2(0.0f, 2.0f));
	}

	void ProjectPanel::DrawScenes(app::LayerContext& context)
	{
		const auto* windows = context.TryGet<EditorWindowActions>();
		const auto* playState = context.TryGet<app::PlayState>();
		const bool editable = windows != nullptr && (playState == nullptr || playState->GetMode() == app::PlayState::Mode::Editing);

		const bool open = iw::SectionHeader(ICON_FA_CUBE "  Scenes", ImGuiTreeNodeFlags_DefaultOpen);
		ImGui::BeginDisabled(!editable);
		const bool pressed = iw::SectionButton(ICON_FA_PLUS "  New");
		const bool menu = viewportui::BeginMenu("##newScene", pressed);
		if (menu)
		{
			if (viewportui::MenuRow(ICON_FA_CUBES, "3D Scene"))
			{
				windows->newScene(false);
			}
			if (viewportui::MenuRow(ICON_FA_IMAGE, "2D Scene"))
			{
				windows->newScene(true);
			}
		}
		viewportui::EndMenu(menu);
		ImGui::EndDisabled();
		if (!open)
		{
			return;
		}
		if (m_sceneNames.empty())
		{
			ImGui::TextDisabled("No scenes yet. Save one and it appears here.");
			return;
		}

		const auto* scenes = context.TryGet<SceneSubsystem>();
		const std::string current = scenes != nullptr ? scenes->GetCurrentScene() : std::string{};
		const float font = ImGui::GetFontSize();
		const float rowHeight = font + 10.0f;
		constexpr std::size_t kMostRows = 10;
		ImGui::BeginChild("##scenes", ImVec2(0.0f, rowHeight * static_cast<float>(std::min(m_sceneNames.size(), kMostRows))));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		for (const std::string& name: m_sceneNames)
		{
			const bool isOpen = name == current;
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const float width = ImGui::GetContentRegionAvail().x;
			ImGui::PushID(name.c_str());
			if (ImGui::InvisibleButton("##scene", ImVec2(width, rowHeight)) && !isOpen && editable)
			{
				windows->openScene(name);
			}
			ImGui::PopID();
			const bool hovered = ImGui::IsItemHovered() && !isOpen && editable;
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			if (hovered)
			{
				drawList->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + rowHeight), ImGui::GetColorU32(chrome::WithAlpha(chrome::kAccent, 0.12f)), 3.0f);
			}
			const float y = pos.y + 5.0f;
			drawList->AddText(ImVec2(pos.x + 4.0f, y), ImGui::GetColorU32(isOpen ? chrome::kAccent : chrome::kMuted), ICON_FA_CUBE);
			drawList->AddText(ImVec2(pos.x + font * 1.8f, y), ImGui::GetColorU32(chrome::kText), name.c_str());
			if (name == m_startupScene)
			{
				chrome::TextSized(drawList, font * 0.9f, ImVec2(pos.x + font * 2.4f + ImGui::CalcTextSize(name.c_str()).x, y + font * 0.05f), chrome::kMuted, "starts here");
			}
			const char* state = isOpen ? "Open now" : hovered ? "Open" : "";
			chrome::TextSized(drawList, font * 0.9f, ImVec2(pos.x + width - chrome::MeasureSized(font * 0.9f, state).x - 4.0f, y + font * 0.05f), chrome::kMuted, state);
		}
		ImGui::PopStyleVar();
		ImGui::EndChild();

		iw::PropLabel("Startup scene");
		if (ImGui::BeginCombo("##startupScene", m_startupScene.empty() ? "Choose one" : m_startupScene.c_str()))
		{
			for (const std::string& name: m_sceneNames)
			{
				const bool selected = name == m_startupScene;
				if (ImGui::Selectable(name.c_str(), selected))
				{
					m_error.clear();
					SetStartupScene(context, name, m_error);
					m_refreshAt = 0.0;
				}
				if (selected)
				{
					ImGui::SetItemDefaultFocus();
				}
			}
			ImGui::EndCombo();
		}
		ImGui::SetItemTooltip("The scene a published game starts in");
		ImGui::Dummy(ImVec2(0.0f, 2.0f));
	}

	void ProjectPanel::DrawFolders(const app::EditorProjectContext& project)
	{
		const bool healthy = m_missingFolders.empty();
		if (!healthy)
		{
			ImGui::SetNextItemOpen(true);
		}
		const bool open = iw::SectionHeader(ICON_FA_FOLDER "  Folders", ImGuiTreeNodeFlags_DefaultOpen);
		if (!healthy && iw::SectionButton("Repair"))
		{
			CreateMissingFolders(project);
			return;
		}
		if (!open)
		{
			return;
		}
		if (healthy)
		{
			chrome::StateRow(ICON_FA_CIRCLE_CHECK, chrome::kSuccess, "All project folders are present");
		}
		for (const std::string& folder: m_missingFolders)
		{
			chrome::StateRow(ICON_FA_TRIANGLE_EXCLAMATION, chrome::kWarning, folder.c_str(), "missing");
		}
	}

	void ProjectPanel::OnImGui(app::LayerContext& context)
	{
		AE_PROFILE_ZONE();

		BeginWindow();

		const auto* project = context.TryGet<app::EditorProjectContext>();
		if (project == nullptr || !project->IsLoaded())
		{
			chrome::EmptyState(ICON_FA_CUBE, "No project is open");
			const auto* actions = context.TryGet<EditorProjectActions>();
			if (actions != nullptr && actions->openLauncher)
			{
				const char* button = "Open launcher";
				const float width = chrome::ButtonWidth(button) + 16.0f;
				ImGui::SetCursorPosX((ImGui::GetWindowWidth() - width) * 0.5f);
				if (chrome::OutlineButton(button, ImVec2(width, 0.0f)))
				{
					actions->openLauncher();
				}
			}
			ImGui::End();
			return;
		}
		if (project->root != m_lastRoot || ImGui::GetTime() >= m_refreshAt)
		{
			Refresh(*project);
		}

		chrome::PanelHeader(project->name.c_str(), nullptr, ICON_FA_CUBE);
		DrawPath(*project);
		DrawJobs(context);
		if (!m_error.empty())
		{
			ImGui::PushStyleColor(ImGuiCol_Text, chrome::kError);
			ImGui::TextWrapped("%s", m_error.c_str());
			ImGui::PopStyleColor();
		}
		DrawScenes(context);
		DrawFolders(*project);

		ImGui::End();
	}
} // namespace aether::editor
