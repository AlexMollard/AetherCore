#pragma once

#include <array>
#include <cstdint>

#include "gpu/GpuHandles.hpp"
#include "gpu/GpuTypes.hpp"
#include "material/MaterialBuffer.hpp"
#include "rendering/AnimeMaterialFrameData.hpp"

namespace aether
{
	class AnimeMaterialBuffer
	{
	public:
		~AnimeMaterialBuffer();

		void Shutdown();
		[[nodiscard]] gpu::DeviceAddress Write(std::uint32_t frameSlot, const AnimeMaterialFrameData& data);

	private:
		[[nodiscard]] bool Initialize();

		struct Frame
		{
			gpu::BufferHandle handle{};
			GpuAnimeModuleData* mapped = nullptr;
			gpu::DeviceAddress address = 0;
		};

		std::array<Frame, kMaxFramesInFlight> m_frames{};
		bool m_initialized = false;
	};
} // namespace aether
