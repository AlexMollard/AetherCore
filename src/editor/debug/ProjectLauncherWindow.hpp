#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#include "editor/EditorProjectContext.hpp"
#include "launcher/LauncherUpdater.hpp"
#include "material/Texture.hpp"
#include "project/ProjectCommon.hpp"

namespace aether
{
	class ServiceContainer;
}

namespace aether::app
{
	enum class ProjectLauncherDialog
	{
		None,
		Open,
		Create,
	};

	// the smallest window the responsive hub layout stays usable at (LauncherLayer
	inline constexpr int kProjectLauncherDefaultWidth = 1920;
	inline constexpr int kProjectLauncherDefaultHeight = 1080;
	inline constexpr int kProjectLauncherMinWidth = 720;
	inline constexpr int kProjectLauncherMinHeight = 540;

	struct ProjectLauncherWindowState
	{
		bool openLastProject = false;
		std::array<char, 260> openPath{};
		std::array<char, 260> newPath{};
		std::array<char, 96> newName{};
		project::ProjectTemplate newTemplate = project::ProjectTemplate::Blank3D;
		GameplayLanguage newLanguage = GameplayLanguage::CSharp;
		ProjectLauncherDialog dialog = ProjectLauncherDialog::None;
		bool launching = false;
		std::string error;
		// The project about to open by itself, while it can still be stopped.
		std::string autoOpenName;
		std::array<char, 96> search{};
		bool sortByName = false;
		bool showMissing = false;
	};

	struct ProjectPreview
	{
		std::uint64_t textureId = 0;
		float aspect = 16.0f / 9.0f;
	};

	struct ProjectLauncherWindowModel
	{
		bool projectLoaded = false;
		bool hasCurrentProject = false;
		std::uint64_t logoTextureId = 0;
		const EditorProjectContext* currentProject = nullptr;
		std::span<const EditorProjectContext> recentProjects;
		// Projects in the same folder as the newest recent one.
		std::span<const EditorProjectContext> nearbyProjects;
		std::function<ProjectPreview(const EditorProjectContext&)> preview;
		std::function<std::string(const EditorProjectContext&)> modifiedLabel;
		launcher::UpdateStatus update;
	};

	struct ProjectLauncherWindowActions
	{
		std::function<void(std::filesystem::path)> openProject;
		std::function<void(std::filesystem::path, std::string_view, project::ProjectTemplate, GameplayLanguage)> createProject;
		std::function<std::optional<std::filesystem::path>()> browseFolder;
		std::function<std::optional<std::filesystem::path>()> browseProjectFile;
		std::function<void()> closeLauncher;
		std::function<void()> saveSettings;
		std::function<void(std::filesystem::path)> removeRecent;
		std::function<void(std::filesystem::path)> revealProjectFolder;
		std::function<void(std::filesystem::path)> relocateRecent;
		std::function<void()> cancelAutoOpen;
		std::function<void()> installUpdate;
	};

	// The projects' saved pictures, each loaded the first time its card is drawn.
	class ProjectPreviews final
	{
	public:
		[[nodiscard]] ProjectPreview Get(ServiceContainer& services, const std::filesystem::path& root);
		void Release(ServiceContainer& services);

	private:
		struct Entry
		{
			Texture texture;
			ProjectPreview preview;
		};
		std::unordered_map<std::string, Entry> m_entries;
		int m_lastLoadFrame = -1;
	};

	class ProjectLauncherWindow final
	{
	public:
		void Draw(ProjectLauncherWindowState& state, const ProjectLauncherWindowModel& model, const ProjectLauncherWindowActions& actions);
	};
} // namespace aether::app
