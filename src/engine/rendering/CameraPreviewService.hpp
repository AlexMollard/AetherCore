#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <span>
#include <string>

#include <glm/glm.hpp>

#include "gpu/GpuHandles.hpp"
#include "gpu/GpuTypes.hpp"
#include "rendering/FrameConstants.hpp"
#include "rendering/FrameConstantsBuffer.hpp"
#include "rendering/GpuContracts.hpp"
#include "rendering/GraphicsPipeline.hpp"
#include "rendering/LightingManager.hpp"
#include "scene/GrassBenderComponent.hpp"
#include "rendering/RenderGraph.hpp"
#include "rendering/RenderQueue.hpp"

namespace aether
{
	class BillboardParticleRenderer;
	class BindlessManager;
	class CullPass;
	class PhysicsDebugRenderer;
	class PostProcessStack;
	class Renderer2D;
	class World;

	namespace ui
	{
		class UiRenderer;
	}

	// One extra view of the scene, drawn beside the main one: the camera thumbnail, or a second
	// pane in the editor's viewport. It has its own camera, size and draw mode, and shares the
	// main view's shadows. Bloom, lens and custom passes belong to the main view alone.
	//
	// Purely additive - it never touches the main scene queue, passes or targets - and it owns
	// no GPU memory until first asked for. Allocating or resizing needs a quiesced graph rebuild,
	// which IsRebuildPending requests; everything else about a view changes per frame.
	class CameraPreviewService
	{
	public:
		static constexpr gpu::Extent2D kThumbnailExtent{480u, 270u};

		struct Request
		{
			bool enabled = false;
			glm::mat4 view{1.0f};
			glm::mat4 proj{1.0f};
			glm::vec3 cameraPos{0.0f};
			float nearPlane = 0.1f;
			gpu::Extent2D extent = kThumbnailExtent;
			SceneViewMode mode = SceneViewMode::Lit;
			bool skybox = true;
			bool fog = true;
			// Editor lines (light ranges, 2D colliders) and 3D collider shapes.
			bool debugLines = false;
			bool debugShapes = false;
			// Disabled UI as well. Only the canvas view draws the game's UI.
			bool disabledUi = false;
		};

		void Initialize(std::string name, const RenderQueueSharedPipelines& pipelines, gpu::Format colorFormat, gpu::Format depthFormat, gpu::Format outputFormat);
		void Shutdown();

		// Game thread, before the frame is prepared.
		void SetRequest(const Request& request)
		{
			m_request = request;
		}

		[[nodiscard]] const Request& GetRequest() const
		{
			return m_request;
		}

		// The view asks for a target it does not have yet.
		[[nodiscard]] bool IsRebuildPending() const
		{
			return m_rebuildPending.load(std::memory_order_acquire);
		}

		// Quiesced, GPU idle: allocate, resize or release to match the request.
		void OnRenderGraphReset();

		// Game thread: latch the request and mirror the scene's mesh draws into this view's queue.
		void PrepareQueue(std::uint32_t drawSlot, World& world, bool drawMeshes, float meshLodPixelError);

		// Render thread: this view's constants, starting from the main frame's.
		void BuildFrameConstants(const FrameConstants& mainFc, std::uint32_t frameIdx, LightingManager* lighting, std::span<const ResourceEntry> mainResources);

		void RegisterComputePasses(RenderGraph& graph, CullPass& cullPass);
		void RegisterGraphicsPasses(RenderGraph& graph,
		        LightingManager* lighting,
		        BindlessManager& bindless,
		        const PostProcessStack& postProcess,
		        gpu::PipelineView skyboxPipeline,
		        Renderer2D& renderer2D,
		        BillboardParticleRenderer& particles,
		        PhysicsDebugRenderer& physicsDebug,
		        ui::UiRenderer* canvasUi);

		// Null until the view has been built.
		[[nodiscard]] gpu::ImageView GetColorView() const
		{
			return m_colorLdrView;
		}

		void DiscardPendingQueue(std::uint32_t slot)
		{
			m_queue.DiscardPending(slot);
		}

		[[nodiscard]] RenderQueue& GetRenderQueue()
		{
			return m_queue;
		}

	private:
		// One frame's request, copied on the game thread for the render thread to read.
		struct Latched
		{
			Request request;
			GrassBenderFrame benders;
		};

		struct ResourceTable
		{
			gpu::BufferHandle handle{};
			void* mapped = nullptr;
			gpu::DeviceAddress address = 0;
		};

		[[nodiscard]] bool IsBuilt() const
		{
			return m_colorLdrHandle.IsValid();
		}

		[[nodiscard]] const Request& FrameRequest(std::uint32_t frameSlot) const
		{
			return m_latched[frameSlot % kMaxFramesInFlight].request;
		}

		void Release();

		std::string m_name;
		const RenderQueueSharedPipelines* m_pipelines = nullptr;

		RenderQueue m_queue;
		FrameConstantsBuffer m_constants;
		std::array<ResourceTable, kMaxFramesInFlight> m_resourceTables{};
		PreparedDrawList m_draws{};
		// The size last built. A failed allocation records it too, so it is not retried every frame.
		gpu::Extent2D m_extent{};

		// Only the finished image is service-owned: its view is an ImGui texture id.
		RGImage m_color{};
		RGImage m_depth{};
		std::uint32_t m_colorBindlessSlot = 0xFFFFFFFFu;
		// Tonemapped, before edge smoothing.
		RGImage m_tonemapped{};
		std::uint32_t m_tonemappedSlot = 0xFFFFFFFFu;

		gpu::TextureHandle m_colorLdrHandle{};
		gpu::ImageView m_colorLdrView = nullptr;
		RGImage m_colorLdr{};

		LightingManager* m_lighting = nullptr;
		LightViewId m_lightView = kInvalidLightView;

		gpu::Format m_colorFormat = gpu::Format::Undefined;
		gpu::Format m_depthFormat = gpu::Format::Undefined;
		// The format the shared FXAA and debug pipelines were built for.
		gpu::Format m_outputFormat = gpu::Format::Undefined;

		Request m_request;
		std::atomic<bool> m_rebuildPending{false};
		std::array<Latched, kMaxFramesInFlight> m_latched{};
		// The frame being recorded, for the shared 2D, particle and debug passes to branch on.
		std::atomic<bool> m_frameEnabled{false};
		std::atomic<bool> m_frameDebugLines{false};
		std::atomic<bool> m_frameDebugShapes{false};
	};
} // namespace aether
