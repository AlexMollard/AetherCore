#pragma once

#include <span>
#include <string>
#include <string_view>

#include <glm/glm.hpp>

#include "scene/Entity.hpp"

namespace aether
{
	class AssetManager;
	class AssetDatabase;
	class Mesh;
	class World;
	struct LoadedModel;
	namespace assets
	{
		struct GltfAsset;
	}
} // namespace aether

namespace aether::app::scripting
{
	struct SceneContext;
}

namespace aether::app::scene
{

	// layout. This is the inspector/file-explorer workflow: create an entity, then
	// Shared in-process model cache behind every script/serde model-load path: returns the
	// LoadedModel for `path`, loading it on first use and RELOADING when the file's
	// FileSystem::ContentStamp changed (re-extract / re-bake). Superseded entries stay
	// alive in ctx.loadedModels so live MeshComponent.mesh pointers never dangle. `read` is the
	// model's file, where the caller has read it already.
	LoadedModel* LoadCachedModel(AssetManager& assets, scripting::SceneContext& ctx, const std::string& path, const assets::GltfAsset* read = nullptr);

	// Puts a scene's models in that cache, reading their files on several threads. Those that
	// fail are left for LoadCachedModel to report.
	void PreloadModels(AssetManager& assets, scripting::SceneContext& ctx, std::span<const std::string> paths);

	bool AssignModelToEntity(World& world, AssetManager& assets, scripting::SceneContext& ctx, Entity root, const std::string& path);

	int ModelPrimitiveCount(AssetManager& assets, scripting::SceneContext& ctx, const std::string& path);

	const Mesh* ResolveModelPrimitiveMesh(AssetManager& assets, scripting::SceneContext& ctx, const std::string& path, int primitiveIndex);

	// Returns -1 for an absent or ambiguous primitive key.
	int ResolveModelPrimitiveIndex(AssetManager& assets, scripting::SceneContext& ctx, const std::string& path, std::string_view key);

	void RegisterModelAssets(AssetDatabase& db, AssetManager& assets, scripting::SceneContext& ctx, const std::string& path);

	// alive so live MeshComponent.mesh pointers never dangle - it is re-pointed by
	bool ReloadModelAssets(AssetDatabase& db, AssetManager& assets, scripting::SceneContext& ctx, const std::string& path);

	bool AssignModelMeshToEntity(World& world, AssetManager& assets, scripting::SceneContext& ctx, Entity entity, const std::string& path, int primitiveIndex);
} // namespace aether::app::scene
