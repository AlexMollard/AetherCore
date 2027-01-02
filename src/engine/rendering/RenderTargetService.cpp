#include "RenderTargetService.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <glm/glm.hpp>
#include <stdexcept>
#include <string>
#include "gpu/GpuEnums.hpp"
#include "gpu/GpuTypes.hpp"
#include "gpu/BindlessManager.hpp"
#include "gpu/ResourceRegistry.hpp"
#include "camera/CameraManager.hpp"
#include "passes/CullPass.hpp"
#include "rendering/GpuContracts.hpp"
#include "rendering/Renderer.hpp"
#include "rendering/WorldRenderer.hpp"
#include "scene/CameraComponents.hpp"
#include "utils/Assert.hpp"
#include "utils/Expected.hpp"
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

		const gpu::MappedBufferDesc desc{
		        .size = sizeof(ResourceEntry) * kFrameResourceCount,
		        .usage = gpu::BufferUsage::Storage | gpu::BufferUsage::ShaderDeviceAddress,
		        .memoryUsage = gpu::MappedMemoryUsage::CpuToGpu,
		        .debugName = "RenderTarget.NullResourceTable",
		};
		m_nullResourceTable = gpu::ResourceRegistry::CreateMappedBuffer(desc);
		if (!m_nullResourceTable.IsValid())
		{
			Throw(AetherError::Engine("RenderTargetService: null resource table CreateMappedBuffer failed"));
		}
		const auto view = gpu::ResourceRegistry::ResolveMappedBuffer(m_nullResourceTable);
		std::array<ResourceEntry, kFrameResourceCount> entries{};
		entries.fill(ResourceEntry{});
		std::memcpy(view.mappedPtr, entries.data(), sizeof(entries));
		gpu::ResourceRegistry::FlushMappedBuffer(m_nullResourceTable, 0, static_cast<gpu::DeviceSize>(sizeof(entries)));
		m_nullResourceTableAddress = view.deviceAddress;
	}

	void RenderTargetService::Shutdown()
	{
		AE_PROFILE_ZONE();
		for (auto& [id, rt]: m_targets)
		{
			(void) id;
			DestroyEntry(rt);
		}
		m_targets.clear();
		m_requests.clear();
		if (m_nullResourceTable.IsValid())
		{
			gpu::ResourceRegistry::Destroy(m_nullResourceTable);
		}
		m_nullResourceTable = {};
		m_nullResourceTableAddress = 0;
	}

	void RenderTargetService::BindRuntime(const FrameContext& frame)
	{
		AE_PROFILE_ZONE();
		AE_ASSERT(frame.graph != nullptr, "RenderTargetService::BindRuntime: frame.graph is null");
		AE_ASSERT(frame.bindless != nullptr, "RenderTargetService::BindRuntime: frame.bindless is null");
		AE_ASSERT(frame.cameras != nullptr, "RenderTargetService::BindRuntime: frame.cameras is null");
		AE_ASSERT(frame.renderer != nullptr, "RenderTargetService::BindRuntime: frame.renderer is null");
		AE_ASSERT(frame.cullPass != nullptr, "RenderTargetService::BindRuntime: frame.cullPass is null");
		AE_ASSERT(m_context != nullptr, "RenderTargetService::BindRuntime: Initialize() was not called");

		m_graph = frame.graph;
		m_bindlessManager = frame.bindless;
		m_cameraManager = frame.cameras;
		m_renderer = frame.renderer;
		m_cullPass = frame.cullPass;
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

		// Every rebuild runs quiesced with the GPU idle, so this is the one place targets are
		// created and freed. A request raised after the rebuild started is picked up by the next.
		(void) ConsumeRebuildPending();
		ReconcileTargets();

		for (auto& [id, rt]: m_targets)
		{
			(void) id;
			rt.rgColor = m_graph->RegisterImage(gpu::ResourceRegistry::ResolveTextureImage(rt.colorTexture), gpu::ResourceRegistry::ResolveTexture(rt.colorTexture).view, gpu::ImageAspect::Color);
			rt.rgDepth = m_graph->CreateTransientDepth(m_depthFormat, rt.extent);
		}
	}

	void RenderTargetService::ReconcileTargets()
	{
		for (auto it = m_targets.begin(); it != m_targets.end();)
		{
			const auto wanted = std::ranges::find_if(m_requests, [&](const Request& request) { return request.camera.id == it->first && request.extent.width == it->second.extent.width && request.extent.height == it->second.extent.height; });
			if (wanted != m_requests.end())
			{
				++it;
				continue;
			}
			DestroyEntry(it->second);
			it = m_targets.erase(it);
		}

		for (const Request& request: m_requests)
		{
			if (m_targets.contains(request.camera.id))
			{
				continue;
			}
			Entry rt{};
			rt.camera = request.camera;
			rt.extent = request.extent;
			rt.debugName = "CameraRT_" + std::to_string(request.camera.id);
			rt.colorTexture = gpu::ResourceRegistry::CreateTexture({
			        .format = m_forwardColorFormat,
			        .extent = request.extent,
			        .usage = gpu::ImageUsage::ColorAttachment | gpu::ImageUsage::Sampled,
			        .aspect = gpu::ImageAspect::Color,
			        .debugName = "CameraRT.Color",
			});
			if (!rt.colorTexture.IsValid())
			{
				AE_ERROR(LogCategory::Engine, "RenderTargetService: could not create a {}x{} render texture for camera {}.", request.extent.width, request.extent.height, request.camera.id);
				continue;
			}
			gpu::ResourceRegistry::EnsureBindlessSampled(rt.colorTexture);
			rt.colorSlot = gpu::ResourceRegistry::GetBindlessSampledSlot(rt.colorTexture);
			rt.constants = std::make_unique<FrameConstantsBuffer>();
			rt.constants->Initialize();
			rt.renderQueue = std::make_unique<RenderQueue>();
			rt.renderQueue->Initialize(*m_sharedPipelines, RenderQueueConfig{.debugName = rt.debugName.c_str()});
			m_targets.emplace(request.camera.id, std::move(rt));
		}
	}

	void RenderTargetService::DestroyEntry(Entry& entry)
	{
		if (entry.renderQueue)
		{
			entry.renderQueue->DiscardAllPending();
			entry.renderQueue->Shutdown();
		}
		if (entry.constants)
		{
			entry.constants->Shutdown();
		}
		if (entry.colorTexture.IsValid())
		{
			gpu::ResourceRegistry::Destroy(entry.colorTexture);
		}
		entry.colorTexture = {};
		entry.colorSlot = 0xFFFFFFFFu;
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
		m_mainFrame = frame;
		m_grassBenders.clear();
		for (const auto& target: targets) m_grassBenders.push_back({target.targetId, target.benders});
	}

	const Camera* RenderTargetService::ResolveCamera(const World& world, const Entity camera) const
	{
		if (m_cameraManager == nullptr || !world.GetRegistry().valid(World::ToEntt(camera)))
		{
			return nullptr;
		}
		const auto* component = world.TryGet<CameraComponent>(camera);
		// The backing camera is created by CameraSystem on a later tick than the entity.
		return component != nullptr && component->backingCamera != 0 ? m_cameraManager->TryGet(CameraHandle{component->backingCamera}) : nullptr;
	}

	void RenderTargetService::ExtractGrassFrames(const World& world, std::vector<GrassTargetFrame>& targets) const
	{
		targets.clear();
		for (const auto& [id, target]: m_targets)
		{
			const auto* camera = ResolveCamera(world, target.camera);
			if (camera != nullptr && ecs::ActiveCameraRenderTexture(world, target.camera) != nullptr)
			{
				targets.push_back({id, ExtractGrassBenders(world, camera->GetPosition())});
			}
		}
	}

	void RenderTargetService::AppendCameraPositions(std::vector<glm::vec3>& positions) const
	{
		for (const auto& [id, target]: m_targets)
		{
			(void) id;
			positions.push_back(target.lastPosition);
		}
	}

	void RenderTargetService::PrepareQueues(const std::uint32_t drawSlot, World& world, const std::uint32_t tonemapMode, const float exposure, const glm::vec4& grade, const float meshLodPixelError)
	{
		AE_PROFILE_ZONE();
		std::vector<Request> requests;
		for (auto&& [raw, target]: world.GetRegistry().view<CameraRenderTextureComponent>().each())
		{
			const Entity camera = World::FromEntt(raw);
			const auto* active = ecs::ActiveCameraRenderTexture(world, camera);
			const auto built = m_targets.find(camera.id);
			const bool live = active != nullptr && built != m_targets.end() && built->second.extent.width == target.width && built->second.extent.height == target.height;
			// Published before any rebuild: an image must never be handed a slot the rebuild frees.
			target.textureSlot = live ? built->second.colorSlot : CameraRenderTextureComponent::kNoSlot;
			target.tonemapMode = tonemapMode;
			target.exposure = exposure;
			target.grade = grade;
			// A paused view keeps its texture, so resuming it needs no rebuild.
			if (ecs::RequestedCameraRenderTexture(world, camera) != nullptr)
			{
				requests.push_back({camera, gpu::Extent2D{target.width, target.height}});
			}
		}
		const bool changed = requests.size() != m_targets.size() || std::ranges::any_of(requests, [&](const Request& request)
		{
			const auto it = m_targets.find(request.camera.id);
			return it == m_targets.end() || it->second.extent.width != request.extent.width || it->second.extent.height != request.extent.height;
		});
		if (changed)
		{
			m_requests = std::move(requests);
			m_rebuildPending.store(true, std::memory_order_release);
		}

		for (auto& [_, rt]: m_targets)
		{
			rt.renderQueue->SetWriteSlot(drawSlot);
			rt.renderQueue->Clear(drawSlot);
			LatchedView& latched = rt.views[drawSlot % kMaxFramesInFlight];
			latched.valid = false;
			const Camera* const cam = ResolveCamera(world, rt.camera);
			if (cam == nullptr || ecs::ActiveCameraRenderTexture(world, rt.camera) == nullptr)
			{
				continue;
			}
			latched.view = cam->GetViewMatrix();
			latched.proj = cam->GetProjectionMatrix(static_cast<float>(rt.extent.width) / static_cast<float>(rt.extent.height));
			latched.position = cam->GetPosition();
			latched.root = ecs::CameraRenderRoot(world, rt.camera);
			latched.valid = true;
			rt.lastPosition = latched.position;
			// Each target has its own camera, and transparent geometry has to be ordered
			// against the eye that will actually see it rather than the main view's.
			WorldRenderer::Flush(world, *rt.renderQueue, latched.position, false, latched.root, /*isolateSky*/ true, MeshLodErrorPerMetre(latched.proj, rt.extent.height, meshLodPixelError));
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

	void RenderTargetService::RegisterPassFor(const std::uint32_t id)
	{
		if (m_graph == nullptr || m_renderer == nullptr || m_cullPass == nullptr || m_bindlessManager == nullptr)
		{
			return;
		}

		auto it = m_targets.find(id);
		if (it == m_targets.end() || !it->second.rgColor.IsValid())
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
			                const LatchedView& latched = rit->second.views[ctx.frameSlot % kMaxFramesInFlight];
			                if (!latched.valid || !rit->second.constants)
			                {
				                rit->second.renderQueue->DiscardPending(ctx.frameSlot);
				                return;
			                }

			                // The main view's constants carry the scene's sun, sky, fog, materials and
			                // time; only the eye and what it may sample change. Local lights are left
			                // out (no tile grid for this view) and so are the shadow cascades: a
			                // portrait is lit by the sun, sky ambient and the object lights.
			                FrameConstants fc = m_mainFrame;
			                fc.view = latched.view;
			                fc.proj = latched.proj;
			                fc.viewProj = fc.proj * fc.view;
			                fc.prevViewProj = fc.viewProj;
			                fc.cameraWorldPos = glm::vec4(latched.position, 1.0f);
			                fc.visibilityCameraWorldPos = fc.cameraWorldPos;
			                fc.tiledLightGridInfo = glm::uvec4(0u);
			                fc.tiledLightBufferOffsets = glm::uvec4(0u);
			                fc.shadowParams.z = 0.0f;
			                fc.shadowLightCount = 0;
			                fc.resourceTableAddr = static_cast<std::uint64_t>(m_nullResourceTableAddress);
			                if (const auto benders = std::ranges::find_if(m_grassBenders, [id](const auto& entry) { return entry.id == id; }); benders != m_grassBenders.end())
			                {
				                for (std::size_t i = 0; i < benders->frame.positions.size(); ++i)
				                {
					                fc.grassBenders[i] = benders->frame.positions[i];
					                fc.grassBenderParams[i] = benders->frame.parameters[i];
				                }
			                }
			                fc.RefreshDerived();

			                const auto frameIdx = ctx.frameSlot;
			                rit->second.constants->Write(frameIdx, fc);
			                const gpu::DeviceAddress frameAddr = rit->second.constants->GetDeviceAddress(frameIdx);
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

		// Cleared to transparent: the forward pass writes coverage into alpha, so the UI shows
		// only what the camera's root actually covers.
		m_graph->AddPass("$CameraRT_" + idStr)
		        .ConsumesDrawList(it->second.drawList)
		        .WriteColor(color, gpu::LoadOp::Clear, gpu::StoreOp::Store, ClearColorValue(0.0f, 0.0f, 0.0f, 0.0f))
		        .WriteDepth(depth, gpu::LoadOp::Clear, gpu::StoreOp::DontCare, ClearDepthValue(1.0f))
		        .SetExtent(gpu::Extent2D{extent.width, extent.height})
		        .Execute(
		                [this, id](PassContext& ctx)
		                {
			                auto rit = m_targets.find(id);
			                if (rit == m_targets.end() || !rit->second.views[ctx.frameSlot % kMaxFramesInFlight].valid)
			                {
				                return;
			                }
			                gpu::CommandList cmd = ctx.recorder.View();
			                m_bindlessManager->CmdBindGlobalResources(cmd);
			                const std::optional<gpu::CullMode> cullMode = m_renderer->GetCullMode();
			                rit->second.renderQueue->FlushDrawPush(cmd, ctx.frameSlot, DrawContracts::LightingAddresses{}, nullptr, 0, cullMode ? &*cullMode : nullptr);
		                });

		// The UI samples the texture through its bindless slot, which the graph cannot see. This
		// declared read is what leaves it shader-readable, and registering it ahead of the UI pass
		// is what orders it before $UiOverlay.
		m_graph->AddPass("$CameraRTReady_" + idStr).ReadTexture(color).Execute([](PassContext&) {});
	}
} // namespace aether
