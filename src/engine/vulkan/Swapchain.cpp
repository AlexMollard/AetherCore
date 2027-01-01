#include "vulkan/Swapchain.hpp"

#include "vulkan/PresentTimingTracker.hpp"

#include <chrono>
#include <format>

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include "utils/AetherExceptions.hpp"
#include "utils/Expected.hpp"
#include "utils/Logger.hpp"
#include "utils/Profiler.hpp"
#include "vulkan/VulkanUtils.hpp"
#include "vulkan/GpuEnumConversions.hpp"
#include "vulkan/VulkanContext.hpp"
#include "platform/Window.hpp"
#include "vulkan/QueueSubmit.hpp"

namespace aether
{
	namespace
	{
		gpu::Format PickDepthFormat(const VkPhysicalDevice physicalDevice)
		{
			constexpr VkFormat kCandidates[] = {
			        VK_FORMAT_D32_SFLOAT,
			        VK_FORMAT_D16_UNORM,
			};

			for (const VkFormat format: kCandidates)
			{
				VkFormatProperties props{};
				vkGetPhysicalDeviceFormatProperties(physicalDevice, format, &props);
				if ((props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0)
				{
					return gpu::FromVk(format);
				}
			}

			Throw(AetherError::Vulkan(0, "Failed to find a supported depth format."));
		}
	} // namespace

	void Swapchain::Initialize(const VulkanContext& ctx, const Window& window, const gpu::PresentMode presentMode)
	{
		// The waiter must let go of the previous handle before it is destroyed; waiting on a
		// retired swapchain is undefined.
		if (m_presentTiming != nullptr)
		{
			m_presentTiming->OnSwapchainRetired();
		}

		int w = 0;
		int h = 0;
		glfwGetFramebufferSize(window.GetHandle(), &w, &h);
		// A minimised window reports a 0x0 framebuffer and no swapchain can exist at
		// that extent, yet the minimise itself is exactly what fires the OUT_OF_DATE
		// that recreates the swapchain here - unclamped, that recreation aborts the
		// engine. 1x1 is the smallest legal extent, and the restore resize recreates
		// the swapchain at the true size.
		if (w <= 0 || h <= 0)
		{
			w = 1;
			h = 1;
		}

		auto buildSwapchain = [&](const VkPresentModeKHR presentMode)
		{
			vkb::SwapchainBuilder builder{ctx.GetDevice()};
			return builder.set_desired_format({.format = VK_FORMAT_B8G8R8A8_UNORM, .colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR})
			        .add_fallback_format({.format = VK_FORMAT_R8G8B8A8_UNORM, .colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR})
			        .set_desired_present_mode(presentMode)
			        .set_desired_extent(static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h))
			        .set_image_usage_flags(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
			        .build();
		};

		// FIFO is the only mode Vulkan guarantees exists, so it is the fallback for both of
		// the others rather than a failure.
		const auto [desired, name] = [presentMode]() -> std::pair<VkPresentModeKHR, const char*>
		{
			switch (presentMode)
			{
				case gpu::PresentMode::Mailbox:
					return {VK_PRESENT_MODE_MAILBOX_KHR, "MAILBOX"};
				case gpu::PresentMode::Immediate:
					return {VK_PRESENT_MODE_IMMEDIATE_KHR, "IMMEDIATE"};
				case gpu::PresentMode::Fifo:
					break;
			}
			return {VK_PRESENT_MODE_FIFO_KHR, "FIFO"};
		}();

		auto result = buildSwapchain(desired);
		if (!result && desired != VK_PRESENT_MODE_FIFO_KHR)
		{
			AE_WARN(LogCategory::Engine, "Swapchain {} present mode unavailable; falling back to FIFO.", name);
			result = buildSwapchain(VK_PRESENT_MODE_FIFO_KHR);
		}

		if (!result)
		{
			Throw(AetherError::Vulkan(0, "Failed to create swapchain: " + result.error().message()));
		}

		m_swapchain = result.value();
		m_presentId = 0;

		// vk-bootstrap silently substitutes FIFO when the desired mode is unsupported, so
		// report what the driver actually gave us. Measuring latency against a mode you only
		// think you asked for is how a present-mode change gets wrongly written off.
		// Once: every window resize comes through here with the same answer.
		const std::pair modes{desired, m_swapchain.present_mode};
		if (modes == std::exchange(m_reportedPresentModes, modes))
		{
			AE_VERBOSE(LogCategory::Engine, "Swapchain rebuilt at {}x{}.", w, h);
		}
		else if (m_swapchain.present_mode != desired)
		{
			AE_INFO(LogCategory::Engine, "Swapchain {} present mode unsupported; driver selected mode {}.", name, static_cast<int>(m_swapchain.present_mode));
		}
		else
		{
			AE_INFO(LogCategory::Engine, "Swapchain present mode: {}", name);
		}

		m_images = m_swapchain.get_images().value();
		m_imageViews = m_swapchain.get_image_views().value();
		m_depthFormat = PickDepthFormat(ctx.GetDevice().physical_device);
		m_allocator = ctx.GetAllocator();
		m_graphicsQueueFamily = ctx.GetGraphicsQueueFamily();

		VkDevice device = ctx.GetDevice().device;
		m_device = device;
		m_shutdown = false;

		const VkImageCreateInfo depthImageInfo{
		        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		        .imageType = VK_IMAGE_TYPE_2D,
		        .format = gpu::ToVk(m_depthFormat),
		        .extent =
		                {
		                        .width = m_swapchain.extent.width,
		                        .height = m_swapchain.extent.height,
		                        .depth = 1,
		                },
		        .mipLevels = 1,
		        .arrayLayers = 1,
		        .samples = VK_SAMPLE_COUNT_1_BIT,
		        .tiling = VK_IMAGE_TILING_OPTIMAL,
		        .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
		        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
		};
		const VmaAllocationCreateInfo depthAllocInfo{
		        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
		};
		VmaAllocationInfo allocInfo{};
		const VkResult depthResult = vmaCreateImage(m_allocator, &depthImageInfo, &depthAllocInfo, &m_depthImage, &m_depthAllocation, &allocInfo);
		if (depthResult != VK_SUCCESS)
		{
			Throw(AetherError::Vulkan(static_cast<int32_t>(depthResult), "Failed to create depth image."));
		}
		// A freshly created image is UNDEFINED, and this runs again on every swapchain
		// recreation. Without resetting the tracked layout, the barrier after a resize was
		// recorded as OPTIMAL -> OPTIMAL and transitioned nothing, so the depth attachment
		// was still UNDEFINED when the frame that declared it OPTIMAL was submitted.
		m_depthLayout = VK_IMAGE_LAYOUT_UNDEFINED;

		const VkImageViewCreateInfo depthViewInfo{
		        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		        .image = m_depthImage,
		        .viewType = VK_IMAGE_VIEW_TYPE_2D,
		        .format = gpu::ToVk(m_depthFormat),
		        .subresourceRange =
		                {
		                        .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
		                        .baseMipLevel = 0,
		                        .levelCount = 1,
		                        .baseArrayLayer = 0,
		                        .layerCount = 1,
		                },
		};
		if (vkCreateImageView(device, &depthViewInfo, nullptr, &m_depthView) != VK_SUCCESS)
		{
			Throw(AetherError::Vulkan(0, "Failed to create depth image view."));
		}

		for (auto& frame: m_frames)
		{
			VkCommandPoolCreateInfo poolInfo{};
			poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
			poolInfo.queueFamilyIndex = m_graphicsQueueFamily;

			if (vkCreateCommandPool(device, &poolInfo, nullptr, &frame.commandPool) != VK_SUCCESS)
			{
				Throw(AetherError::Vulkan(0, "Failed to create swapchain command pool."));
			}

			VkCommandBufferAllocateInfo bufAllocInfo{};
			bufAllocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
			bufAllocInfo.commandPool = frame.commandPool;
			bufAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
			bufAllocInfo.commandBufferCount = 1;

			if (vkAllocateCommandBuffers(device, &bufAllocInfo, &frame.commandBuffer) != VK_SUCCESS)
			{
				Throw(AetherError::Vulkan(0, "Failed to allocate swapchain command buffer."));
			}

			const VkSemaphoreCreateInfo semInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
			if (vkCreateSemaphore(device, &semInfo, nullptr, &frame.imageAvailable) != VK_SUCCESS)
			{
				Throw(AetherError::Vulkan(0, "Failed to create image available semaphore."));
			}

			VkFenceCreateInfo fenceInfo{};
			fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
			fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
			if (vkCreateFence(device, &fenceInfo, nullptr, &frame.inFlight) != VK_SUCCESS)
			{
				Throw(AetherError::Vulkan(0, "Failed to create in-flight fence."));
			}
		}

		const VkSemaphoreCreateInfo semInfo2{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
		m_renderFinishedSemaphores.resize(m_images.size(), VK_NULL_HANDLE);
		for (auto& sem: m_renderFinishedSemaphores)
		{
			if (vkCreateSemaphore(device, &semInfo2, nullptr, &sem) != VK_SUCCESS)
			{
				Throw(AetherError::Vulkan(0, "Failed to create render finished semaphore."));
			}
		}

		for (std::size_t i = 0; i < m_images.size(); ++i)
		{
			const std::string imgName = std::format("Swapchain.Color[{}]", i);
			const std::string viewName = std::format("Swapchain.Color[{}].View", i);
			vkutil::SetObjectName(device, reinterpret_cast<std::uint64_t>(m_images[i]), VK_OBJECT_TYPE_IMAGE, imgName.c_str());
			vkutil::SetObjectName(device, reinterpret_cast<std::uint64_t>(m_imageViews[i]), VK_OBJECT_TYPE_IMAGE_VIEW, viewName.c_str());
		}
		vkutil::SetObjectName(device, reinterpret_cast<std::uint64_t>(m_depthImage), VK_OBJECT_TYPE_IMAGE, "Swapchain.Depth");
		vkutil::SetObjectName(device, reinterpret_cast<std::uint64_t>(m_depthView), VK_OBJECT_TYPE_IMAGE_VIEW, "Swapchain.Depth.View");
		for (std::size_t i = 0; i < kMaxFramesInFlight; ++i)
		{
			const std::string cbName = std::format("Swapchain.CmdBuf[{}]", i);
			vkutil::SetObjectName(device, reinterpret_cast<std::uint64_t>(m_frames[i].commandBuffer), VK_OBJECT_TYPE_COMMAND_BUFFER, cbName.c_str());
		}

		AE_INFO(LogCategory::Vulkan, "Swapchain initialized. {}x{} format={}", m_swapchain.extent.width, m_swapchain.extent.height, static_cast<int>(m_swapchain.image_format));
	}

	void Swapchain::Shutdown(VkDevice device)
	{
		if (device == VK_NULL_HANDLE || m_shutdown)
		{
			return;
		}
		m_shutdown = true;

		// Before anything is destroyed, not after: this is the function that frees the handle,
		// so it is the one place that covers both a recreate and engine teardown. Retiring
		// only in Initialize() left the waiter inside vkWaitForPresentKHR on a swapchain this
		// function had already destroyed.
		if (m_presentTiming != nullptr)
		{
			m_presentTiming->OnSwapchainRetired();
		}

		if (m_depthView != VK_NULL_HANDLE)
		{
			vkDestroyImageView(device, m_depthView, nullptr);
			m_depthView = VK_NULL_HANDLE;
		}
		if (m_depthImage != VK_NULL_HANDLE)
		{
			vmaDestroyImage(m_allocator, m_depthImage, m_depthAllocation);
			m_depthImage = VK_NULL_HANDLE;
			m_depthAllocation = VK_NULL_HANDLE;
		}
		m_depthFormat = gpu::Format::Undefined;

		for (auto& frame: m_frames)
		{
			if (frame.inFlight != VK_NULL_HANDLE)
			{
				vkDestroyFence(device, frame.inFlight, nullptr);
				frame.inFlight = VK_NULL_HANDLE;
			}
			if (frame.imageAvailable != VK_NULL_HANDLE)
			{
				vkDestroySemaphore(device, frame.imageAvailable, nullptr);
				frame.imageAvailable = VK_NULL_HANDLE;
			}
			if (frame.commandPool != VK_NULL_HANDLE)
			{
				vkDestroyCommandPool(device, frame.commandPool, nullptr);
				frame.commandPool = VK_NULL_HANDLE;
				frame.commandBuffer = VK_NULL_HANDLE;
			}
		}

		for (auto& sem: m_renderFinishedSemaphores)
		{
			if (sem != VK_NULL_HANDLE)
			{
				vkDestroySemaphore(device, sem, nullptr);
			}
		}
		m_renderFinishedSemaphores.clear();

		for (auto* view: m_imageViews)
		{
			vkDestroyImageView(device, view, nullptr);
		}
		m_imageViews.clear();
		m_images.clear();

		vkb::destroy_swapchain(m_swapchain);
	}

	void Swapchain::BeginFrame(VkDevice device)
	{
		m_frameValid = false;

		const FrameSync& frame = m_frames[m_currentFrame];

		{
			const auto fenceStart = std::chrono::steady_clock::now();
			AE_PROFILE_ZONE();
			if (vkWaitForFences(device, 1, &frame.inFlight, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
			{
				Throw(AetherError::Vulkan(0, "Failed to wait for fence."));
			}
			AE_PROFILE_PLOT("Swapchain/FenceWaitNs", static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - fenceStart).count()));
		}

		VkResult acquireResult = VK_SUCCESS;
		{
			const auto acquireStart = std::chrono::steady_clock::now();
			AE_PROFILE_ZONE();
			acquireResult = vkAcquireNextImageKHR(device, m_swapchain.swapchain, UINT64_MAX, frame.imageAvailable, VK_NULL_HANDLE, &m_imageIndex);
			AE_PROFILE_PLOT("Swapchain/AcquireImageNs", static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - acquireStart).count()));
		}

		if (acquireResult == VK_ERROR_OUT_OF_DATE_KHR)
		{
			AE_VERBOSE(LogCategory::Vulkan, "Swapchain out of date - recreation needed.");
			m_needsRecreation.store(true, std::memory_order_release);
			return;
		}

		if (acquireResult == VK_SUBOPTIMAL_KHR)
		{
			AE_VERBOSE(LogCategory::Vulkan, "Swapchain suboptimal - will recreate after present.");
			m_needsRecreation.store(true, std::memory_order_release);
		}
		else if (acquireResult != VK_SUCCESS)
		{
			// No image was acquired and imageAvailable was not signaled. Leave the
			// in-flight fence signaled and prevent recording/submission for this frame.
			Throw(AetherError::Vulkan(acquireResult, std::format("Failed to acquire swapchain image (VkResult {}).", static_cast<int>(acquireResult))));
		}

		if (vkResetFences(device, 1, &frame.inFlight) != VK_SUCCESS)
		{
			Throw(AetherError::Vulkan(0, "Failed to reset in-flight fence."));
		}
		if (vkResetCommandPool(device, frame.commandPool, 0) != VK_SUCCESS)
		{
			Throw(AetherError::Vulkan(0, "Failed to reset command pool."));
		}

		const VkCommandBufferBeginInfo beginInfo{
		        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
		};
		if (vkBeginCommandBuffer(frame.commandBuffer, &beginInfo) != VK_SUCCESS)
		{
			Throw(AetherError::Vulkan(0, "Failed to begin commands buffer."));
		}

		vkutil::TransitionImage(frame.commandBuffer,
		        m_images[m_imageIndex],
		        VK_IMAGE_LAYOUT_UNDEFINED,
		        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
		        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
		        VK_ACCESS_2_NONE,
		        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
		        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

		// Depth layout transition. On the first frame the image is truly UNDEFINED;
		const bool depthIsFirstFrame = (m_depthLayout == VK_IMAGE_LAYOUT_UNDEFINED);
		const VkPipelineStageFlags2 depthSrcStage = depthIsFirstFrame ? VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT : (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT);
		const VkAccessFlags2 depthSrcAccess = depthIsFirstFrame ? VK_ACCESS_2_NONE : VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		vkutil::TransitionImage(frame.commandBuffer,
		        m_depthImage,
		        m_depthLayout,
		        VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
		        depthSrcStage,
		        depthSrcAccess,
		        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT,
		        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
		        VK_IMAGE_ASPECT_DEPTH_BIT);
		m_depthLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;

		m_frameValid = true;
	}

	void Swapchain::SubmitAndPresent(VkQueue graphicsQueue, VkQueue presentQueue, gpu::TimelineSemaphoreHandle extraWaitSemaphore, std::uint64_t extraWaitValue, void* transferWaitSemaphore, std::uint64_t transferWaitValue)
	{
		auto* vkExtraWait = extraWaitSemaphore ? extraWaitSemaphore->semaphore : VK_NULL_HANDLE;
		auto* vkTransferWait = static_cast<VkSemaphore>(transferWaitSemaphore);

		if (!m_frameValid)
		{
			m_currentFrame = (m_currentFrame + 1) % kMaxFramesInFlight;
			return;
		}

		const FrameSync& frame = m_frames[m_currentFrame];
		VkCommandBuffer cmd = frame.commandBuffer;

		if (m_prePresentCapture)
		{
			m_prePresentCapture(static_cast<void*>(cmd), static_cast<void*>(m_images[m_imageIndex]), GetExtent());
		}

		vkutil::TransitionImage(cmd,
		        m_images[m_imageIndex],
		        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
		        VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
		        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
		        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
		        VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
		        VK_ACCESS_2_NONE);

		{
			const auto endStart = std::chrono::steady_clock::now();
			AE_PROFILE_ZONE_N("Swapchain.EndCommandBuffer");
			if (vkEndCommandBuffer(cmd) != VK_SUCCESS)
			{
				Throw(AetherError::Vulkan(0, "Failed to end command buffer."));
			}
			AE_PROFILE_PLOT("Swapchain/EndCommandBufferNs", static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - endStart).count()));
		}

		VkSemaphore renderFinished = m_renderFinishedSemaphores[m_imageIndex];

		const VkSemaphoreSubmitInfo imageWait{
		        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
		        .semaphore = frame.imageAvailable,
		        .value = 0,
		        .stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
		};

		const VkSemaphoreSubmitInfo extraWait{
		        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
		        .semaphore = vkExtraWait,
		        .value = extraWaitValue,
		        .stageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
		};

		// TransferManager uploads feed vertex input, indirect args and shader reads, so
		// the whole frame waits (once per frame; the value is almost always signalled
		// long before this submit reaches the GPU).
		const VkSemaphoreSubmitInfo transferWait{
		        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
		        .semaphore = vkTransferWait,
		        .value = transferWaitValue,
		        .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
		};

		VkSemaphoreSubmitInfo waitInfos[3] = {imageWait, imageWait, imageWait};
		std::uint32_t waitCount = 1;
		if (extraWaitSemaphore != VK_NULL_HANDLE)
		{
			waitInfos[waitCount++] = extraWait;
		}
		if (vkTransferWait != VK_NULL_HANDLE)
		{
			waitInfos[waitCount++] = transferWait;
		}

		const VkCommandBufferSubmitInfo cmdInfo{
		        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
		        .commandBuffer = cmd,
		};

		const VkSemaphoreSubmitInfo signalInfo{
		        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
		        .semaphore = renderFinished,
		        .value = 0,
		        .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
		};

		const VkSubmitInfo2 submit{
		        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
		        .waitSemaphoreInfoCount = waitCount,
		        .pWaitSemaphoreInfos = waitInfos,
		        .commandBufferInfoCount = 1,
		        .pCommandBufferInfos = &cmdInfo,
		        .signalSemaphoreInfoCount = 1,
		        .pSignalSemaphoreInfos = &signalInfo,
		};
		{
			const auto submitStart = std::chrono::steady_clock::now();
			AE_PROFILE_ZONE_N("Swapchain.QueueSubmit");
			const std::lock_guard<std::mutex> queueLock(aether::vulkan::QueueSubmitMutex());
			const VkResult submitResult = vkQueueSubmit2(graphicsQueue, 1, &submit, frame.inFlight);
			AE_PROFILE_PLOT("Swapchain/QueueSubmitNs", static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - submitStart).count()));
			if (submitResult == VK_ERROR_DEVICE_LOST)
			{
				AE_ERROR(LogCategory::Vulkan, "VK_ERROR_DEVICE_LOST on vkQueueSubmit2 (frame {}). GPU has crashed - check validation output above.", m_currentFrame);
				std::terminate();
			}
			if (submitResult != VK_SUCCESS)
			{
				Throw(AetherError::Vulkan(static_cast<int32_t>(submitResult), "Failed to submit queue."));
			}
		}

		// Present ids must increase strictly within a swapchain, and restart with each new
		// one; they are the handle vkWaitForPresentKHR uses to identify a frame.
		const std::uint64_t presentId = m_presentTiming != nullptr ? ++m_presentId : 0;
		const VkPresentIdKHR presentIdInfo{
		        .sType = VK_STRUCTURE_TYPE_PRESENT_ID_KHR,
		        .pNext = nullptr,
		        .swapchainCount = 1,
		        .pPresentIds = &presentId,
		};
		const VkPresentInfoKHR presentInfo{
		        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
		        .pNext = presentId != 0 ? &presentIdInfo : nullptr,
		        .waitSemaphoreCount = 1,
		        .pWaitSemaphores = &renderFinished,
		        .swapchainCount = 1,
		        .pSwapchains = &m_swapchain.swapchain,
		        .pImageIndices = &m_imageIndex,
		};
		VkResult presentResult = VK_SUCCESS;
		{
			const auto presentStart = std::chrono::steady_clock::now();
			AE_PROFILE_ZONE_N("Swapchain.QueuePresent");
			const std::lock_guard<std::mutex> queueLock(aether::vulkan::QueueSubmitMutex());
			presentResult = vkQueuePresentKHR(presentQueue, &presentInfo);
			AE_PROFILE_PLOT("Swapchain/PresentNs", static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - presentStart).count()));
		}
		if (presentResult == VK_SUCCESS && presentId != 0)
		{
			m_presentTiming->OnPresented(m_swapchain.swapchain, presentId, m_frameLatchTimeNs);
		}
		if (presentResult == VK_ERROR_DEVICE_LOST)
		{
			AE_ERROR(LogCategory::Vulkan, "VK_ERROR_DEVICE_LOST on vkQueuePresentKHR (frame {}). GPU has crashed - check validation output above.", m_currentFrame);
			std::terminate();
		}
		if (presentResult == VK_ERROR_OUT_OF_DATE_KHR || presentResult == VK_SUBOPTIMAL_KHR)
		{
			m_needsRecreation.store(true, std::memory_order_release);
		}

		m_currentFrame = (m_currentFrame + 1) % kMaxFramesInFlight;
	}

	VkCommandBuffer Swapchain::GetCurrentCommandBuffer() const
	{
		if (!m_frameValid)
		{
			return VK_NULL_HANDLE;
		}
		return m_frames[m_currentFrame].commandBuffer;
	}

	gpu::Extent2D Swapchain::GetExtent() const
	{
		return gpu::Extent2D(m_swapchain.extent);
	}

	gpu::Format Swapchain::GetImageFormat() const
	{
		return gpu::FromVk(m_swapchain.image_format);
	}

	gpu::Format Swapchain::GetDepthFormat() const
	{
		return m_depthFormat;
	}

	VkImage Swapchain::GetCurrentImage() const
	{
		return m_frameValid ? m_images[m_imageIndex] : VK_NULL_HANDLE;
	}

	VkImageView Swapchain::GetCurrentImageView() const
	{
		return m_frameValid ? m_imageViews[m_imageIndex] : VK_NULL_HANDLE;
	}

	std::uint32_t Swapchain::GetCurrentImageIndex() const
	{
		return m_frameValid ? m_imageIndex : UINT32_MAX;
	}

	VkImage Swapchain::GetDepthImage() const
	{
		return m_depthImage;
	}

	VkImageView Swapchain::GetDepthImageView() const
	{
		return m_depthView;
	}

	bool Swapchain::IsFrameValid() const
	{
		return m_frameValid;
	}

	bool Swapchain::NeedsRecreation() const
	{
		return m_needsRecreation.load(std::memory_order_acquire);
	}

	void Swapchain::ClearRecreationFlag()
	{
		m_needsRecreation.store(false, std::memory_order_release);
	}

	void Swapchain::RequestRecreation()
	{
		m_needsRecreation.store(true, std::memory_order_release);
	}
} // namespace aether
