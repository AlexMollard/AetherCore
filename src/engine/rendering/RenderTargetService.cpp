#include "RenderTargetService.hpp"
#include <algorithm>
#include <glm/glm.hpp>
#include <stdexcept>
#include <string>
#include "gpu/GpuEnums.hpp"
#include "gpu/GpuTypes.hpp"
#include "gpu/BindlessManager.hpp"
#include "camera/CameraManager.hpp"
#include "passes/CullPass.hpp"
#include "rendering/LightingManager.hpp"
#include "material/MaterialBuffer.hpp"
#include "material/EffectParamBuffer.hpp"
#include "rendering/Renderer.hpp"
#include "rendering/WorldRenderer.hpp"
#include "scene/CameraComponents.hpp"
#include "utils/Assert.hpp"
#include "utils/Expected.hpp"
#include "vulkan/GpuEnumConversions.hpp"
#include "vulkan/Swapchain.hpp"
#include "vulkan/VulkanContext.hpp"
#include "scene/World.hpp"
#include "scene/GrassBenderExtraction.hpp"
#include "rendering/RenderFramePacket.hpp"
#include "utils/Profiler.hpp"

namespace aether
{
	void RenderTargetService::Initialize(VulkanContext& context, const RenderQueueSharedPipelines& pipelines)
	{
		AE_PROFILE_ZONE();
		m_context = &context;
		m_sharedPipelines = &pipelines;
	}

	void RenderTargetService::Shutdown()
	{
		AE_PROFILE_ZONE();
		for (auto& [id, rt]: m_targets)
		{
			(void) id;
			rt.renderQueue->Shutdown();
			if (rt.constants)
			{
				rt.constants->Shutdown();
			}
		}
		m_targets.clear();
	}

	void RenderTargetService::BindRuntime(const FrameContext& frame)
	{
		AE_PROFILE_ZONE();
		AE_ASSERT(frame.graph != nullptr, "RenderTargetService::BindRuntime: frame.graph is null");
		AE_ASSERT(frame.bindless != nullptr, "RenderTargetService::BindRuntime: frame.bindless is null");
		AE_ASSERT(frame.cameras != nullptr, "RenderTargetService::BindRuntime: frame.cameras is null");
		AE_ASSERT(frame.lighting != nullptr, "RenderTargetService::BindRuntime: frame.lighting is null");
		AE_ASSERT(frame.renderer != nullptr, "RenderTargetService::BindRuntime: frame.renderer is null");
		AE_ASSERT(frame.materials != nullptr, "RenderTargetService::BindRuntime: frame.materials is null");
		AE_ASSERT(frame.cullPass != nullptr, "RenderTargetService::BindRuntime: frame.cullPass is null");
		AE_ASSERT(frame.frameIndex, "RenderTargetService::BindRuntime: frame.frameIndex is empty");
		AE_ASSERT(m_context != nullptr, "RenderTargetService::BindRuntime: Initialize() was not called");

		m_graph = frame.graph;
		m_bindlessManager = frame.bindless;
		m_cameraManager = frame.cameras;
		m_lightingManager = frame.lighting;
		m_renderer = frame.renderer;
		m_materialBuffer = frame.materials;
		m_effectParamBuffer = frame.effectParams;
		m_cullPass = frame.cullPass;
		m_getFrameIndex = frame.frameIndex;
		m_device = static_cast<gpu::Device>(m_context->GetDevice().device);
		m_depthFormat = frame.depthFormat;
		m_forwardColorFormat = frame.colorFormat;
	}

	void RenderTargetService::OnRenderGraphReset(const gpu::Device device, const gpu::Format depthFormat, const gpu::Format forwardColorFormat)
	{
		AE_PROFILE_ZONE();
		m_device = device;
		m_depthFormat = depthFormat;
		m_forwardColorFormat = forwardColorFormat;

		if (m_graph == nullptr || m_bindlessManager == nullptr)
		{
			return;
		}

		for (auto& [id, rt]: m_targets)
		{
			rt.rgColor = m_graph->CreateTransientColor(m_forwardColorFormat, gpu::Extent2D{rt.extent.width, rt.extent.height}, gpu::ImageUsage::Sampled);
			const std::uint32_t slot = m_graph->EnsureBindlessSampled(rt.rgColor);
			if (slot == 0xFFFFFFFFu)
			{
				Throw(AetherError::Engine("RenderTargetService: failed to bindless-register transient RTT color for target id=" + std::to_string(id)));
			}
			rt.rgDepth = m_graph->CreateTransientDepth(m_depthFormat, gpu::Extent2D{rt.extent.width, rt.extent.height});
		}
	}

	void RenderTargetService::RegisterPasses()
	{
		AE_PROFILE_ZONE();
		for (const auto& [id, _]: m_targets)
		{
			(void) _;
			RegisterPassFor(id);
		}
	}

	void RenderTargetService::SetGrassFrame(const FrameConstants& frame, const std::vector<GrassTargetFrame>& targets)
	{
		m_grassElapsedTime = frame.elapsedTime;
		m_grassBenders.clear();
		for (const auto& target: targets) m_grassBenders.push_back({target.targetId, target.benders});
	}

	void RenderTargetService::ExtractGrassFrames(const World& world, std::vector<GrassTargetFrame>& targets) const
	{
		targets.clear();
		if (!m_cameraManager) return;
		for (const auto& [id, target]: m_targets)
		{
			if (const auto* camera = m_cameraManager->TryGet(CameraHandle{target.cameraHandleRaw}))
			{
				targets.push_back({id, ExtractGrassBenders(world, camera->GetPosition())});
			}
		}
	}

	void RenderTargetService::AppendCameraPositions(std::vector<glm::vec3>& positions) const
	{
		if (m_cameraManager == nullptr) return;
		for (const auto& [id, target]: m_targets)
		{
			if (const auto* camera = m_cameraManager->TryGet(CameraHandle{target.cameraHandleRaw}))
			{
				positions.push_back(camera->GetPosition());
			}
		}
	}

	void RenderTargetService::PrepareQueues(const std::uint32_t drawSlot, World& world)
	{
		AE_PROFILE_ZONE();
		for (auto& [_, rt]: m_targets)
		{
			rt.renderQueue->SetWriteSlot(drawSlot);
			rt.renderQueue->Clear(drawSlot);
			// Each target has its own camera, and transparent geometry has to be ordered
			// against the eye that will actually see it rather than the main view's.
			const Camera* const cam = (m_cameraManager != nullptr) ? m_cameraManager->TryGet(CameraHandle{rt.cameraHandleRaw}) : nullptr;
			WorldRenderer::Flush(world, *rt.renderQueue, cam ? cam->GetPosition() : glm::vec3(0.0f), false, ecs::CameraRenderRootForBacking(world, rt.cameraHandleRaw));
		}
	}

	void RenderTargetService::ClearAllQueues()
	{
		AE_PROFILE_ZONE();
		for (auto& [_, rt]: m_targets)
		{
			if (rt.renderQueue)
			{
				rt.renderQueue->DiscardAllPending();
			}
		}
	}

	void RenderTargetService::DiscardPendingQueues(const std::uint32_t slot)
	{
		AE_PROFILE_ZONE();
		for (auto& [_, rt]: m_targets)
		{
			if (rt.renderQueue)
			{
				rt.renderQueue->DiscardPending(slot);
			}
		}
	}

	void RenderTargetService::SetAnimationDatabase(const AnimationDatabase* animationDb)
	{
		for (auto& [_, rt]: m_targets)
		{
			rt.renderQueue->SetAnimationDatabase(animationDb);
		}
	}

	void RenderTargetService::ForEachRenderQueue(const std::function<void(RenderQueue&)>& fn)
	{
		for (auto& [_, rt]: m_targets)
		{
			if (rt.renderQueue)
			{
				fn(*rt.renderQueue);
			}
		}
	}

	Expected<std::uint32_t> RenderTargetService::CreateCameraRenderTarget(const std::uint32_t cameraHandleRaw, const gpu::Extent2D extent)
	{
		AE_PROFILE_ZONE();
		AE_ASSERT_ALWAYS(m_context && m_graph && m_bindlessManager, "RenderTargetService: runtime dependencies not bound before CreateCameraRenderTarget.");
		// Extent is external input (script layer); a zero dimension would otherwise feed a
		// divide-by-zero aspect into the RTT cull pass's projection every frame.
		if (extent.width == 0u || extent.height == 0u)
		{
			AE_UNEXPECTED(AetherError::Engine("RenderTargetService: camera render target extent must be non-zero (got " + std::to_string(extent.width) + "x" + std::to_string(extent.height) + ")"));
		}

		const std::uint32_t id = m_nextId++;
		Entry rt{};
		rt.cameraHandleRaw = cameraHandleRaw;
		rt.extent = extent;
		rt.debugName = "CameraRT_" + std::to_string(id);

		rt.rgColor = m_graph->CreateTransientColor(m_forwardColorFormat, extent, gpu::ImageUsage::Sampled);
		const std::uint32_t slot = m_graph->EnsureBindlessSampled(rt.rgColor);
		if (slot == 0xFFFFFFFFu)
		{
			AE_UNEXPECTED(AetherError::Engine("failed to register transient color image as bindless sampled"));
		}
		rt.rgDepth = m_graph->CreateTransientDepth(m_depthFormat, extent);

		rt.constants = std::make_unique<FrameConstantsBuffer>();
		rt.constants->Initialize();
		rt.renderQueue = std::make_unique<RenderQueue>();
		rt.renderQueue->Initialize(*m_sharedPipelines, RenderQueueConfig{.debugName = rt.debugName.c_str()});

		m_targets.emplace(id, std::move(rt));
		RegisterPassFor(id);
		return id;
	}

	void RenderTargetService::DestroyCameraRenderTarget(const std::uint32_t id)
	{
		AE_PROFILE_ZONE();
		if (id == 0 || m_graph == nullptr)
		{
			return;
		}

		auto it = m_targets.find(id);
		if (it == m_targets.end())
		{
			return;
		}
		if (m_lightingManager != nullptr && it->second.lightViewId != kInvalidLightView)
		{
			m_lightingManager->UnregisterView(it->second.lightViewId);
			it->second.lightViewId = kInvalidLightView;
		}

		m_graph->RemovePass("$CameraRT_" + std::to_string(id));
		m_graph->RemovePass("$CullDraws_RTT_" + std::to_string(id));
		m_graph->RemovePreparedDrawList(it->second.drawList);
		m_graph->ReleaseImage(it->second.rgColor);
		m_graph->ReleaseImage(it->second.rgDepth);

		it->second.renderQueue->Shutdown();
		if (it->second.constants)
		{
			it->second.constants->Shutdown();
		}

		m_targets.erase(it);
	}

	RGImage RenderTargetService::GetRenderTargetColorImage(const std::uint32_t id) const
	{
		auto it = m_targets.find(id);
		if (it == m_targets.end())
		{
			return {};
		}
		return it->second.rgColor;
	}

	std::uint32_t RenderTargetService::GetRenderTargetBindlessSlot(const std::uint32_t id) const
	{
		if (m_graph == nullptr)
		{
			return 0xFFFFFFFFu;
		}
		auto it = m_targets.find(id);
		if (it == m_targets.end())
		{
			return 0xFFFFFFFFu;
		}
		return m_graph->GetBindlessSampledSlot(it->second.rgColor);
	}

	bool RenderTargetService::HasTarget(const std::uint32_t id) const
	{
		return m_targets.contains(id);
	}

	void RenderTargetService::RegisterPassFor(const std::uint32_t id)
	{
		if (m_graph == nullptr || m_cameraManager == nullptr || m_lightingManager == nullptr || m_renderer == nullptr || m_materialBuffer == nullptr || m_cullPass == nullptr || m_bindlessManager == nullptr)
		{
			return;
		}

		auto it = m_targets.find(id);
		if (it == m_targets.end())
		{
			return;
		}

		const std::string idStr = std::to_string(id);
		const RGImage color = it->second.rgColor;
		const RGImage depth = it->second.rgDepth;
		const gpu::Extent2D extent = it->second.extent;
		const gpu::PipelineView cullPipeline = m_cullPass->GetSinglePipeline();
		it->second.drawList = m_graph->CreatePreparedDrawList("CameraRTDraws_" + idStr);

		auto cullPass = m_graph->AddComputePass("$CullDraws_RTT_" + idStr);
		cullPass.HasSideEffects("produces render-target RenderQueue prepared draw state")
		        .ProducesDrawList(it->second.drawList)
		        .ExecuteCompute(
		                [this, id, cullPipeline](PassContext& ctx)
		                {
			                auto rit = m_targets.find(id);
			                if (rit == m_targets.end())
			                {
				                return;
			                }

			                const Camera* cam = m_cameraManager->TryGet(CameraHandle{rit->second.cameraHandleRaw});
			                if (cam == nullptr || !rit->second.constants)
			                {
				                rit->second.renderQueue->DiscardPending(ctx.frameSlot);
				                return;
			                }

			                const float aspect = static_cast<float>(rit->second.extent.width) / static_cast<float>(rit->second.extent.height);

			                FrameConstants fc{};
			                fc.view = cam->GetViewMatrix();
			                fc.proj = cam->GetProjectionMatrix(aspect);
			                fc.viewProj = fc.proj * fc.view;
			                fc.cameraWorldPos = glm::vec4(cam->GetPosition(), 1.0f);
			                fc.visibilityCameraWorldPos = fc.cameraWorldPos;
			                fc.elapsedTime = m_grassElapsedTime;
			                if (const auto benders = std::ranges::find_if(m_grassBenders, [id](const auto& entry) { return entry.id == id; }); benders != m_grassBenders.end())
			                {
				                for (std::size_t i = 0; i < benders->frame.positions.size(); ++i)
				                {
					                fc.grassBenders[i] = benders->frame.positions[i];
					                fc.grassBenderParams[i] = benders->frame.parameters[i];
				                }
			                }
			                fc.materialBufferAddr = m_materialBuffer->GetDeviceAddressU64();
			                fc.effectParamBufferAddr = (m_effectParamBuffer != nullptr) ? m_effectParamBuffer->GetDeviceAddressU64() : 0;
			                fc.sunDirectionIntensity = m_renderer->GetDirectionalLightVector();
			                fc.ambientColor = m_renderer->GetAmbientLightVector();
			                fc.sunColor = m_renderer->GetSunColorVector();
			                fc.skyHorizonColor = m_renderer->GetSkyHorizonColorVector();
			                fc.skyZenithColor = m_renderer->GetSkyZenithColorVector();
			                fc.skyVoidColor = m_renderer->GetSkyVoidColorVector();
			                fc.fogParams = m_renderer->GetFogParams();
			                fc.skyParams = m_renderer->GetSkyParams();
			                fc.shadingParams = m_renderer->GetShadingParams();
			                fc.objectAmbient = m_renderer->GetObjectAmbientVector();
			                fc.objectLight0Direction = m_renderer->GetObjectLight0DirectionVector();
			                fc.objectLight0Color = m_renderer->GetObjectLight0ColorVector();
			                fc.objectLight1Direction = m_renderer->GetObjectLight1DirectionVector();
			                fc.objectLight1Color = m_renderer->GetObjectLight1ColorVector();

			                const auto frameIdx = ctx.frameSlot;
			                if (rit->second.lightViewId == kInvalidLightView)
			                {
				                rit->second.lightViewId = m_lightingManager->RegisterView(rit->second.debugName);
			                }
			                const bool lit = rit->second.lightViewId != kInvalidLightView && m_lightingManager->PrepareView(rit->second.lightViewId, frameIdx, fc.view, fc.proj, cam->GetNearPlane(), gpu::Extent2D(rit->second.extent), fc);
			                rit->second.constants->Write(frameIdx, fc);
			                const gpu::DeviceAddress frameAddr = rit->second.constants->GetDeviceAddress(frameIdx);

			                if (lit)
			                {
				                m_lightingManager->RecordBinLights(rit->second.lightViewId, frameIdx, ctx.recorder.View());
			                }
			                rit->second.renderQueue->PrepareAndDispatch(ctx.recorder, frameAddr, cullPipeline, ctx.frameSlot);
		                })
		        .OnDebugDisabled(
		                [this, id](PassContext& ctx)
		                {
			                if (auto rit = m_targets.find(id); rit != m_targets.end())
			                {
				                rit->second.renderQueue->DiscardPending(ctx.frameSlot);
			                }
		                });

		m_graph->AddPass("$CameraRT_" + idStr)
		        .ConsumesDrawList(it->second.drawList)
		        .WriteColor(color, gpu::LoadOp::Clear, gpu::StoreOp::Store, ClearColorValue(0.02f, 0.02f, 0.03f, 1.0f))
		        .WriteDepth(depth, gpu::LoadOp::Clear, gpu::StoreOp::DontCare, ClearDepthValue(1.0f))
		        .SetExtent(gpu::Extent2D{extent.width, extent.height})
		        .Execute(
		                [this, id](PassContext& ctx)
		                {
			                auto rit = m_targets.find(id);
			                if (rit == m_targets.end())
			                {
				                return;
			                }
			                if (!rit->second.constants)
			                {
				                return;
			                }

			                const auto frameIdx = ctx.frameSlot;
			                auto lightingAddr = m_lightingManager && rit->second.lightViewId != kInvalidLightView ? m_lightingManager->GetLightingAddresses(rit->second.lightViewId, frameIdx) : DrawContracts::LightingAddresses{};
			                gpu::CommandList cmd = ctx.recorder.View();
			                m_bindlessManager->CmdBindGlobalResources(cmd);
			                const std::optional<gpu::CullMode> cullMode = m_renderer->GetCullMode();
			                rit->second.renderQueue->FlushDrawPush(cmd, ctx.frameSlot, lightingAddr, nullptr, 0, cullMode ? &*cullMode : nullptr);
		                });
	}
} // namespace aether
