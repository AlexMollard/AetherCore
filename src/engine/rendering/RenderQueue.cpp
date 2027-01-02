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
		constexpr gpu::BufferUsage kSsboFlags = gpu::BufferUsage::Storage | gpu::BufferUsage::ShaderDeviceAddress;
	}

	void SortDraws(std::span<const DrawCommand> draws, std::vector<DrawSortKey>& out)
	{
		out.clear();
		out.reserve(draws.size());
		for (const DrawCommand& draw: draws)
		{
			DrawSortKey key{.index = static_cast<std::uint32_t>(out.size())};
			if (draw.sky)
			{
				key.order = draw.skyOrder;
			}
			else
			{
				// Transparent geometry draws after everything opaque. It does not write
				// depth, so anything opaque submitted after it would pass the depth test
				// and paint straight over it - the blend would be undone by the very
				// surface it was meant to show through.
				key.group = draw.blended ? 3u : draw.ink ? 2u : 1u;
				// Transparent surfaces composite in the order they are drawn, so two of
				// them overlapping only reads correctly if the far one goes down first.
				// Opaque geometry does not need this - the depth test resolves it however
				// it is ordered - and sorting it by depth would break the batching,
				// so only the blended group pays for it. The bits of a float that is not
				// negative order as the float does.
				key.order = draw.blended ? ~std::bit_cast<std::uint32_t>(std::max(draw.viewDepthSq, 0.0f)) : 0u;
				// Within each group the order stays by pipeline then mesh, which is what
				// keeps state changes down.
				key.pipeline = reinterpret_cast<std::uintptr_t>(draw.pipeline);
				key.mesh = reinterpret_cast<std::uintptr_t>(draw.mesh);
			}
			out.push_back(key);
		}
		std::ranges::sort(out);
	}

	RenderQueue::MappedPerFrame RenderQueue::CreateMapped(std::uint64_t size, const char* name)
	{
		const auto handle = gpu::ResourceRegistry::CreateMappedBuffer(gpu::MappedBufferDesc{.size = size, .usage = kSsboFlags, .memoryUsage = gpu::MappedMemoryUsage::CpuToGpu, .debugName = name});
		if (!handle.IsValid())
		{
			return {};
		}
		const auto view = gpu::ResourceRegistry::ResolveMappedBuffer(handle);
		return {.handle = handle, .mapped = view.mappedPtr, .address = view.deviceAddress};
	}

	void RenderQueue::Initialize(SkinningPool& skinning, const RenderQueueConfig& config)
	{
		m_skinning = &skinning;
		m_multiFrustumCull = config.cullRegions == kCullMultiFrustumCount;
		m_debugName = config.debugName != nullptr ? config.debugName : "RenderQueue";
		m_slotConsumed.fill(true);
		AE_INFO(LogCategory::Render, "RenderQueue::Initialize({}): room for {} draws and {} batches to start with", m_debugName, config.maxDraws, config.maxBatches);
		for (std::uint32_t slot = 0; slot < kFramesInFlight; ++slot)
		{
			GrowDrawBuffers(slot, config.maxDraws, config.cullRegions);
			GrowBatchBuffer(slot, config.maxBatches);
			if (m_drawCapacity[slot] != config.maxDraws || m_batchCapacity[slot] != config.maxBatches)
			{
				Throw(AetherError::Engine("RenderQueue: creating the draw buffers failed"));
			}
		}
	}

	void RenderQueue::GrowBatchBuffer(const std::uint32_t frameSlot, const std::uint32_t newCapacity)
	{
		const MappedPerFrame grown = CreateMapped(static_cast<std::uint64_t>(newCapacity) * sizeof(CullContracts::Batch), "RenderQueue.BatchDesc");
		if (!grown.handle.IsValid())
		{
			// Capacity stays where it was; the prepare loop's overflow branch degrades
			// gracefully instead of asserting.
			AE_WARN(LogCategory::Render, "RenderQueue({}): growing slot {} batch capacity to {} failed - keeping {}.", m_debugName, frameSlot, newCapacity, m_batchCapacity[frameSlot]);
			return;
		}
		if (m_batchDesc[frameSlot].handle.IsValid())
		{
			gpu::ResourceRegistry::Destroy(m_batchDesc[frameSlot].handle);
			AE_INFO(LogCategory::Render, "RenderQueue({}): slot {} batch capacity grown to {}.", m_debugName, frameSlot, newCapacity);
		}
		m_batchDesc[frameSlot] = grown;
		m_batchCapacity[frameSlot] = newCapacity;
	}

	void RenderQueue::GrowDrawBuffers(const std::uint32_t frameSlot, const std::uint32_t newCapacity, const std::uint32_t newRegions)
	{
		const MappedPerFrame instances = CreateMapped(static_cast<std::uint64_t>(newCapacity) * sizeof(DrawContracts::InstanceData), "RenderQueue.InstanceData");
		const MappedPerFrame cullInput = CreateMapped(static_cast<std::uint64_t>(newCapacity) * sizeof(CullContracts::DrawInput), "RenderQueue.CullInput");
		const auto indirect = gpu::ResourceRegistry::CreateBuffer(gpu::BufferDesc{
		        .size = static_cast<gpu::DeviceSize>(newCapacity) * newRegions * sizeof(gpu::DrawIndexedIndirectCommand),
		        .usage = gpu::BufferUsage::Indirect | gpu::BufferUsage::Storage | gpu::BufferUsage::ShaderDeviceAddress | gpu::BufferUsage::TransferDst,
		        .debugName = "RenderQueue.IndirectOutput",
		});
		const auto release = [](gpu::BufferHandle handle)
		{
			if (handle.IsValid())
			{
				gpu::ResourceRegistry::Destroy(handle);
			}
		};
		if (!instances.handle.IsValid() || !cullInput.handle.IsValid() || !indirect.IsValid())
		{
			release(instances.handle);
			release(cullInput.handle);
			release(indirect);
			if (!m_drawOverflowWarned)
			{
				m_drawOverflowWarned = true;
				AE_WARN(LogCategory::Render, "RenderQueue({}): no memory for {} draws in {} views - what does not fit is left out.", m_debugName, newCapacity, newRegions);
			}
			return;
		}
		if (m_drawCapacity[frameSlot] != 0)
		{
			AE_INFO(LogCategory::Render, "RenderQueue({}): slot {} grown to {} draws for {} views.", m_debugName, frameSlot, newCapacity, newRegions);
		}
		release(m_instanceData[frameSlot].handle);
		release(m_cullInput[frameSlot].handle);
		release(m_outputIndirect[frameSlot].handle);
		m_instanceData[frameSlot] = instances;
		m_cullInput[frameSlot] = cullInput;
		m_outputIndirect[frameSlot] = {.handle = indirect, .address = gpu::ResourceRegistry::ResolveBuffer(indirect).deviceAddress};
		m_drawCapacity[frameSlot] = newCapacity;
		m_regionCapacity[frameSlot] = newRegions;
	}

	void RenderQueue::Shutdown()
	{
		m_skinning = nullptr;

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
		DestroyAll(m_outputIndirect);

		for (PreparedFrame& prepared: m_preparedFrames)
		{
			prepared.Reset();
		}

		m_drawCapacity.fill(0u);
		m_regionCapacity.fill(0u);
		m_batchCapacity.fill(0u);
		m_batchOverflowWarned = false;
		m_drawOverflowWarned = false;
		m_sortScratch = {};
		m_keyScratch = {};
	}

	void RenderQueue::Submit(const DrawCommand& cmd)
	{
		const std::lock_guard lock(m_slotMutexes[m_writeSlot]);
		m_looseDraws[m_writeSlot].push_back(static_cast<std::uint32_t>(m_commandSlots[m_writeSlot].size()));
		m_commandSlots[m_writeSlot].push_back(cmd);
	}

	void RenderQueue::SubmitMany(bool leased, const std::function<void(std::vector<DrawCommand>&)>& append)
	{
		const std::lock_guard lock(m_slotMutexes[m_writeSlot]);
		auto& commands = m_commandSlots[m_writeSlot];
		auto first = static_cast<std::uint32_t>(commands.size());
		append(commands);
		for (; !leased && first < commands.size(); ++first)
		{
			m_looseDraws[m_writeSlot].push_back(first);
		}
	}

	void RenderQueue::ForEachPendingDraw(std::uint32_t slot, const std::function<void(const DrawCommand&)>& visitor)
	{
		const auto idx = slot % kFramesInFlight;
		const std::lock_guard lock(m_slotMutexes[idx]);
		for (const std::uint32_t draw: m_looseDraws[idx])
		{
			visitor(m_commandSlots[idx][draw]);
		}
	}

	void RenderQueue::PrepareAndDispatch(gpu::CommandList& cmdList, gpu::DeviceAddress frameAddr, gpu::PipelineView computePipeline, std::uint32_t frameIndex)
	{
		AE_PROFILE_ZONE();
		const gpu::CommandBuffer rawCmd = cmdList.GetCommandBuffer();
		const auto frameSlot = frameIndex % kFramesInFlight;
		// Move the commands out of the slot under the lock, so the game thread can refill it while
		// this works. The slot gets the list back empty, to keep its memory.
		std::vector<DrawCommand> commands;
		{
			const std::lock_guard lock(m_slotMutexes[frameSlot]);
			commands = std::move(m_commandSlots[frameSlot]);
			m_commandSlots[frameSlot].clear();
			m_looseDraws[frameSlot].clear();
			m_slotConsumed[frameSlot] = true;
		}
		m_slotCv[frameSlot].notify_one();
		struct ReturnMemory
		{
			RenderQueue& queue;
			std::vector<DrawCommand>& commands;
			std::uint32_t slot;
			~ReturnMemory()
			{
				commands.clear();
				const std::lock_guard lock(queue.m_slotMutexes[slot]);
				if (queue.m_commandSlots[slot].capacity() == 0)
				{
					queue.m_commandSlots[slot] = std::move(commands);
				}
			}
		} returnMemory{*this, commands, frameSlot};
		PreparedFrame& prepared = m_preparedFrames[frameSlot];
		prepared.Reset();
		if (commands.empty())
		{
			return;
		}
		m_skinning->Dispatch(cmdList, frameSlot);

		const auto submittedDraws = static_cast<std::uint32_t>(commands.size());
		const std::array ownView{frameAddr};
		const std::span<const gpu::DeviceAddress> views = m_cullViews.empty() ? std::span<const gpu::DeviceAddress>(ownView) : std::span<const gpu::DeviceAddress>(m_cullViews);
		const auto regions = static_cast<std::uint32_t>(views.size());
		if (submittedDraws > m_drawCapacity[frameSlot] || regions > m_regionCapacity[frameSlot])
		{
			GrowDrawBuffers(frameSlot, std::max(m_drawCapacity[frameSlot], std::bit_ceil(submittedDraws)), std::max(m_regionCapacity[frameSlot], regions));
			if (regions > m_regionCapacity[frameSlot])
			{
				return; // no memory for every view's commands; growing has logged it
			}
		}
		SortDraws(commands, m_sortScratch);
		if (submittedDraws > m_drawCapacity[frameSlot])
		{
			// A draw-list overflow must not kill the editor (this runs on the render
			// thread inside the frame): drop the tail. The sorted order
			// puts opaque pipeline/mesh groups first, so the dropped tail is mostly
			// far transparent geometry - degraded, not broken.
			m_sortScratch.resize(m_drawCapacity[frameSlot]);
		}

		// Pre-count the (pipeline, mesh) runs this exact draw order produces and grow the
		// slot's BatchDesc buffer up front, so a streamed scene raises its own capacity
		// instead of tripping an assert. The blended half of the list is depth-sorted, so
		// its runs are per-draw - the reason batch counts outrun unique-mesh counts.
		m_keyScratch.clear();
		m_keyScratch.reserve(m_sortScratch.size());
		for (const DrawSortKey& key: m_sortScratch)
		{
			const DrawCommand& dc = commands[key.index];
			m_keyScratch.push_back(render_queue_batching::DrawKey{.blended = dc.blended, .pipeline = dc.pipeline, .mesh = dc.mesh});
		}
		const render_queue_batching::BatchRunStats runStats = render_queue_batching::CountBatchRuns(m_keyScratch.data(), m_keyScratch.data() + m_keyScratch.size());
		if (runStats.runs > m_batchCapacity[frameSlot])
		{
			GrowBatchBuffer(frameSlot, render_queue_batching::GrownBatchCapacity(m_batchCapacity[frameSlot], runStats.runs));
		}

		prepared.frameAddr = frameAddr;
		prepared.indirectHandle = m_outputIndirect[frameSlot].handle;
		prepared.instanceDataAddr = m_instanceData[frameSlot].address;
		prepared.skinPaletteAddr = m_skinning->PaletteAddress(frameSlot);
		const gpu::DeviceAddress morphWeightsAddr = m_skinning->MorphWeightsAddress(frameSlot);
		auto* const instances = static_cast<DrawContracts::InstanceData*>(m_instanceData[frameSlot].mapped);
		auto* const cullInput = static_cast<CullContracts::DrawInput*>(m_cullInput[frameSlot].mapped);
		auto* const batches = static_cast<CullContracts::Batch*>(m_batchDesc[frameSlot].mapped);

		// Neighbouring draws mostly share a database, so its check is not repeated for each.
		const AnimationDatabase* checkedDb = nullptr;
		std::uint32_t checkedGeneration = 0;
		bool checkedUsable = false;
		const auto databaseUsable = [&](const DrawCommand& dc)
		{
			if (dc.animDb != checkedDb || dc.animDbGeneration != checkedGeneration)
			{
				checkedDb = dc.animDb;
				checkedGeneration = dc.animDbGeneration;
				checkedUsable = checkedDb != nullptr && checkedDb->IsAlive() && checkedDb->IsValid() && checkedDb->GetGeneration() == checkedGeneration;
			}
			return checkedUsable;
		};

		std::uint32_t globalDrawIdx = 0;
		std::uint32_t batchIdx = 0;

		for (std::size_t i = 0; i < m_sortScratch.size();)
		{
			const DrawCommand& first = commands[m_sortScratch[i].index];
			const GraphicsPipeline* batchPipeline = first.pipeline;
			const Mesh* batchMesh = first.mesh;

			std::size_t batchEnd = i;
			while (batchEnd < m_sortScratch.size() && m_keyScratch[batchEnd].pipeline == batchPipeline && m_keyScratch[batchEnd].mesh == batchMesh)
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
					AE_WARN(LogCategory::Render,
					        "RenderQueue({}): {} batch runs needed ({} draws, {} blended) but capacity {} could not grow - dropping the tail every frame. Unique meshes: {}.",
					        m_debugName,
					        runStats.runs,
					        m_sortScratch.size(),
					        runStats.blendedDraws,
					        m_batchCapacity[frameSlot],
					        render_queue_batching::CountUniqueMeshes(m_keyScratch.data(), m_keyScratch.data() + m_keyScratch.size()));
				}
				break;
			}

			const std::uint32_t meshGeneration = batchMesh->GetGeneration();
			const std::uint32_t meshIndexCount = batchMesh->GetIndexCount();
			const gpu::DeviceAddress vertexAddress = batchMesh->GetVertexDeviceAddress();
			for (std::size_t j = i; j < batchEnd; ++j)
			{
				const DrawCommand& dc = commands[m_sortScratch[j].index];
				if (dc.meshGeneration != meshGeneration)
				{
					continue;
				}
				const bool usable = databaseUsable(dc);
				const bool skinned = usable && prepared.skinPaletteAddr != 0;
				const bool morphed = usable && morphWeightsAddr != 0 && dc.morphTargetCount != 0;

				instances[globalDrawIdx] = DrawContracts::InstanceData{
				        .model = dc.modelMatrix,
				        .materialIndex = dc.materialIndex,
				        .skinPaletteOffset = skinned ? dc.palette.offset : 0u,
				        .skinJointCount = skinned ? dc.palette.jointCount : 0u,
				        .effectParamIndex = dc.effectParamIndex,
				        .worldBoundingSphere = dc.worldBoundingSphere,
				        .vertexBufferAddr = vertexAddress,
				        .morphDeltasAddr = morphed ? dc.animDb->GetMorphDeltasAddr() : 0,
				        .morphWeightsAddr = morphed ? morphWeightsAddr + static_cast<gpu::DeviceSize>(dc.morphWeightOffset) * sizeof(float) : 0,
				        .morphDeltaOffset = dc.morphDeltaOffset,
				        .morphTargetCount = morphed ? dc.morphTargetCount : 0u,
				        .morphVertexCount = dc.morphVertexCount,
				};

				cullInput[globalDrawIdx] = CullContracts::DrawInput{
				        .indexCount = dc.lod.indexCount != 0 ? dc.lod.indexCount : meshIndexCount,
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

			batches[batchIdx] = CullContracts::Batch{.inputStart = batchOutputStart, .drawCount = batchDrawCount, .outputStart = batchOutputStart};

			prepared.batchRenderInfos.push_back(BatchRenderInfo{
			        .pipeline = batchPipeline,
			        .mesh = batchMesh,
			        .meshGeneration = meshGeneration,
			        .outputStart = batchOutputStart,
			        .drawCount = batchDrawCount,
			        .skipPrepass = first.blended || first.ink,
			});

			++batchIdx;
			i = batchEnd;
		}

		const std::uint32_t totalDraws = globalDrawIdx;
		if (totalDraws == 0)
		{
			return;
		}

		gpu::ResourceRegistry::FlushMappedBuffer(m_instanceData[frameSlot].handle, 0, static_cast<gpu::DeviceSize>(totalDraws) * sizeof(DrawContracts::InstanceData));
		gpu::ResourceRegistry::FlushMappedBuffer(m_cullInput[frameSlot].handle, 0, static_cast<gpu::DeviceSize>(totalDraws) * sizeof(CullContracts::DrawInput));
		gpu::ResourceRegistry::FlushMappedBuffer(m_batchDesc[frameSlot].handle, 0, static_cast<gpu::DeviceSize>(batchIdx) * sizeof(CullContracts::Batch));
		cmdList.PipelineMemoryBarrier(gpu::PipelineStage::Host, gpu::AccessFlags::HostWrite, gpu::PipelineStage::AllCommands, gpu::AccessFlags::ShaderStorageRead | gpu::AccessFlags::ShaderStorageWrite);

		const std::uint32_t groups = (totalDraws + 63u) / 64u;
		cmdList.BeginDebugLabel("CullPass.cullDraws", 0.4f, 0.8f, 0.4f, 1.0f);
		cmdList.BindComputePipeline(computePipeline);
		AE_GPU_ZONE_SCOPED(rawCmd, "CullPass.cullDraws");
		const std::uint32_t regionBytes = m_drawCapacity[frameSlot] * static_cast<std::uint32_t>(sizeof(gpu::DrawIndexedIndirectCommand));
		if (m_multiFrustumCull)
		{
			assert(regions == kCullMultiFrustumCount);
			const CullContracts::MultiPushConstants multiPc{
			        .frameAddrs = {views[0], views[1], views[2]},
			        .instanceDataAddr = prepared.instanceDataAddr,
			        .inputCmdAddr = m_cullInput[frameSlot].address,
			        .outputCmdAddr = m_outputIndirect[frameSlot].address,
			        .batchDescAddr = m_batchDesc[frameSlot].address,
			        .totalDrawCount = totalDraws,
			        .outputCascadeStride = regionBytes,
			        .debugFlags = m_debugForceVisible ? CullContracts::kDebugForceVisibleBit : 0u,
			        .skinPaletteAddr = prepared.skinPaletteAddr,
			};
			cmdList.PushDataRaw(0, std::span(reinterpret_cast<const std::byte*>(&multiPc), sizeof(multiPc)));
			cmdList.Dispatch(groups, 1, 1);
		}
		else
		{
			CullContracts::PushConstants pc{
			        .instanceDataAddr = prepared.instanceDataAddr,
			        .inputCmdAddr = m_cullInput[frameSlot].address,
			        .outputCmdAddr = m_outputIndirect[frameSlot].address,
			        .batchDescAddr = m_batchDesc[frameSlot].address,
			        .skinPaletteAddr = prepared.skinPaletteAddr,
			        .totalDrawCount = totalDraws,
			        .debugFlags = m_debugForceVisible ? CullContracts::kDebugForceVisibleBit : 0u,
			};
			for (const gpu::DeviceAddress view: views)
			{
				pc.frameAddr = view;
				cmdList.PushDataRaw(0, std::span(reinterpret_cast<const std::byte*>(&pc), sizeof(pc)));
				cmdList.Dispatch(groups, 1, 1);
				pc.outputCmdAddr += regionBytes;
			}
		}
		cmdList.EndDebugLabel();

		cmdList.PipelineMemoryBarrier(gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageWrite, gpu::PipelineStage::AllCommands, gpu::AccessFlags::IndirectCommandRead);
		AE_PROFILE_PLOT("RenderQueue/TotalDraws", static_cast<int64_t>(totalDraws));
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
			const GraphicsPipeline* activePipeline = scenePrepass ? SelectScenePrepassPipeline(batch.pipeline, overridePipeline, batch.skipPrepass) : overridePipeline != nullptr ? overridePipeline : batch.pipeline;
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
				        static_cast<gpu::DeviceSize>(cascadeOffset + batch.outputStart) * sizeof(gpu::DrawIndexedIndirectCommand),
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
		m_looseDraws[idx].clear();
	}

	void RenderQueue::DiscardPending(std::uint32_t slot)
	{
		const auto idx = slot % kFramesInFlight;
		{
			const std::lock_guard lock(m_slotMutexes[idx]);
			m_commandSlots[idx].clear();
			m_looseDraws[idx].clear();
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
} // namespace aether
