#include "ScriptedSceneLayer.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>

#include "scripting/CSharpScriptingSubsystem.hpp"
#include "scripting/RustScriptingSubsystem.hpp"
#include "utils/AetherExceptions.hpp"

#include "AetherCore.hpp"
#include "audio/AudioSubsystem.hpp"
#include "IEngineRuntime.hpp"
#include "assets/AssetManager.hpp"
#include "assets/AssetSubsystem.hpp"
#include "material/MaterialAuthoring.hpp"
#include "camera/CameraManager.hpp"
#include "material/EffectManager.hpp"
#include "gpu/BindlessManager.hpp"
#include "mesh/PrimitiveMeshes.hpp"
#include "mesh/GrassMeshData.hpp"
#include "scene/Components.hpp"
#include "scene/GrassComponent.hpp"
#include "scene/GrassRuntime.hpp"
#include "material/MaterialSystem.hpp"
#include "material/MaterialRegistry.hpp"
#include "material/PipelineCache.hpp"
#include "rendering/GrassTilePool.hpp"
#include "rendering/RenderingSubsystem.hpp"
#include "rendering/RenderTargetService.hpp"
#include "scene/ModelBakeHook.hpp"
#include <cmath>
#include <glm/gtc/type_ptr.hpp>
#include <limits>
#include "scene/ModelSpawn.hpp"
#include "passes/PostProcessStack.hpp"
#include "PlayState.hpp"
#include "platform/Input.hpp"
#include "scene/SceneSerializer.hpp"
#include "scene/SceneSerializerDetail.hpp"
#include "scene/WorldStreaming.hpp"
#include "rendering/Renderer.hpp"
#include "gpu/GpuDevice.hpp"
#include "scene/World.hpp"
#include "physics/PhysicsSystem.hpp"
#include "physics2d/Physics2DSystem.hpp"
#include "systems/DayNightSystem.hpp"
#include "systems/ScriptComponentSystem.hpp"
#include "scene/SceneSubsystem.hpp"
#include "utils/EngineSettings.hpp"
#include "utils/SettingsService.hpp"
#include "utils/Logger.hpp"
#include "vulkan/Swapchain.hpp"
#include "utils/Profiler.hpp"

#ifdef AETHERCORE_EDITOR_APP
#	include "editor/EditorProjectContext.hpp"
#	include "project/ProjectStartupScene.hpp"
#endif

namespace aether::app
{

	void ScriptedSceneLayer::DestroySceneEntities(LayerContext& context)
	{
		auto& world = context.Get<World>();
		m_sceneCtx.engineRuntime->RunExclusive(QuiesceMode::Drain, [&]
		{
			// Tiles hand their pool slots back only through retirement
			GrassStreamingCommands retire;
			for (const auto& [key, field]: m_sceneCtx.grassMeshes)
			{
				for (const auto& [tileKey, tile]: field.tiles)
				{
					retire.retired.push_back(tile);
				}
			}
			context.Get<AetherCore>().QueueGrassStreaming(std::move(retire));
			context.Get<AetherCore>().FlushGrassStreaming();
			for (const aether::Entity e: m_sceneCtx.sceneEntities)
			{
				world.Destroy(e);
			}
			m_sceneCtx.sceneEntities.clear();
			auto& assets = context.Get<AssetManager>();
			for (auto& model: m_sceneCtx.loadedModels)
			{
				assets.ReleaseModelTextures(model);
			}
			for (const auto& [id, root]: m_sceneCtx.grassRoots)
			{
				if (!root.material || !root.material->ready.load(std::memory_order_acquire)) continue;
				assets.GetMaterialRegistry().Release(root.material->handle);
			}
			m_sceneCtx.grassRoots.clear();
			m_sceneCtx.grassMeshes.clear();
			m_sceneCtx.loadedModels.clear();
			m_sceneCtx.loadedModelMap.clear();
			m_sceneCtx.loadedModelStamps.clear();
			m_sceneCtx.meshCache.clear();
			assets.GetMaterialAuthoring().ReleaseAll();
			context.Get<Renderer>().ClearPointLights();
			context.Get<Renderer>().ClearSpotLights();
		});
	}

	void ScriptedSceneLayer::DoReload(LayerContext& context)
	{
		AE_PROFILE_ZONE();
		AE_INFO(LogCategory::App, "ScriptedSceneLayer: reloading entity scripts in-place");

		if (m_csharp != nullptr)
		{
			std::string buildError;
			if (!m_csharp->RebuildFromSource(buildError))
			{
				m_csharp->ReportScriptError("Script rebuild failed:\n" + buildError);
				return;
			}
		}

		if (auto* scriptSystem = context.TryGet<ScriptComponentSystem>())
		{
			scriptSystem->Invalidate(context.Get<World>());
		}

		if (m_csharp != nullptr && m_csharp->IsAvailable())
		{
			m_csharp->ClearErrors();
			m_csharp->LoadScripts();
		}

		AE_INFO(LogCategory::App, "ScriptedSceneLayer: reload complete.");
	}

	void ScriptedSceneLayer::OnAttach(LayerContext& context)
	{
		AE_PROFILE_ZONE();
		m_csharp = context.TryGet<scripting::CSharpScriptingSubsystem>();

		context.Get<aether::AssetSubsystem>().InitializePipelineCache({
		        .colorFormat = aether::PostProcessStack::GetForwardColorFormat(),
		        .depthFormat = context.Get<Swapchain>().GetDepthFormat(),
		        .descriptorHeapMappings = context.Get<BindlessManager>().GetDescriptorHeapMappings(),
		});

		{
			aether::effects::EffectDef plasma;
			plasma.templateDesc.shaderVfsPath = "shaders://plasma.spv";
			plasma.templateDesc.depthWriteEnable = true;
			plasma.defaultParams.tint = glm::vec4(1.0f, 0.3f, 0.8f, 1.0f);
			plasma.defaultParams.speed = 0.5f;
			plasma.defaultParams.scale = 2.0f;
			plasma.defaultParams.intensity = 0.8f;
			m_effectManager.Register("plasma", plasma);

			aether::effects::EffectDef molten;
			molten.templateDesc.shaderVfsPath = "shaders://molten.spv";
			molten.templateDesc.depthWriteEnable = true;
			molten.defaultParams.tint = glm::vec4(1.0f, 0.35f, 0.05f, 1.0f);
			molten.defaultParams.speed = 1.0f;
			molten.defaultParams.scale = 1.6f;
			molten.defaultParams.intensity = 1.2f;
			m_effectManager.Register("molten", molten);
		}

		m_sceneCtx.world = &context.Get<World>();
		m_sceneCtx.services = &context.services;
		m_sceneCtx.assets = &context.Get<AssetManager>();
		m_sceneCtx.cameras = &context.Get<CameraManager>();
		m_sceneCtx.renderer = &context.Get<Renderer>();
		m_sceneCtx.input = &context.Get<Input>();
		m_sceneCtx.effects = &m_effectManager;
		if (auto* assetsSub = context.TryGet<aether::AssetSubsystem>())
		{
			m_sceneCtx.uploadPool = assetsSub->GetUploadContext().GetCommandPool();
		}
		if (auto* dn = context.TryGet<aether::app::DayNightSystem>())
		{
			m_sceneCtx.dayNight = dn;
		}
		m_sceneCtx.primitives = &context.Get<PrimitiveMeshes>();
		if (auto* physSys = context.Get<World>().FindSystem("PhysicsSystem"))
		{
			m_sceneCtx.physics = dynamic_cast<aether::PhysicsSystem*>(physSys);
		}
		if (auto* phys2DSys = context.Get<World>().FindSystem("Physics2DSystem"))
		{
			m_sceneCtx.physics2D = dynamic_cast<aether::Physics2DSystem*>(phys2DSys);
		}
		m_sceneCtx.audio = context.TryGet<aether::audio::AudioSubsystem>();
		m_sceneCtx.engineRuntime = &context.Get<aether::IEngineRuntime>();
		if (auto* engine = context.TryGet<aether::AetherCore>())
		{
			m_sceneCtx.debugVertices = &engine->GetPendingDebugVertices();
		}

		context.services.Register<scripting::SceneContext>(m_sceneCtx);
		auto streamingDeps = scene::MakeApplySceneDeps(context.services);
		if (const auto* bakeHook = context.TryGet<scene::ModelBakeHook>(); bakeHook != nullptr)
		{
			// Kept for the whole session, so it must notice a model edited after its first use.
			streamingDeps.ensureModelBaked = bakeHook->ensureBaked;
		}
		m_worldStreaming = std::make_unique<scene::WorldStreaming>(scene::CreateNativeStreamingBackend(m_sceneCtx, streamingDeps));
		m_sceneCtx.streaming = m_worldStreaming.get();
		context.services.Register<scene::WorldStreaming>(*m_worldStreaming);

		if (auto* assetDb = context.services.TryGet<AssetDatabase>())
		{
			assetDb->SetModelMeshResolver([this](const std::string& path, int primitiveIndex) -> const Mesh* { return m_sceneCtx.assets != nullptr ? scene::ResolveModelPrimitiveMesh(*m_sceneCtx.assets, m_sceneCtx, path, primitiveIndex) : nullptr; });
		}

		if (auto* rust = context.TryGet<scripting::RustScriptingSubsystem>())
		{
			if (const auto initialized = rust->Initialize(m_sceneCtx); !initialized)
			{
				AE_ERROR(LogCategory::App, "Rust gameplay initialization failed: {}", initialized.error().message);
#ifndef AETHERCORE_EDITOR_APP
				throw aether::EngineError(initialized.error().message);
#endif
			}
		}
		LoadStartupScene(context);
	}

	void ScriptedSceneLayer::LoadStartupScene(LayerContext& context)
	{
#ifdef AETHERCORE_EDITOR_APP
		const auto* project = context.TryGet<EditorProjectContext>();
		if (project != nullptr && !project->IsLoaded())
		{
			return;
		}
#endif

		const auto* settingsService = context.TryGet<aether::SettingsService>();
		std::string sceneName = settingsService != nullptr ? settingsService->Get().app.startupScene : std::string{};
#ifdef AETHERCORE_EDITOR_APP
		if (project != nullptr && project->IsLoaded()) sceneName = ReadProjectStartupScene(project->projectFile);
#endif
		if (sceneName.empty())
		{
			AE_WARN(LogCategory::App, "No startup scene configured (app.startupScene is empty) - booting an EMPTY world. Set it in ProjectSettings.toml / EngineSettings.toml.");
			return;
		}
		scene::ApplySceneDeps deps{};
		deps.assets = m_sceneCtx.assets;
		deps.primitives = m_sceneCtx.primitives;
		deps.effectManager = m_sceneCtx.effects;
		deps.effectParams = m_sceneCtx.assets ? &m_sceneCtx.assets->GetEffectParamBuffer() : nullptr;
		deps.pipelines = m_sceneCtx.assets ? &m_sceneCtx.assets->GetPipelineCache() : nullptr;
		deps.sceneContext = &m_sceneCtx;
		deps.physics = m_sceneCtx.physics;
		deps.renderer = m_sceneCtx.renderer;
		if (const auto* bakeHook = context.TryGet<scene::ModelBakeHook>(); bakeHook != nullptr)
		{
			deps.ensureModelBaked = bakeHook->OncePerModel();
		}

		if (auto* scenes = context.TryGet<aether::SceneSubsystem>())
		{
			scenes->SetCurrentScene(sceneName);
		}

		if (const auto desc = scene::ReadSceneFile(sceneName))
		{
			scene::ApplyScene(*desc, context.Get<World>(), deps);
			AE_INFO(LogCategory::App, "Startup scene '{}' loaded ({} entities)", sceneName, desc->entities.size());
		}
		else if (m_sceneCtx.assets != nullptr && !sceneName.contains("://"))
		{
			AE_WARN(LogCategory::App, "Startup scene '{}' could not be read - attempting to auto-generate it from script content.", sceneName);
			const auto captured = scene::CaptureScene(context.Get<World>(), m_sceneCtx.assets->GetMaterialRegistry(), m_sceneCtx.assets->GetTextureRegistry(), m_sceneCtx.renderer);
			if (scene::SaveSceneFile(sceneName, captured))
			{
				AE_INFO(LogCategory::App, "Startup scene '{}' auto-generated from script content - commit resources/scenes/{}.scene.toml", sceneName, sceneName);
			}
			else
			{
				AE_ERROR(LogCategory::App, "Startup scene '{}' auto-generate FAILED - the world is empty.", sceneName);
			}
		}
		else
		{
			AE_ERROR(LogCategory::App, "Startup scene '{}' could not be read and no asset manager is available to auto-generate it - the world is empty.", sceneName);
		}
	}

	void ScriptedSceneLayer::OnDetach(LayerContext& context)
	{
		AE_PROFILE_ZONE();
		if (m_worldStreaming)
			m_worldStreaming->Shutdown();
		context.services.Unregister<scene::WorldStreaming>();
		m_sceneCtx.streaming = nullptr;
		m_worldStreaming.reset();
		DestroySceneEntities(context);
		context.services.Unregister<scripting::SceneContext>();

		m_sceneCtx.defaultMaterialInitialized = false;
		m_sceneCtx.defaultMaterial = {};
		m_sceneCtx.meshCache.clear();
	}

	void ScriptedSceneLayer::OnUpdate(LayerContext& context)
	{
		AE_PROFILE_ZONE();
		auto& world = context.Get<World>();
		auto& assets = context.Get<AssetManager>();
		auto staleGrass = world.GetRegistry().view<GrassRuntimeComponent>(entt::exclude<GrassComponent>);
		for (const auto entity: staleGrass)
		{
			world.GetRegistry().remove<GrassRuntimeComponent>(entity);
		}
		auto grassView = world.GetRegistry().view<GrassComponent>();
		GrassStreamingCommands streaming;
		auto& registry = assets.GetMaterialRegistry();
		const auto* camera = m_sceneCtx.cameras->TryGetEditorCamera();
		if (m_sceneCtx.streaming != nullptr)
		{
			const auto* settings = context.TryGet<aether::SettingsService>();
			const auto* regions = world.GetRegistry().ctx().find<scene::detail::ActiveStreamingRegions>();
			if (settings != nullptr)
			{
				const auto& config = settings->Get().streaming;
				if (const auto budgets = StreamingBudgetsFromSettings(config))
					(void)m_sceneCtx.streaming->SetBudgets(*budgets);
				if (config.defaultCameraSource && regions != nullptr && !regions->regions.empty() && camera != nullptr)
				{
					streaming::Source source;
					source.id = "__aether_default_camera";
					source.position = camera->GetPosition();
					source.loadRadius = config.loadRadius;
					source.prefetchRadius = std::max(config.loadRadius, config.prefetchRadius);
					(void)m_sceneCtx.streaming->SetSource(std::move(source));
				}
				else
					m_sceneCtx.streaming->RemoveSource("__aether_default_camera");
			}
			m_sceneCtx.streaming->Update();
		}
		auto& cameraPositions = m_sceneCtx.grassCameras;
		cameraPositions.clear();
		cameraPositions.push_back(camera ? camera->GetPosition() : glm::vec3(0.0f));
		if (auto* targets = context.TryGet<RenderTargetService>()) targets->AppendCameraPositions(cameraPositions);
		if (auto* rendering = context.TryGet<RenderingSubsystem>())
		{
			for (const CameraPreviewService& view: rendering->GetSceneViews())
			{
				if (view.GetRequest().enabled) cameraPositions.push_back(view.GetRequest().cameraPos);
			}
		}
		for (auto& [key, field]: m_sceneCtx.grassMeshes)
		{
			field.desired.clear();
			field.active = false;
		}
		auto& candidates = m_sceneCtx.grassCandidates;
		candidates.clear();
		std::set<std::uint32_t> liveRoots;
		for (const auto id: grassView)
		{
			const Entity entity = World::FromEntt(id);
			const auto& grass = grassView.get<GrassComponent>(id);
			if (!world.Has<TransformComponent>(entity))
			{
				world.Emplace<TransformComponent>(entity);
			}
			if (!world.Has<MeshRendererComponent>(entity))
			{
				world.Emplace<MeshRendererComponent>(entity, MeshRendererComponent{.castShadows = false});
			}
			auto& runtime = world.GetRegistry().get_or_emplace<GrassRuntimeComponent>(id);
			runtime.draws.clear();
			runtime.selected.clear();
			if (!grass.enabled)
			{
				continue;
			}
			auto key = MeshGen::GrassMeshKey(grass);
			runtime.key = key;
			auto fieldIt = m_sceneCtx.grassMeshes.find(key);
			if (fieldIt == m_sceneCtx.grassMeshes.end())
			{
				if (const auto* hook = context.TryGet<scene::ModelBakeHook>(); hook && hook->ensureBaked)
				{
					for (const auto* path: {&grass.surfaceMesh, &grass.exclusionMesh})
					{
						if (path->empty()) continue;
						std::string error;
						if (!hook->ensureBaked(*path, error))
						{
							AE_WARN(LogCategory::App, "Grass source '{}' import failed: {}", *path, error);
						}
					}
					key = MeshGen::GrassMeshKey(grass);
					runtime.key = key;
					fieldIt = m_sceneCtx.grassMeshes.find(key);
				}
				if (fieldIt == m_sceneCtx.grassMeshes.end())
				{
					auto prepared = MeshGen::GrassField::Load(grass);
					if (!prepared)
					{
						AE_WARN(LogCategory::App, "Grass generation failed: {}", prepared.error());
						continue;
					}
					fieldIt = m_sceneCtx.grassMeshes.try_emplace(key).first;
					fieldIt->second.field = std::move(*prepared);
				}
			}
			auto& field = fieldIt->second;
			field.active = true;
			const glm::mat4 inverse = glm::inverse(world.Get<TransformComponent>(entity).localToWorld);
			const glm::mat3 basis(inverse);
			const glm::mat3 gram = glm::transpose(basis) * basis;
			float maxRow = 0.0f;
			for (int row = 0; row < 3; ++row)
			{
				maxRow = std::max(maxRow, std::abs(gram[0][row]) + std::abs(gram[1][row]) + std::abs(gram[2][row]));
			}
			const float scale = std::sqrt(maxRow);
			for (const glm::vec3 cameraPosition: cameraPositions)
			{
				const glm::vec3 localCamera = glm::vec3(inverse * glm::vec4(cameraPosition, 1.0f));
				auto& selected = m_sceneCtx.grassSelectionScratch;
				if (auto result = field.field.SelectTiles(localCamera, selected, scale); !result)
				{
					AE_WARN(LogCategory::App, "Grass tile selection failed: {}", result.error());
					continue;
				}
				for (const auto& request: selected)
				{
					runtime.selected.push_back(request.key);
					candidates.push_back({request.distance / scale, &field, request.key});
				}
			}
			std::ranges::sort(runtime.selected);
			runtime.selected.erase(std::unique(runtime.selected.begin(), runtime.selected.end()), runtime.selected.end());
			const auto rootId = static_cast<std::uint32_t>(id);
			liveRoots.insert(rootId);
			auto& root = m_sceneCtx.grassRoots[rootId];
			const auto* authored = world.TryGet<MaterialComponent>(entity);
			const auto source = authored ? authored->handle : MaterialHandle{};
			const glm::vec4 grassParams = MeshGen::GrassTileMaterialParams(grass);
			if (!(root.source == source) || root.windStrength != grass.windStrength || root.grassParams != grassParams || !root.material)
			{
				MaterialAsset material;
				const bool held = source.IsValid() && registry.AddRef(source);
				if (held) registry.TryDescribe(source, material);
				// Upright blades shaded with the ground's up normal glint at every tip under the default sheen
				if (!held) material.roughnessFactor = 1.0f;
				// Blades are built from tile records in gltf_mesh's vertex stage; a custom shader would read them as mesh vertices
				material.templateDesc = MaterialAsset{}.templateDesc;
				// Ring fades shrink blades instead of dithering them away
				material.distanceFade = {};
				material.grass = true;
				material.grassWindStrength = grass.windStrength;
				material.grassParams = grassParams;
				material.doubleSided = true;
				material.modulateVertexColor = true;
				material.alphaMask = false;
				material.alphaBlend = false;
				material.additiveBlend = false;
				material.foliage = true;
				if (root.material) streaming.retiredMaterials.push_back(std::move(root.material));
				root.material = std::make_shared<GrassMaterialState>();
				streaming.materials.push_back({root.material, std::move(material), held ? source : MaterialHandle{}});
				root.source = source;
				root.windStrength = grass.windStrength;
				root.grassParams = grassParams;
			}
			runtime.pipeline = root.material->ready.load(std::memory_order_acquire) ? root.material->pipeline : nullptr;
		}
		std::erase_if(m_sceneCtx.grassRoots, [&](const auto& entry)
		{
			if (liveRoots.contains(entry.first)) return false;
			if (entry.second.material) streaming.retiredMaterials.push_back(entry.second.material);
			return true;
		});
		// One pool serves every field: the nearest tiles win and the farthest drop first when it is full
		std::ranges::sort(candidates, [](const auto& a, const auto& b) { return a.field != b.field ? a.field < b.field : a.key != b.key ? a.key < b.key : a.distance < b.distance; });
		candidates.erase(std::unique(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) { return a.field == b.field && a.key == b.key; }), candidates.end());
		std::ranges::stable_sort(candidates, [](const auto& a, const auto& b) { return a.distance < b.distance; });
		constexpr std::uint32_t kTileBudget = GrassTilePool::kSlots - GrassTilePool::kDrainReserve;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(4);
		std::uint32_t used = 0, dropped = 0;
		bool generating = true;
		for (const auto& candidate: candidates)
		{
			auto& field = *candidate.field;
			auto it = field.tiles.find(candidate.key);
			if (it == field.tiles.end())
			{
				if (used >= kTileBudget)
				{
					++dropped;
					continue;
				}
				if (!generating)
				{
					continue;
				}
				auto generated = field.field.GenerateTile(candidate.key);
				generating = std::chrono::steady_clock::now() < deadline;
				if (!generated)
				{
					AE_WARN(LogCategory::App, "Grass tile generation failed: {}", generated.error());
					continue;
				}
				auto tile = std::make_shared<GrassRuntimeTile>();
				tile->origin = generated->origin;
				tile->bounds = generated->bounds;
				tile->key = candidate.key;
				tile->bladeCount = generated->header.bladeCount;
				it = field.tiles.emplace(candidate.key, tile).first;
				if (tile->bladeCount > 0)
				{
					GrassUpload upload{tile, std::vector<std::byte>(sizeof(MeshGen::GrassTileHeader) + generated->records.size() * sizeof(MeshGen::GrassBladeRecord))};
					std::memcpy(upload.bytes.data(), &generated->header, sizeof(MeshGen::GrassTileHeader));
					std::memcpy(upload.bytes.data() + sizeof(MeshGen::GrassTileHeader), generated->records.data(), generated->records.size() * sizeof(MeshGen::GrassBladeRecord));
					streaming.uploads.push_back(std::move(upload));
				}
			}
			if (it->second->bladeCount > 0)
			{
				if (used >= kTileBudget)
				{
					++dropped;
					continue;
				}
				++used;
			}
			field.desired.push_back(candidate.key);
		}
		if (dropped > 0 && !m_sceneCtx.grassPoolWarned)
		{
			m_sceneCtx.grassPoolWarned = true;
			AE_WARN(LogCategory::App, "Grass tile pool budget of {} tiles is full; dropping the {} farthest. Raise spacing or lower lod_distances.x.", kTileBudget, dropped);
		}
		for (auto& [key, field]: m_sceneCtx.grassMeshes)
		{
			std::ranges::sort(field.desired);
			std::erase_if(field.tiles, [&](const auto& entry)
			{
				if (std::binary_search(field.desired.begin(), field.desired.end(), entry.first)) return false;
				if (entry.second->bladeCount > 0) streaming.retired.push_back(entry.second);
				return true;
			});
		}
		std::erase_if(m_sceneCtx.grassMeshes, [](const auto& entry) { return !entry.second.active; });
		if (!streaming.uploads.empty() || !streaming.materials.empty() || !streaming.retired.empty() || !streaming.retiredMaterials.empty())
		{
			context.Get<AetherCore>().QueueGrassStreaming(std::move(streaming));
		}
		for (const auto id: grassView)
		{
			auto* runtime = world.GetRegistry().try_get<GrassRuntimeComponent>(id);
			if (runtime == nullptr) continue;
			const auto field = m_sceneCtx.grassMeshes.find(runtime->key);
			const auto root = m_sceneCtx.grassRoots.find(static_cast<std::uint32_t>(id));
			if (field == m_sceneCtx.grassMeshes.end() || root == m_sceneCtx.grassRoots.end()) continue;
			if (!root->second.material || !root->second.material->ready.load(std::memory_order_acquire)) continue;
			for (const auto tileKey: runtime->selected)
			{
				const auto tile = field->second.tiles.find(tileKey);
				if (tile != field->second.tiles.end() && tile->second->bladeCount > 0 && tile->second->ready.load(std::memory_order_acquire))
				{
					runtime->draws.push_back({tile->second.get(), root->second.material->slot});
				}
			}
		}

		if (m_csharp != nullptr && m_csharp->HasReloadRequest())
		{
			// A live Play session is a SIMULATION of the saved/authored state - the same
			// reasoning AutosaveService.cpp's own Play guard already uses to refuse a
			// background write. DoReload() calls ScriptComponentSystem::Invalidate(),
			// which destroys and recreates every C# instance in the world; anything a
			// running script had cached about itself (FirstPersonPlayer's own camera
			// child, resolved once in OnAttach and never revisited) does not survive
			// that, so mid-Play a script that looked correctly wired the frame before
			// silently stops working the frame after - not from anything the player did,
			// from a dev-only F5/"Reload Scripts" shortcut nothing gates today. Dropped
			// outright rather than deferred to Stop: a reload firing as a surprise the
			// moment Play ends is its own kind of confusing.
			const auto* playState = context.TryGet<PlayState>();
			if (playState != nullptr && playState->IsPlaying())
			{
				m_csharp->ClearReloadRequest();
				AE_WARN(LogCategory::App, "ScriptedSceneLayer: script reload ignored while Play is running - Stop first.");
			}
			else
			{
				m_csharp->ClearReloadRequest();
				DoReload(context);
			}
		}
	}
} // namespace aether::app
