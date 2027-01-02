#pragma once

#include <functional>
#include <array>
#include <condition_variable>
#include <cstdint>
#include <glm/glm.hpp>
#include <mutex>
#include <string>
#include <vector>
#include "gpu/CommandList.hpp"
#include "gpu/GpuHandles.hpp"
#include "gpu/GpuTypes.hpp"
#include "gpu/ResourceRegistry.hpp"

#include "animation/AnimationDatabase.hpp"
#include "mesh/MeshLod.hpp"
#include "rendering/BatchRuns.hpp"
#include "rendering/GpuContracts.hpp"
#include "rendering/SkinningPool.hpp"
#include "vulkan/Swapchain.hpp"

namespace aether
{
	class GraphicsPipeline;
	class Mesh;

	struct DrawCommand
	{
		const GraphicsPipeline* pipeline = nullptr;
		const Mesh* mesh = nullptr; // must be indexed; null draws are not supported
		MeshLod lod{}; // indexCount 0 draws the full mesh
		glm::mat4 modelMatrix{1.0f};
		std::uint32_t materialIndex = 0xFFFFFFFFu;
		std::uint32_t effectParamIndex = 0xFFFFFFFFu;
		glm::vec4 worldBoundingSphere{};
		// Where the SkinningPool puts this draw's joints and morph weights.
		SkinningJobs::Palette palette;
		std::uint32_t morphWeightOffset = 0;
		const AnimationDatabase* animDb = nullptr;
		std::uint32_t morphDeltaOffset = 0;
		std::uint32_t morphTargetCount = 0;
		std::uint32_t morphVertexCount = 0;
		std::uint32_t animDbGeneration = 0;
		std::uint32_t meshGeneration = 0;
		// Blended draws are ordered after every opaque one, and among themselves far to near;
		// see SortDraws in RenderQueue.cpp. Squared distance from the eye, because ordering only
		// needs the comparison and the square root would not change it.
		bool blended = false;
		float viewDepthSq = 0.0f;
		// An outline around a mesh drawn earlier. Opaque, so it goes between the opaque and the
		// blended draws and batches like the former, but the depth prepass leaves it out.
		bool ink = false;
		// Sky draws go before everything, opaque and blended alike, ordered by skyOrder (the
		// primitive index): every sky layer sits at the same infinite depth, so the layers
		// composite in draw order, and scenery drawn later covers them by depth.
		bool sky = false;
		std::uint32_t skyOrder = 0;
	};

	// The order draws go out in, as indices into `draws`. Equal draws keep the order they came in.
	struct DrawSortKey
	{
		std::uint32_t group = 0; // sky, opaque, ink, blended
		std::uint32_t order = 0; // sky layer, or blended depth
		std::uintptr_t pipeline = 0;
		std::uintptr_t mesh = 0;
		std::uint32_t index = 0;
		auto operator<=>(const DrawSortKey&) const = default;
	};
	void SortDraws(std::span<const DrawCommand> draws, std::vector<DrawSortKey>& out);

	// The first two sizes are what a queue starts with; both grow when a scene needs more.
	struct RenderQueueConfig
	{
		std::uint32_t maxDraws = 8192;
		std::uint32_t maxBatches = 1024;
		std::uint32_t cullRegions = 1; // kCullMultiFrustumCount culls that many views in one dispatch
		const char* debugName = "RenderQueue";
	};

	class RenderQueue
	{
	public:
		static constexpr std::uint32_t kFramesInFlight = Swapchain::kMaxFramesInFlight;

		RenderQueue() = default;

		~RenderQueue()
		{
			Shutdown();
		}

		RenderQueue(const RenderQueue&) = delete;
		RenderQueue& operator=(const RenderQueue&) = delete;
		RenderQueue(RenderQueue&&) = delete;
		RenderQueue& operator=(RenderQueue&&) = delete;

		void Initialize(SkinningPool& skinning, const RenderQueueConfig& config = {});
		void Shutdown();

		void SetAnimationDatabase(const AnimationDatabase* db)
		{
			m_animationDb = db;
		}

		void SetWriteSlot(std::uint32_t slot)
		{
			m_writeSlot = slot;
		}

		void Submit(const DrawCommand& cmd);
		// Adds many draws at once. `leased` says that the caller keeps what they point at alive
		// until the frame is drawn; ForEachPendingDraw leaves those out.
		void SubmitMany(bool leased, const std::function<void(std::vector<DrawCommand>&)>& append);
		// Game-thread snapshot of the just-filled slot, before it is published
		// to the render thread. The visitor must not mutate this queue.
		void ForEachPendingDraw(std::uint32_t slot, const std::function<void(const DrawCommand&)>& visitor);

		[[nodiscard]] SkinningPool& GetSkinning() const
		{
			return *m_skinning;
		}

		void SetDebugForceVisible(bool enabled)
		{
			m_debugForceVisible = enabled;
		}

		[[nodiscard]] bool IsDebugForceVisible() const
		{
			return m_debugForceVisible;
		}

		void SetDebugBypassIndirect(bool enabled)
		{
			m_debugBypassIndirect = enabled;
		}

		[[nodiscard]] bool IsDebugBypassIndirect() const
		{
			return m_debugBypassIndirect;
		}

		// constants addresses; the computePipeline/layout must then be compatible
		void PrepareAndDispatch(gpu::CommandList& cmd, gpu::DeviceAddress frameAddr, gpu::PipelineView computePipeline, std::uint32_t frameIndex);

		// Frame constants of each view to cull for, each into its own commands; without any, the
		// next prepare culls for its own frameAddr. Render thread.
		void SetCullViews(std::span<const gpu::DeviceAddress> frameAddrs)
		{
			m_cullViews.assign(frameAddrs.begin(), frameAddrs.end());
		}

		// Commands between one cull region and the next in the frame prepared last in this slot.
		[[nodiscard]] std::uint32_t GetCullRegionStride(std::uint32_t slot) const
		{
			return m_drawCapacity[slot % kFramesInFlight];
		}

		void FlushDrawPush(
		        gpu::CommandList& cmd, std::uint32_t frameIndex, const DrawContracts::LightingAddresses& lighting, const GraphicsPipeline* overridePipeline = nullptr, std::uint32_t cascadeOffset = 0, const gpu::CullMode* cullModeOverride = nullptr);

		void FlushDrawWithFrameAddr(gpu::CommandList& cmd,
		        std::uint32_t frameIndex,
		        const DrawContracts::LightingAddresses* lighting,
		        gpu::DeviceAddress overrideFrameAddr,
		        const GraphicsPipeline* overridePipeline = nullptr,
		        std::uint32_t cascadeOffset = 0,
		        const gpu::CullMode* cullModeOverride = nullptr,
		        bool wireframe = false);

		void FlushScenePrepass(gpu::CommandList& cmd, std::uint32_t frameIndex, gpu::DeviceAddress frameAddr, const GraphicsPipeline* fallback, const gpu::CullMode* cullModeOverride = nullptr);

		void Clear(std::uint32_t slot);
		void DiscardPending(std::uint32_t slot);
		void DiscardAllPending();

		[[nodiscard]] bool IsEmpty(std::uint32_t slot) const;

	private:
		struct MappedPerFrame
		{
			gpu::BufferHandle handle{};
			void* mapped = nullptr;
			gpu::DeviceAddress address = 0;
		};

		struct DevicePerFrame
		{
			gpu::BufferHandle handle{};
			gpu::DeviceAddress address = 0;
		};

		// Both recreate one slot's buffers at a larger capacity. They run on the render thread
		// inside PrepareAndDispatch, after this frame's BeginFrame fence wait has proven the GPU
		// finished with everything this slot held last time around. Without memory the slot keeps
		// what it had and the frame drops the draws that do not fit.
		void GrowBatchBuffer(std::uint32_t frameSlot, std::uint32_t newCapacity);
		void GrowDrawBuffers(std::uint32_t frameSlot, std::uint32_t newCapacity, std::uint32_t newRegions);
		[[nodiscard]] static MappedPerFrame CreateMapped(std::uint64_t size, const char* name);

		// Each slot is protected by m_slotMutexes[slot]. The game thread
		std::array<std::vector<DrawCommand>, kFramesInFlight> m_commandSlots;
		std::array<std::vector<std::uint32_t>, kFramesInFlight> m_looseDraws; // the ones from Submit
		std::array<std::mutex, kFramesInFlight> m_slotMutexes;
		std::array<std::condition_variable, kFramesInFlight> m_slotCv;
		std::array<bool, kFramesInFlight> m_slotConsumed{};
		std::uint32_t m_writeSlot = 0; // set by game thread via SetWriteSlot()

		std::array<MappedPerFrame, kFramesInFlight> m_instanceData;
		std::array<MappedPerFrame, kFramesInFlight> m_cullInput;
		std::array<MappedPerFrame, kFramesInFlight> m_batchDesc;
		std::array<DevicePerFrame, kFramesInFlight> m_outputIndirect;

		// Per-slot because slots grow lazily: only the slot being prepared can be grown
		// safely (its previous GPU use is fence-proven done), the others catch up when
		// their next prepare overflows.
		std::array<std::uint32_t, kFramesInFlight> m_drawCapacity{};
		std::array<std::uint32_t, kFramesInFlight> m_batchCapacity{};
		std::array<std::uint32_t, kFramesInFlight> m_regionCapacity{};
		bool m_multiFrustumCull = false;
		bool m_batchOverflowWarned = false;
		bool m_drawOverflowWarned = false;
		std::vector<DrawSortKey> m_sortScratch;
		std::vector<render_queue_batching::DrawKey> m_keyScratch;
		std::string m_debugName = "RenderQueue";

		struct BatchRenderInfo
		{
			const GraphicsPipeline* pipeline = nullptr;
			const Mesh* mesh = nullptr;
			std::uint32_t meshGeneration = 0;
			std::uint32_t outputStart = 0;
			std::uint32_t drawCount = 0;
			bool skipPrepass = false;
		};

		struct PreparedFrame
		{
			std::vector<BatchRenderInfo> batchRenderInfos;
			gpu::DeviceAddress frameAddr = 0;
			gpu::DeviceAddress instanceDataAddr = 0;
			gpu::DeviceAddress skinPaletteAddr = 0;
			gpu::BufferHandle indirectHandle{};

			void Reset()
			{
				batchRenderInfos.clear();
				frameAddr = 0;
				instanceDataAddr = 0;
				skinPaletteAddr = 0;
				indirectHandle = {};
			}
		};

		std::array<PreparedFrame, kFramesInFlight> m_preparedFrames;

		std::vector<gpu::DeviceAddress> m_cullViews;
		bool m_debugForceVisible = false;
		bool m_debugBypassIndirect = false;

		void FlushDrawImpl(gpu::CommandList& cmd,
		        std::uint32_t frameIndex,
		        gpu::DeviceAddress frameAddr,
		        const DrawContracts::LightingAddresses* lighting,
		        const GraphicsPipeline* overridePipeline,
		        std::uint32_t cascadeOffset,
		        const gpu::CullMode* cullModeOverride,
		        const char* debugLabel,
		        float r,
		        float g,
		        float b,
		        bool scenePrepass = false,
		        bool wireframe = false);

		SkinningPool* m_skinning = nullptr;
		const AnimationDatabase* m_animationDb = nullptr;
	};
} // namespace aether
