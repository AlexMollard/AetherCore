#include "scene/SceneWorkflow.hpp"
#include "scene/World.hpp"

#include "utils/LogCategory.hpp"
#include "utils/Logger.hpp"

namespace aether::app::scene
{
	std::string NewScene(World& world, const ApplySceneDeps& deps, SceneKind kind, bool emptyScene)
	{
		// Not ReadSceneFile("default"): a project's own "default" scene is its game, and a new
		// scene would open as a copy of it.
		if (auto desc = ReadSceneTemplate(kind); desc.has_value())
		{
			if (emptyScene)
			{
				// What is left is the camera and, in 3D, the light.
				std::erase_if(desc->entities, [](const EntityRecord& record) { return record.mesh || record.sprite || !record.scripts.empty(); });
				for (EntityRecord& record: desc->entities)
				{
					record.parentIndex = -1;
					record.parentNodeId = 0;
				}
			}
			ReplaceScene(*desc, world, deps);
			return desc->name.empty() ? std::string{"Untitled"} : desc->name;
		}

		SceneDescription empty;
		empty.name = "Untitled";
		empty.kind = kind;
		empty.features = DefaultSceneFeatures(kind);
		ReplaceScene(empty, world, deps);
		return empty.name;
	}

	bool QuickSave(World& world, const std::string& sceneName, const MaterialRegistry& materials, const TextureRegistry& textures, const Renderer* renderer)
	{
		if (sceneName.empty())
		{
			return false;
		}
		return SaveSceneFile(sceneName, CaptureScene(world, materials, textures, renderer));
	}

	bool SwitchScene(const std::string& sceneName, World& world, const ApplySceneDeps& deps, OnLoadFailure onFailure)
	{
		if (!sceneName.empty() && LoadSceneFile(sceneName, world, deps))
		{
			return true;
		}
		if (onFailure == OnLoadFailure::KeepCurrent)
		{
			AE_WARN(LogCategory::App, "SwitchScene: could not load '{}'; leaving the current scene untouched.", sceneName);
			return false;
		}
		SceneDescription empty;
		empty.kind = world.GetSceneKind();
		empty.features = world.GetSceneFeatures();
		ReplaceScene(empty, world, deps);
		return false;
	}
} // namespace aether::app::scene
