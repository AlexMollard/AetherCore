#include "rendering/AnimeMaterialBuffer.hpp"

#include "gpu/ResourceRegistry.hpp"
#include "utils/Expected.hpp"

namespace aether
{
	AnimeMaterialBuffer::~AnimeMaterialBuffer()
	{
		Shutdown();
	}

	bool AnimeMaterialBuffer::Initialize()
	{
		if (m_initialized)
		{
			return true;
		}
		for (Frame& frame: m_frames)
		{
			frame.handle = gpu::ResourceRegistry::CreateMappedBuffer({
			        .size = sizeof(GpuAnimeModuleData),
			        .usage = gpu::BufferUsage::Storage | gpu::BufferUsage::ShaderDeviceAddress,
			        .memoryUsage = gpu::MappedMemoryUsage::CpuToGpu,
			        .debugName = "AnimeMaterial",
			});
			if (!frame.handle.IsValid())
			{
				Shutdown();
				return false;
			}
			const auto view = gpu::ResourceRegistry::ResolveMappedBuffer(frame.handle);
			frame.mapped = static_cast<GpuAnimeModuleData*>(view.mappedPtr);
			frame.address = view.deviceAddress;
		}
		m_initialized = true;
		return true;
	}

	void AnimeMaterialBuffer::Shutdown()
	{
		for (Frame& frame: m_frames)
		{
			if (frame.handle.IsValid())
			{
				gpu::ResourceRegistry::Destroy(frame.handle);
			}
			frame = {};
		}
		m_initialized = false;
	}

	gpu::DeviceAddress AnimeMaterialBuffer::Write(const std::uint32_t frameSlot, const AnimeMaterialFrameData& data)
	{
		if (data.entries.empty())
		{
			return 0;
		}
		if (!Initialize())
		{
			return 0;
		}

		Frame& frame = m_frames[frameSlot % kMaxFramesInFlight];
		frame.mapped->settings = {
		        .scales = {data.outlineScale, data.enabled ? data.shadingStrength : 0.0f, data.faceShadowStrength, 1.0f},
		        .flags = (data.enabled ? GpuAnimeFrameSettings::kEnabled : 0u)
		                | (data.outlines ? GpuAnimeFrameSettings::kOutlines : 0u)
		                | (data.rimLighting ? GpuAnimeFrameSettings::kRimLighting : 0u),
		};
		for (const AnimeMaterialFrameEntry& entry: data.entries)
		{
			if (entry.materialIndex < MaterialBuffer::kMaxMaterials)
			{
				frame.mapped->materials[entry.materialIndex] = entry.material;
			}
		}
		gpu::ResourceRegistry::FlushMappedBuffer(frame.handle, 0, sizeof(GpuAnimeModuleData));
		return frame.address;
	}
} // namespace aether
