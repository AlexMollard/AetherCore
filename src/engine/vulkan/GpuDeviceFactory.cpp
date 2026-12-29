#include "gpu/GpuDeviceFactory.hpp"

#include "vulkan/volk.hpp"
#include "vulkan/GpuEnumConversions.hpp"
#include "vulkan/VulkanUtils.hpp"

#include "utils/Assert.hpp"

namespace aether::gpu::Factory
{

	CommandPool CreateCommandPool(Device device, const CommandPoolDesc& desc) noexcept
	{
		AE_ASSERT(device != nullptr, "CreateCommandPool: device is null");

		VkCommandPoolCreateFlags flags = 0;
		if (desc.transient)
		{
			flags |= VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
		}
		if (desc.resetCommandBuffer)
		{
			flags |= VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
		}

		const VkCommandPoolCreateInfo createInfo{
		        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
		        .flags = flags,
		        .queueFamilyIndex = desc.queueFamilyIndex,
		};

		VkCommandPool vkPool = VK_NULL_HANDLE;
		if (vkCreateCommandPool(static_cast<VkDevice>(device), &createInfo, nullptr, &vkPool) != VK_SUCCESS)
		{
			return nullptr;
		}
		return static_cast<CommandPool>(vkPool);
	}

	QueryPool CreateQueryPool(Device device, const QueryPoolDesc& desc) noexcept
	{
		AE_ASSERT(device != nullptr, "CreateQueryPool: device is null");

		VkQueryType vkType = VK_QUERY_TYPE_TIMESTAMP;
		switch (desc.type)
		{
			case QueryType::Timestamp:
				vkType = VK_QUERY_TYPE_TIMESTAMP;
				break;
			case QueryType::Occlusion:
				vkType = VK_QUERY_TYPE_OCCLUSION;
				break;
			case QueryType::PipelineStatistics:
				vkType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
				break;
		}

		const VkQueryPoolCreateInfo createInfo{
		        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
		        .queryType = vkType,
		        .queryCount = desc.count,
		};

		VkQueryPool vkPool = VK_NULL_HANDLE;
		if (vkCreateQueryPool(static_cast<VkDevice>(device), &createInfo, nullptr, &vkPool) != VK_SUCCESS)
		{
			return nullptr;
		}
		return static_cast<QueryPool>(vkPool);
	}

	void DestroyQueryPool(Device device, QueryPool pool) noexcept
	{
		if (pool == nullptr)
		{
			return;
		}
		vkDestroyQueryPool(static_cast<VkDevice>(device), static_cast<VkQueryPool>(pool), nullptr);
	}

	void ResetQueryPool(Device device, QueryPool pool, std::uint32_t firstQuery, std::uint32_t queryCount) noexcept
	{
		if (pool == nullptr)
		{
			return;
		}
		vkResetQueryPool(static_cast<VkDevice>(device), static_cast<VkQueryPool>(pool), firstQuery, queryCount);
	}

	PhysicalDeviceProperties GetPhysicalDeviceProperties(PhysicalDevice physicalDevice) noexcept
	{
		AE_ASSERT(physicalDevice != nullptr, "GetPhysicalDeviceProperties: physicalDevice is null");
		PhysicalDeviceProperties out{};
		VkPhysicalDeviceProperties props{};
		vkGetPhysicalDeviceProperties(static_cast<VkPhysicalDevice>(physicalDevice), &props);
		out.limits.timestampComputeAndGraphics = (props.limits.timestampComputeAndGraphics == VK_TRUE);
		out.limits.timestampPeriod = props.limits.timestampPeriod;
		return out;
	}

	std::uint32_t GetQueryPoolResults(Device device, QueryPool pool, std::uint32_t firstQuery, std::uint32_t queryCount, std::span<std::uint64_t> outTicks) noexcept
	{
		if (pool == nullptr || queryCount == 0)
		{
			return 0;
		}
		const std::uint32_t readable = std::min(queryCount, static_cast<std::uint32_t>(outTicks.size()));
		if (readable == 0)
		{
			return 0;
		}
		const VkResult result = vkGetQueryPoolResults(static_cast<VkDevice>(device), static_cast<VkQueryPool>(pool), firstQuery, readable, readable * sizeof(std::uint64_t), outTicks.data(), sizeof(std::uint64_t), VK_QUERY_RESULT_64_BIT);
		return result == VK_SUCCESS ? readable : 0;
	}

} // namespace aether::gpu::Factory
