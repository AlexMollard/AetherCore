#include "rendering/RenderQueue.hpp"

#include <bit>

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <utility>

#include "gpu/GpuTypes.hpp"
#include "gpu/PushConstantsBytes.hpp"
#include "gpu/ResourceRegistry.hpp"
#include "io/FileSystem.hpp"
#include "vulkan/VulkanUtils.hpp"
#include "rendering/GpuContracts.hpp"
#include "rendering/GraphicsPipeline.hpp"
#include "utils/Expected.hpp"
#include "utils/Logger.hpp"
#include "mesh/Mesh.hpp"
#include "utils/Profiler.hpp"
#include "gpu/GpuProfiler.hpp"
#include "vulkan/ShaderUtils.hpp"

namespace aether
{
	namespace
	{
		render_queue_anim::SampleKey AnimationSampleKey(const DrawCommand& draw)
		{
			return {.db = draw.animDb, .dbGeneration = draw.animDb->GetGeneration(), .clip = draw.animClipIndex, .time = draw.animTime, .blends = draw.blends, .overrides = draw.ragdollOverrides};
		}
	}

	AnimationScratchCapacity MeasureAnimationScratch(std::span<const AnimationScratchDraw> draws)
	{
		AnimationScratchCapacity result;
		render_queue_anim::DedupeTable<render_queue_anim::SampleKey> samples;
		render_queue_anim::DedupeTable<render_queue_anim::SkinKey> skins;
		const auto add = [](std::uint32_t& count, std::uint64_t increment)
		{
			count = static_cast<std::uint32_t>(std::min<std::uint64_t>(UINT32_MAX, count + increment));
		};
		for (const auto& draw: draws)
		{
			if (draw.nodeCount == 0 || draw.jointCount == 0) { continue; }
			auto sample = samples.Find(draw.state);
			if (sample == decltype(samples)::kNone)
			{
				sample = samples.Add(draw.state);
				add(result.nodes, draw.nodeCount);
				add(result.overrides, draw.state.overrides.size());
				add(result.blends, render_queue_anim::BlendSlots(draw.state.blends));
			}
			const render_queue_anim::SkinKey skin{.sampleJob = sample, .skinIndex = draw.skinIndex};
			if (skins.Find(skin) == decltype(skins)::kNone)
			{
				skins.Add(skin);
				add(result.joints, draw.jointCount);
			}
		}
		result.sampleJobs = samples.Size();
		result.skinJobs = skins.Size();
		return result;
	}

	AnimationScratchCapacity GrowAnimationScratch(AnimationScratchCapacity current, AnimationScratchCapacity demand, AnimationScratchCapacity limits)
	{
		const auto grow = [](std::uint32_t old, std::uint32_t needed, std::uint32_t cap)
		{
			if (needed <= old) { return std::min(old, cap); }
			// 64-bit rounding also handles UINT32_MAX without bit_ceil overflow.
			return static_cast<std::uint32_t>(std::min<std::uint64_t>(cap, std::bit_ceil(static_cast<std::uint64_t>(needed))));
		};
		return {grow(current.sampleJobs, demand.sampleJobs, limits.sampleJobs), grow(current.skinJobs, demand.skinJobs, limits.skinJobs),
		        grow(current.nodes, demand.nodes, limits.nodes), grow(current.joints, demand.joints, limits.joints), grow(current.overrides, demand.overrides, limits.overrides),
		        grow(current.blends, demand.blends, limits.blends)};
	}

	void RenderQueue::Initialize(const RenderQueueSharedPipelines& pipelines, const RenderQueueConfig& config)
	{
		m_sharedPipelines = &pipelines;
		m_maxDraws = config.maxDraws;
		m_maxBatches = config.maxBatches;
		m_batchCapacity.fill(m_maxBatches);
		m_outputDrawCapacity = (config.outputDrawCapacity > 0) ? config.outputDrawCapacity : config.maxDraws;
		m_maxAnimationDraws = (config.maxAnimationDraws == UINT32_MAX) ? std::min(config.maxDraws, kDefaultMaxAnimationDraws) : config.maxAnimationDraws;
		m_maxSkinJoints = m_maxAnimationDraws * 128u;
		m_maxSampledPoses = m_maxSkinJoints * 2u;
		m_maxRagdollOverrides = config.maxRagdollOverrides;
		// shortcut: about 200 morphing face draws per queue; past that a draw keeps its neutral shape
		// and warns. Grow it on demand when crowds of talking characters need it.
		m_maxMorphWeights = 16384u;
		m_debugName = config.debugName != nullptr ? config.debugName : "RenderQueue";
		m_slotConsumed.fill(true);
		AE_INFO(LogCategory::Render, "RenderQueue::Initialize({}): maxDraws={}, maxAnimationDraws={}, maxSkinJoints={}, maxSampledPoses={}", m_debugName, m_maxDraws, m_maxAnimationDraws, m_maxSkinJoints, m_maxSampledPoses);
		if (m_outputDrawCapacity > m_maxDraws && static_cast<std::uint64_t>(m_outputDrawCapacity) < static_cast<std::uint64_t>(m_maxDraws) * kCullMultiFrustumCount)
		{
			AE_WARN(LogCategory::Render,
			        "RenderQueue::Initialize({}): outputDrawCapacity={} cannot hold {} cascade regions of {} draws; multi-frustum cull disabled, falling back to single-frustum cull.",
			        m_debugName,
			        m_outputDrawCapacity,
			        kCullMultiFrustumCount,
			        m_maxDraws);
		}

		constexpr gpu::BufferUsage kSsboFlags = gpu::BufferUsage::Storage | gpu::BufferUsage::ShaderDeviceAddress;

		for (std::uint32_t i = 0; i < kFramesInFlight; ++i)
		{
			const gpu::MappedBufferDesc desc{
			        .size = static_cast<gpu::DeviceSize>(m_maxMorphWeights) * sizeof(float),
			        .usage = kSsboFlags,
			        .memoryUsage = gpu::MappedMemoryUsage::CpuToGpu,
			        .debugName = "RenderQueue.MorphWeights",
			};
			m_morphWeights[i].handle = gpu::ResourceRegistry::CreateMappedBuffer(desc);
			if (!m_morphWeights[i].handle.IsValid())
			{
				Throw(AetherError::Engine("RenderQueue: MorphWeights CreateMappedBuffer failed"));
			}
			const auto view = gpu::ResourceRegistry::ResolveMappedBuffer(m_morphWeights[i].handle);
			m_morphWeights[i].mapped = view.mappedPtr;
			m_morphWeights[i].address = view.deviceAddress;
		}

		for (std::uint32_t i = 0; i < kFramesInFlight; ++i)
		{
			const gpu::MappedBufferDesc desc{
			        .size = static_cast<gpu::DeviceSize>(config.maxDraws) * sizeof(DrawContracts::InstanceData),
			        .usage = kSsboFlags,
			        .memoryUsage = gpu::MappedMemoryUsage::CpuToGpu,
			        .debugName = "RenderQueue.InstanceData",
			};
			m_instanceData[i].handle = gpu::ResourceRegistry::CreateMappedBuffer(desc);
			if (!m_instanceData[i].handle.IsValid())
			{
				Throw(AetherError::Engine("RenderQueue: InstanceData CreateMappedBuffer failed"));
			}
			const auto view = gpu::ResourceRegistry::ResolveMappedBuffer(m_instanceData[i].handle);
			m_instanceData[i].mapped = view.mappedPtr;
			m_instanceData[i].address = view.deviceAddress;
		}

		for (std::uint32_t i = 0; i < kFramesInFlight; ++i)
		{
			const gpu::MappedBufferDesc desc{
			        .size = static_cast<gpu::DeviceSize>(config.maxDraws) * sizeof(CullContracts::DrawInput),
			        .usage = kSsboFlags,
			        .memoryUsage = gpu::MappedMemoryUsage::CpuToGpu,
			        .debugName = "RenderQueue.CullInput",
			};
			m_cullInput[i].handle = gpu::ResourceRegistry::CreateMappedBuffer(desc);
			if (!m_cullInput[i].handle.IsValid())
			{
				Throw(AetherError::Engine("RenderQueue: CullInput CreateMappedBuffer failed"));
			}
			const auto view = gpu::ResourceRegistry::ResolveMappedBuffer(m_cullInput[i].handle);
			m_cullInput[i].mapped = view.mappedPtr;
			m_cullInput[i].address = view.deviceAddress;
		}

		for (std::uint32_t i = 0; i < kFramesInFlight; ++i)
		{
			const gpu::MappedBufferDesc desc{
			        .size = static_cast<gpu::DeviceSize>(config.maxBatches) * sizeof(CullContracts::Batch),
			        .usage = kSsboFlags,
			        .memoryUsage = gpu::MappedMemoryUsage::CpuToGpu,
			        .debugName = "RenderQueue.BatchDesc",
			};
			m_batchDesc[i].handle = gpu::ResourceRegistry::CreateMappedBuffer(desc);
			if (!m_batchDesc[i].handle.IsValid())
			{
				Throw(AetherError::Engine("RenderQueue: BatchDesc CreateMappedBuffer failed"));
			}
			const auto view = gpu::ResourceRegistry::ResolveMappedBuffer(m_batchDesc[i].handle);
			m_batchDesc[i].mapped = view.mappedPtr;
			m_batchDesc[i].address = view.deviceAddress;
		}

		for (std::uint32_t i = 0; i < kFramesInFlight; ++i)
		{
			const gpu::BufferDesc desc{
			        .size = static_cast<gpu::DeviceSize>(m_outputDrawCapacity) * sizeof(gpu::DrawIndexedIndirectCommand),
			        .usage = gpu::BufferUsage::Indirect | gpu::BufferUsage::Storage | gpu::BufferUsage::ShaderDeviceAddress | gpu::BufferUsage::TransferDst,
			        .debugName = "RenderQueue.IndirectOutput",
			};
			m_outputIndirect[i].handle = gpu::ResourceRegistry::CreateBuffer(desc);
			if (!m_outputIndirect[i].handle.IsValid())
			{
				Throw(AetherError::Engine("RenderQueue: IndirectOutput CreateBuffer failed"));
			}
			m_outputIndirect[i].address = gpu::ResourceRegistry::ResolveBuffer(m_outputIndirect[i].handle).deviceAddress;
		}

		m_instanceDataMapped = static_cast<DrawContracts::InstanceData*>(m_instanceData[0].mapped);
		m_cullInputMapped = static_cast<CullContracts::DrawInput*>(m_cullInput[0].mapped);
		m_batchDescMapped = static_cast<CullContracts::Batch*>(m_batchDesc[0].mapped);
	}

	// Runs on the render thread inside PrepareAndDispatch for the slot being prepared.
	// BeginFrame already waited this slot's in-flight fence, which only signals once the
	// GPU finished the last frame that used the slot, so destroying the old buffer here
	// can never strand an in-flight read. Other slots keep their capacity and grow the
	// same way when their own prepare overflows.
	void RenderQueue::GrowBatchBuffer(const std::uint32_t frameSlot, const std::uint32_t newCapacity)
	{
		constexpr gpu::BufferUsage kSsboFlags = gpu::BufferUsage::Storage | gpu::BufferUsage::ShaderDeviceAddress;

		if (m_batchDesc[frameSlot].handle.IsValid())
		{
			gpu::ResourceRegistry::Destroy(m_batchDesc[frameSlot].handle);
			m_batchDesc[frameSlot] = {};
		}

		const gpu::MappedBufferDesc desc{
		        .size = static_cast<gpu::DeviceSize>(newCapacity) * sizeof(CullContracts::Batch),
		        .usage = kSsboFlags,
		        .memoryUsage = gpu::MappedMemoryUsage::CpuToGpu,
		        .debugName = "RenderQueue.BatchDesc",
		};
		m_batchDesc[frameSlot].handle = gpu::ResourceRegistry::CreateMappedBuffer(desc);
		if (!m_batchDesc[frameSlot].handle.IsValid())
		{
			// Capacity stays where it was; the prepare loop's overflow branch degrades
			// gracefully instead of asserting.
			AE_WARN(LogCategory::Render, "RenderQueue({}): growing slot {} batch capacity to {} failed - keeping {}.", m_debugName, frameSlot, newCapacity, m_batchCapacity[frameSlot]);
			return;
		}
		const auto view = gpu::ResourceRegistry::ResolveMappedBuffer(m_batchDesc[frameSlot].handle);
		m_batchDesc[frameSlot].mapped = view.mappedPtr;
		m_batchDesc[frameSlot].address = view.deviceAddress;
		m_batchDescMapped = static_cast<CullContracts::Batch*>(view.mappedPtr);
		m_batchCapacity[frameSlot] = newCapacity;
		m_maxBatches = std::max(m_maxBatches, newCapacity);
		AE_INFO(LogCategory::Render, "RenderQueue({}): slot {} batch capacity grown to {}.", m_debugName, frameSlot, newCapacity);
	}

	// Grow only the slot BeginFrame has fenced. Other slots keep their live addresses.
	// New handles are published together; an allocation failure leaves the old set intact.
	void RenderQueue::EnsureAnimationBuffers(std::uint32_t frameSlot, AnimationScratchCapacity demand)
	{
		AE_PROFILE_ZONE();
		const AnimationScratchCapacity limits{m_maxAnimationDraws, m_maxAnimationDraws, m_maxSampledPoses, m_maxSkinJoints, m_maxRagdollOverrides, m_maxAnimationDraws * 16u};
		const auto capacity = GrowAnimationScratch(m_animationCapacity[frameSlot], demand, limits);
		if (capacity == m_animationCapacity[frameSlot] || capacity.sampleJobs == 0) { return; }

		constexpr gpu::BufferUsage kSsboFlags = gpu::BufferUsage::Storage | gpu::BufferUsage::ShaderDeviceAddress;
		constexpr gpu::BufferUsage kAnimationFlags = kSsboFlags | gpu::BufferUsage::TransferDst;
		std::vector<gpu::BufferHandle> allocations;
		allocations.reserve(7);
		struct Rollback
		{
			std::vector<gpu::BufferHandle>& handles;
			bool published = false;
			~Rollback()
			{
				if (!published)
				{
					for (auto handle: handles) { gpu::ResourceRegistry::Destroy(handle); }
				}
			}
		} rollback{allocations};
		const auto mapped = [&](std::uint32_t count, std::size_t stride, const char* name) -> MappedPerFrame
		{
			if (count == 0) { return {}; }
			const gpu::MappedBufferDesc desc{.size = static_cast<gpu::DeviceSize>(count) * stride, .usage = kSsboFlags, .memoryUsage = gpu::MappedMemoryUsage::CpuToGpu, .debugName = name};
			const auto handle = gpu::ResourceRegistry::CreateMappedBuffer(desc);
			if (!handle.IsValid()) { Throw(AetherError::Engine("RenderQueue: animation mapped allocation failed")); }
			allocations.push_back(handle);
			const auto view = gpu::ResourceRegistry::ResolveMappedBuffer(handle);
			if (view.mappedPtr == nullptr) { Throw(AetherError::Engine("RenderQueue: animation mapping failed")); }
			return {.handle = handle, .mapped = view.mappedPtr, .address = view.deviceAddress};
		};
		const auto device = [&](std::uint32_t count, std::size_t stride, const char* name) -> DevicePerFrame
		{
			if (count == 0) { return {}; }
			const gpu::BufferDesc desc{.size = static_cast<gpu::DeviceSize>(count) * stride, .usage = kAnimationFlags, .debugName = name};
			const auto handle = gpu::ResourceRegistry::CreateBuffer(desc);
			if (!handle.IsValid()) { Throw(AetherError::Engine("RenderQueue: animation device allocation failed")); }
			allocations.push_back(handle);
			return {.handle = handle, .address = gpu::ResourceRegistry::ResolveBuffer(handle).deviceAddress};
		};
		const auto skinJobs = mapped(capacity.skinJobs, sizeof(AnimationContracts::SkinCopyJob), "RenderQueue.SkinCopyJobs");
		const auto sampleJobs = mapped(capacity.sampleJobs, sizeof(AnimationContracts::AnimatorSampleJob), "RenderQueue.AnimSampleJobs");
		const auto overrides = mapped(capacity.overrides, sizeof(AnimationContracts::RagdollOverrideEntry), "RenderQueue.RagdollOverrides");
		const auto blends = mapped(capacity.blends, sizeof(AnimationContracts::AnimationBlendEntry), "RenderQueue.AnimationBlends");
		const auto palette = device(capacity.joints, sizeof(glm::mat4), "RenderQueue.SkinPalette");
		const auto poses = device(capacity.nodes, sizeof(AnimationContracts::SampledNodePose), "RenderQueue.SampledPoses");
		const auto globals = device(capacity.nodes, sizeof(glm::mat4), "RenderQueue.NodeGlobalTransforms");
		// ResourceRegistry retires old allocations through its destruction ring. This slot's
		// preceding submission is already complete, and no other slot refers to these buffers.
		const auto publish = [](auto& target, const auto& replacement)
		{
			gpu::ResourceRegistry::Destroy(target.handle);
			target = replacement;
		};
		publish(m_skinCopyJobs[frameSlot], skinJobs);
		publish(m_animationSampleJobs[frameSlot], sampleJobs);
		publish(m_ragdollOverrides[frameSlot], overrides);
		publish(m_animationBlends[frameSlot], blends);
		publish(m_skinPalette[frameSlot], palette);
		publish(m_sampledPoses[frameSlot], poses);
		publish(m_nodeGlobalTransforms[frameSlot], globals);
		rollback.published = true;
		m_animationCapacity[frameSlot] = capacity;
		m_animationSlotCleared[frameSlot] = false;
		m_animationInputHash[frameSlot] = 0;
		m_animationBuffersReady = true;
		const auto deviceBytes = static_cast<std::uint64_t>(capacity.joints) * sizeof(glm::mat4)
		        + static_cast<std::uint64_t>(capacity.nodes) * (sizeof(AnimationContracts::SampledNodePose) + sizeof(glm::mat4));
		const auto mappedBytes = static_cast<std::uint64_t>(capacity.skinJobs) * sizeof(AnimationContracts::SkinCopyJob)
		        + static_cast<std::uint64_t>(capacity.sampleJobs) * sizeof(AnimationContracts::AnimatorSampleJob)
		        + static_cast<std::uint64_t>(capacity.overrides) * sizeof(AnimationContracts::RagdollOverrideEntry)
		        + static_cast<std::uint64_t>(capacity.blends) * sizeof(AnimationContracts::AnimationBlendEntry);
		AE_INFO(LogCategory::Render, "RenderQueue({}): slot {} animation scratch grown: sampleJobs={}, skinJobs={}, nodes={}, joints={}, overrides={}, blends={}, deviceBytes={}, mappedBytes={}",
		        m_debugName, frameSlot, capacity.sampleJobs, capacity.skinJobs, capacity.nodes, capacity.joints, capacity.overrides, capacity.blends, deviceBytes, mappedBytes);
	}

	// The mirror of EnsureAnimationBuffers. Everything it touches is put back exactly as
	// this queue was before its first skinned draw: null handles, null mapped pointers,
	// zero device addresses. PrepareAndDispatch already treats that state as "no GPU
	// skinning this frame" - it is the state every queue starts life in - so releasing
	// cannot make a frame render wrong, only make the next skinned frame re-create.
	//
	// Configured limits (m_maxAnimationDraws and friends) stay unchanged; allocated
	// per-slot capacities reset so the next animated packet sizes them again.
	void RenderQueue::ReleaseAnimationBuffers()
	{
		AE_PROFILE_ZONE();
		if (!m_animationBuffersReady)
		{
			return;
		}

		auto DestroyAll = [](auto& arr)
		{
			for (auto& e: arr)
			{
				if (e.handle.IsValid())
				{
					gpu::ResourceRegistry::Destroy(e.handle);
				}
				e = {};
			}
		};
		DestroyAll(m_skinCopyJobs);
		DestroyAll(m_animationSampleJobs);
		DestroyAll(m_sampledPoses);
		DestroyAll(m_nodeGlobalTransforms);
		DestroyAll(m_skinPalette);
		DestroyAll(m_ragdollOverrides);
		DestroyAll(m_animationBlends);
		DestroyAll(m_morphWeights);

		m_skinCopyJobsMapped = nullptr;
		m_animationSampleJobsMapped = nullptr;
		m_ragdollOverridesMapped = nullptr;
		m_morphWeightsMapped = nullptr;
		// The addresses these frames were prepared against are gone; a stale one handed to
		// a shader would be a dangling device pointer.
		for (PreparedFrame& prepared: m_preparedFrames)
		{
			prepared.skinPaletteAddr = 0;
			prepared.nodeGlobalTransformsAddr = 0;
		}
		m_animationSlotCleared.fill(false);
		// The palettes those hashes described are gone.
		m_animationInputHash.fill(0ull);
		m_animationBuffersReady = false;
		m_animationCapacity = {};

		AE_INFO(LogCategory::Render, "RenderQueue({}): animation buffers released after sustained absence of skinned draws.", m_debugName);
	}

	void RenderQueue::Shutdown()
	{
		m_sharedPipelines = nullptr;

		auto DestroyAll = [](auto& arr)
		{
			for (auto& e: arr)
			{
				if (e.handle.IsValid())
				{
					gpu::ResourceRegistry::Destroy(e.handle);
				}
				e = {};
			}
		};
		DestroyAll(m_instanceData);
		DestroyAll(m_cullInput);
		DestroyAll(m_batchDesc);
		DestroyAll(m_skinCopyJobs);
		DestroyAll(m_animationSampleJobs);
		DestroyAll(m_outputIndirect);
		DestroyAll(m_sampledPoses);
		DestroyAll(m_nodeGlobalTransforms);
		DestroyAll(m_skinPalette);
		DestroyAll(m_ragdollOverrides);
		DestroyAll(m_animationBlends);
		DestroyAll(m_morphWeights);

		m_morphWeightsMapped = nullptr;
		m_instanceDataMapped = nullptr;
		m_cullInputMapped = nullptr;
		m_batchDescMapped = nullptr;
		m_skinCopyJobsMapped = nullptr;
		m_animationSampleJobsMapped = nullptr;
		m_ragdollOverridesMapped = nullptr;
		for (PreparedFrame& prepared: m_preparedFrames)
		{
			prepared.Reset();
		}

		m_maxDraws = 0;
		m_outputDrawCapacity = 0;
		m_maxBatches = 0;
		m_batchCapacity.fill(0u);
		m_batchOverflowWarned = false;
		m_drawOverflowWarned = false;
		m_keyScratch.clear();
		m_keyScratch.shrink_to_fit();
		m_maxAnimationDraws = 0;
		m_maxSkinJoints = 0;
		m_maxSampledPoses = 0;
		m_maxRagdollOverrides = 0;
		m_animationSlotCleared = {};
		m_animationInputHash = {};
		m_animationBuffersReady = false;
		m_animationCapacity = {};
		m_slotHasAnimatedDraws = {};
	}

	void RenderQueue::Submit(const DrawCommand& cmd)
	{
		const std::lock_guard lock(m_slotMutexes[m_writeSlot]);
		m_commandSlots[m_writeSlot].push_back(cmd);
		// Exactly the condition EnsureAnimationBuffers tests on the render thread, recorded
		// here so the game thread can answer "does this frame need the skinning pools?"
		// without walking the command list a second time.
		if (cmd.animDb != nullptr)
		{
			m_slotHasAnimatedDraws[m_writeSlot] = true;
		}
	}

	void RenderQueue::ForEachPendingDraw(std::uint32_t slot, const std::function<void(const DrawCommand&)>& visitor)
	{
		const auto idx = slot % kFramesInFlight;
		const std::lock_guard lock(m_slotMutexes[idx]);
		for (const auto& command: m_commandSlots[idx])
		{
			visitor(command);
		}
	}

	void RenderQueue::PrepareAndDispatch(gpu::CommandList& cmdList, gpu::DeviceAddress frameAddr, gpu::PipelineView computePipeline, std::uint32_t frameIndex)
	{
		AE_PROFILE_ZONE();
		const gpu::CommandBuffer rawCmd = cmdList.GetCommandBuffer();
		// Move the commands out of the slot under the lock. This gives the
		const auto frameSlot = frameIndex % kFramesInFlight;
		std::vector<DrawCommand> commands;
		{
			const std::lock_guard lock(m_slotMutexes[frameSlot]);
			commands = std::move(m_commandSlots[frameSlot]);
			m_slotConsumed[frameSlot] = true;
		}
		m_slotCv[frameSlot].notify_one();
		PreparedFrame& prepared = m_preparedFrames[frameSlot];
		prepared.Reset();
		if (commands.empty())
		{
			return;
		}

		prepared.frameAddr = frameAddr;
		m_animationSampleJobCount = 0;

		m_animationDemandDraws.clear();
		for (const auto& draw: commands)
		{
			const auto* db = draw.animDb;
			if (!db || (draw.animDbGeneration != 0 && (!db->IsAlive() || draw.animDbGeneration != db->GetGeneration()))
			    || !db->IsValid() || draw.skinJointCount == 0 || draw.skinIndex < 0 || (db->GetClipCount() != 0 && draw.animClipIndex >= db->GetClipCount()) || !std::cmp_less(draw.skinIndex, db->GetSkinCount()))
			{
				continue;
			}
			if (draw.mesh == nullptr || !draw.mesh->IsAlive() || !draw.mesh->IsValid() || draw.mesh->GetGeneration() != draw.meshGeneration || !draw.mesh->GetIndexBuffer().IsValid())
			{
				continue;
			}
			m_animationDemandDraws.push_back({.state = AnimationSampleKey(draw), .skinIndex = static_cast<std::uint32_t>(draw.skinIndex), .nodeCount = db->GetNodeCount(), .jointCount = draw.skinJointCount});
		}
		EnsureAnimationBuffers(frameSlot, MeasureAnimationScratch(m_animationDemandDraws));

		const std::uint32_t animJobBase = 0;

		m_instanceDataMapped = static_cast<DrawContracts::InstanceData*>(m_instanceData[frameSlot].mapped);
		m_cullInputMapped = static_cast<CullContracts::DrawInput*>(m_cullInput[frameSlot].mapped);
		m_batchDescMapped = static_cast<CullContracts::Batch*>(m_batchDesc[frameSlot].mapped);
		m_skinCopyJobsMapped = static_cast<AnimationContracts::SkinCopyJob*>(m_skinCopyJobs[frameSlot].mapped);
		m_animationSampleJobsMapped = static_cast<AnimationContracts::AnimatorSampleJob*>(m_animationSampleJobs[frameSlot].mapped);
		m_ragdollOverridesMapped = static_cast<AnimationContracts::RagdollOverrideEntry*>(m_ragdollOverrides[frameSlot].mapped);
		m_morphWeightsMapped = static_cast<float*>(m_morphWeights[frameSlot].mapped);

		if (!m_animationSlotCleared[frameSlot])
		{
			m_animationSlotCleared[frameSlot] = true;
			if (m_skinPalette[frameSlot].handle.IsValid())
			{
				const gpu::DeviceSize slotSize = static_cast<gpu::DeviceSize>(m_animationCapacity[frameSlot].joints) * sizeof(glm::mat4);
				cmdList.FillBuffer(gpu::ResourceRegistry::ResolveBufferVkHandle(m_skinPalette[frameSlot].handle), 0, slotSize, 0);
			}
			if (m_sampledPoses[frameSlot].handle.IsValid())
			{
				const gpu::DeviceSize slotSize = static_cast<gpu::DeviceSize>(m_animationCapacity[frameSlot].nodes) * sizeof(AnimationContracts::SampledNodePose);
				cmdList.FillBuffer(gpu::ResourceRegistry::ResolveBufferVkHandle(m_sampledPoses[frameSlot].handle), 0, slotSize, 0);
			}
			if (m_nodeGlobalTransforms[frameSlot].handle.IsValid())
			{
				const gpu::DeviceSize slotSize = static_cast<gpu::DeviceSize>(m_animationCapacity[frameSlot].nodes) * sizeof(glm::mat4);
				cmdList.FillBuffer(gpu::ResourceRegistry::ResolveBufferVkHandle(m_nodeGlobalTransforms[frameSlot].handle), 0, slotSize, 0);
			}
			cmdList.PipelineMemoryBarrier(gpu::PipelineStage::Transfer, gpu::AccessFlags::TransferWrite, gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageRead | gpu::AccessFlags::ShaderStorageWrite);
		}
		prepared.drawBase = 0;
		prepared.indirectHandle = m_outputIndirect[frameSlot].handle;
		prepared.instanceDataAddr = m_instanceData[frameSlot].address;
		const gpu::DeviceAddress currSkinPaletteAddr = (m_maxSkinJoints > 0u) ? m_skinPalette[frameSlot].address : 0;
		const gpu::DeviceAddress currSampledPosesAddr = (m_maxSampledPoses > 0u) ? m_sampledPoses[frameSlot].address : 0;
		const gpu::DeviceAddress currNodeGlobalTransformsAddr = (m_maxSampledPoses > 0u) ? m_nodeGlobalTransforms[frameSlot].address : 0;
		const gpu::DeviceAddress currRagdollOverridesAddr = (m_maxRagdollOverrides > 0u) ? m_ragdollOverrides[frameSlot].address : 0;
		prepared.nodeGlobalTransformsAddr = currNodeGlobalTransformsAddr;
		prepared.skinPaletteAddr = currSkinPaletteAddr;
		const bool gpuSamplingEnabled = m_animationSampleJobsMapped != nullptr && m_skinCopyJobsMapped != nullptr && m_maxAnimationDraws > 0u;

		std::uint32_t skinJointCursor = 0;
		std::uint32_t nodePoseCursor = 0;
		std::uint32_t ragdollOverrideCursor = 0;
		std::uint32_t blendCursor = 0;
		std::uint32_t morphWeightCursor = 0;
		std::uint64_t animationInputHash = 0ull;
		std::uint32_t animatedDraws = 0;
		m_sampleKeys.Clear();
		m_skinKeys.Clear();
		m_pendingSampleJobs.clear();
		m_pendingSkinJobs.clear();
		m_animSampleBatches.clear();
		m_skinPaletteBatches.clear();

		std::ranges::stable_sort(commands,

		        [](const DrawCommand& a, const DrawCommand& b)
		        {
			        if (a.sky != b.sky)
			        {
				        return a.sky;
			        }
			        if (a.sky)
			        {
				        return a.skyOrder < b.skyOrder;
			        }
			        // Transparent geometry draws after everything opaque. It does not write
			        // depth, so anything opaque submitted after it would pass the depth test
			        // and paint straight over it - the blend would be undone by the very
			        // surface it was meant to show through.
			        if (a.blended != b.blended)
			        {
				        return !a.blended;
			        }
			        // Transparent surfaces composite in the order they are drawn, so two of
			        // them overlapping only reads correctly if the far one goes down first.
			        // Opaque geometry does not need this - the depth test resolves it however
			        // it is ordered - and sorting it by depth would break the batching below,
			        // so only the blended group pays for it.
			        if (a.blended && a.viewDepthSq != b.viewDepthSq)
			        {
				        return a.viewDepthSq > b.viewDepthSq;
			        }
			        // Within each group the order stays by pipeline then mesh, which is what
			        // keeps state changes down.
			        if (a.pipeline != b.pipeline)
			        {
				        return a.pipeline < b.pipeline;
			        }
			        return a.mesh < b.mesh;
		        });

		const auto submittedDraws = static_cast<std::uint32_t>(commands.size());
		if (submittedDraws > m_maxDraws)
		{
			// A draw-list overflow must not kill the editor (this runs on the render
			// thread inside the frame): drop the tail and say so once. The sorted order
			// puts opaque pipeline/mesh groups first, so the dropped tail is mostly
			// far transparent geometry - degraded, not broken.
			if (!m_drawOverflowWarned)
			{
				m_drawOverflowWarned = true;
				AE_WARN(LogCategory::Render, "RenderQueue({}): {} draws exceed maxDraws {} - dropping the tail every frame until capacity grows or content shrinks.", m_debugName, submittedDraws, m_maxDraws);
			}
			commands.resize(m_maxDraws);
		}

		// Pre-count the (pipeline, mesh) runs this exact draw order produces and grow the
		// slot's BatchDesc buffer up front, so a streamed scene raises its own capacity
		// instead of tripping an assert. The blended half of the list is depth-sorted, so
		// its runs are per-draw - the reason batch counts outrun unique-mesh counts.
		{
			m_keyScratch.clear();
			m_keyScratch.reserve(commands.size());
			for (const DrawCommand& dc: commands)
			{
				m_keyScratch.push_back(render_queue_batching::DrawKey{.blended = dc.blended, .pipeline = dc.pipeline, .mesh = dc.mesh});
			}
			const render_queue_batching::BatchRunStats runStats = render_queue_batching::CountBatchRuns(m_keyScratch.data(), m_keyScratch.data() + m_keyScratch.size());
			if (runStats.runs > m_batchCapacity[frameSlot])
			{
				const std::uint32_t grown = render_queue_batching::GrownBatchCapacity(m_batchCapacity[frameSlot], runStats.runs);
				GrowBatchBuffer(frameSlot, grown);
			}
		}

		std::uint32_t globalDrawIdx = 0;
		std::uint32_t batchIdx = 0;

		for (std::size_t i = 0; i < commands.size();)
		{
			const GraphicsPipeline* batchPipeline = commands[i].pipeline;
			const Mesh* batchMesh = commands[i].mesh;

			std::size_t batchEnd = i;
			while (batchEnd < commands.size() && commands[batchEnd].pipeline == batchPipeline && commands[batchEnd].mesh == batchMesh)
			{
				++batchEnd;
			}

			if (batchMesh == nullptr || !batchMesh->IsAlive() || !batchMesh->IsValid() || !batchMesh->GetIndexBuffer().IsValid())
			{
				i = batchEnd;
				continue;
			}

			const std::uint32_t batchOutputStart = globalDrawIdx;

			if (batchIdx >= m_batchCapacity[frameSlot])
			{
				// Growth failed or was refused (allocation error): degrade instead of
				// killing the editor - keep every batch already emitted this frame, drop
				// the rest, and explain once, with the numbers that size the fix.
				if (!m_batchOverflowWarned)
				{
					m_batchOverflowWarned = true;
					const render_queue_batching::BatchRunStats runStats = render_queue_batching::CountBatchRuns(m_keyScratch.data(), m_keyScratch.data() + m_keyScratch.size());
					AE_WARN(LogCategory::Render,
					        "RenderQueue({}): {} batch runs needed ({} draws, {} blended) but capacity {} could not grow - dropping the tail every frame. Unique meshes: {}.",
					        m_debugName,
					        runStats.runs,
					        commands.size(),
					        runStats.blendedDraws,
					        m_batchCapacity[frameSlot],
					        render_queue_batching::CountUniqueMeshes(m_keyScratch.data(), m_keyScratch.data() + m_keyScratch.size()));
				}
				break;
			}

			for (std::size_t j = i; j < batchEnd; ++j)
			{
				const DrawCommand& dc = commands[j];

				if ((dc.mesh != nullptr) && (!dc.mesh->IsAlive() || !dc.mesh->IsValid() || dc.mesh->GetGeneration() != dc.meshGeneration || !dc.mesh->GetIndexBuffer().IsValid()))
				{
					continue;
				}

				std::uint32_t skinPaletteOffset = 0;
				std::uint32_t skinJointCount = 0;
				const AnimationDatabase* drawAnimDb = dc.animDb;
				const bool generationValid = drawAnimDb != nullptr && (dc.animDbGeneration == 0 || (drawAnimDb->IsAlive() && dc.animDbGeneration == drawAnimDb->GetGeneration()));
				const bool dbValid = drawAnimDb != nullptr && drawAnimDb->IsValid() && generationValid;
				const std::uint32_t drawClipCount = dbValid ? drawAnimDb->GetClipCount() : 0u;
				const std::uint32_t drawNodeCount = dbValid ? drawAnimDb->GetNodeCount() : 0u;
				const std::uint32_t drawSkinCount = dbValid ? drawAnimDb->GetSkinCount() : 0u;

				const bool wantsGpuSampling = gpuSamplingEnabled && dbValid && dc.skinJointCount > 0 && dc.skinIndex >= 0 &&
				                              (drawClipCount == 0u || dc.animClipIndex < drawClipCount) && std::cmp_less(dc.skinIndex, drawSkinCount);
				if (wantsGpuSampling)
				{
					++animatedDraws;
					// Everything the palette content depends on. Offsets are in here too,
					// so a reordered draw list counts as a change even when the poses
					// themselves are identical.
					const auto mix = [&animationInputHash](std::uint64_t v)
					{
						animationInputHash ^= v + 0x9e3779b97f4a7c15ull + (animationInputHash << 6) + (animationInputHash >> 2);
					};

					// One sample job per distinct animator state: a skinned actor's child
					// meshes all submit the same one, and so does every draw of it the shadow
					// cascades share. Overrides are part of the key, so a ragdoll's or a
					// script's per-instance node overrides still get their own job.
					const auto sampleKey = AnimationSampleKey(dc);

					std::uint32_t sampleIdx = m_sampleKeys.Find(sampleKey);
					if (sampleIdx == render_queue_anim::DedupeTable<render_queue_anim::SampleKey>::kNone)
					{
						if (drawNodeCount == 0u || nodePoseCursor + drawNodeCount > m_maxSampledPoses)
						{
							AE_WARN(LogCategory::Animation, "RenderQueue({}): sampled node-pose pool overflow (needed {}, cap {}) - dropping GPU skinning for this draw.", m_debugName, nodePoseCursor + drawNodeCount, m_maxSampledPoses);
						}
						else if (m_sampleKeys.Size() >= m_maxAnimationDraws)
						{
							if (!m_animJobOverflowWarned)
							{
								m_animJobOverflowWarned = true;
								AE_WARN(LogCategory::Animation, "RenderQueue({}): more than {} distinct animator states in one frame - dropping GPU skinning for the rest ({} animated draws so far).", m_debugName, m_maxAnimationDraws, animatedDraws);
							}
						}
						else
						{
							AnimationContracts::AnimatorSampleJob animJob{};
							animJob.animClipIndex = dc.animClipIndex;
							animJob.animTime = dc.animTime;
							animJob.nodePoseOffset = nodePoseCursor;
							animJob.nodeCount = drawNodeCount;
							animJob.clipsAddr = drawAnimDb->GetClipsAddr();
							animJob.channelsAddr = drawAnimDb->GetChannelsAddr();
							animJob.timesAddr = drawAnimDb->GetTimesAddr();
							animJob.valuesAddr = drawAnimDb->GetValuesAddr();
							animJob.clipCount = drawClipCount;
							if (const auto slots = static_cast<std::uint32_t>(render_queue_anim::BlendSlots(dc.blends)); slots != 0u)
							{
								if (blendCursor + slots > m_animationCapacity[frameSlot].blends)
								{
									AE_WARN(LogCategory::Animation, "RenderQueue({}): animation blend pool overflow (needed {}, cap {}) - this instance shows its playing clip alone.", m_debugName, blendCursor + slots, m_animationCapacity[frameSlot].blends);
								}
								else
								{
									animJob.blendsAddr = m_animationBlends[frameSlot].address + static_cast<gpu::DeviceSize>(blendCursor) * sizeof(AnimationContracts::AnimationBlendEntry);
									animJob.blendCount = static_cast<std::uint32_t>(dc.blends.size());
									animJob.bindTranslationsAddr = drawAnimDb->GetBindTranslationsAddr();
									animJob.bindRotationsAddr = drawAnimDb->GetBindRotationsAddr();
									animJob.bindScalesAddr = drawAnimDb->GetBindScalesAddr();
									render_queue_anim::WriteBlends(dc.blends, static_cast<AnimationContracts::AnimationBlendEntry*>(m_animationBlends[frameSlot].mapped) + blendCursor, animJob.blendsAddr);
									blendCursor += slots;
								}
							}

							// Ragdoll skin-drive seam: dc.ragdollOverrides is empty for every
							// ordinary animated draw (see RagdollSkinDrive.hpp for who fills it).
							if (!dc.ragdollOverrides.empty())
							{
								if (ragdollOverrideCursor + dc.ragdollOverrides.size() > m_maxRagdollOverrides)
								{
									AE_WARN(LogCategory::Animation,
									        "RenderQueue: ragdoll override pool overflow (needed {}, cap {}) - this instance renders its last sampled animation pose instead of tracking its ragdoll this frame.",
									        ragdollOverrideCursor + dc.ragdollOverrides.size(),
									        m_maxRagdollOverrides);
								}
								else if (m_ragdollOverridesMapped != nullptr)
								{
									for (std::size_t k = 0; k < dc.ragdollOverrides.size(); ++k)
									{
										m_ragdollOverridesMapped[ragdollOverrideCursor + k] = dc.ragdollOverrides[k];
									}
									animJob.overrideCount = static_cast<std::uint32_t>(dc.ragdollOverrides.size());
									animJob.overridesAddr = currRagdollOverridesAddr + static_cast<gpu::DeviceSize>(ragdollOverrideCursor) * sizeof(AnimationContracts::RagdollOverrideEntry);
									ragdollOverrideCursor += static_cast<std::uint32_t>(dc.ragdollOverrides.size());
								}
							}

							sampleIdx = m_sampleKeys.Add(sampleKey);
							m_pendingSampleJobs.push_back({.job = animJob, .db = drawAnimDb});
							// The key hash covers db, clip, times, blend and override contents -
							// a ragdoll's bones move every physics step and a script's joint
							// offsets change as it blends them, so they must count toward "did
							// the pose change" or NodeFlatten would be skipped on a moving pose.
							mix(sampleKey.Hash());
							mix((static_cast<std::uint64_t>(nodePoseCursor) << 32) | drawNodeCount);
							nodePoseCursor += drawNodeCount;
						}
					}

					if (sampleIdx != render_queue_anim::DedupeTable<render_queue_anim::SampleKey>::kNone)
					{
						// One palette per distinct (state, skin): child meshes of one actor
						// may use different skins of the same database.
						const render_queue_anim::SkinKey skinKey{.sampleJob = sampleIdx, .skinIndex = static_cast<std::uint32_t>(dc.skinIndex)};
						const std::uint32_t skinIdx = m_skinKeys.Find(skinKey);
						if (skinIdx != render_queue_anim::DedupeTable<render_queue_anim::SkinKey>::kNone)
						{
							skinPaletteOffset = m_pendingSkinJobs[skinIdx].job.dstPaletteOffset;
							skinJointCount = m_pendingSkinJobs[skinIdx].job.jointCount;
						}
						else if (skinJointCursor + dc.skinJointCount > m_maxSkinJoints)
						{
							AE_WARN(LogCategory::Animation, "RenderQueue({}): sampled skin palette pool overflow (needed {}, cap {}) - dropping GPU skinning for this draw.", m_debugName, skinJointCursor + dc.skinJointCount, m_maxSkinJoints);
						}
						else if (m_skinKeys.Size() >= m_maxAnimationDraws)
						{
							if (!m_animJobOverflowWarned)
							{
								m_animJobOverflowWarned = true;
								AE_WARN(LogCategory::Animation, "RenderQueue({}): more than {} distinct skin palettes in one frame - dropping GPU skinning for the rest ({} animated draws so far).", m_debugName, m_maxAnimationDraws, animatedDraws);
							}
						}
						else
						{
							skinPaletteOffset = skinJointCursor;
							skinJointCount = dc.skinJointCount;
							const std::uint32_t poseOffset = m_pendingSampleJobs[sampleIdx].job.nodePoseOffset;
							m_skinKeys.Add(skinKey);
							m_pendingSkinJobs.push_back({.job =
							                                     AnimationContracts::SkinCopyJob{
							                                             .sampledPosesAddr = currSampledPosesAddr + static_cast<gpu::DeviceSize>(poseOffset) * sizeof(AnimationContracts::SampledNodePose),
							                                             .dstPaletteOffset = skinPaletteOffset,
							                                             .jointCount = dc.skinJointCount,
							                                             .skinIndex = static_cast<std::uint32_t>(dc.skinIndex),
							                                             .nodeCount = drawNodeCount,
							                                             .nodePoseOffset = poseOffset,
							                                     },
							        .db = drawAnimDb});
							mix(static_cast<std::uint64_t>(dc.skinIndex));
							mix((static_cast<std::uint64_t>(skinPaletteOffset) << 32) | dc.skinJointCount);
							mix(poseOffset);
							skinJointCursor += dc.skinJointCount;
						}
					}
				}

				gpu::DeviceAddress morphWeightsAddr = 0;
				std::uint32_t morphTargetCount = 0;
				gpu::DeviceAddress morphDeltasAddr = 0;
				if (dc.animDb && dc.animDb->IsAlive() && dc.animDb->IsValid() && dc.morphTargetCount != 0 && dc.morphVertexCount != 0)
				{
					const std::uint32_t weightCount = std::min(dc.morphTargetCount, static_cast<std::uint32_t>(dc.morphWeights.size()));
					if (weightCount != dc.morphTargetCount || morphWeightCursor + weightCount > m_maxMorphWeights || m_morphWeightsMapped == nullptr)
					{
						AE_WARN(LogCategory::Animation, "RenderQueue({}): morph weights unavailable for draw - expected {}, supplied {}, capacity remaining {}.", m_debugName, dc.morphTargetCount, weightCount, m_maxMorphWeights - std::min(morphWeightCursor, m_maxMorphWeights));
					}
					else
					{
						std::memcpy(m_morphWeightsMapped + morphWeightCursor, dc.morphWeights.data(), weightCount * sizeof(float));
						morphWeightsAddr = m_morphWeights[frameSlot].address + static_cast<gpu::DeviceSize>(morphWeightCursor) * sizeof(float);
						morphWeightCursor += weightCount;
						morphTargetCount = weightCount;
						morphDeltasAddr = dc.animDb->GetMorphDeltasAddr();
					}
				}

				m_instanceDataMapped[globalDrawIdx] = DrawContracts::InstanceData{
				        .model = dc.modelMatrix,
				        .materialIndex = dc.materialIndex,
				        .skinPaletteOffset = skinPaletteOffset,
				        .skinJointCount = skinJointCount,
				        .effectParamIndex = dc.effectParamIndex,
				        .worldBoundingSphere = dc.worldBoundingSphere,
				        .vertexBufferAddr = (dc.mesh != nullptr) ? dc.mesh->GetVertexDeviceAddress() : 0,
				        .morphDeltasAddr = morphDeltasAddr,
				        .morphWeightsAddr = morphWeightsAddr,
				        .morphDeltaOffset = dc.morphDeltaOffset,
				        .morphTargetCount = morphTargetCount,
				        .morphVertexCount = dc.morphVertexCount,
				};

				m_cullInputMapped[globalDrawIdx] = CullContracts::DrawInput{
				        .indexCount = dc.lod.indexCount != 0 ? dc.lod.indexCount : (dc.mesh != nullptr) ? dc.mesh->GetIndexCount() : 0u,
				        .instanceCount = 1u,
				        .firstIndex = dc.lod.firstIndex,
				        .vertexOffset = 0,
				        .firstInstance = globalDrawIdx,
				        .batchIndex = batchIdx,
				};

				++globalDrawIdx;
			}

			const std::uint32_t batchDrawCount = globalDrawIdx - batchOutputStart;
			if (batchDrawCount == 0)
			{
				i = batchEnd;
				continue;
			}

			m_batchDescMapped[batchIdx] = CullContracts::Batch{.inputStart = batchOutputStart, .drawCount = batchDrawCount, .outputStart = batchOutputStart};

			prepared.batchRenderInfos.push_back(BatchRenderInfo{
			        .pipeline = batchPipeline,
			        .mesh = batchMesh,
			        .meshGeneration = batchMesh ? batchMesh->GetGeneration() : 0,
			        .outputStart = batchOutputStart,
			        .drawCount = batchDrawCount,
			        .blended = commands[i].blended,
			});

			++batchIdx;
			i = batchEnd;
		}

		// Jobs were collected in draw order, where databases interleave. Group them by
		// database so each one's PoseInit/NodeFlatten/skin dispatches cover one contiguous
		// range. Order within a group is fixed by the (unique) pose/palette offset, so the
		// layout is deterministic. Nothing else refers to a job by its position: skin jobs
		// read their pose by offset, and draws read their palette by offset.
		const auto sampleBefore = [](const PendingSampleJob& a, const PendingSampleJob& b)
		{
			return a.db != b.db ? std::less<>{}(a.db, b.db) : a.job.nodePoseOffset < b.job.nodePoseOffset;
		};
		const auto skinBefore = [](const PendingSkinJob& a, const PendingSkinJob& b)
		{
			return a.db != b.db ? std::less<>{}(a.db, b.db) : a.job.dstPaletteOffset < b.job.dstPaletteOffset;
		};
		std::ranges::sort(m_pendingSampleJobs, sampleBefore);
		std::ranges::sort(m_pendingSkinJobs, skinBefore);
		const auto sampleJobsThisFrame = static_cast<std::uint32_t>(m_pendingSampleJobs.size());
		const auto skinJobCount = static_cast<std::uint32_t>(m_pendingSkinJobs.size());
		const auto appendToBatch = [](std::vector<AnimJobBatch>& batches, const AnimationDatabase* db, std::uint32_t job)
		{
			if (!batches.empty() && batches.back().db == db)
			{
				++batches.back().count;
			}
			else
			{
				batches.push_back({.db = db, .dbGeneration = db->GetGeneration(), .startJob = job, .count = 1u});
			}
		};
		for (std::uint32_t k = 0; k < sampleJobsThisFrame; ++k)
		{
			m_animationSampleJobsMapped[animJobBase + k] = m_pendingSampleJobs[k].job;
			appendToBatch(m_animSampleBatches, m_pendingSampleJobs[k].db, k);
		}
		for (std::uint32_t k = 0; k < skinJobCount; ++k)
		{
			m_skinCopyJobsMapped[animJobBase + k] = m_pendingSkinJobs[k].job;
			appendToBatch(m_skinPaletteBatches, m_pendingSkinJobs[k].db, k);
		}
		const auto animSampleBatchCount = static_cast<std::uint32_t>(m_animSampleBatches.size());
		const auto skinPaletteBatchCount = static_cast<std::uint32_t>(m_skinPaletteBatches.size());
		const auto& animSampleBatches = m_animSampleBatches;
		const auto& skinPaletteBatches = m_skinPaletteBatches;

		gpu::ResourceRegistry::FlushMappedBuffer(m_instanceData[frameSlot].handle, 0, static_cast<gpu::DeviceSize>(globalDrawIdx) * sizeof(DrawContracts::InstanceData));
		gpu::ResourceRegistry::FlushMappedBuffer(m_cullInput[frameSlot].handle, 0, static_cast<gpu::DeviceSize>(globalDrawIdx) * sizeof(CullContracts::DrawInput));
		gpu::ResourceRegistry::FlushMappedBuffer(m_batchDesc[frameSlot].handle, 0, static_cast<gpu::DeviceSize>(batchIdx) * sizeof(CullContracts::Batch));
		if (m_skinCopyJobsMapped != nullptr && skinJobCount > 0)
		{
			gpu::ResourceRegistry::FlushMappedBuffer(m_skinCopyJobs[frameSlot].handle, 0, static_cast<gpu::DeviceSize>(skinJobCount) * sizeof(AnimationContracts::SkinCopyJob));
		}
		if (sampleJobsThisFrame > 0)
		{
			gpu::ResourceRegistry::FlushMappedBuffer(m_animationSampleJobs[frameSlot].handle, 0, static_cast<gpu::DeviceSize>(sampleJobsThisFrame) * sizeof(AnimationContracts::AnimatorSampleJob));
		}
		if (ragdollOverrideCursor > 0)
		{
			gpu::ResourceRegistry::FlushMappedBuffer(m_ragdollOverrides[frameSlot].handle, 0, static_cast<gpu::DeviceSize>(ragdollOverrideCursor) * sizeof(AnimationContracts::RagdollOverrideEntry));
		}
		if (blendCursor > 0)
		{
			gpu::ResourceRegistry::FlushMappedBuffer(m_animationBlends[frameSlot].handle, 0, static_cast<gpu::DeviceSize>(blendCursor) * sizeof(AnimationContracts::AnimationBlendEntry));
		}

		cmdList.PipelineMemoryBarrier(gpu::PipelineStage::Host, gpu::AccessFlags::HostWrite, gpu::PipelineStage::AllCommands, gpu::AccessFlags::ShaderStorageRead | gpu::AccessFlags::ShaderStorageWrite);

		// The palette this slot already holds is still correct if nothing feeding it moved.
		// An idle or paused character - and every character in the editor, where animation
		// time does not advance - then costs nothing per frame instead of a full sample,
		// blend, node-flatten and palette build.
		const bool poseUnchanged = sampleJobsThisFrame > 0 && animationInputHash != 0ull && m_animationInputHash[frameSlot] == animationInputHash;
		// A pose that should be static but keeps missing means something upstream is
		// perturbing the draw list, which costs a full animation rebuild every frame.
		if (sampleJobsThisFrame > 0 && m_animationInputHash[frameSlot] != animationInputHash && m_animationInputHash[frameSlot] != 0ull)
		{
			AE_VERBOSE(LogCategory::Animation, "Skin palette rebuild on {} slot={}: {} jobs, {} joints, {} node poses", m_debugName, frameSlot, sampleJobsThisFrame, skinJointCursor, nodePoseCursor);
		}
		m_animationInputHash[frameSlot] = animationInputHash;

		if (sampleJobsThisFrame > 0 && !m_debugDisableAnimation && !poseUnchanged)
		{
			AE_VERBOSE(LogCategory::Animation, "Animation dispatch enabled: {} sampleJobs, {} skinJobs", sampleJobsThisFrame, skinJobCount);
			// in parallel (each thread handles one (job, node) pair).
			if (((m_debugAnimPassMask & 1u) != 0u) && m_sharedPipelines != nullptr && m_sharedPipelines->poseInit.IsValid())
			{
				const auto poseInitPipe = gpu::ResourceRegistry::ResolvePipeline(m_sharedPipelines->poseInit);
				AE_PROFILE_ZONE();
				AE_VERBOSE(LogCategory::Animation, "PoseInit: currSampledPosesAddr=0x{:x}, animJobsBDA=0x{:x}", currSampledPosesAddr, m_animationSampleJobs[frameSlot].address);

				cmdList.BindComputePipeline(poseInitPipe.state);
				cmdList.BeginDebugLabel("Animation.PoseInit", 0.9f, 0.6f, 0.3f, 1.0f);
				AE_GPU_ZONE_SCOPED(rawCmd, "Animation.PoseInit");

				const gpu::DeviceAddress animJobsBDAForInit = m_animationSampleJobs[frameSlot].address;

				for (std::uint32_t bi = 0; bi < animSampleBatchCount; ++bi)
				{
					const auto& batch = animSampleBatches[bi];
					if (batch.db == nullptr || !batch.db->IsAlive() || batch.dbGeneration != batch.db->GetGeneration())
					{
						continue;
					}
					const std::uint32_t nodeCount = batch.db->GetNodeCount();
					if (nodeCount == 0)
					{
						continue;
					}
					AE_VERBOSE(LogCategory::Animation,
					        "  PoseInit Batch[{}]: nodeCount={} jobCount={} bindT=0x{:x} bindR=0x{:x} bindS=0x{:x}",
					        bi,
					        nodeCount,
					        batch.count,
					        batch.db->GetBindTranslationsAddr(),
					        batch.db->GetBindRotationsAddr(),
					        batch.db->GetBindScalesAddr());
					if (nodeCount == 0)
					{
						continue;
					}

					const AnimationContracts::PoseInitPush initPc{
					        .bindTranslationsAddr = batch.db->GetBindTranslationsAddr(),
					        .bindRotationsAddr = batch.db->GetBindRotationsAddr(),
					        .bindScalesAddr = batch.db->GetBindScalesAddr(),
					        .animatorJobsAddr = animJobsBDAForInit + static_cast<gpu::DeviceSize>(batch.startJob) * sizeof(AnimationContracts::AnimatorSampleJob),
					        .sampledPosesAddr = currSampledPosesAddr,
					        .jobCount = batch.count,
					        .nodeCountPerJob = nodeCount,
					};
					cmdList.PushDataRaw(0, std::span(reinterpret_cast<const std::byte*>(&initPc), sizeof(initPc)));

					const std::uint32_t groupsX = (batch.count + 7u) / 8u;
					const std::uint32_t groupsY = (nodeCount + 7u) / 8u;
					cmdList.Dispatch(groupsX, groupsY, 1);
				}

				cmdList.PipelineMemoryBarrier(gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageWrite, gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageRead | gpu::AccessFlags::ShaderStorageWrite);

				cmdList.EndDebugLabel();
			}

			AE_PROFILE_ZONE();

			if (((m_debugAnimPassMask & 2u) != 0u) && m_sharedPipelines != nullptr && m_sharedPipelines->animSample.IsValid() && sampleJobsThisFrame > 0)
			{
				const auto animSamplePipe = gpu::ResourceRegistry::ResolvePipeline(m_sharedPipelines->animSample);
				cmdList.BindComputePipeline(animSamplePipe.state);
				cmdList.BeginDebugLabel("Animation.SampleClips", 0.9f, 0.6f, 0.3f, 1.0f);

				const AnimationContracts::AnimationSamplePush animPc{
				        .animDbClipsAddr = 0,
				        .animDbChannelsAddr = 0,
				        .animDbTimesAddr = 0,
				        .animDbValuesAddr = 0,
				        .bindTranslationsAddr = 0,
				        .bindRotationsAddr = 0,
				        .bindScalesAddr = 0,
				        .animatorJobsAddr = m_animationSampleJobs[frameSlot].address,
				        .sampledPosesAddr = currSampledPosesAddr,
				        .jobCount = sampleJobsThisFrame,
				        .clipCount = 0,
				};
				cmdList.PushDataRaw(0, std::span(reinterpret_cast<const std::byte*>(&animPc), sizeof(animPc)));
				{
					AE_GPU_ZONE_SCOPED(rawCmd, "Animation.SampleClips");
					const std::uint32_t groups = (sampleJobsThisFrame + 63u) / 64u;
					cmdList.Dispatch(groups, 1, 1);
				}

				cmdList.EndDebugLabel();

				cmdList.PipelineMemoryBarrier(gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageWrite, gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageRead);
			}

			m_animationSampleJobCount = 0;
		}

		if (skinJobCount > 0 && m_debugLogSkinJobsFramesLeft > 0)
		{
			--m_debugLogSkinJobsFramesLeft;
			AE_VERBOSE(LogCategory::Animation, "RenderQueue SkinJob dump (frame {}, {} jobs, {} sampleJobs, {} anim batches, {} skin batches):", frameIndex, skinJobCount, sampleJobsThisFrame, animSampleBatchCount, skinPaletteBatchCount);
			AE_VERBOSE(LogCategory::Animation, "  dstPaletteAddr=0x{:x}", currSkinPaletteAddr);
			const AnimationDatabase* logDb = (skinPaletteBatchCount > 0) ? skinPaletteBatches[0].db : nullptr;
			AE_VERBOSE(LogCategory::Animation,
			        "  nodeParentsAddr=0x{:x}  skinMetasAddr=0x{:x}  skinJointsAddr=0x{:x}  skinInverseBindsAddr=0x{:x}",
			        logDb ? logDb->GetNodeParentsAddr() : 0,
			        logDb ? logDb->GetSkinMetasAddr() : 0,
			        logDb ? logDb->GetSkinJointsAddr() : 0,
			        logDb ? logDb->GetSkinInverseBindsAddr() : 0);
			const std::uint32_t logLimit = std::min(skinJobCount, 8u);
			for (std::uint32_t ji = 0; ji < logLimit; ++ji)
			{
				const AnimationContracts::SkinCopyJob& sj = m_skinCopyJobsMapped[animJobBase + ji];
				AE_VERBOSE(LogCategory::Animation, "  Job[{}]: dstOff={} joints={} skin={} nodes={} sampledAddr=0x{:x}", ji, sj.dstPaletteOffset, sj.jointCount, sj.skinIndex, sj.nodeCount, sj.sampledPosesAddr);
			}
			for (std::uint32_t ji = 0; ji < std::min(sampleJobsThisFrame, logLimit); ++ji)
			{
				const AnimationContracts::AnimatorSampleJob& aj = m_animationSampleJobsMapped[animJobBase + ji];
				AE_VERBOSE(LogCategory::Animation, "  SampleJob[{}]: clip={} time={:.3f} poseOff={} nodeCount={}", ji, aj.animClipIndex, aj.animTime, aj.nodePoseOffset, aj.nodeCount);
			}

			if (logDb && sampleJobsThisFrame > 0)
			{
				const AnimationContracts::AnimatorSampleJob& aj = m_animationSampleJobsMapped[animJobBase];
				const auto& bindT = logDb->GetBindTranslations();
				const auto& bindR = logDb->GetBindRotations();
				const auto& bindS = logDb->GetBindScales();
				const auto& parents = logDb->GetNodeParents();
				AE_VERBOSE(LogCategory::Animation, "  === BIND POSE DUMP (nodeCount={}) ===", aj.nodeCount);
				const std::uint32_t dumpLimit = std::min(aj.nodeCount, 10u);
				for (std::uint32_t n = 0; n < dumpLimit; ++n)
				{
					const auto& t = bindT[n];
					const auto& r = bindR[n];
					const auto& s = bindS[n];
					AE_VERBOSE(LogCategory::Animation, "    Node[{}]: T=[{:.2f},{:.2f},{:.2f}] R=[{:.3f},{:.3f},{:.3f},{:.3f}] S=[{:.2f},{:.2f},{:.2f}] parent={}", n, t.x, t.y, t.z, r.x, r.y, r.z, r.w, s.x, s.y, s.z, parents[n]);
				}
			}
		}

		if (((m_debugAnimPassMask & 4u) != 0u) && sampleJobsThisFrame > 0 && !m_debugDisableAnimation && m_sharedPipelines->nodeFlatten.IsValid())
		{
			const auto nodeFlattenPipe = gpu::ResourceRegistry::ResolvePipeline(m_sharedPipelines->nodeFlatten);
			AE_PROFILE_ZONE();
			AE_VERBOSE(LogCategory::Animation, "NodeFlatten: {} batches, {} sampleJobs", animSampleBatchCount, sampleJobsThisFrame);

			cmdList.BindComputePipeline(nodeFlattenPipe.state);
			cmdList.BeginDebugLabel("Animation.NodeFlatten", 0.3f, 0.8f, 0.6f, 1.0f);
			AE_GPU_ZONE_SCOPED(rawCmd, "Animation.NodeFlatten");

			const gpu::DeviceAddress animJobsBDA = m_animationSampleJobs[frameSlot].address;

			for (std::uint32_t bi = 0; bi < animSampleBatchCount; ++bi)
			{
				const auto& batch = animSampleBatches[bi];
				if (batch.db == nullptr || !batch.db->IsAlive() || batch.dbGeneration != batch.db->GetGeneration())
				{
					continue;
				}
				const gpu::DeviceAddress depthAddr = batch.db->GetDepthRangesAddr();
				if (depthAddr == 0)
				{
					continue;
				}
				const std::uint32_t depthCount = batch.db->GetDepthCount();
				AE_VERBOSE(LogCategory::Animation, "  Batch[{}]: depthCount={} nodeParentsAddr=0x{:x} depthSortedNodesAddr=0x{:x}", bi, depthCount, batch.db->GetNodeParentsAddr(), batch.db->GetDepthSortedNodesAddr());
				if (depthCount == 0)
				{
					continue;
				}

				for (std::uint32_t di = 0; di < depthCount; ++di)
				{
					const AnimationDatabase::DepthRange& range = batch.db->GetDepthRange(di);
					if (range.count == 0)
					{
						continue;
					}

					const AnimationContracts::NodeFlattenPush flattenPc{
					        .sampledPosesAddr = currSampledPosesAddr,
					        .nodeParentsAddr = batch.db->GetNodeParentsAddr(),
					        .globalTransformsAddr = currNodeGlobalTransformsAddr,
					        .depthSortedNodesAddr = batch.db->GetDepthSortedNodesAddr(),
					        .animatorJobsAddr = animJobsBDA,
					        .depthOffset = range.startIndex,
					        .nodeCount = range.count,
					        .batchStartJob = batch.startJob,
					        .batchJobCount = batch.count,
					};
					cmdList.PushDataRaw(0, std::span<const std::byte>(reinterpret_cast<const std::byte*>(&flattenPc), sizeof(flattenPc)));

					const std::uint32_t totalWork = batch.count * range.count;
					const std::uint32_t groups = (totalWork + 63u) / 64u;
					cmdList.Dispatch(groups, 1, 1);

					// dispatch must be visible to the next level's reads.
					if (di + 1 < depthCount)
					{
						cmdList.PipelineMemoryBarrier(gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageWrite, gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageRead);
					}
				}
			}
			cmdList.EndDebugLabel();

			cmdList.PipelineMemoryBarrier(gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageWrite, gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageRead);
		}

		if (((m_debugAnimPassMask & 8u) != 0u) && skinJobCount > 0 && !m_debugDisableAnimation)
		{
			AE_PROFILE_ZONE();

			const auto skinPipe = gpu::ResourceRegistry::ResolvePipeline(m_sharedPipelines->skinCopy);
			cmdList.BindComputePipeline(skinPipe.state);
			cmdList.BeginDebugLabel("Animation.BuildSkinPalette", 0.8f, 0.35f, 0.9f, 1.0f);

			for (std::uint32_t bi = 0; bi < skinPaletteBatchCount; ++bi)
			{
				const auto& batch = skinPaletteBatches[bi];
				if (batch.db == nullptr || !batch.db->IsAlive() || batch.dbGeneration != batch.db->GetGeneration())
				{
					continue;
				}
				const std::uint64_t skinMetasAddr = batch.db->GetSkinMetasAddr();
				if (skinMetasAddr == 0)
				{
					continue;
				}
				const AnimationContracts::SkinPalettePush skinPc{
				        .jobsAddr = m_skinCopyJobs[frameSlot].address + static_cast<gpu::DeviceSize>(batch.startJob) * sizeof(AnimationContracts::SkinCopyJob),
				        .dstPaletteAddr = currSkinPaletteAddr,
				        .globalTransformsAddr = currNodeGlobalTransformsAddr,
				        .skinMetasAddr = batch.db->GetSkinMetasAddr(),
				        .skinJointsAddr = batch.db->GetSkinJointsAddr(),
				        .skinInverseBindsAddr = batch.db->GetSkinInverseBindsAddr(),
				        .jobCount = batch.count,
				};
				cmdList.PushDataRaw(0, std::span<const std::byte>(reinterpret_cast<const std::byte*>(&skinPc), sizeof(skinPc)));
				{
					AE_GPU_ZONE_SCOPED(rawCmd, "Animation.BuildSkinPalette");
					const std::uint32_t groups = (batch.count + 63u) / 64u;
					cmdList.Dispatch(groups, 1, 1);
				}
			}

			cmdList.EndDebugLabel();

			cmdList.PipelineMemoryBarrier(gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageWrite, gpu::PipelineStage::AllCommands, gpu::AccessFlags::ShaderStorageRead);
		}
		else if (sampleJobsThisFrame > 0 && m_debugDisableAnimation)
		{
			AE_WARN(LogCategory::Animation, "Animation dispatch DISABLED by debug flag ({} sampleJobs, {} skinJobs skipped)", sampleJobsThisFrame, skinJobCount);
		}

		const std::uint32_t totalDraws = globalDrawIdx;
		if (totalDraws == 0)
		{
			return;
		}

		const gpu::DeviceSize inputCmdOffset = 0;
		const gpu::DeviceSize batchDescOffset = 0;

		// The multi-frustum cull writes kCullMultiFrustumCount independent output regions of
		// cascadeStride each, so the indirect buffer must hold at least maxDraws *
		// kCullMultiFrustumCount commands or the shader writes past its end. The
		// kCullMultiFrustumCount frame constant BDAs come from SetMultiCullFrameAddrs.
		if (static_cast<std::uint64_t>(m_outputDrawCapacity) >= static_cast<std::uint64_t>(m_maxDraws) * kCullMultiFrustumCount)
		{
			const gpu::DeviceSize outputCmdOffset = 0;
			const gpu::DeviceSize cascadeStride = static_cast<gpu::DeviceSize>(m_maxDraws) * sizeof(gpu::DrawIndexedIndirectCommand);

			const CullContracts::MultiPushConstants multiPc{
			        .frameAddrs = {m_multiFrameAddrs[0], m_multiFrameAddrs[1], m_multiFrameAddrs[2]},
			        .instanceDataAddr = prepared.instanceDataAddr,
			        .inputCmdAddr = m_cullInput[frameSlot].address + inputCmdOffset,
			        .outputCmdAddr = m_outputIndirect[frameSlot].address + outputCmdOffset,
			        .batchDescAddr = m_batchDesc[frameSlot].address + batchDescOffset,
			        .totalDrawCount = totalDraws,
			        .outputCascadeStride = static_cast<std::uint32_t>(cascadeStride),
			        .debugFlags = m_debugForceVisible ? CullContracts::kDebugForceVisibleBit : 0u,
			};

			{
				AE_PROFILE_ZONE();
				cmdList.BeginDebugLabel("CullPass.cullDrawsMulti", 0.4f, 0.8f, 0.4f, 1.0f);
				cmdList.BindComputePipeline(computePipeline);
				cmdList.PushDataRaw(0, std::span(reinterpret_cast<const std::byte*>(&multiPc), sizeof(multiPc)));
				{
					AE_GPU_ZONE_SCOPED(rawCmd, "CullPass.cullDrawsMulti");
					const std::uint32_t groups = (totalDraws + 63u) / 64u;
					cmdList.Dispatch(groups, 1, 1);
				}
				cmdList.EndDebugLabel();
			}
		}
		else
		{
			const gpu::DeviceSize outputCmdOffset = 0;
			const CullContracts::PushConstants pc{
			        .frameAddr = frameAddr,
			        .instanceDataAddr = prepared.instanceDataAddr,
			        .inputCmdAddr = m_cullInput[frameSlot].address + inputCmdOffset,
			        .outputCmdAddr = m_outputIndirect[frameSlot].address + outputCmdOffset,
			        .batchDescAddr = m_batchDesc[frameSlot].address + batchDescOffset,
			        .batchCountAddr = 0,
			        .totalDrawCount = totalDraws,
			        .debugFlags = m_debugForceVisible ? CullContracts::kDebugForceVisibleBit : 0u,
			};

			{
				AE_PROFILE_ZONE();
				cmdList.BeginDebugLabel("CullPass.cullDraws", 0.4f, 0.8f, 0.4f, 1.0f);
				cmdList.BindComputePipeline(computePipeline);
				cmdList.PushDataRaw(0, std::span(reinterpret_cast<const std::byte*>(&pc), sizeof(pc)));
				{
					AE_GPU_ZONE_SCOPED(rawCmd, "CullPass.cullDraws");
					const std::uint32_t groups = (totalDraws + 63u) / 64u;
					cmdList.Dispatch(groups, 1, 1);
				}
				cmdList.EndDebugLabel();
			}
		}

		cmdList.PipelineMemoryBarrier(gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageWrite, gpu::PipelineStage::AllCommands, gpu::AccessFlags::IndirectCommandRead);

#ifdef TRACY_ENABLE
		{
			AE_PROFILE_PLOT("Animation/SampleJobs", static_cast<int64_t>(sampleJobsThisFrame));
			AE_PROFILE_PLOT("Animation/SkinCopyJobs", static_cast<int64_t>(skinJobCount));
			AE_PROFILE_PLOT("RenderQueue/TotalDraws", static_cast<int64_t>(totalDraws));
		}
#endif
	}

	void RenderQueue::FlushDrawPush(gpu::CommandList& cmd, std::uint32_t frameIndex, const DrawContracts::LightingAddresses& lighting, const GraphicsPipeline* overridePipeline, std::uint32_t cascadeOffset, const gpu::CullMode* cullModeOverride)
	{
		const PreparedFrame& prepared = m_preparedFrames[frameIndex % kFramesInFlight];
		FlushDrawImpl(cmd, frameIndex, prepared.frameAddr, &lighting, overridePipeline, cascadeOffset, cullModeOverride, "RenderQueue.FlushDraw", 0.85f, 0.60f, 0.18f);
	}

	void RenderQueue::FlushDrawWithFrameAddr(gpu::CommandList& cmd,
	        std::uint32_t frameIndex,
	        const DrawContracts::LightingAddresses* lighting,
	        const gpu::DeviceAddress overrideFrameAddr,
	        const GraphicsPipeline* overridePipeline,
	        std::uint32_t cascadeOffset,
	        const gpu::CullMode* cullModeOverride,
	        bool wireframe)
	{
		FlushDrawImpl(cmd, frameIndex, overrideFrameAddr, lighting, overridePipeline, cascadeOffset, cullModeOverride, "RenderQueue.FlushDrawWithAddr", 0.85f, 0.40f, 0.60f, false, wireframe);
	}

	void RenderQueue::FlushScenePrepass(gpu::CommandList& cmd, std::uint32_t frameIndex, gpu::DeviceAddress frameAddr, const GraphicsPipeline* fallback, const gpu::CullMode* cullModeOverride)
	{
		FlushDrawImpl(cmd, frameIndex, frameAddr, nullptr, fallback, 0, cullModeOverride, "RenderQueue.ScenePrepass", 0.85f, 0.40f, 0.60f, true);
	}

	void RenderQueue::FlushDrawImpl(gpu::CommandList& cmd,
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
	        bool scenePrepass,
	        bool wireframe)
	{
		AE_PROFILE_ZONE();
		if (!cmd.IsValid())
		{
			return;
		}
		const PreparedFrame& prepared = m_preparedFrames[frameIndex % kFramesInFlight];
		if (prepared.batchRenderInfos.empty())
		{
			return;
		}

		cmd.BeginDebugLabel(debugLabel, r, g, b, 1.0f);

		const DrawContracts::PushConstants sharedPc{
		        .frameAddr = frameAddr,
		        .instanceDataAddr = prepared.instanceDataAddr,
		        .skinPaletteAddr = prepared.skinPaletteAddr,
		        .lightDataAddr = lighting ? lighting->lightDataAddr : gpu::DeviceAddress{0},
		        .tileHeadersAddr = lighting ? lighting->tileHeadersAddr : gpu::DeviceAddress{0},
		        .tileLightIndicesAddr = lighting ? lighting->tileLightIndicesAddr : gpu::DeviceAddress{0},		};
		AE_VERBOSE(LogCategory::Render, "FlushDraw: frameAddr=0x{:x}, instanceDataAddr=0x{:x}, skinPaletteAddr=0x{:x}, batches={}", frameAddr, prepared.instanceDataAddr, prepared.skinPaletteAddr, prepared.batchRenderInfos.size());

		const GraphicsPipeline* lastPipeline = nullptr;
		gpu::BufferHandle lastIndexBuffer{};
		gpu::DeviceSize lastIndexOffset = ~0ull;

		for (const auto& batch: prepared.batchRenderInfos)
		{
			const GraphicsPipeline* activePipeline = scenePrepass ? SelectScenePrepassPipeline(batch.pipeline, overridePipeline, batch.blended) : overridePipeline != nullptr ? overridePipeline : batch.pipeline;
			if (scenePrepass && activePipeline == nullptr)
			{
				continue;
			}

			if (activePipeline != nullptr && activePipeline != lastPipeline)
			{
				cmd.BindPipeline(activePipeline->GetPipeline());
				if (cullModeOverride != nullptr)
				{
					cmd.SetCullMode(*cullModeOverride);
				}
				if (wireframe)
				{
					cmd.SetPolygonMode(gpu::PolygonMode::Line);
				}
				lastPipeline = activePipeline;
			}

			if (activePipeline != nullptr)
			{
				cmd.PushDataRaw(0, gpu::AsPushConstantBytes(sharedPc));
			}

			if (batch.mesh != nullptr && batch.mesh->IsAlive() && batch.mesh->IsValid() && batch.mesh->GetGeneration() == batch.meshGeneration && batch.mesh->GetIndexBuffer().IsValid())
			{
				const gpu::BufferHandle indexBufferHandle = batch.mesh->GetIndexBuffer();
				const gpu::DeviceSize indexOffset = batch.mesh->GetIndexByteOffset();
				if (indexBufferHandle != lastIndexBuffer || indexOffset != lastIndexOffset)
				{
					cmd.BindIndexBuffer(indexBufferHandle, indexOffset);
					lastIndexBuffer = indexBufferHandle;
					lastIndexOffset = indexOffset;
				}
			}

			if (m_debugBypassIndirect)
			{
				const std::uint32_t indexCount = (batch.mesh != nullptr && batch.mesh->IsAlive() && batch.mesh->IsValid() && batch.mesh->GetGeneration() == batch.meshGeneration) ? batch.mesh->GetIndexCount() : 0u;
				for (std::uint32_t local = 0; local < batch.drawCount; ++local)
				{
					cmd.DrawIndexed(indexCount, 1u, 0u, 0, batch.outputStart + local);
				}
			}
			else
			{
				cmd.DrawIndexedIndirect(gpu::ResourceRegistry::ResolveBufferVkHandle(prepared.indirectHandle),
				        static_cast<gpu::DeviceSize>(prepared.drawBase + cascadeOffset + batch.outputStart) * sizeof(gpu::DrawIndexedIndirectCommand),
				        batch.drawCount,
				        sizeof(gpu::DrawIndexedIndirectCommand));
			}
		}

		cmd.EndDebugLabel();
	}

	void RenderQueue::Clear(std::uint32_t slot)
	{
		const auto idx = slot % kFramesInFlight;
		std::unique_lock lock(m_slotMutexes[idx]);
		while (!m_slotConsumed[idx])
		{
			if (m_slotCv[idx].wait_for(lock, std::chrono::seconds(2), [this, idx] { return m_slotConsumed[idx]; }))
			{
				break;
			}
			AE_WARN(LogCategory::Render, "RenderQueue::Clear({}): waiting for '{}' slot {} to be consumed. The cull pass for this queue may have been skipped or disabled.", slot, m_debugName, idx);
		}
		m_slotConsumed[idx] = false;
		m_commandSlots[idx].clear();
		m_slotHasAnimatedDraws[idx] = false;
	}

	void RenderQueue::DiscardPending(std::uint32_t slot)
	{
		const auto idx = slot % kFramesInFlight;
		{
			const std::lock_guard lock(m_slotMutexes[idx]);
			m_commandSlots[idx].clear();
			m_slotHasAnimatedDraws[idx] = false;
			m_slotConsumed[idx] = true;
		}
		m_slotCv[idx].notify_one();
	}

	void RenderQueue::DiscardAllPending()
	{
		for (std::uint32_t i = 0; i < kFramesInFlight; ++i)
		{
			DiscardPending(i);
		}
	}

	bool RenderQueue::IsEmpty(std::uint32_t slot) const
	{
		return m_commandSlots[slot % kFramesInFlight].empty();
	}

	void RenderQueueSharedPipelines::Initialize(gpu::Device device)
	{
		skinCopy = gpu::ResourceRegistry::CreateComputePipeline(device,
		        gpu::ComputePipelineDesc{
		                .shaderVfsPath = "shaders://skin_palette_build.spv",
		                .shaderEntry = "main",
		                .debugName = "Animation.BuildSkinPalette",
		        });
		if (!skinCopy.IsValid())
		{
			Throw(AetherError::Vulkan(0, "RenderQueueSharedPipelines: failed to create skin copy compute pipeline."));
		}

		animSample = gpu::ResourceRegistry::CreateComputePipeline(device,
		        gpu::ComputePipelineDesc{
		                .shaderVfsPath = "shaders://animation_sample.spv",
		                .shaderEntry = "main",
		                .debugName = "Animation.SampleClips",
		        });
		if (!animSample.IsValid())
		{
			Throw(AetherError::Vulkan(0, "RenderQueueSharedPipelines: failed to create animation sample compute pipeline."));
		}

		poseInit = gpu::ResourceRegistry::CreateComputePipeline(device,
		        gpu::ComputePipelineDesc{
		                .shaderVfsPath = "shaders://pose_init.spv",
		                .shaderEntry = "main",
		                .debugName = "Animation.PoseInit",
		        });
		if (!poseInit.IsValid())
		{
			Throw(AetherError::Vulkan(0, "RenderQueueSharedPipelines: failed to create pose init compute pipeline."));
		}

		nodeFlatten = gpu::ResourceRegistry::CreateComputePipeline(device,
		        gpu::ComputePipelineDesc{
		                .shaderVfsPath = "shaders://node_flatten.spv",
		                .shaderEntry = "main",
		                .debugName = "Animation.NodeFlatten",
		        });
		if (!nodeFlatten.IsValid())
		{
			Throw(AetherError::Vulkan(0, "RenderQueueSharedPipelines: failed to create nodeFlatten compute pipeline."));
		}
	}

	void RenderQueueSharedPipelines::Shutdown()
	{
		if (skinCopy.IsValid())
		{
			gpu::ResourceRegistry::Destroy(skinCopy);
			skinCopy = {};
		}
		if (animSample.IsValid())
		{
			gpu::ResourceRegistry::Destroy(animSample);
			animSample = {};
		}
		if (nodeFlatten.IsValid())
		{
			gpu::ResourceRegistry::Destroy(nodeFlatten);
			nodeFlatten = {};
		}
		if (poseInit.IsValid())
		{
			gpu::ResourceRegistry::Destroy(poseInit);
			poseInit = {};
		}
	}
} // namespace aether
