#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "layers/AppLayer.hpp"
#include "editor/ControlServer.hpp"
#include "launcher/LauncherProcess.hpp"
#include "launcher/LauncherUpdater.hpp"
#include "debug/ProjectLauncherWindow.hpp"
#include "editor/EditorProjectContext.hpp"
#include "material/Texture.hpp"
#include "utils/TomlConfig.hpp"

namespace aether
{
	class ServiceContainer;
}

namespace aether::app
{
	// ProjectCommon, so the slim Launcher target never links the editor.
	class LauncherLayer final : public AppLayer
	{
	public:
		~LauncherLayer() override;

		void OnAttach(LayerContext& context) override;
		void OnDetach(LayerContext& context) override;
		void OnUpdate(LayerContext& context) override;
		void OnImGui(LayerContext& context) override;

		[[nodiscard]] std::span<const EditorProjectContext> RecentProjects() const;
		[[nodiscard]] bool IsLaunchingEditor() const noexcept;
		[[nodiscard]] std::string_view ControlError() const noexcept { return m_windowState.error; }
		[[nodiscard]] std::string QueueOpenProjectForControl(const std::filesystem::path& root);
		[[nodiscard]] std::string QueueCreateProjectForControl(const std::filesystem::path& root, std::string_view name, project::ProjectTemplate projectTemplate, GameplayLanguage language = GameplayLanguage::CSharp);

		// Recents management - also exposed as control methods (remove/reveal/relocate).
		void RemoveRecent(const std::filesystem::path& root);
		bool RelocateRecent(const std::filesystem::path& oldRoot, const std::filesystem::path& newRoot, std::string& error);
		void RevealProjectFolder(const std::filesystem::path& root);

	private:
		enum class PendingControlActionKind
		{
			Open,
			Create,
		};

		struct PendingControlAction
		{
			PendingControlActionKind kind = PendingControlActionKind::Open;
			std::filesystem::path root;
			std::string name;
			project::ProjectTemplate projectTemplate = project::ProjectTemplate::Blank3D;
			GameplayLanguage language = GameplayLanguage::CSharp;
			std::chrono::steady_clock::time_point executeAfter{};
		};

		void OpenProject(const std::filesystem::path& root);
		void CreateProject(const std::filesystem::path& root, std::string_view name, project::ProjectTemplate projectTemplate, GameplayLanguage language = GameplayLanguage::CSharp);
		void SpawnEditorFor(const std::filesystem::path& root);
		void StartControlServer();
		void StopControlServer();
		void RememberRecent(const std::filesystem::path& root);
		void RelocateRecent(const std::filesystem::path& oldRoot); // UI: opens folder picker, delegates to the public overload
		void PersistSettings();

		ProjectLauncherWindow m_window;
		ProjectLauncherWindowState m_windowState;
		ProjectPreviews m_previews;
		std::vector<EditorProjectContext> m_recentProjects;
		std::vector<EditorProjectContext> m_nearbyProjects;
		std::filesystem::path m_autoOpenRoot;
		std::chrono::steady_clock::time_point m_autoOpenAt{};
		EditorProjectContext m_currentProject;
		TomlConfig m_config;

		Texture m_logoTexture;
		std::uint64_t m_logoTextureId = 0;
		ServiceContainer* m_services = nullptr;
		std::unique_ptr<editor::ControlServer> m_controlServer;

		int m_controlBasePort = 0;
		std::optional<PendingControlAction> m_pendingControlAction;
		std::optional<launcher::EditorLaunch> m_pendingEditor;
		launcher::LauncherUpdater m_updater;
		double m_editorStartupSeconds = 0.0;
	};
} // namespace aether::app
