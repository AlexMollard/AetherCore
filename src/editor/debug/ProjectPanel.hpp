#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "debug/DebugPanel.hpp"
#include "editor/EditorProjectActions.hpp"
#include "editor/EditorProjectContext.hpp"

namespace aether::editor
{
	class ProjectPanel final : public DebugPanel
	{
	public:
		std::string_view GetName() const override
		{
			return "Project";
		}

		// Part of the default layout: the project and its folders.
		[[nodiscard]] bool DefaultVisible() const override
		{
			return true;
		}

		void OnImGui(app::LayerContext& context) override;

	private:
		void Refresh(const app::EditorProjectContext& project);
		void CreateMissingFolders(const app::EditorProjectContext& project);
		void DrawPath(const app::EditorProjectContext& project);
		void DrawJobs(app::LayerContext& context);
		void DrawScenes(app::LayerContext& context);
		void DrawFolders(const app::EditorProjectContext& project);

		std::filesystem::path m_lastRoot;
		double m_refreshAt = 0.0;
		std::vector<std::string> m_sceneNames;
		std::string m_startupScene;
		// The folders a project cannot work without that are not there, relative to its root.
		std::vector<std::string> m_missingFolders;
		std::string m_error;
	};
} // namespace aether::editor
