#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "gpu/CommandList.hpp"
#include "gpu/GpuHandles.hpp"
#include "gpu/GpuTypes.hpp"
#include "rendering/AnimJobDedupe.hpp"
#include "rendering/GpuContracts.hpp"
#include "vulkan/Swapchain.hpp"

namespace aether
{
	class AnimationDatabase;

	struct SkinningCapacity
	{
		std::uint32_t poses = 0, palettes = 0, nodes = 0, joints = 0, overrides = 0, blends = 0, morphWeights = 0;
		bool operator==(const SkinningCapacity&) const = default;
	};

	// Rounds whatever falls short up to a power of two; nothing shrinks.
	[[nodiscard]] SkinningCapacity GrowSkinningCapacity(const SkinningCapacity& current, const SkinningCapacity& demand);

	// One frame's animation work, gathered on the game thread. Free of GPU calls, so tests can run it.
	class SkinningJobs
	{
	public:
		struct Palette
		{
			std::uint32_t offset = 0;
			std::uint32_t jointCount = 0; // 0 draws the mesh unskinned
		};

		struct PoseJob
		{
			const void* db = nullptr;
			std::uint32_t dbGeneration = 0;
			std::uint32_t clip = 0;
			float time = 0.0f;
			std::uint32_t nodeOffset = 0;
			std::uint32_t nodeCount = 0;
			std::uint32_t firstBlend = 0;
			std::uint32_t blendCount = 0;
			std::uint32_t firstOverride = 0;
			std::uint32_t overrideCount = 0;
		};

		struct PaletteJob
		{
			std::uint32_t pose = 0;
			std::uint32_t skinIndex = 0;
			Palette palette;
		};

		void Clear();

		// The palette of this state and skin: meshes that share both share the work. The spans in
		// `state` must stay valid until the next Clear (see NextScratch).
		[[nodiscard]] Palette Add(const render_queue_anim::SampleKey& state, std::uint32_t skinIndex, std::uint32_t nodeCount, std::uint32_t jointCount);
		// The two halves of Add, for callers that know a mesh has the same pose as another.
		static constexpr std::uint32_t kNoPose = UINT32_MAX;
		[[nodiscard]] std::uint32_t AddPose(const render_queue_anim::SampleKey& state, std::uint32_t nodeCount);
		[[nodiscard]] Palette AddPalette(std::uint32_t pose, std::uint32_t skinIndex, std::uint32_t jointCount);
		[[nodiscard]] std::uint32_t AddMorphWeights(std::span<const float> weights);

		// Lists that live until the next Clear, for states that have to build theirs.
		struct Scratch
		{
			std::vector<AnimationBlend> blends;
			std::vector<AnimationContracts::RagdollOverrideEntry> overrides;
		};
		[[nodiscard]] Scratch& NextScratch();

		[[nodiscard]] const std::vector<PoseJob>& Poses() const { return m_poses; }
		[[nodiscard]] const std::vector<PaletteJob>& Palettes() const { return m_palettes; }
		[[nodiscard]] const std::vector<AnimationContracts::AnimationBlendEntry>& Blends() const { return m_blends; } // mask addresses count from the first entry
		[[nodiscard]] const std::vector<AnimationContracts::RagdollOverrideEntry>& Overrides() const { return m_overrides; }
		[[nodiscard]] const std::vector<float>& MorphWeights() const { return m_morphWeights; }
		[[nodiscard]] SkinningCapacity Demand() const;
		// Equal for two frames whose palettes come out equal.
		[[nodiscard]] std::uint64_t Hash() const { return m_hash; }

	private:
		void MixHash(std::uint64_t value);

		render_queue_anim::DedupeTable<render_queue_anim::SampleKey> m_poseKeys;
		render_queue_anim::DedupeTable<render_queue_anim::SkinKey> m_paletteKeys;
		std::vector<PoseJob> m_poses;
		std::vector<PaletteJob> m_palettes;
		std::vector<AnimationContracts::AnimationBlendEntry> m_blends;
		std::vector<AnimationContracts::RagdollOverrideEntry> m_overrides;
		std::vector<float> m_morphWeights;
		std::deque<Scratch> m_scratch;
		std::size_t m_scratchUsed = 0;
		std::uint32_t m_nodeCount = 0;
		std::uint32_t m_jointCount = 0;
		std::uint64_t m_hash = 0;
	};

	// Every skinned mesh's palette, built on the GPU once a frame and read by every view and shadow
	// pass. The game thread fills a slot's jobs; the first queue the render thread prepares in that
	// frame dispatches them. The frame loop does not hand a slot out again until the render thread is
	// done with its last frame, so the jobs need no lock.
	class SkinningPool
	{
	public:
		static constexpr std::uint32_t kFramesInFlight = Swapchain::kMaxFramesInFlight;

		void Initialize(gpu::Device device);
		void Shutdown();

		// Game thread: empties the slot and sends the following jobs to it.
		void BeginFrame(std::uint32_t slot);
		[[nodiscard]] SkinningJobs& Jobs() { return m_slots[m_writeSlot].jobs; }
		[[nodiscard]] bool HasWork(std::uint32_t slot) const;

		// Render thread. Does nothing after the first call of a frame.
		void Dispatch(gpu::CommandList& cmdList, std::uint32_t slot);
		// 0 when the slot has none; the shaders then draw the meshes as modelled.
		[[nodiscard]] gpu::DeviceAddress PaletteAddress(std::uint32_t slot) const;
		[[nodiscard]] gpu::DeviceAddress MorphWeightsAddress(std::uint32_t slot) const;

		// Only with the GPU idle and the render thread parked. The next skinned frame makes them again.
		void ReleaseBuffers();

		// A debug switch: paused meshes show their modelled pose.
		void SetPaused(bool paused) { m_paused = paused; }
		[[nodiscard]] bool IsPaused() const { return m_paused; }

	private:
		struct Buffer
		{
			gpu::BufferHandle handle{};
			void* mapped = nullptr;
			gpu::DeviceAddress address = 0;
		};

		struct Slot
		{
			SkinningJobs jobs;
			bool dispatched = false;
			bool ready = false; // its buffers fit this frame's jobs
			bool posed = false; // the palettes are this frame's
			SkinningCapacity capacity;
			// What the palette buffer was last built from; 0 when it holds nothing.
			std::uint64_t builtHash = 0;
			Buffer poseJobs, paletteJobs, overrides, blends, morphWeights;
			Buffer palette, poses, globals;
		};

		struct Batch
		{
			const AnimationDatabase* db = nullptr;
			std::uint32_t start = 0;
			std::uint32_t count = 0;
		};

		[[nodiscard]] bool GrowBuffers(Slot& slot, gpu::CommandList& cmdList);
		static void Destroy(Slot& slot);

		gpu::PipelineHandle m_poseInit;
		gpu::PipelineHandle m_sampleClips;
		gpu::PipelineHandle m_nodeFlatten;
		gpu::PipelineHandle m_buildPalette;
		std::array<Slot, kFramesInFlight> m_slots;
		std::uint32_t m_writeSlot = 0;
		bool m_paused = false;
		bool m_growthFailed = false;
		std::vector<std::uint32_t> m_order;
		std::vector<Batch> m_poseBatches;
		std::vector<Batch> m_paletteBatches;
	};
} // namespace aether
