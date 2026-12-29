#include "gpu/Semaphore.hpp"

#include "vulkan/volk.hpp"
#include "utils/Assert.hpp"
#include "utils/Logger.hpp"
#include "utils/LogCategory.hpp"
#include "vulkan/VulkanUtils.hpp"

namespace aether::gpu
{
	TimelineSemaphoreHandle CreateTimelineSemaphore(const TimelineSemaphoreDesc& desc) noexcept
	{
		auto* device = static_cast<VkDevice>(desc.device);
		if (device == VK_NULL_HANDLE)
		{
			return nullptr;
		}

		const VkSemaphoreTypeCreateInfo timelineTypeInfo{
		        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
		        .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
		        .initialValue = desc.initialValue,
		};
		const VkSemaphoreCreateInfo semInfo{
		        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
		        .pNext = &timelineTypeInfo,
		};

		auto* data = new detail::TimelineSemaphoreData;
		if (vkCreateSemaphore(device, &semInfo, nullptr, &data->semaphore) != VK_SUCCESS)
		{
			AE_ERROR(LogCategory::Vulkan, "gpu::CreateTimelineSemaphore: vkCreateSemaphore failed.");
			delete data;
			return nullptr;
		}

		if (desc.debugName != nullptr)
		{
			vkutil::SetObjectName(device, reinterpret_cast<std::uint64_t>(data->semaphore), VK_OBJECT_TYPE_SEMAPHORE, desc.debugName);
		}

		return data;
	}

	void DestroyTimelineSemaphore(Device device, TimelineSemaphoreHandle sem) noexcept
	{
		if (sem == nullptr)
		{
			return;
		}
		auto* vkDevice = static_cast<VkDevice>(device);
		if (vkDevice != VK_NULL_HANDLE && sem->semaphore != VK_NULL_HANDLE)
		{
			vkDestroySemaphore(vkDevice, sem->semaphore, nullptr);
		}
		delete sem;
	}

} // namespace aether::gpu
