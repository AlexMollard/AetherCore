#include "rendering/WorldRenderer.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <unordered_map>

#include "material/GpuMaterial.hpp"
#include "material/MaterialRegistry.hpp"
#include "mesh/Mesh.hpp"
#include "rendering/FrameConstants.hpp"
#include "rendering/SceneEffectExtraction.hpp"

#include "physics/PhysicsComponents.hpp"
#include "rendering/GpuContracts.hpp"
#include "rendering/RagdollSkinDrive.hpp"
#include "rendering/RenderQueue.hpp"
#include "scene/Components.hpp"
#include "scene/GrassComponent.hpp"
#include "scene/GrassRuntime.hpp"
#include <glm/gtc/matrix_transform.hpp>
#include "scene/Entity.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/CameraComponents.hpp"
#include "scene/LightComponents.hpp"
#include "scene/World.hpp"
#include "utils/Profiler.hpp"

namespace aether
{
	namespace
	{
		glm::vec4 TransformBoundingSphere(glm::vec4 localSphere, const glm::mat4& model)
		{
			return TransformEffectBoundingSphere(localSphere, model);
		}

	} // namespace

	void WorldRenderer::Flush(const World& world, RenderQueue& queue, glm::vec3 eyeWorldPos, bool shadowPass, Entity renderRoot, bool isolateSky, float lodErrorPerMetre)
	{
		AE_PROFILE_ZONE();
		auto view = world.GetRegistry().view<const PipelineComponent, const MeshComponent, const TransformComponent>();
		for (auto enttEntity: view)
		{
			const auto& pipelineComp = view.get<const PipelineComponent>(enttEntity);
			if (shadowPass && pipelineComp.sky) { continue; } // a sky dome would shade the whole world
			if (!ecs::CameraIncludesEntity(world, renderRoot, World::FromEntt(enttEntity), pipelineComp.sky && !isolateSky)) { continue; }
			if (!pipelineComp.sky && !ecs::LodIncludesEntity(world, World::FromEntt(enttEntity), eyeWorldPos)) { continue; }
			const auto& meshComp = view.get<const MeshComponent>(enttEntity);
			const auto& transformComp = view.get<const TransformComponent>(enttEntity);

			if (!meshComp.mesh || !meshComp.mesh->IsAlive())
			{
				continue;
			}

			if (ecs::HasDisabledAncestor(world, World::FromEntt(enttEntity)) || ecs::IsHiddenInEditor(world, World::FromEntt(enttEntity)))
			{
				continue;
			}

			if (const auto* mr = world.GetRegistry().try_get<MeshRendererComponent>(enttEntity); mr != nullptr && (!mr->visible || (shadowPass && !mr->castShadows)))
			{
				continue;
			}

			std::uint32_t materialIndex = 0xFFFFFFFFu;
			if (const auto* const material = world.GetRegistry().try_get<MaterialComponent>(enttEntity))
			{
				materialIndex = material->gpuSlot;
			}

			std::uint32_t effectParamIndex = 0xFFFFFFFFu;
			if (const auto* const fx = world.GetRegistry().try_get<EffectParamsComponent>(enttEntity))
			{
				effectParamIndex = fx->paramSlot;
			}

			std::int32_t skinIndex = -1;
			std::uint32_t skinJointCount = 0;
			std::uint32_t animClipIndex = 0;
			float animTime = 0.f;
			std::vector<AnimationBlend> blends;
			const AnimationDatabase* animDb = nullptr;
			std::uint32_t morphDeltaOffset = 0;
			std::uint32_t morphTargetCount = 0;
			std::uint32_t morphVertexCount = 0;
			std::span<const float> morphWeights;
			std::span<const JointRotationOffset> jointOffsets;
			std::span<const JointRotationOffset> springOffsets;
			std::vector<float> animatedMorphWeights;
			const auto* const skinned = world.GetRegistry().try_get<SkinnedMeshComponent>(enttEntity);
			if (const auto* const smc = skinned)
			{
				if (smc->animDb && smc->animDb->IsAlive() && smc->animDb->IsValid())
				{
					skinIndex = static_cast<std::int32_t>(smc->skinIndex);
					skinJointCount = smc->jointCount;
					animClipIndex = smc->clipIndex;
					animTime = smc->animTime;
					std::ranges::copy_if(smc->blends, std::back_inserter(blends), [&](const AnimationBlend& blend) { return blend.Contributes(smc->animDb->GetClipCount()); });
					animDb = smc->animDb;
					jointOffsets = smc->jointOffsets;
					springOffsets = smc->springOffsets;
				}
			}
			if (const auto* const morph = world.GetRegistry().try_get<MorphTargetComponent>(enttEntity))
			{
				if (morph->animDb && morph->animDb->IsAlive() && morph->animDb->IsValid() && morph->targetCount == morph->weights.size())
				{
					animDb = animDb ? animDb : morph->animDb;
					morphDeltaOffset = morph->deltaOffset;
					morphTargetCount = morph->targetCount;
					morphVertexCount = morph->vertexCount;
					morphWeights = morph->weights;
					if (skinned && morph->animDb)
					{
						const auto sampled = morph->animDb->SampleMorphWeights(morph->nodeIndex, morph->weights, skinned->clipIndex, skinned->animTime, skinned->blends);
						if (sampled)
						{
							animatedMorphWeights = *sampled;
							morphWeights = animatedMorphWeights;
						}
						else
						{
							AE_WARN(LogCategory::Animation, "WorldRenderer: failed to sample morph weights: {}", sampled.error().message);
						}
					}
				}
			}

			// Per-node override seam: RagdollSkinDriveComponent is absent and jointOffsets is
			// empty for every ordinary skinned mesh (the overwhelming common case), so this is
			// one try_get plus two empty checks - the same cost this loop already pays for
			// MaterialComponent/EffectParamsComponent above.
			std::vector<AnimationContracts::RagdollOverrideEntry> ragdollOverrides;
			if (animDb != nullptr)
			{
				if (const auto* const drive = world.GetRegistry().try_get<RagdollSkinDriveComponent>(enttEntity))
				{
					ragdollOverrides = BuildRagdollSkinOverrides(world, drive->ragdollRoot, animDb->GetNodeNames(), glm::inverse(transformComp.localToWorld));
				}
				if (!jointOffsets.empty())
				{
					AppendJointRotationOverrides(jointOffsets, ragdollOverrides);
				}
				if (!springOffsets.empty())
				{
					AppendJointRotationOverrides(springOffsets, ragdollOverrides);
				}
				if (skinned && skinned->rootOffset.node != UINT32_MAX)
				{
					ragdollOverrides.push_back({.nodeIndex = skinned->rootOffset.node, .kind = AnimationContracts::kNodeOverrideTranslation, .transform = glm::translate(glm::mat4{1.0f}, skinned->rootOffset.translation)});
				}
				if (!world.GetRegistry().try_get<RagdollSkinDriveComponent>(enttEntity))
				{
					if (skinned)
					{
						for (const auto& correction: skinned->jointPoseOverrides)
						{
							ragdollOverrides.push_back({.nodeIndex = correction.node, .transform = correction.transform});
						}
					}
				}
			}

			constexpr float kSkinnedMeshSphereMargin = 2.0f;
			glm::vec4 localSphere = meshComp.mesh->GetBoundingSphere();
			if ((world.GetRegistry().try_get<SkinnedMeshComponent>(enttEntity) || morphTargetCount != 0) && localSphere.w > 0.0f)
			{
				localSphere.w *= kSkinnedMeshSphereMargin;
			}

			const bool deformable = world.GetRegistry().try_get<SkinnedMeshComponent>(enttEntity) != nullptr || morphTargetCount != 0;
			const glm::vec4 worldSphere = TransformMeshVisibilitySphere(localSphere, transformComp.localToWorld, deformable);

			std::uint32_t skyOrder = 0;
			if (pipelineComp.sky)
			{
				if (const auto* src = world.GetRegistry().try_get<MeshSourceComponent>(enttEntity))
				{
					skyOrder = src->primitiveIndex;
				}
			}

			const float viewDepthSq = glm::dot(glm::vec3(worldSphere) - eyeWorldPos, glm::vec3(worldSphere) - eyeWorldPos);
			const std::uint32_t meshGeneration = meshComp.mesh ? meshComp.mesh->GetGeneration() : 0;
			const MeshLod* lod = SelectMeshLod(meshComp.mesh->GetLods(), worldSphere, transformComp.localToWorld, eyeWorldPos, lodErrorPerMetre);
			DrawCommand draw{
			        .pipeline = pipelineComp.pipeline,
			        .mesh = meshComp.mesh,
			        .lod = lod ? *lod : MeshLod{},
			        .modelMatrix = transformComp.localToWorld,
			        .materialIndex = materialIndex,
			        .effectParamIndex = effectParamIndex,
			        .skinIndex = skinIndex,
			        .skinJointCount = skinJointCount,
			        .animClipIndex = animClipIndex,
			        .animTime = animTime,
			        .blends = std::move(blends),
			        .worldBoundingSphere = worldSphere,
			        .ragdollOverrides = std::move(ragdollOverrides),
			        .animDb = animDb,
			        .morphDeltaOffset = morphDeltaOffset,
			        .morphTargetCount = morphTargetCount,
			        .morphVertexCount = morphVertexCount,
			        .morphWeights = std::vector<float>(morphWeights.begin(), morphWeights.end()),
			        .animDbGeneration = animDb ? animDb->GetGeneration() : 0,
			        .meshGeneration = meshGeneration,
			        .blended = pipelineComp.blended,
			        .viewDepthSq = viewDepthSq,
			        .sky = pipelineComp.sky,
			        .skyOrder = skyOrder,
			};
			const auto submit = [&]
			{
				queue.Submit(draw);
				// The second look at the same surface: scenery foliage's soft fringe or an anime
				// outline (MaterialSystem). Colour only, so shadows skip it.
				// ponytail: the depth prepass draws this copy too (it flushes every draw); the depth is the
				// same, so the cost is only the extra geometry there.
				if (pipelineComp.edgePipeline != nullptr && !shadowPass)
				{
					DrawCommand edge = draw;
					edge.pipeline = pipelineComp.edgePipeline;
					edge.blended = true;
					queue.Submit(edge);
				}
			};
			// A chunk's bounds do not follow a deforming mesh, and a blended one keeps its triangle order.
			if (const auto chunks = meshComp.mesh->GetChunks(); !chunks.empty() && !deformable && !pipelineComp.blended && !pipelineComp.sky)
			{
				// Each keeps the whole mesh's viewDepthSq, so sorting leaves them side by side in one batch.
				for (const MeshChunk& chunk: chunks)
				{
					draw.worldBoundingSphere = TransformMeshVisibilitySphere(chunk.sphere, transformComp.localToWorld, false);
					const MeshLod* level = SelectMeshLod(chunk.levels, draw.worldBoundingSphere, transformComp.localToWorld, eyeWorldPos, lodErrorPerMetre);
					draw.lod = level ? *level : chunk.levels.front();
					submit();
				}
				continue;
			}
			submit();
		}
		auto grassView = world.GetRegistry().view<const GrassComponent, const GrassRuntimeComponent, const TransformComponent>();
		for (const auto entity: grassView)
		{
			if (!ecs::CameraIncludesEntity(world, renderRoot, World::FromEntt(entity))) { continue; }
			if (!ecs::LodIncludesEntity(world, World::FromEntt(entity), eyeWorldPos)) { continue; }
			const auto& grass = grassView.get<const GrassComponent>(entity);
			const auto& runtime = grassView.get<const GrassRuntimeComponent>(entity);
			const auto* pipeline = runtime.pipeline;
			const auto& transform = grassView.get<const TransformComponent>(entity);
			if (!grass.enabled || pipeline == nullptr || ecs::HasDisabledAncestor(world, World::FromEntt(entity)) || ecs::IsHiddenInEditor(world, World::FromEntt(entity)))
			{
				continue;
			}
			if (const auto* renderer = world.GetRegistry().try_get<MeshRendererComponent>(entity); renderer != nullptr && (!renderer->visible || (shadowPass && !renderer->castShadows)))
			{
				continue;
			}
			const auto* effect = world.GetRegistry().try_get<EffectParamsComponent>(entity);
			// Blades widen with distance in the vertex shader (GrassBlade.slangh) beyond the tile bounds.
			const glm::vec4 grassParams = MeshGen::GrassTileMaterialParams(grass);
			const float widening = 0.5f * grassParams.x * grassParams.z * std::max(glm::length(glm::vec3(transform.localToWorld[0])), glm::length(glm::vec3(transform.localToWorld[2])));
			for (const auto& draw: runtime.draws)
			{
				const auto& tile = *draw.tile;
				const glm::mat4 model = glm::translate(transform.localToWorld, tile.origin);
				glm::vec4 sphere = TransformBoundingSphere(tile.bounds, model);
				sphere.w += widening;
				const glm::vec3 delta = glm::vec3(sphere) - eyeWorldPos;
				const float depth = glm::dot(delta, delta);
				queue.Submit({
				        .pipeline = pipeline,
				        .mesh = &tile.mesh,
				        .modelMatrix = model,
				        .materialIndex = draw.materialSlot,
				        .effectParamIndex = effect ? effect->paramSlot : 0xFFFFFFFFu,
				        .worldBoundingSphere = sphere,
				        .meshGeneration = tile.mesh.GetGeneration(),
				        .blended = false,
				        .viewDepthSq = depth,
				});
			}
		}
	}

	std::size_t WorldRenderer::GatherBlobShadows(const World& world, const MaterialRegistry& materials, const glm::vec3 eyeWorldPos, std::vector<glm::vec4>& out, Entity renderRoot)
	{
		AE_PROFILE_ZONE();
		out.clear();
		std::vector<BlobShadowSource> sources;
		auto view = world.GetRegistry().view<const MeshComponent, const MaterialComponent, const TransformComponent>();
		for (auto enttEntity: view)
		{
			const auto& meshComp = view.get<const MeshComponent>(enttEntity);
			if (!meshComp.mesh || !meshComp.mesh->IsAlive())
			{
				continue;
			}
			const std::uint32_t flags = materials.GetFlags(view.get<const MaterialComponent>(enttEntity).handle);
			if ((flags & GpuMaterial::kObjectLit) == 0u || (flags & GpuMaterial::kAlphaBlend) != 0u)
			{
				continue;
			}
			const Entity entity = World::FromEntt(enttEntity);
			if (!ecs::CameraIncludesEntity(world, renderRoot, entity)) { continue; }
			if (!ecs::LodIncludesEntity(world, entity, eyeWorldPos)) { continue; }
			if (ecs::HasDisabledAncestor(world, entity) || ecs::IsHiddenInEditor(world, entity))
			{
				continue;
			}
			if (const auto* mr = world.GetRegistry().try_get<MeshRendererComponent>(enttEntity); mr != nullptr && !mr->visible)
			{
				continue;
			}
			const glm::vec4 sphere = TransformBoundingSphere(meshComp.mesh->GetBoundingSphere(), view.get<const TransformComponent>(enttEntity).localToWorld);
			const auto* hierarchy = world.GetRegistry().try_get<HierarchyComponent>(enttEntity);
			const std::uint32_t key = (hierarchy != nullptr && hierarchy->parent.IsValid()) ? hierarchy->parent.id : entity.id;
			sources.push_back({key, sphere, (flags & GpuMaterial::kCharacter) != 0u});
		}
		return ExtractBlobShadows(sources, eyeWorldPos, kMaxBlobShadows, out);
	}

	void WorldRenderer::GatherDarknessVolumes(const World& world, const glm::vec3 eyeWorldPos, std::vector<glm::vec4>& out)
	{
		AE_PROFILE_ZONE();
		out.clear();
		std::vector<DarknessVolumeSource> sources;
		auto view = world.GetRegistry().view<const DarknessVolumeComponent, const TransformComponent>();
		for (auto enttEntity: view)
		{
			const Entity entity = World::FromEntt(enttEntity);
			if (ecs::HasDisabledAncestor(world, entity))
			{
				continue;
			}
			sources.push_back({view.get<const TransformComponent>(enttEntity).localToWorld, view.get<const DarknessVolumeComponent>(enttEntity).fadeDepth});
		}
		ExtractDarknessVolumes(sources, eyeWorldPos, kMaxDarknessVolumes, out);
	}

} // namespace aether
