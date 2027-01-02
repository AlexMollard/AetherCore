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

		// The mesh whose pose was queued last: the other meshes of its character mostly follow it.
		struct LastPose
		{
			const SkinnedMeshComponent* smc = nullptr;
			std::uint32_t pose = SkinningJobs::kNoPose;
		};

		// Queues the skinned mesh's pose and says where its joints go.
		SkinningJobs::Palette AddSkin(const World& world, entt::entity entity, const SkinnedMeshComponent& smc, const glm::mat4& localToWorld, SkinningJobs& jobs, LastPose& last)
		{
			const AnimationDatabase& db = *smc.animDb;
			const std::uint32_t clipCount = db.GetClipCount();
			if (smc.jointCount == 0 || smc.skinIndex >= db.GetSkinCount() || (clipCount != 0 && smc.clipIndex >= clipCount))
			{
				return {};
			}
			const auto* const drive = world.GetRegistry().try_get<RagdollSkinDriveComponent>(entity);
			if (drive == nullptr && last.smc != nullptr && SamePose(*last.smc, smc))
			{
				return jobs.AddPalette(last.pose, smc.skinIndex, smc.jointCount);
			}
			render_queue_anim::SampleKey state{.db = &db, .dbGeneration = db.GetGeneration(), .clip = smc.clipIndex, .time = smc.animTime, .blends = smc.blends};
			SkinningJobs::Scratch* scratch = nullptr;
			const auto contributes = [clipCount](const AnimationBlend& blend) { return blend.Contributes(clipCount); };
			if (!std::ranges::all_of(smc.blends, contributes))
			{
				scratch = &jobs.NextScratch();
				std::ranges::copy_if(smc.blends, std::back_inserter(scratch->blends), contributes);
				state.blends = scratch->blends;
			}
			// Bones that something other than a clip moves. Most characters have none.
			const bool rootMoved = smc.rootOffset.node != UINT32_MAX;
			if (drive != nullptr || rootMoved || !smc.jointOffsets.empty() || !smc.timelineOffsets.empty() || smc.springOffsets || !smc.jointPoseOverrides.empty())
			{
				scratch = scratch ? scratch : &jobs.NextScratch();
				auto& overrides = scratch->overrides;
				if (drive != nullptr)
				{
					overrides = BuildRagdollSkinOverrides(world, drive->ragdollRoot, db.GetNodeNames(), glm::inverse(localToWorld));
				}
				AppendJointRotationOverrides(smc.jointOffsets, overrides);
				AppendJointRotationOverrides(smc.timelineOffsets, overrides);
				if (smc.springOffsets)
				{
					AppendJointRotationOverrides(*smc.springOffsets, overrides);
				}
				if (rootMoved)
				{
					overrides.push_back({.nodeIndex = smc.rootOffset.node, .kind = AnimationContracts::kNodeOverrideTranslation, .transform = glm::translate(glm::mat4{1.0f}, smc.rootOffset.translation)});
				}
				if (drive == nullptr)
				{
					for (const auto& correction: smc.jointPoseOverrides)
					{
						overrides.push_back({.nodeIndex = correction.node, .transform = correction.transform});
					}
				}
				state.overrides = overrides;
			}
			const std::uint32_t pose = jobs.AddPose(state, db.GetNodeCount());
			last = {.smc = drive == nullptr ? &smc : nullptr, .pose = pose};
			return jobs.AddPalette(pose, smc.skinIndex, smc.jointCount);
		}
	} // namespace

	void WorldRenderer::Gather(const World& world, SkinningJobs& skinning, SceneDraws& out)
	{
		AE_PROFILE_ZONE();
		out.world = &world;
		out.items.clear();
		LastPose lastPose;
		const auto& registry = world.GetRegistry();
		auto view = registry.view<const PipelineComponent, const MeshComponent, const TransformComponent>();
		for (auto enttEntity: view)
		{
			const auto& pipelineComp = view.get<const PipelineComponent>(enttEntity);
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

			SceneDraws::Item item{
			        .draw = {.pipeline = pipelineComp.pipeline, .mesh = meshComp.mesh, .modelMatrix = transformComp.localToWorld, .meshGeneration = meshComp.mesh->GetGeneration(), .blended = pipelineComp.blended, .sky = pipelineComp.sky},
			        .entity = World::FromEntt(enttEntity),
			        .edgePipeline = pipelineComp.edgePipeline,
			        .edgeBlended = pipelineComp.edgeBlended,
			};
			DrawCommand& draw = item.draw;
			if (const auto* renderer = registry.try_get<MeshRendererComponent>(enttEntity))
			{
				if (!renderer->visible)
				{
					continue;
				}
				item.castsShadow = renderer->castShadows;
			}
			if (const auto* const material = registry.try_get<MaterialComponent>(enttEntity))
			{
				draw.materialIndex = material->gpuSlot;
			}
			if (const auto* const fx = registry.try_get<EffectParamsComponent>(enttEntity))
			{
				draw.effectParamIndex = fx->paramSlot;
			}

			const auto* const skinned = registry.try_get<SkinnedMeshComponent>(enttEntity);
			if (skinned && skinned->animDb && skinned->animDb->IsAlive() && skinned->animDb->IsValid())
			{
				draw.animDb = skinned->animDb;
				draw.palette = AddSkin(world, enttEntity, *skinned, transformComp.localToWorld, skinning, lastPose);
			}
			const auto* const morph = registry.try_get<MorphTargetComponent>(enttEntity);
			if (morph && morph->animDb && morph->animDb->IsAlive() && morph->animDb->IsValid() && morph->targetCount == morph->weights.size())
			{
				draw.animDb = draw.animDb ? draw.animDb : morph->animDb;
				draw.morphDeltaOffset = morph->deltaOffset;
				draw.morphTargetCount = morph->targetCount;
				draw.morphVertexCount = morph->vertexCount;
				Expected<std::vector<float>> sampled;
				if (skinned)
				{
					sampled = morph->animDb->SampleMorphWeights(morph->nodeIndex, morph->weights, skinned->clipIndex, skinned->animTime, skinned->blends);
					if (!sampled)
					{
						AE_WARN(LogCategory::Animation, "WorldRenderer: failed to sample morph weights: {}", sampled.error().message);
					}
				}
				draw.morphWeightOffset = skinning.AddMorphWeights(skinned && sampled ? *sampled : morph->weights);
			}
			draw.animDbGeneration = draw.animDb ? draw.animDb->GetGeneration() : 0;

			item.deformable = skinned != nullptr || draw.morphTargetCount != 0;
			// Culling moves the sphere with the joints (FrustumCull.slangh), but knows nothing of morphs.
			constexpr float kMorphedMeshSphereMargin = 2.0f;
			glm::vec4 localSphere = meshComp.mesh->GetBoundingSphere();
			if (draw.morphTargetCount != 0 && localSphere.w > 0.0f)
			{
				localSphere.w *= kMorphedMeshSphereMargin;
			}
			draw.worldBoundingSphere = TransformMeshVisibilitySphere(localSphere, transformComp.localToWorld, item.deformable);

			if (pipelineComp.sky)
			{
				if (const auto* src = registry.try_get<MeshSourceComponent>(enttEntity))
				{
					draw.skyOrder = src->primitiveIndex;
				}
			}
			out.items.push_back(item);
		}
	}

	void WorldRenderer::Flush(const SceneDraws& scene, RenderQueue& queue, glm::vec3 eyeWorldPos, bool shadowPass, Entity renderRoot, bool isolateSky, float lodErrorPerMetre)
	{
		AE_PROFILE_ZONE();
		const World& world = *scene.world;
		queue.SubmitMany(scene.leased, [&](std::vector<DrawCommand>& out)
		{
			for (const SceneDraws::Item& item: scene.items)
			{
				const DrawCommand& source = item.draw;
				if (shadowPass && (source.sky || !item.castsShadow)) { continue; } // a sky dome would shade the whole world
				if (!ecs::CameraIncludesEntity(world, renderRoot, item.entity, source.sky && !isolateSky)) { continue; }
				if (!source.sky && !ecs::LodIncludesEntity(world, item.entity, eyeWorldPos)) { continue; }
				const auto submit = [&](const MeshLod* lod, const glm::vec4& sphere)
				{
					DrawCommand& draw = out.emplace_back(source);
					draw.lod = lod ? *lod : MeshLod{};
					draw.worldBoundingSphere = sphere;
					// A chunk keeps the whole mesh's depth, so sorting leaves them side by side in one batch.
					const glm::vec3 delta = glm::vec3(source.worldBoundingSphere) - eyeWorldPos;
					draw.viewDepthSq = glm::dot(delta, delta);
					// Depth alone comes out the same in any order, so shadows batch these too.
					draw.blended = source.blended && !shadowPass;
					// The second look at the same surface: scenery foliage's soft fringe or an anime
					// outline (MaterialSystem). Colour only, so shadows and the depth prepass skip it.
					if (item.edgePipeline != nullptr && !shadowPass)
					{
						DrawCommand edge = draw;
						edge.pipeline = item.edgePipeline;
						edge.blended = item.edgeBlended;
						edge.ink = !item.edgeBlended;
						out.push_back(edge);
					}
				};
				// A chunk's bounds do not follow a deforming mesh, and a blended one keeps its triangle order.
				if (const auto chunks = source.mesh->GetChunks(); !chunks.empty() && !item.deformable && !source.blended && !source.sky)
				{
					for (const MeshChunk& chunk: chunks)
					{
						const glm::vec4 sphere = TransformMeshVisibilitySphere(chunk.sphere, source.modelMatrix, false);
						const MeshLod* level = SelectMeshLod(chunk.levels, sphere, source.modelMatrix, eyeWorldPos, lodErrorPerMetre);
						submit(level ? level : &chunk.levels.front(), sphere);
					}
					continue;
				}
				submit(SelectMeshLod(source.mesh->GetLods(), source.worldBoundingSphere, source.modelMatrix, eyeWorldPos, lodErrorPerMetre), source.worldBoundingSphere);
			}
		});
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
