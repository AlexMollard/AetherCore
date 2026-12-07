#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "gpu/GpuHandles.hpp"
#include "gpu/GpuTypes.hpp"
#include "scene/GrassRuntime.hpp"

namespace aether
{
	namespace gpu
	{
		class UploadContext;
	}

	// GPU-free slot bookkeeping. A retired slot is reusable once the frame ring comes back to the frame that retired it.
	class GrassSlotAllocator
	{
	public:
		GrassSlotAllocator(std::uint32_t capacity, std::uint32_t framesInFlight);

		[[nodiscard]] std::optional<std::uint32_t> Allocate();
		// For a slot the GPU never saw
		void Free(std::uint32_t slot);
		void Retire(std::uint32_t slot, std::uint64_t frameIndex);
		void BeginFrame(std::uint64_t frameIndex);
		// Only once the GPU is idle
		void FreeRetired();
		[[nodiscard]] std::uint32_t Capacity() const { return m_capacity; }
		[[nodiscard]] std::uint32_t Used() const { return m_capacity - static_cast<std::uint32_t>(m_free.size()); }

	private:
		std::uint32_t m_capacity = 0;
		std::vector<std::uint32_t> m_free;
		std::vector<std::vector<std::uint32_t>> m_retiring;
	};

	// Render thread only. One buffer of fixed tile slots (header + blade records) plus a shared
	// blade index buffer; buffers exist only while some tile holds or drains a slot.
	class GrassTilePool
	{
	public:
		// 1024 slots of 8,256 B: 8.06 MiB holding up to 1,048,576 blades
		static constexpr std::uint32_t kSlots = 1024;
		// The game thread keeps this many slots spare for tiles still draining through the frame ring
		static constexpr std::uint32_t kDrainReserve = 128;

		explicit GrassTilePool(std::uint32_t framesInFlight);
		~GrassTilePool();
		GrassTilePool(const GrassTilePool&) = delete;
		GrassTilePool& operator=(const GrassTilePool&) = delete;

		void Update(gpu::UploadContext& upload, GrassStreamingCommands& commands, std::uint64_t frameIndex);
		// Blocks on every copy in flight and frees drained slots; the GPU must be idle
		void Flush(gpu::UploadContext& upload);
		void Release();

	private:
		bool EnsureBuffers(gpu::UploadContext& upload);

		struct Transfer
		{
			std::shared_ptr<GrassRuntimeTile> tile;
			std::uint64_t ticket = 0;
		};

		GrassSlotAllocator m_slots;
		gpu::BufferHandle m_buffer{};
		gpu::BufferHandle m_indices{};
		gpu::DeviceAddress m_bufferAddress = 0;
		gpu::DeviceAddress m_indexAddress = 0;
		std::vector<GrassUpload> m_pending;
		std::vector<Transfer> m_transfers;
		std::uint64_t m_frameIndex = 0;
		bool m_fullWarned = false;
	};
}
