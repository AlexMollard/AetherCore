#include "rendering/SkinningPool.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <functional>
#include <numeric>

#include "animation/AnimationDatabase.hpp"
#include "gpu/GpuProfiler.hpp"
#include "gpu/ResourceRegistry.hpp"
#include "utils/Expected.hpp"
#include "utils/Logger.hpp"
#include "utils/Profiler.hpp"

namespace aether
{
	namespace
	{
		const AnimationDatabase* LiveDatabase(const SkinningJobs::PoseJob& job)
		{
			const auto* db = static_cast<const AnimationDatabase*>(job.db);
			return db->IsAlive() && db->IsValid() && db->GetGeneration() == job.dbGeneration ? db : nullptr;
		}

		template<class Push>
		void PushConstants(gpu::CommandList& cmdList, const Push& push)
		{
			cmdList.PushDataRaw(0, std::span(reinterpret_cast<const std::byte*>(&push), sizeof(push)));
		}

		void ComputeBarrier(gpu::CommandList& cmdList)
		{
			cmdList.PipelineMemoryBarrier(gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageWrite, gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageRead | gpu::AccessFlags::ShaderStorageWrite);
		}
	} // namespace

	SkinningCapacity GrowSkinningCapacity(const SkinningCapacity& current, const SkinningCapacity& demand)
	{
		const auto grow = [](std::uint32_t have, std::uint32_t need)
		{
			// 64-bit rounding, since bit_ceil overflows above 2^31.
			return need <= have ? have : static_cast<std::uint32_t>(std::min<std::uint64_t>(UINT32_MAX, std::bit_ceil(std::uint64_t{need})));
		};
		return {grow(current.poses, demand.poses), grow(current.palettes, demand.palettes), grow(current.nodes, demand.nodes), grow(current.joints, demand.joints),
		        grow(current.overrides, demand.overrides), grow(current.blends, demand.blends), grow(current.morphWeights, demand.morphWeights)};
	}

	void SkinningJobs::Clear()
	{
		m_poseKeys.Clear();
		m_paletteKeys.Clear();
		m_poses.clear();
		m_palettes.clear();
		m_blends.clear();
		m_overrides.clear();
		m_morphWeights.clear();
		m_scratchUsed = 0;
		m_nodeCount = 0;
		m_jointCount = 0;
		m_hash = 0;
	}

	SkinningJobs::Scratch& SkinningJobs::NextScratch()
	{
		if (m_scratchUsed == m_scratch.size())
		{
			m_scratch.emplace_back();
		}
		Scratch& scratch = m_scratch[m_scratchUsed++];
		scratch.blends.clear();
		scratch.overrides.clear();
		return scratch;
	}

	SkinningJobs::Palette SkinningJobs::Add(const render_queue_anim::SampleKey& state, std::uint32_t skinIndex, std::uint32_t nodeCount, std::uint32_t jointCount)
	{
		return jointCount == 0 ? Palette{} : AddPalette(AddPose(state, nodeCount), skinIndex, jointCount);
	}

	void SkinningJobs::MixHash(std::uint64_t value)
	{
		m_hash ^= value + 0x9e3779b97f4a7c15ull + (m_hash << 6) + (m_hash >> 2);
	}

	std::uint32_t SkinningJobs::AddPose(const render_queue_anim::SampleKey& state, std::uint32_t nodeCount)
	{
		if (nodeCount == 0 || std::uint64_t{m_nodeCount} + nodeCount > UINT32_MAX)
		{
			return kNoPose;
		}
		const std::uint64_t hash = state.Hash();
		std::uint32_t pose = m_poseKeys.Find(state, hash);
		if (pose == render_queue_anim::DedupeTable<render_queue_anim::SampleKey>::kNone)
		{
			pose = m_poseKeys.Add(state, hash);
			PoseJob job{.db = state.db, .dbGeneration = state.dbGeneration, .clip = state.clip, .time = state.time, .nodeOffset = m_nodeCount, .nodeCount = nodeCount,
			        .firstBlend = static_cast<std::uint32_t>(m_blends.size()), .blendCount = static_cast<std::uint32_t>(state.blends.size()),
			        .firstOverride = static_cast<std::uint32_t>(m_overrides.size()), .overrideCount = static_cast<std::uint32_t>(state.overrides.size())};
			if (!state.blends.empty())
			{
				m_blends.resize(m_blends.size() + render_queue_anim::BlendSlots(state.blends));
				render_queue_anim::WriteBlends(state.blends, m_blends.data() + job.firstBlend, std::uint64_t{job.firstBlend} * sizeof(AnimationContracts::AnimationBlendEntry));
			}
			m_overrides.insert(m_overrides.end(), state.overrides.begin(), state.overrides.end());
			m_poses.push_back(job);
			MixHash(hash);
			MixHash((std::uint64_t{m_nodeCount} << 32) | nodeCount);
			m_nodeCount += nodeCount;
		}
		return pose;
	}

	SkinningJobs::Palette SkinningJobs::AddPalette(std::uint32_t pose, std::uint32_t skinIndex, std::uint32_t jointCount)
	{
		if (pose == kNoPose || jointCount == 0 || std::uint64_t{m_jointCount} + jointCount > UINT32_MAX)
		{
			return {};
		}
		const render_queue_anim::SkinKey key{.sampleJob = pose, .skinIndex = skinIndex};
		const std::uint32_t known = m_paletteKeys.Find(key);
		if (known != render_queue_anim::DedupeTable<render_queue_anim::SkinKey>::kNone)
		{
			return m_palettes[known].palette;
		}
		m_paletteKeys.Add(key);
		const Palette palette{.offset = m_jointCount, .jointCount = jointCount};
		m_palettes.push_back({.pose = pose, .skinIndex = skinIndex, .palette = palette});
		MixHash((std::uint64_t{pose} << 32) | skinIndex);
		MixHash((std::uint64_t{m_jointCount} << 32) | jointCount);
		m_jointCount += jointCount;
		return palette;
	}

	std::uint32_t SkinningJobs::AddMorphWeights(std::span<const float> weights)
	{
		const auto first = static_cast<std::uint32_t>(m_morphWeights.size());
		m_morphWeights.insert(m_morphWeights.end(), weights.begin(), weights.end());
		return first;
	}

	SkinningCapacity SkinningJobs::Demand() const
	{
		const auto count = [](const auto& list) { return static_cast<std::uint32_t>(list.size()); };
		return {count(m_poses), count(m_palettes), m_nodeCount, m_jointCount, count(m_overrides), count(m_blends), count(m_morphWeights)};
	}

	void SkinningPool::Initialize(gpu::Device device)
	{
		const auto create = [device](const char* shader, const char* name)
		{
			const auto pipeline = gpu::ResourceRegistry::CreateComputePipeline(device, gpu::ComputePipelineDesc{.shaderVfsPath = shader, .shaderEntry = "main", .debugName = name});
			if (!pipeline.IsValid())
			{
				Throw(AetherError::Vulkan(0, std::string("SkinningPool: failed to create compute pipeline ") + name));
			}
			return pipeline;
		};
		m_poseInit = create("shaders://pose_init.spv", "Animation.PoseInit");
		m_sampleClips = create("shaders://animation_sample.spv", "Animation.SampleClips");
		m_nodeFlatten = create("shaders://node_flatten.spv", "Animation.NodeFlatten");
		m_buildPalette = create("shaders://skin_palette_build.spv", "Animation.BuildSkinPalette");
	}

	void SkinningPool::Shutdown()
	{
		ReleaseBuffers();
		for (gpu::PipelineHandle* pipeline: {&m_poseInit, &m_sampleClips, &m_nodeFlatten, &m_buildPalette})
		{
			if (pipeline->IsValid())
			{
				gpu::ResourceRegistry::Destroy(*pipeline);
			}
			*pipeline = {};
		}
	}

	void SkinningPool::Destroy(Slot& slot)
	{
		for (Buffer* buffer: {&slot.poseJobs, &slot.paletteJobs, &slot.overrides, &slot.blends, &slot.morphWeights, &slot.palette, &slot.poses, &slot.globals})
		{
			if (buffer->handle.IsValid())
			{
				gpu::ResourceRegistry::Destroy(buffer->handle);
			}
			*buffer = {};
		}
		slot.capacity = {};
		slot.builtHash = 0;
		slot.ready = false;
	}

	void SkinningPool::ReleaseBuffers()
	{
		AE_PROFILE_ZONE();
		for (Slot& slot: m_slots)
		{
			Destroy(slot);
		}
		m_growthFailed = false;
	}

	void SkinningPool::BeginFrame(std::uint32_t slot)
	{
		m_writeSlot = slot % kFramesInFlight;
		m_slots[m_writeSlot].jobs.Clear();
		m_slots[m_writeSlot].dispatched = false;
		m_slots[m_writeSlot].ready = false;
	}

	bool SkinningPool::HasWork(std::uint32_t slot) const
	{
		const SkinningJobs& jobs = m_slots[slot % kFramesInFlight].jobs;
		return !jobs.Poses().empty() || !jobs.MorphWeights().empty();
	}

	gpu::DeviceAddress SkinningPool::PaletteAddress(std::uint32_t slot) const
	{
		const Slot& s = m_slots[slot % kFramesInFlight];
		return s.ready && s.posed ? s.palette.address : 0;
	}

	gpu::DeviceAddress SkinningPool::MorphWeightsAddress(std::uint32_t slot) const
	{
		const Slot& s = m_slots[slot % kFramesInFlight];
		return s.ready ? s.morphWeights.address : 0;
	}

	// The slot's last frame has left the GPU by now (its fence was waited on), and the registry
	// retires what it destroys, so only this slot's buffers change hands.
	bool SkinningPool::GrowBuffers(Slot& slot, gpu::CommandList& cmdList)
	{
		const SkinningCapacity wanted = GrowSkinningCapacity(slot.capacity, slot.jobs.Demand());
		if (wanted == slot.capacity)
		{
			return true;
		}
		bool failed = false;
		constexpr gpu::BufferUsage kStorage = gpu::BufferUsage::Storage | gpu::BufferUsage::ShaderDeviceAddress;
		const auto grow = [&failed](Buffer& buffer, bool onGpu, std::uint32_t have, std::uint32_t need, std::size_t stride, const char* name)
		{
			if (need == have || failed)
			{
				return false;
			}
			if (buffer.handle.IsValid())
			{
				gpu::ResourceRegistry::Destroy(buffer.handle);
			}
			buffer = {};
			const auto size = static_cast<gpu::DeviceSize>(need) * stride;
			if (onGpu)
			{
				buffer.handle = gpu::ResourceRegistry::CreateBuffer(gpu::BufferDesc{.size = size, .usage = kStorage | gpu::BufferUsage::TransferDst, .debugName = name});
				failed = !buffer.handle.IsValid();
				buffer.address = failed ? 0 : gpu::ResourceRegistry::ResolveBuffer(buffer.handle).deviceAddress;
				return !failed;
			}
			buffer.handle = gpu::ResourceRegistry::CreateMappedBuffer(gpu::MappedBufferDesc{.size = size, .usage = kStorage, .memoryUsage = gpu::MappedMemoryUsage::CpuToGpu, .debugName = name});
			if (buffer.handle.IsValid())
			{
				const auto view = gpu::ResourceRegistry::ResolveMappedBuffer(buffer.handle);
				buffer.mapped = view.mappedPtr;
				buffer.address = view.deviceAddress;
			}
			failed = buffer.mapped == nullptr;
			return !failed;
		};
		using namespace AnimationContracts;
		const SkinningCapacity& have = slot.capacity;
		grow(slot.poseJobs, false, have.poses, wanted.poses, sizeof(AnimatorSampleJob), "Skinning.PoseJobs");
		grow(slot.paletteJobs, false, have.palettes, wanted.palettes, sizeof(SkinCopyJob), "Skinning.PaletteJobs");
		grow(slot.overrides, false, have.overrides, wanted.overrides, sizeof(RagdollOverrideEntry), "Skinning.NodeOverrides");
		grow(slot.blends, false, have.blends, wanted.blends, sizeof(AnimationBlendEntry), "Skinning.Blends");
		grow(slot.morphWeights, false, have.morphWeights, wanted.morphWeights, sizeof(float), "Skinning.MorphWeights");
		const bool newPalette = grow(slot.palette, true, have.joints, wanted.joints, sizeof(glm::mat4), "Skinning.Palette");
		const bool newPoses = grow(slot.poses, true, have.nodes, wanted.nodes, sizeof(SampledNodePose), "Skinning.SampledPoses");
		const bool newGlobals = grow(slot.globals, true, have.nodes, wanted.nodes, sizeof(glm::mat4), "Skinning.NodeTransforms");
		if (failed)
		{
			Destroy(slot);
			if (!m_growthFailed)
			{
				m_growthFailed = true;
				AE_ERROR(LogCategory::Animation, "SkinningPool: no memory for {} poses, {} nodes and {} joints - characters show their modelled pose.", wanted.poses, wanted.nodes, wanted.joints);
			}
			return false;
		}
		// Nodes outside every depth range are never written, and a skin may still name one.
		const auto clear = [&cmdList](const Buffer& buffer, std::uint32_t count, std::size_t stride)
		{
			cmdList.FillBuffer(gpu::ResourceRegistry::ResolveBufferVkHandle(buffer.handle), 0, static_cast<gpu::DeviceSize>(count) * stride, 0);
		};
		if (newPalette)
		{
			clear(slot.palette, wanted.joints, sizeof(glm::mat4));
		}
		if (newPoses)
		{
			clear(slot.poses, wanted.nodes, sizeof(SampledNodePose));
		}
		if (newGlobals)
		{
			clear(slot.globals, wanted.nodes, sizeof(glm::mat4));
		}
		if (newPalette || newPoses || newGlobals)
		{
			cmdList.PipelineMemoryBarrier(gpu::PipelineStage::Transfer, gpu::AccessFlags::TransferWrite, gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageRead | gpu::AccessFlags::ShaderStorageWrite);
		}
		slot.capacity = wanted;
		slot.builtHash = 0;
		AE_INFO(LogCategory::Render, "SkinningPool: room for {} poses, {} palettes, {} nodes, {} joints, {} overrides, {} blends, {} morph weights.", wanted.poses, wanted.palettes, wanted.nodes, wanted.joints, wanted.overrides, wanted.blends, wanted.morphWeights);
		return true;
	}

	void SkinningPool::Dispatch(gpu::CommandList& cmdList, std::uint32_t slotIndex)
	{
		Slot& slot = m_slots[slotIndex % kFramesInFlight];
		if (slot.dispatched)
		{
			return;
		}
		slot.dispatched = true;
		if (!HasWork(slotIndex) || !GrowBuffers(slot, cmdList))
		{
			return;
		}
		AE_PROFILE_ZONE();
		slot.ready = true;
		const SkinningJobs& jobs = slot.jobs;
		const gpu::CommandBuffer rawCmd = cmdList.GetCommandBuffer();
		const auto upload = [](const Buffer& buffer, const auto& list)
		{
			if (!list.empty())
			{
				std::memcpy(buffer.mapped, list.data(), list.size() * sizeof(list[0]));
				gpu::ResourceRegistry::FlushMappedBuffer(buffer.handle, 0, static_cast<gpu::DeviceSize>(list.size() * sizeof(list[0])));
			}
		};
		upload(slot.morphWeights, jobs.MorphWeights());

		const bool unchanged = !jobs.Poses().empty() && slot.builtHash == jobs.Hash();
		slot.posed = !m_paused && !jobs.Poses().empty();
		if (!slot.posed || unchanged)
		{
			cmdList.PipelineMemoryBarrier(gpu::PipelineStage::Host, gpu::AccessFlags::HostWrite, gpu::PipelineStage::AllCommands, gpu::AccessFlags::ShaderStorageRead);
			return;
		}
		slot.builtHash = jobs.Hash();
		upload(slot.overrides, jobs.Overrides());
		upload(slot.blends, jobs.Blends());

		using namespace AnimationContracts;
		// Jobs arrive in scene order, where models interleave. Grouped by database, each one's
		// dispatches cover a single run.
		const auto inDatabaseOrder = [this](const auto& list, auto&& databaseOf)
		{
			m_order.resize(list.size());
			std::iota(m_order.begin(), m_order.end(), 0u);
			const auto before = [&](std::uint32_t a, std::uint32_t b) { return std::less<>{}(databaseOf(list[a]), databaseOf(list[b])); };
			if (!std::ranges::is_sorted(m_order, before))
			{
				std::ranges::stable_sort(m_order, before);
			}
		};
		const auto batch = [](std::vector<Batch>& batches, const AnimationDatabase* db, std::uint32_t job)
		{
			if (batches.empty() || batches.back().db != db)
			{
				batches.push_back({.db = db, .start = job});
			}
			++batches.back().count;
		};
		const auto& poses = jobs.Poses();
		m_poseBatches.clear();
		m_paletteBatches.clear();
		inDatabaseOrder(poses, [](const SkinningJobs::PoseJob& job) { return job.db; });
		auto* poseJobs = static_cast<AnimatorSampleJob*>(slot.poseJobs.mapped);
		std::uint32_t poseCount = 0;
		for (const std::uint32_t index: m_order)
		{
			const SkinningJobs::PoseJob& job = poses[index];
			const AnimationDatabase* db = LiveDatabase(job);
			if (db == nullptr)
			{
				continue; // unloaded since; RenderQueue draws its meshes unskinned
			}
			AnimatorSampleJob out{
			        .animClipIndex = job.clip,
			        .animTime = job.time,
			        .nodePoseOffset = job.nodeOffset,
			        .nodeCount = job.nodeCount,
			        .clipsAddr = db->GetClipsAddr(),
			        .channelsAddr = db->GetChannelsAddr(),
			        .timesAddr = db->GetTimesAddr(),
			        .valuesAddr = db->GetValuesAddr(),
			        .clipCount = db->GetClipCount(),
			        .overrideCount = job.overrideCount,
			        .overridesAddr = job.overrideCount != 0 ? slot.overrides.address + static_cast<gpu::DeviceSize>(job.firstOverride) * sizeof(RagdollOverrideEntry) : 0,
			};
			if (job.blendCount != 0)
			{
				out.blendsAddr = slot.blends.address + static_cast<gpu::DeviceSize>(job.firstBlend) * sizeof(AnimationBlendEntry);
				out.blendCount = job.blendCount;
				out.bindTranslationsAddr = db->GetBindTranslationsAddr();
				out.bindRotationsAddr = db->GetBindRotationsAddr();
				out.bindScalesAddr = db->GetBindScalesAddr();
				for (std::uint32_t i = job.firstBlend; i < job.firstBlend + job.blendCount; ++i)
				{
					AnimationBlendEntry entry = jobs.Blends()[i];
					if (entry.maskWords != 0)
					{
						entry.maskAddr += slot.blends.address;
						static_cast<AnimationBlendEntry*>(slot.blends.mapped)[i] = entry;
					}
				}
			}
			poseJobs[poseCount] = out;
			batch(m_poseBatches, db, poseCount++);
		}
		const auto& palettes = jobs.Palettes();
		inDatabaseOrder(palettes, [&poses](const SkinningJobs::PaletteJob& job) { return poses[job.pose].db; });
		auto* paletteJobs = static_cast<SkinCopyJob*>(slot.paletteJobs.mapped);
		std::uint32_t paletteCount = 0;
		for (const std::uint32_t index: m_order)
		{
			const SkinningJobs::PaletteJob& job = palettes[index];
			const SkinningJobs::PoseJob& pose = poses[job.pose];
			const AnimationDatabase* db = LiveDatabase(pose);
			if (db == nullptr || db->GetSkinMetasAddr() == 0)
			{
				continue;
			}
			paletteJobs[paletteCount] = SkinCopyJob{
			        .sampledPosesAddr = slot.poses.address + static_cast<gpu::DeviceSize>(pose.nodeOffset) * sizeof(SampledNodePose),
			        .dstPaletteOffset = job.palette.offset,
			        .jointCount = job.palette.jointCount,
			        .skinIndex = job.skinIndex,
			        .nodeCount = pose.nodeCount,
			        .nodePoseOffset = pose.nodeOffset,
			};
			batch(m_paletteBatches, db, paletteCount++);
		}
		const auto flush = [](const Buffer& buffer, std::size_t count, std::size_t stride)
		{
			if (count != 0)
			{
				gpu::ResourceRegistry::FlushMappedBuffer(buffer.handle, 0, static_cast<gpu::DeviceSize>(count * stride));
			}
		};
		flush(slot.blends, jobs.Blends().size(), sizeof(AnimationBlendEntry));
		flush(slot.poseJobs, poseCount, sizeof(AnimatorSampleJob));
		flush(slot.paletteJobs, paletteCount, sizeof(SkinCopyJob));
		cmdList.PipelineMemoryBarrier(gpu::PipelineStage::Host, gpu::AccessFlags::HostWrite, gpu::PipelineStage::AllCommands, gpu::AccessFlags::ShaderStorageRead | gpu::AccessFlags::ShaderStorageWrite);
		if (poseCount == 0)
		{
			return;
		}

		{
			cmdList.BindComputePipeline(gpu::ResourceRegistry::ResolvePipeline(m_poseInit).state);
			cmdList.BeginDebugLabel("Animation.PoseInit", 0.9f, 0.6f, 0.3f, 1.0f);
			AE_GPU_ZONE_SCOPED(rawCmd, "Animation.PoseInit");
			for (const Batch& b: m_poseBatches)
			{
				const std::uint32_t nodeCount = b.db->GetNodeCount();
				PushConstants(cmdList, PoseInitPush{
				        .bindTranslationsAddr = b.db->GetBindTranslationsAddr(),
				        .bindRotationsAddr = b.db->GetBindRotationsAddr(),
				        .bindScalesAddr = b.db->GetBindScalesAddr(),
				        .animatorJobsAddr = slot.poseJobs.address + static_cast<gpu::DeviceSize>(b.start) * sizeof(AnimatorSampleJob),
				        .sampledPosesAddr = slot.poses.address,
				        .jobCount = b.count,
				        .nodeCountPerJob = nodeCount,
				});
				cmdList.Dispatch((b.count + 7u) / 8u, (nodeCount + 7u) / 8u, 1);
			}
			cmdList.EndDebugLabel();
		}
		ComputeBarrier(cmdList);
		{
			cmdList.BindComputePipeline(gpu::ResourceRegistry::ResolvePipeline(m_sampleClips).state);
			cmdList.BeginDebugLabel("Animation.SampleClips", 0.9f, 0.6f, 0.3f, 1.0f);
			AE_GPU_ZONE_SCOPED(rawCmd, "Animation.SampleClips");
			PushConstants(cmdList, AnimationSamplePush{.animatorJobsAddr = slot.poseJobs.address, .sampledPosesAddr = slot.poses.address, .jobCount = poseCount});
			cmdList.Dispatch((poseCount + 63u) / 64u, 1, 1);
			cmdList.EndDebugLabel();
		}
		ComputeBarrier(cmdList);
		{
			cmdList.BindComputePipeline(gpu::ResourceRegistry::ResolvePipeline(m_nodeFlatten).state);
			cmdList.BeginDebugLabel("Animation.NodeFlatten", 0.3f, 0.8f, 0.6f, 1.0f);
			AE_GPU_ZONE_SCOPED(rawCmd, "Animation.NodeFlatten");
			std::uint32_t depths = 0;
			for (const Batch& b: m_poseBatches)
			{
				depths = std::max(depths, b.db->GetDepthRangesAddr() != 0 ? b.db->GetDepthCount() : 0u);
			}
			// A level reads the one above it. Databases do not read each other, so they share the barrier.
			for (std::uint32_t depth = 0; depth < depths; ++depth)
			{
				for (const Batch& b: m_poseBatches)
				{
					if (b.db->GetDepthRangesAddr() == 0 || depth >= b.db->GetDepthCount() || b.db->GetDepthRange(depth).count == 0)
					{
						continue;
					}
					const auto& range = b.db->GetDepthRange(depth);
					PushConstants(cmdList, NodeFlattenPush{
					        .sampledPosesAddr = slot.poses.address,
					        .nodeParentsAddr = b.db->GetNodeParentsAddr(),
					        .globalTransformsAddr = slot.globals.address,
					        .depthSortedNodesAddr = b.db->GetDepthSortedNodesAddr(),
					        .animatorJobsAddr = slot.poseJobs.address,
					        .depthOffset = range.startIndex,
					        .nodeCount = range.count,
					        .batchStartJob = b.start,
					        .batchJobCount = b.count,
					});
					cmdList.Dispatch((b.count * range.count + 63u) / 64u, 1, 1);
				}
				ComputeBarrier(cmdList);
			}
			cmdList.EndDebugLabel();
		}
		if (paletteCount != 0)
		{
			cmdList.BindComputePipeline(gpu::ResourceRegistry::ResolvePipeline(m_buildPalette).state);
			cmdList.BeginDebugLabel("Animation.BuildSkinPalette", 0.8f, 0.35f, 0.9f, 1.0f);
			AE_GPU_ZONE_SCOPED(rawCmd, "Animation.BuildSkinPalette");
			for (const Batch& b: m_paletteBatches)
			{
				PushConstants(cmdList, SkinPalettePush{
				        .jobsAddr = slot.paletteJobs.address + static_cast<gpu::DeviceSize>(b.start) * sizeof(SkinCopyJob),
				        .dstPaletteAddr = slot.palette.address,
				        .globalTransformsAddr = slot.globals.address,
				        .skinMetasAddr = b.db->GetSkinMetasAddr(),
				        .skinJointsAddr = b.db->GetSkinJointsAddr(),
				        .skinInverseBindsAddr = b.db->GetSkinInverseBindsAddr(),
				        .jobCount = b.count,
				});
				cmdList.Dispatch((b.count + 63u) / 64u, 1, 1);
			}
			cmdList.EndDebugLabel();
			cmdList.PipelineMemoryBarrier(gpu::PipelineStage::ComputeShader, gpu::AccessFlags::ShaderStorageWrite, gpu::PipelineStage::AllCommands, gpu::AccessFlags::ShaderStorageRead);
		}
		AE_PROFILE_PLOT("Animation/SampleJobs", static_cast<int64_t>(poseCount));
		AE_PROFILE_PLOT("Animation/SkinCopyJobs", static_cast<int64_t>(paletteCount));
	}
} // namespace aether
