#pragma once

#include <string>

#include "editor/EditorProjectContext.hpp"
#include "layers/AppLayer.hpp"
#include "project/ProjectStartupScene.hpp"
#include "utils/SettingsService.hpp"

namespace aether::editor
{
	// The startup scene belongs to the project, not to this machine - see
	// app::WriteProjectStartupScene. It is mirrored into the live settings as well, so every
	// window shows the change now instead of on the next project load.
	inline bool SetStartupScene(app::LayerContext& context, const std::string& scene, std::string& error)
	{
		const auto* project = context.TryGet<app::EditorProjectContext>();
		if (project == nullptr)
		{
			error = "No project is open.";
			return false;
		}
		if (!app::WriteProjectStartupScene(project->projectFile, scene, error))
		{
			return false;
		}
		if (auto* settings = context.TryGet<SettingsService>())
		{
			settings->Values().app.startupScene = scene;
			settings->Base().app.startupScene = scene;
			settings->ApplyField("app.startupScene");
		}
		return true;
	}
} // namespace aether::editor
