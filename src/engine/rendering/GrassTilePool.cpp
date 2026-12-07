#include "rendering/GrassTilePool.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>

#include "gpu/ResourceRegistry.hpp"
#include "gpu/UploadContext.hpp"
#include "utils/Assert.hpp"
#include "utils/Logger.hpp"

namespace aether
{
	GrassSlotAllocator::GrassSlotAllocator(std::uint32_t capacity, std::uint32_t framesInFlight)
	      : m_capacity(capacity), m_retiring(std::max(framesInFlight, 1u))
	{
		// Low slots go out first so a lightly used pool stays compact
		m_free.reserve(capacity);
		for (std::uint32_t i = 0; i < capacity; ++i)
		{
			m_free.push_back(capacity - 1 - i);
		}
	}

	std::optional<std::uint32_t> GrassSlotAllocator::Allocate()
	{
		if (m_free.empty())
		{
			return std::nullopt;
		}
		const std::uint32_t slot = m_free.back();
		m_free.pop_back();
		return slot;
	}

	void GrassSlotAllocator::Free(std::uint32_t slot)
	{
		m_free.push_back(slot);
	}

	void GrassSlotAllocator::Retire(std::uint32_t slot, std::uint64_t frameIndex)
	{
		m_retiring[frameIndex % m_retiring.size()].push_back(slot);
	}

	void GrassSlotAllocator::BeginFrame(std::uint64_t frameIndex)
	{
		auto& drained = m_retiring[frameIndex % m_retiring.size()];
		m_free.insert(m_free.end(), drained.begin(), drained.end());
		drained.clear();
	}

	void GrassSlotAllocator::FreeRetired()
	{
		for (auto& drained: m_retiring)
		{
			m_free.insert(m_free.end(), drained.begin(), drained.end());
			drained.clear();
		}
	}

	GrassTilePool::GrassTilePool(std::uint32_t framesInFlight)
	      : m_slots(kSlots, framesInFlight)
	{
	}

	GrassTilePool::~GrassTilePool()
	{
		Release();
	}

	void GrassTilePool::Update(gpu::UploadContext& upload, GrassStreamingCommands& commands, std::uint64_t frameIndex)
	{
		m_frameIndex = frameIndex;
		m_slots.BeginFrame(frameIndex);
		upload.CollectAsyncUploads();
		std::erase_if(m_transfers, [&](Transfer& transfer)
		{
			if (!upload.IsUploadComplete(transfer.ticket))
			{
				return false;
			}
			auto& tile = *transfer.tile;
			if (tile.retired)
			{
				m_slots.Retire(tile.slot, frameIndex);
				tile.slot = UINT32_MAX;
			}
			else
			{
				tile.ready.store(true, std::memory_order_release);
			}
			return true;
		});
		for (const auto& tile: commands.retired)
		{
			tile->retired = true;
			if (tile->slot == UINT32_MAX)
			{
				std::erase_if(m_pending, [&](const GrassUpload& pending) { return pending.tile == tile; });
			}
			// A copy still in flight retires its slot when it lands
			else if (tile->ready.load(std::memory_order_relaxed))
			{
				m_slots.Retire(tile->slot, frameIndex);
				tile->slot = UINT32_MAX;
			}
		}
		for (auto& request: commands.uploads)
		{
			// Deferred packets can deliver a tile's retirement before its upload
			if (!request.tile->retired)
			{
				m_pending.push_back(std::move(request));
			}
		}
		std::size_t started = 0;
		for (; started < m_pending.size(); ++started)
		{
			auto& request = m_pending[started];
			if (!EnsureBuffers(upload))
			{
				break;
			}
			const auto slot = m_slots.Allocate();
			if (!slot)
			{
				if (!m_fullWarned)
				{
					m_fullWarned = true;
					AE_WARN(LogCategory::Render, "Grass tile pool full ({} slots); {} tiles wait for retired slots to drain.", kSlots, m_pending.size() - started);
				}
				break;
			}
			const auto size = static_cast<gpu::DeviceSize>(request.bytes.size());
			AE_ASSERT(size <= MeshGen::kGrassTileBytes, "Grass tile exceeds its pool slot");
			const gpu::BufferHandle staging = gpu::ResourceRegistry::CreateMappedBuffer({.size = size, .usage = gpu::BufferUsage::TransferSrc, .debugName = "Grass.TileStaging"});
			const gpu::MappedBufferView view = staging.IsValid() ? gpu::ResourceRegistry::ResolveMappedBuffer(staging) : gpu::MappedBufferView{};
			if (view.mappedPtr == nullptr)
			{
				if (staging.IsValid())
				{
					gpu::ResourceRegistry::Destroy(staging);
				}
				m_slots.Free(*slot);
				break;
			}
			std::memcpy(view.mappedPtr, request.bytes.data(), request.bytes.size());
			gpu::ResourceRegistry::FlushMappedBuffer(staging, 0, size);
			const gpu::DeviceSize offset = static_cast<gpu::DeviceSize>(*slot) * MeshGen::kGrassTileBytes;
			const std::uint64_t ticket = upload.CopyBufferAsyncOwned(staging, m_buffer, size, offset);
			if (ticket == 0)
			{
				m_slots.Free(*slot);
				break;
			}
			auto& tile = *request.tile;
			const std::uint32_t blades = tile.bladeCount;
			tile.slot = *slot;
			tile.mesh = Mesh::CreateView(m_buffer, m_indices, blades * 5, blades * 9, offset, 0, m_bufferAddress + offset, m_indexAddress);
			m_transfers.push_back({std::move(request.tile), ticket});
		}
		m_pending.erase(m_pending.begin(), m_pending.begin() + static_cast<std::ptrdiff_t>(started));
		if (m_slots.Used() == 0 && m_pending.empty() && m_transfers.empty())
		{
			Release();
		}
	}

	void GrassTilePool::Flush(gpu::UploadContext& upload)
	{
		for (const auto& transfer: m_transfers)
		{
			upload.WaitForUpload(transfer.ticket);
		}
		GrassStreamingCommands none;
		Update(upload, none, m_frameIndex);
		m_slots.FreeRetired();
		if (m_slots.Used() == 0 && m_pending.empty() && m_transfers.empty())
		{
			Release();
		}
	}

	void GrassTilePool::Release()
	{
		for (auto* buffer: {&m_buffer, &m_indices})
		{
			if (buffer->IsValid())
			{
				gpu::ResourceRegistry::Destroy(*buffer);
				*buffer = {};
			}
		}
		m_bufferAddress = 0;
		m_indexAddress = 0;
	}

	bool GrassTilePool::EnsureBuffers(gpu::UploadContext& upload)
	{
		if (m_buffer.IsValid())
		{
			return true;
		}
		m_buffer = gpu::ResourceRegistry::CreateBuffer({.size = static_cast<gpu::DeviceSize>(kSlots) * MeshGen::kGrassTileBytes, .usage = gpu::BufferUsage::Vertex | gpu::BufferUsage::TransferDst | gpu::BufferUsage::ShaderDeviceAddress, .debugName = "Grass.TilePool"});
		// Every slot draws blade b from vertices 5b..5b+4: base pair, middle pair, tip
		std::vector<std::uint32_t> indices;
		indices.reserve(MeshGen::kGrassTileBlades * 9);
		for (std::uint32_t blade = 0; blade < MeshGen::kGrassTileBlades; ++blade)
		{
			const std::uint32_t base = blade * 5;
			indices.insert(indices.end(), {base, base + 1, base + 2, base + 1, base + 3, base + 2, base + 2, base + 3, base + 4});
		}
		const auto indexBytes = static_cast<gpu::DeviceSize>(indices.size() * sizeof(std::uint32_t));
		m_indices = gpu::ResourceRegistry::CreateBuffer({.size = indexBytes, .usage = gpu::BufferUsage::Index | gpu::BufferUsage::TransferDst | gpu::BufferUsage::ShaderDeviceAddress, .debugName = "Grass.TileIndices"});
		const gpu::BufferHandle staging = gpu::ResourceRegistry::CreateMappedBuffer({.size = indexBytes, .usage = gpu::BufferUsage::TransferSrc, .debugName = "Grass.IndexStaging"});
		const gpu::MappedBufferView view = staging.IsValid() ? gpu::ResourceRegistry::ResolveMappedBuffer(staging) : gpu::MappedBufferView{};
		if (!m_buffer.IsValid() || !m_indices.IsValid() || view.mappedPtr == nullptr)
		{
			if (staging.IsValid())
			{
				gpu::ResourceRegistry::Destroy(staging);
			}
			Release();
			if (!m_fullWarned)
			{
				m_fullWarned = true;
				AE_WARN(LogCategory::Render, "Grass tile pool allocation failed; grass stays hidden.");
			}
			return false;
		}
		std::memcpy(view.mappedPtr, indices.data(), indices.size() * sizeof(std::uint32_t));
		gpu::ResourceRegistry::FlushMappedBuffer(staging, 0, indexBytes);
		upload.CopyBuffer(staging, m_indices, indexBytes);
		gpu::ResourceRegistry::Destroy(staging);
		m_bufferAddress = gpu::ResourceRegistry::ResolveBuffer(m_buffer).deviceAddress;
		m_indexAddress = gpu::ResourceRegistry::ResolveBuffer(m_indices).deviceAddress;
		return true;
	}
}
