// Custom scene serde for Mesh Source (+ Skinned Mesh). Apply resolves the mesh - a
// primitive, or a model loaded/auto-baked through the deps and cached on the scene
// context - and the skinned setup reads the loaded model's animation database, so the
// two are one coupled unit here (Skinned needs the model that Mesh just loaded). Order
// 10 keeps it before the material serde so the mesh renderer exists first.

#include "scene/SceneComponentSerde.hpp"

#include <algorithm>
#include <utility>

#include "assets/AssetDatabase.hpp"
#include "assets/AssetManager.hpp"
#include "assets/AssetTypes.hpp"
#include "io/FileSystem.hpp"
#include "material/MaterialSystem.hpp"
#include "mesh/Mesh.hpp"
#include "mesh/PrimitiveMeshes.hpp"
#include "scene/Components.hpp"
#include "scene/ModelSpawn.hpp"
#include "scene/World.hpp"
#include "scripting/SceneContext.hpp"
#include "scene/SceneSerializerDetail.hpp"
#include "utils/Logger.hpp"

namespace aether::app::scene
{
	using namespace detail;

	namespace
	{
		void CaptureMesh(SceneCaptureContext& c)
		{
			if (const auto* ms = c.world.TryGet<MeshSourceComponent>(c.entity))
			{
				c.rec.mesh = *ms;
			}
			if (const auto* smc = c.world.TryGet<SkinnedMeshComponent>(c.entity))
			{
				c.rec.skinned = SkinnedRecord{.clipIndex = smc->clipIndex, .animTime = smc->animTime, .playbackSpeed = smc->playbackSpeed, .looping = smc->looping};
			}
		}

		void ApplyMesh(SceneApplyContext& c)
		{
			if (!c.rec.mesh)
			{
				return;
			}
			World& world = c.world;
			const Entity e = c.entity;
			const ApplySceneDeps& deps = c.deps;

			const Mesh* resolved = nullptr;
			std::uint32_t primitiveIndex = c.rec.mesh->primitiveIndex;
			LoadedModel* model = nullptr;
			if (c.rec.mesh->kind == MeshSourceComponent::Kind::Primitive)
			{
				if (deps.assets != nullptr && deps.primitives != nullptr)
				{
					if (const auto prim = PrimitiveFromName(c.rec.mesh->path))
					{
						resolved = &deps.primitives->Get(*prim);
					}
				}
			}
			else if (deps.sceneContext != nullptr)
			{
				auto& ctx = *deps.sceneContext;
				if (deps.assets != nullptr)
				{
					const std::string sourcePath = io::FileSystem::ResolveAssetPath(c.rec.mesh->path);
					bool bakeReady = true;
					if (deps.ensureModelBaked && (sourcePath.ends_with(".gltf") || sourcePath.ends_with(".glb")) && io::FileSystem::Exists(sourcePath))
					{
						std::string bakeError;
						bakeReady = deps.ensureModelBaked(sourcePath, bakeError);
						if (!bakeReady)
							AE_WARN(LogCategory::App, "Scene load: auto-import of model '{}' failed: {}", c.rec.mesh->path, bakeError);
					}
					if (bakeReady)
						model = LoadCachedModel(*deps.assets, ctx, c.rec.mesh->path);
					if (model == nullptr)
					{
						AE_WARN(LogCategory::App, "Scene load: model '{}' failed", c.rec.mesh->path);
					}
				}
				if (model != nullptr)
				{
					if (!c.rec.mesh->primitiveKey.empty())
					{
						const int index = ResolveModelPrimitiveIndex(*deps.assets, ctx, c.rec.mesh->path, c.rec.mesh->primitiveKey);
						if (index >= 0)
						{
							primitiveIndex = static_cast<std::uint32_t>(index);
						}
					}
					if (primitiveIndex < model->primitives.size())
						resolved = &model->primitives[primitiveIndex].mesh;
				}
			}

			if (resolved != nullptr)
			{
				world.Emplace<MeshComponent>(e, MeshComponent{.mesh = resolved});
				if (model != nullptr && primitiveIndex < model->primitives.size() && model->primitives[primitiveIndex].hasMaterial && deps.assets != nullptr)
				{
					MaterialSystem::AssignMaterial(world, e, deps.assets->GetMaterialRegistry(), deps.assets->GetPipelineCache(), model->primitives[primitiveIndex].material);
				}
				auto source = *c.rec.mesh;
				if (model != nullptr && primitiveIndex < model->primitives.size())
				{
					source.primitiveIndex = primitiveIndex;
					source.primitiveKey = model->primitives[primitiveIndex].primitiveKey;
				}
				world.Emplace<MeshSourceComponent>(e, std::move(source));
				if (deps.assetDatabase != nullptr)
				{
					deps.assetDatabase->Register(c.rec.mesh->kind == MeshSourceComponent::Kind::Primitive ? MakePrimitiveMeshSource(c.rec.mesh->path) : MakeModelMeshSource(c.rec.mesh->path, static_cast<int>(primitiveIndex)));
				}
			}
			else
			{
				world.Emplace<MeshSourceComponent>(e, *c.rec.mesh);
				AE_WARN(LogCategory::App, "Scene load: mesh source '{}' unresolved for '{}'", c.rec.mesh->path, c.rec.name);
			}

			const bool modelPrimitiveValid = model != nullptr && primitiveIndex < model->primitives.size();
			if (c.rec.skinned && model != nullptr && !modelPrimitiveValid)
			{
				// Same bound as the `resolved` lookup above: a file whose mesh.index
				// exceeds the loaded model's primitive count (model re-exported with
				// fewer primitives, a hand-edited or corrupt file) would read out of
				// bounds here and cast a garbage skinIndex into SkinnedMeshComponent.
				AE_WARN(LogCategory::App, "Scene load: skinned record for '{}' skipped - mesh index {} outside model '{}' ({} primitives)",
				        c.rec.name, primitiveIndex, c.rec.mesh->path, model->primitives.size());
			}
			else if (model != nullptr && model->animationDb.IsValid() && modelPrimitiveValid)
			{
				const auto& primitive = model->primitives[primitiveIndex];
				if (primitive.skinIndex >= 0)
				{
					const auto skinIdx = static_cast<std::uint32_t>(primitive.skinIndex);
					const std::uint32_t joints = model->animationDb.GetSkinJointCount(skinIdx);
					SkinnedMeshComponent smc{};
					smc.animDb = &model->animationDb;
					smc.skinIndex = skinIdx;
					smc.jointCount = joints;
					if (c.rec.skinned)
					{
						const std::uint32_t clipCount = model->animationDb.GetClipCount();
						smc.clipIndex = clipCount > 0 ? std::min(c.rec.skinned->clipIndex, clipCount - 1) : 0;
						smc.animTime = c.rec.skinned->animTime;
						smc.playbackSpeed = c.rec.skinned->playbackSpeed;
						smc.looping = c.rec.skinned->looping;
					}
					world.EmplaceOrReplace<SkinnedMeshComponent>(e, smc);
				}
				if (primitive.morphTargetCount != 0)
				{
					world.EmplaceOrReplace<MorphTargetComponent>(e, MorphTargetComponent{
					        .animDb = &model->animationDb,
					        .nodeIndex = primitive.morphNodeIndex,
					        .deltaOffset = primitive.morphDeltaOffset,
					        .targetCount = primitive.morphTargetCount,
					        .vertexCount = primitive.morphVertexCount,
					        .targetNames = primitive.morphTargetNames,
					        .weights = primitive.morphDefaultWeights,
					        .expressions = primitive.morphExpressions,
					});
				}
			}
		}

		AE_SCENE_SERDE(Mesh, "Mesh Source", 10, CaptureMesh, ApplyMesh)
	} // namespace
} // namespace aether::app::scene
