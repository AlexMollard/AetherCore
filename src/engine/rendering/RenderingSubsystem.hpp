#pragma once

#include <algorithm>

#include <atomic>
#include <array>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>

#include "RuntimeProfile.hpp"
#include "gpu/GpuHandles.hpp"
#include "gpu/GpuTypes.hpp"
#include "passes/CullPass.hpp"
#include "passes/GTAOPass.hpp"
#include "rendering/CameraPreviewService.hpp"
#include "rendering/ModelPreviewService.hpp"
#include "rendering/FrameConstantsBuffer.hpp"
#include "rendering/GpuContracts.hpp"
#include "rendering/GraphicsPipeline.hpp"
#include "rendering/LazyTargetGates.hpp"
#include "passes/PostProcessStack.hpp"
#include "rendering/LocalShadowService.hpp"
#include "rendering/Renderer.hpp"
#include "rendering/CustomPassRenderer.hpp"
#include "rendering/Light2DCompositor.hpp"
#include "rendering/BillboardParticleRenderer.hpp"
#include "rendering/Renderer2D.hpp"
#include "rendering/RenderGraph.hpp"
#include "rendering/RenderFramePacket.hpp"
#include "rendering/RenderQueue.hpp"
#include "rendering/RenderTargetService.hpp"
#include "rendering/ShadowService.hpp"
#include "rendering/SkinningPool.hpp"
#include "rendering/WorldRenderer.hpp"
#include "scene/SceneKind.hpp"
#include "physics/PhysicsDebugRenderer.hpp"
#include "ui/UiRenderer.hpp"

namespace aether
{
	class BindlessManager;
	class ServiceContainer;
} // namespace aether

namespace aether
{
	enum class SceneViewportResolutionMode : std::uint32_t
	{
		WindowNative = 0,
		Fixed720p,
		Fixed1080p,
		Fixed1440p,
		Custom,
		MatchPanel,
	};

	struct SceneViewportSettings
	{
		SceneViewportResolutionMode resolutionMode = SceneViewportResolutionMode::WindowNative;
		gpu::Extent2D customExtent{1280, 720};
	};

	class RenderingSubsystem
	{
	public:
		void Init(ServiceContainer& services, RuntimeProfile profile = RuntimeProfile::Full);
		// Takes the container so it can withdraw the services Init registered by reference
		// (FontRegistry lives inside m_uiRenderer), rather than leaving dangling pointers behind.
		void Shutdown(ServiceContainer& services);
		void RegisterPasses(ServiceContainer& services);

		void RecreateSwapchainResources(ServiceContainer& services);
		// Fraction of the output the SCENE renders at; the final fullscreen pass upscales.
		// Only applies outside the editor viewport, which has its own resolution control.
		// Same range the setting and AetherCore::SetRenderScale use. Three copies of this
		// bound exist and all three have to agree: raising the other two while this one
		// still said 1.0 left supersampling silently doing nothing at all.
		void SetRenderScale(float scale)
		{
			m_renderScale = std::clamp(scale, 0.25f, 2.0f);
		}

		// Takes effect when the targets are next created, as the render scale does.
		void SetMsaa(bool enabled)
		{
			m_msaa = enabled;
		}

		// Scales BOTH ways. Below 1 the scene renders small and is upscaled on present, which
		// is the performance dial. Above 1 it renders large and is downsampled, which is
		// supersampling - every output pixel becomes the average of several shaded samples,
		// so geometric edges, specular glints and alpha-tested foliage all resolve. It is
		// the bluntest antialiasing there is and also the best, and the editor viewport has
		// quietly been getting it for free all along by rendering at window resolution into
		// a smaller docked panel. A shipped game had no way to ask for the same thing.
		//
		// Capped at 2x, where the target memory is already 4x and the shading cost with it.
		[[nodiscard]] gpu::Extent2D ApplyRenderScale(gpu::Extent2D extent) const
		{
			if (m_renderScale == 1.0f)
			{
				return extent;
			}
			extent.width = std::clamp(static_cast<std::uint32_t>(static_cast<float>(extent.width) * m_renderScale), 64u, 8192u);
			extent.height = std::clamp(static_cast<std::uint32_t>(static_cast<float>(extent.height) * m_renderScale), 64u, 8192u);
			return extent;
		}

		// Ask for the render targets and graph to be rebuilt at the next safe point. Rides
		// the scene viewport's existing pending flag rather than recreating anything here:
		// a setting can change on any thread at any point in a frame, and tearing down
		// targets underneath work already recorded is how this crashes.
		void RequestResourceRebuild()
		{
			m_sceneViewportRebuildPending.store(true, std::memory_order_release);
		}

		void SetSceneViewportEnabled(ServiceContainer& services, bool enabled);
		void SetSceneViewportSettings(ServiceContainer& services, const SceneViewportSettings& settings);
		bool CommitPendingSceneViewportSettings();

		// Non-consuming peek used by the main-thread quiesced recreate to decide
		[[nodiscard]] bool IsSceneViewportRebuildPending() const
		{
			return m_sceneViewportRebuildPending.load(std::memory_order_acquire);
		}

		// Feeds this frame's measured content into the lazy-target gates. Called from the
		// game thread once the render queues and light lists for the frame are complete.
		void PublishContentSignals(const RenderContentSignals& signals);

		// Non-consuming peek: true when a gate wants targets created or released.
		[[nodiscard]] bool IsLazyTargetRebuildPending() const
		{
			return m_lazyTargetRebuildPending.load(std::memory_order_acquire) || m_renderTargetService.IsRebuildPending()
			       || std::ranges::any_of(m_sceneViews, &CameraPreviewService::IsRebuildPending);
		}

		// Consumes the pending request and commits the gates. Returns true when the
		// committed state changed and the render graph therefore has to be rebuilt.
		bool CommitPendingLazyTargets();

		[[nodiscard]] const LazyTargetGates& GetLazyTargetGates() const
		{
			return m_lazyGates;
		}

		[[nodiscard]] SkinningPool& GetSkinningPool()
		{
			return m_skinningPool;
		}

		// Game thread: this frame's meshes, kept between frames for their memory alone.
		[[nodiscard]] SceneDraws& GetSceneDraws()
		{
			return m_sceneDraws;
		}

		void DiscardPendingFrameQueues(std::uint32_t slot);

		[[nodiscard]] SceneViewportSettings GetSceneViewportSettings() const;
		[[nodiscard]] gpu::Extent2D ResolveRequestedSceneViewportExtent(gpu::Extent2D swapchainExtent) const;

		void SetFrameIndexProvider(std::function<std::uint64_t()> provider)
		{
			m_frameIndexProvider = std::move(provider);
		}

		void SetForwardPassEnabled(bool enabled)
		{
			m_forwardPassEnabled.store(enabled, std::memory_order_relaxed);
		}

		[[nodiscard]] bool IsForwardPassEnabled() const
		{
			return m_forwardPassEnabled.load(std::memory_order_relaxed);
		}

		[[nodiscard]] bool IsSceneViewportEnabled() const;

		[[nodiscard]] RenderGraph& GetRenderGraph()
		{
			return m_renderGraph;
		}

		[[nodiscard]] RenderQueue& GetRenderQueue()
		{
			return m_renderQueue;
		}

		[[nodiscard]] Renderer& GetRenderer()
		{
			return m_renderer;
		}

		void SetSceneFeatures(SceneFeatureFlags features)
		{
			m_sceneFeatures.store(static_cast<std::uint32_t>(features), std::memory_order_relaxed);
		}

		// Packet-carried "this frame submitted 3D geometry". Render-thread passes gate on
		// this rather than on a scene feature flag.
		void SetFrameSceneDraws(bool hasSceneDraws)
		{
			m_frameSceneDraws.store(hasSceneDraws, std::memory_order_relaxed);
		}

		[[nodiscard]] bool HasFrameSceneDraws() const
		{
			return m_frameSceneDraws.load(std::memory_order_relaxed);
		}

		// Both halves of the volumetric pass ask this, and they have to agree: marching
		// without compositing wastes the work, and compositing without marching reads a
		// cleared buffer. Three conditions - the machine allows it, the scene asked for
		// it, and there is actually air to march through.
		[[nodiscard]] bool ShouldMarchVolumetrics() const
		{
			return m_renderer.AreVolumetricsEnabled() && m_renderer.GetSkyParams().z > 0.0f && m_renderer.GetFogParams().x > 0.0f;
		}

		void SetDepthOfFieldParams(glm::vec4 params)
		{
			m_dofParams = params;
		}

		[[nodiscard]] bool IsDepthOfFieldEnabled() const
		{
			return m_dofParams.w > 0.5f;
		}

		void SetBackgroundParams(std::uint32_t mode, float angleRadians, std::uint32_t stopCount, const std::array<glm::vec4, PostProcessStack::kMaxBackgroundStops>& stops)
		{
			m_postProcessStack.SetBackgroundParams(mode, angleRadians, stopCount, stops);
		}

		[[nodiscard]] bool IsSceneFeatureEnabled(SceneFeatureFlags feature) const
		{
			const auto features = static_cast<SceneFeatureFlags>(m_sceneFeatures.load(std::memory_order_relaxed));
			return HasSceneFeature(features, feature);
		}

		[[nodiscard]] Renderer2D& GetRenderer2D()
		{
			return m_renderer2D;
		}

		[[nodiscard]] BillboardParticleRenderer& GetBillboardParticles()
		{
			return m_billboardParticles;
		}

		[[nodiscard]] CustomPassRenderer& GetCustomPassRenderer()
		{
			return m_customPassRenderer;
		}

		[[nodiscard]] Light2DCompositor& GetLight2DCompositor()
		{
			return m_light2D;
		}

		[[nodiscard]] FrameConstantsBuffer& GetFrameConstantsBuffer()
		{
			return m_frameConstantsBuffer;
		}

		[[nodiscard]] ShadowService& GetShadowService()
		{
			return m_shadowService;
		}

		[[nodiscard]] LocalShadowService& GetLocalShadowService()
		{
			return m_localShadowService;
		}

		[[nodiscard]] RenderTargetService& GetRenderTargetService()
		{
			return m_renderTargetService;
		}

		[[nodiscard]] CullPass& GetCullPass()
		{
			return m_cullPass;
		}

		[[nodiscard]] GTAOPass& GetGtaoPass()
		{
			return m_gtaoPass;
		}

		[[nodiscard]] PostProcessStack& GetPostProcessStack()
		{
			return m_postProcessStack;
		}

		static constexpr std::uint32_t kTexturePreviewSize = 2048;

		// Producer-thread request, copied into each render packet.
		void SetTexturePreviewRequest(std::uint32_t bindlessSlot, gpu::Extent2D srcExtent, std::uint32_t channel, float exposure, std::uint32_t flags, std::uint32_t tonemapMode, bool enabled);
		[[nodiscard]] TexturePreviewRequest GetTexturePreviewRequest() const { return m_requestedTexturePreview; }
		void SetFrameTexturePreview(const TexturePreviewRequest& request) { m_frameTexturePreview = request; }


		[[nodiscard]] gpu::ImageView GetTexturePreviewView() const
		{
			return m_texturePreviewView;
		}

		// Bumped every time the preview image is created or destroyed. A UI holding a
		// backend texture handle for the view must drop it when this changes.
		[[nodiscard]] std::uint32_t GetTexturePreviewGeneration() const
		{
			return m_texturePreviewGeneration;
		}

		[[nodiscard]] PhysicsDebugRenderer& GetPhysicsDebugRenderer()
		{
			return m_physicsDebug;
		}

		// Extra views of the scene beside the main one: the camera thumbnail first, then one per
		// editor viewport pane that the main view does not fill, then the UI canvas.
		static constexpr std::size_t kSceneViewCount = 6;

		[[nodiscard]] std::span<CameraPreviewService, kSceneViewCount> GetSceneViews()
		{
			return m_sceneViews;
		}

		// The game camera with the game's UI over it, at a size the editor picks.
		[[nodiscard]] CameraPreviewService& GetUiCanvasView()
		{
			return m_sceneViews.back();
		}

		// Game thread. The render thread sees them through the frame packet.
		void SetMainViewOverlays(const MainViewOverlays& overlays)
		{
			m_mainViewOverlays = overlays;
		}

		[[nodiscard]] const MainViewOverlays& GetMainViewOverlays() const
		{
			return m_mainViewOverlays;
		}

		void SetFrameOverlays(const MainViewOverlays& overlays)
		{
			m_frameDebugLines.store(overlays.debugLines, std::memory_order_relaxed);
			m_frameDebugShapes.store(overlays.debugShapes, std::memory_order_relaxed);
			m_uiRenderer.SetFrameVisible(overlays.gameUi);
		}

		[[nodiscard]] ModelPreviewService& GetModelPreview()
		{
			return m_modelPreview;
		}

		// A second preview instance, dedicated to baking small material thumbnails. It is
		// separate so that baking one never disturbs whatever the Material window is showing:
		// the two would otherwise fight over a single preview scene.
		[[nodiscard]] ModelPreviewService& GetMaterialThumbnailBaker()
		{
			return m_materialThumbnailBaker;
		}

		[[nodiscard]] ui::UiRenderer& GetUiRenderer()
		{
			return m_uiRenderer;
		}

		void WriteResourceTable(std::uint32_t frameIndex, std::span<const ResourceEntry> entries);
		// Visits all main, shadow, preview and render-target queues.
		void ForEachRenderQueue(const std::function<void(RenderQueue&)>& fn);

		// Fills `table` with what it published, for the extra views to start from.
		[[nodiscard]] gpu::DeviceAddress PublishFrameResourceTable(std::uint32_t frameIndex, std::span<ResourceEntry, kFrameResourceCount> table);

		[[nodiscard]] gpu::DeviceAddress GetResourceTableAddress(std::uint32_t frameIndex) const
		{
			return m_resourceTableBuffers[frameIndex].address;
		}

	private:
		[[nodiscard]] gpu::Extent2D ResolveSceneViewportExtent(gpu::Extent2D swapchainExtent) const;
		void DestroySceneViewportDepth();
		void CreateSceneViewportDepth(gpu::Device device, gpu::Format depthFormat, RenderGraph& graph, BindlessManager& bindless);

		// lifetime of the subsystem, but RenderGraph::Clear() (on every scene-viewport
		void RegisterTexturePreviewImage();

		void CreateTexturePreviewImage();
		void DestroyTexturePreviewImage();

		// Creates or releases every lazily-allocated target to match the committed gates.
		// Runs on the main thread with the render thread parked and the GPU quiesced,
		// immediately before the render graph is rebuilt around what now exists.
		void ApplyLazyTargetState(ServiceContainer& services);


		struct PerFrameResourceTable
		{
			gpu::BufferHandle handle{};
			void* mapped = nullptr;
			gpu::DeviceAddress address = 0;
		};

		RuntimeProfile m_profile = RuntimeProfile::Full;

		SkinningPool m_skinningPool;
		SceneDraws m_sceneDraws;
		RenderGraph m_renderGraph;
		RenderQueue m_renderQueue;
		Renderer m_renderer;
		Renderer2D m_renderer2D;
		BillboardParticleRenderer m_billboardParticles;
		CustomPassRenderer m_customPassRenderer;
		Light2DCompositor m_light2D;
		FrameConstantsBuffer m_frameConstantsBuffer;
		std::array<PerFrameResourceTable, kMaxFramesInFlight> m_resourceTableBuffers{};
		ShadowService m_shadowService;
		LocalShadowService m_localShadowService;
		std::array<CameraPreviewService, kSceneViewCount> m_sceneViews;
		MainViewOverlays m_mainViewOverlays;
		std::atomic<bool> m_frameDebugLines{true};
		std::atomic<bool> m_frameDebugShapes{true};
		ModelPreviewService m_modelPreview;
		ModelPreviewService m_materialThumbnailBaker;
		RenderTargetService m_renderTargetService;
		CullPass m_cullPass;
		GraphicsPipeline m_preDepthPipeline;
		GraphicsPipeline m_skyboxPipeline;
		GTAOPass m_gtaoPass;
		PostProcessStack m_postProcessStack;
		RGImage m_sceneDepth;
		// $EngineForward's own depth. Its shaders sample m_sceneDepth (contact shadows, water,
		// toon rims), so it cannot also be the attachment they write.
		RGImage m_forwardDepth;
		std::uint32_t m_forwardDepthBindlessSlot = 0xFFFFFFFFu;
		// What the sky and forward passes draw into when multisampling; resolved into the HDR
		// colour and m_forwardDepth. Invalid otherwise.
		RGImage m_sceneColorMs;
		RGImage m_sceneDepthMs;
		// Thin G-buffer written alongside depth in the prepass: octahedral normal,
		// roughness, metallic. Transient - only screen-space passes read it.
		RGImage m_sceneGBuffer;
		// Base colour, written by the same prepass into a second target. A metal's Fresnel
		// reflectance IS its base colour, and the reflection composite has to reproduce the
		// exact colour the forward pass weighted its sky specular by.
		RGImage m_sceneBaseColor;
		BindlessManager* m_bindlessManager = nullptr;
		std::uint32_t m_sceneDepthBindlessSlot = 0xFFFFFFFFu;
		std::uint32_t m_sceneGBufferBindlessSlot = 0xFFFFFFFFu;
		std::uint32_t m_sceneBaseColorBindlessSlot = 0xFFFFFFFFu;
		GraphicsPipeline m_prepassPipeline;
		// Screen-space reflections march into their own buffer, because the march has to
		// sample the HDR colour it would otherwise be writing.
		RGImage m_ssrColor;
		std::uint32_t m_ssrBindlessSlot = 0xFFFFFFFFu;
		GraphicsPipeline m_ssrPipeline;
		GraphicsPipeline m_ssrCompositePipeline;
		// Half resolution: an integral through a medium is smooth, so the only detail
		// lost is the depth buffer's edges, and those come back on upsample.
		glm::vec4 m_dofParams{10.0f, 0.0f, 0.0f, 0.0f};
		// Half resolution: the whole point of the buffer is that it is out of focus.
		RGImage m_dofColor;
		std::uint32_t m_dofBindlessSlot = 0xFFFFFFFFu;
		GraphicsPipeline m_dofPipeline;
		RGImage m_volumetricFog;
		std::uint32_t m_volumetricBindlessSlot = 0xFFFFFFFFu;
		GraphicsPipeline m_volumetricPipeline;
		GraphicsPipeline m_volumetricCompositePipeline;

		// The requested state is producer-owned; the active state is render-thread-owned.
		GraphicsPipeline m_texturePreviewPipeline;
		gpu::TextureHandle m_texturePreviewHandle;
		RGImage m_texturePreview;
		gpu::ImageView m_texturePreviewView = nullptr;
		TexturePreviewRequest m_requestedTexturePreview;
		TexturePreviewRequest m_frameTexturePreview;
		std::uint32_t m_texturePreviewGeneration = 0;
		std::function<std::uint64_t()> m_frameIndexProvider;
		PhysicsDebugRenderer m_physicsDebug;
		ui::UiRenderer m_uiRenderer;
		std::atomic_bool m_forwardPassEnabled = true;
		std::atomic_uint32_t m_sceneFeatures{static_cast<std::uint32_t>(DefaultSceneFeatures(SceneKind::Scene3D))};
		std::atomic_bool m_frameSceneDraws = false;
		std::atomic_bool m_sceneViewportRebuildPending = false;
		std::atomic_bool m_lazyTargetRebuildPending = false;
		LazyTargetGates m_lazyGates;
		mutable std::mutex m_sceneViewportMutex;
		bool m_sceneViewportEnabled = false;
		float m_renderScale = 1.0f;
		bool m_msaa = true;
		bool m_requestedSceneViewportEnabled = false;
		SceneViewportSettings m_sceneViewportSettings;
		SceneViewportSettings m_requestedSceneViewportSettings;
	};
} // namespace aether
