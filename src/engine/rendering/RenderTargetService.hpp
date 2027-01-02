#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <unordered_map>

#include "gpu/GpuFormat.hpp"
#include "gpu/GpuHandles.hpp"
#include "gpu/GpuTypes.hpp"
#include "rendering/FrameConstants.hpp"
#include "rendering/FrameConstantsBuffer.hpp"
#include "rendering/FrameContext.hpp"
#include "rendering/LightingManager.hpp"
#include "scene/Entity.hpp"
#include "scene/GrassBenderComponent.hpp"
#include "rendering/RenderGraph.hpp"
#include "rendering/RenderQueue.hpp"

namespace aether
{
	class AnimationDatabase;
	class BindlessManager;
	class Camera;
	class CameraManager;
	class CullPass;
	class LightingManager;
	class MaterialBuffer;
	class EffectParamBuffer;
	class Renderer;
	class VulkanContext;
	struct GrassTargetFrame;
	class World;

	// Camera render textures (CameraRenderTextureComponent). Each request, active or paused, owns
	// a colour texture the UI samples through its bindless slot, a cull pass, a forward pass and a
	// ready pass that leaves the texture shader-readable before the UI overlay draws.
	//
	// The graph is only changed by a quiesced rebuild: the game thread diffs the world's requests
	// in PrepareQueues and raises IsRebuildPending, and the frame loop's RunExclusive rebuild
	// (RenderingSubsystem::RecreateSwapchainResources) reconciles in OnRenderGraphReset. Creating,
	// resizing or removing a view costs one rebuild; pausing one only skips its culling and draws.
	class RenderTargetService
	{
	public:
		void Initialize(VulkanContext& context, const RenderQueueSharedPipelines& pipelines);
		void Shutdown();

		void BindRuntime(const FrameContext& frame);

		void OnRenderGraphReset(gpu::Device device, gpu::Format depthFormat, gpu::Format forwardColorFormat);
		void RegisterPasses();

		// tonemapMode/exposure/grade: the main view's, published on each component for the UI.
		void PrepareQueues(std::uint32_t drawSlot, World& world, std::uint32_t tonemapMode, float exposure, const glm::vec4& grade, float meshLodPixelError);
		[[nodiscard]] bool IsRebuildPending() const
		{
			return m_rebuildPending.load(std::memory_order_acquire);
		}
		bool ConsumeRebuildPending()
		{
			return m_rebuildPending.exchange(false, std::memory_order_acq_rel);
		}
		void AppendCameraPositions(std::vector<glm::vec3>& positions) const;
		// Render thread, before the graph executes: the main view's constants, which every target
		// starts from, and its grass benders.
		void SetGrassFrame(const FrameConstants& frame, const std::vector<GrassTargetFrame>& targets);
		void ExtractGrassFrames(const World& world, std::vector<GrassTargetFrame>& targets) const;
		void ClearAllQueues();
		void DiscardPendingQueues(std::uint32_t slot);
		void SetAnimationDatabase(const AnimationDatabase* animationDb);

		// Every live render-to-texture queue. The set is dynamic - a target exists while its
		// camera asks for one - so this is a visitor rather than a fixed list of accessors.
		void ForEachRenderQueue(const std::function<void(RenderQueue&)>& fn);

		[[nodiscard]] std::size_t GetTargetCount() const
		{
			return m_targets.size();
		}

	private:
		struct Request
		{
			Entity camera{};
			gpu::Extent2D extent{};
		};

		// One frame's view, latched on the game thread for the render thread to read.
		struct LatchedView
		{
			glm::mat4 view{1.0f};
			glm::mat4 proj{1.0f};
			glm::vec3 position{0.0f};
			Entity root{};
			bool valid = false;
		};

		struct Entry
		{
			Entity camera{};
			gpu::Extent2D extent;
			std::string debugName;
			PreparedDrawList drawList{};
			gpu::TextureHandle colorTexture{};
			std::uint32_t colorSlot = 0xFFFFFFFFu;
			RGImage rgColor{};
			RGImage rgDepth{};
			std::unique_ptr<FrameConstantsBuffer> constants;
			std::unique_ptr<RenderQueue> renderQueue;
			std::array<LatchedView, kMaxFramesInFlight> views{};
			glm::vec3 lastPosition{0.0f};
		};

		[[nodiscard]] const Camera* ResolveCamera(const World& world, Entity camera) const;
		void ReconcileTargets();
		void DestroyEntry(Entry& entry);
		void RegisterPassFor(std::uint32_t id);
		struct TargetBenders { std::uint32_t id; GrassBenderFrame frame; };
		std::vector<TargetBenders> m_grassBenders;
		FrameConstants m_mainFrame{};

		// Keyed by the camera entity's id. Only ReconcileTargets (quiesced) adds or removes.
		std::unordered_map<std::uint32_t, Entry> m_targets;
		// Game thread: the requests the next rebuild reconciles against.
		std::vector<Request> m_requests;
		std::atomic<bool> m_rebuildPending{false};

		// Every entry invalid: a target's view must not sample the main view's screen-space
		// resources (GTAO, scene depth, shadow cascades) through the main resource table.
		gpu::BufferHandle m_nullResourceTable{};
		gpu::DeviceAddress m_nullResourceTableAddress = 0;

		const RenderQueueSharedPipelines* m_sharedPipelines = nullptr;
		VulkanContext* m_context = nullptr;
		RenderGraph* m_graph = nullptr;
		BindlessManager* m_bindlessManager = nullptr;
		CameraManager* m_cameraManager = nullptr;
		Renderer* m_renderer = nullptr;
		const CullPass* m_cullPass = nullptr;
		gpu::Device m_device = nullptr;
		gpu::Format m_depthFormat = gpu::Format::Undefined;
		gpu::Format m_forwardColorFormat = gpu::Format::Undefined;
	};
} // namespace aether
