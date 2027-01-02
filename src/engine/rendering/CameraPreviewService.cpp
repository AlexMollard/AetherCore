#include "rendering/CameraPreviewService.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <utility>

#include "gpu/BindlessManager.hpp"
#include "gpu/CommandList.hpp"
#include "gpu/PushConstantsBytes.hpp"
#include "gpu/ResourceRegistry.hpp"
#include "passes/CullPass.hpp"
#include "passes/FxaaDefs.hpp"
#include "passes/PostProcessStack.hpp"
#include "physics/PhysicsDebugRenderer.hpp"
#include "rendering/BillboardParticleRenderer.hpp"
#include "rendering/LightingManager.hpp"
#include "rendering/RenderGraphTypes.hpp"
#include "rendering/Renderer2D.hpp"
#include "rendering/WorldRenderer.hpp"
#include "scene/GrassBenderExtraction.hpp"
#include "scene/World.hpp"
#include "ui/UiRenderer.hpp"
#include "utils/Assert.hpp"
#include "utils/Profiler.hpp"

namespace aether
{
	void CameraPreviewService::Initialize(std::string name, const RenderQueueSharedPipelines& pipelines, gpu::Format colorFormat, gpu::Format depthFormat, gpu::Format outputFormat)
	{
		m_outputFormat = outputFormat;
		m_name = std::move(name);
		m_pipelines = &pipelines;
		m_colorFormat = colorFormat;
		m_depthFormat = depthFormat;
	}

	void CameraPreviewService::Shutdown()
	{
		Release();
		m_request = {};
		m_pipelines = nullptr;
	}

	void CameraPreviewService::Release()
	{
		m_extent = {};
		m_queue.DiscardAllPending();
		m_queue.Shutdown();
		m_constants.Shutdown();
		for (ResourceTable& table: m_resourceTables)
		{
			if (table.handle.IsValid())
			{
				gpu::ResourceRegistry::Destroy(table.handle);
			}
			table = {};
		}
		if (m_colorLdrHandle.IsValid())
		{
			gpu::ResourceRegistry::Destroy(m_colorLdrHandle);
		}
		if (m_lighting != nullptr && m_lightView != kInvalidLightView)
		{
			m_lighting->UnregisterView(m_lightView);
		}
		m_lighting = nullptr;
		m_lightView = kInvalidLightView;
		m_colorLdrHandle = {};
		m_colorLdrView = nullptr;
		m_colorBindlessSlot = 0xFFFFFFFFu;
		m_latched = {};
		m_frameEnabled.store(false, std::memory_order_relaxed);
	}

	void CameraPreviewService::OnRenderGraphReset()
	{
		AE_PROFILE_ZONE();
		m_rebuildPending.store(false, std::memory_order_release);
		if (!m_request.enabled)
		{
			if (IsBuilt())
			{
				Release();
			}
			return;
		}
		if (m_request.extent.width == m_extent.width && m_request.extent.height == m_extent.height)
		{
			return;
		}

		if (IsBuilt())
		{
			gpu::ResourceRegistry::Destroy(m_colorLdrHandle);
		}
		else
		{
			m_queue.Initialize(*m_pipelines, RenderQueueConfig{.maxDraws = 8192u, .debugName = m_name.c_str()});
			m_constants.Initialize();
			for (ResourceTable& table: m_resourceTables)
			{
				table.handle = gpu::ResourceRegistry::CreateMappedBuffer({
				        .size = sizeof(ResourceEntry) * kFrameResourceCount,
				        .usage = gpu::BufferUsage::Storage | gpu::BufferUsage::ShaderDeviceAddress,
				        .memoryUsage = gpu::MappedMemoryUsage::CpuToGpu,
				        .debugName = "SceneView.ResourceTable",
				});
				if (!table.handle.IsValid())
				{
					Throw(AetherError::Engine("CameraPreviewService: resource table CreateMappedBuffer failed"));
				}
				const auto view = gpu::ResourceRegistry::ResolveMappedBuffer(table.handle);
				table.mapped = view.mappedPtr;
				table.address = view.deviceAddress;
			}
		}

		// The HDR colour and the depth are graph transients, declared on every graph build. Only
		// the LDR image is created here, because the viewport hands its view to ImGui as a texture
		// id and that descriptor names one specific image.
		m_colorLdrHandle = gpu::ResourceRegistry::CreateTexture({
		        .format = m_outputFormat,
		        .extent = m_request.extent,
		        .usage = gpu::ImageUsage::ColorAttachment | gpu::ImageUsage::Sampled,
		        .aspect = gpu::ImageAspect::Color,
		        .debugName = "SceneView.ColorLdr",
		});
		const gpu::Extent2D built = m_request.extent;
		if (!m_colorLdrHandle.IsValid())
		{
			AE_ERROR(LogCategory::Engine, "CameraPreviewService: could not create a {}x{} image for {}.", built.width, built.height, m_name);
			Release();
		}
		else
		{
			m_colorLdrView = gpu::ResourceRegistry::ResolveTexture(m_colorLdrHandle).view;
		}
		m_extent = built;
	}

	void CameraPreviewService::PrepareQueue(std::uint32_t drawSlot, World& world, bool drawMeshes, float meshLodPixelError)
	{
		if (m_request.enabled && (m_request.extent.width != m_extent.width || m_request.extent.height != m_extent.height))
		{
			m_rebuildPending.store(true, std::memory_order_release);
		}
		if (!IsBuilt())
		{
			return;
		}
		Latched& latched = m_latched[drawSlot % kMaxFramesInFlight];
		latched.request = m_request;
		m_queue.SetWriteSlot(drawSlot);
		m_queue.Clear(drawSlot);
		if (m_request.enabled && drawMeshes)
		{
			latched.benders = ExtractGrassBenders(world, m_request.cameraPos);
			WorldRenderer::Flush(world, m_queue, m_request.cameraPos, /*shadowPass*/ false, {}, false, MeshLodErrorPerMetre(m_request.proj, m_request.extent.height, meshLodPixelError));
		}
	}

	void CameraPreviewService::BuildFrameConstants(const FrameConstants& mainFc, std::uint32_t frameIdx, LightingManager* lighting, std::span<const ResourceEntry> mainResources)
	{
		if (!IsBuilt())
		{
			return;
		}
		const Latched& latched = m_latched[frameIdx % kMaxFramesInFlight];
		const Request& request = latched.request;
		m_frameEnabled.store(request.enabled, std::memory_order_relaxed);
		m_frameDebugLines.store(request.enabled && request.debugLines, std::memory_order_relaxed);
		m_frameDebugShapes.store(request.enabled && request.debugShapes, std::memory_order_relaxed);

		FrameConstants fc = mainFc;
		for (std::size_t i = 0; i < latched.benders.positions.size(); ++i)
		{
			fc.grassBenders[i] = latched.benders.positions[i];
			fc.grassBenderParams[i] = latched.benders.parameters[i];
		}
		fc.view = request.view;
		fc.proj = request.proj;
		fc.viewProj = request.proj * request.view;
		fc.cameraWorldPos = glm::vec4(request.cameraPos, 1.0f);
		fc.visibilityCameraWorldPos = fc.cameraWorldPos;
		// No motion blur here, so nothing to reproject through. Equal matrices mean zero screen
		// velocity; the default identity would read as a jump from the origin every frame.
		fc.prevViewProj = fc.viewProj;
		// The shadow maps were fitted to the main camera: look them up by position, not by depth.
		fc.shadowCascadeSplits.w = 1.0f;
		fc.viewMode = static_cast<std::uint32_t>(request.mode);
		// The volumetric pass is the main view's; without this the surfaces would leave the fog to it.
		fc.skyParams.z = 0.0f;
		if (!request.fog)
		{
			fc.fogParams.x = 0.0f;
		}

		// The main view's screen-space inputs describe its own pixels. They only line up here when
		// this view is the same picture, as a pane showing a draw mode of the main camera is.
		const ResourceEntry& mainDepth = mainResources[static_cast<std::size_t>(FrameResourceId::SceneDepth)];
		if (fc.viewProj != mainFc.viewProj || mainDepth.width != m_extent.width || mainDepth.height != m_extent.height)
		{
			std::array<ResourceEntry, kFrameResourceCount> table{};
			std::ranges::copy(mainResources, table.begin());
			for (const FrameResourceId id: {FrameResourceId::SceneDepth, FrameResourceId::HdrColor, FrameResourceId::Gtao, FrameResourceId::SceneGBuffer, FrameResourceId::SceneBaseColor})
			{
				table[static_cast<std::size_t>(id)] = ResourceEntry{};
			}
			const ResourceTable& target = m_resourceTables[frameIdx % kMaxFramesInFlight];
			std::memcpy(target.mapped, table.data(), sizeof(table));
			gpu::ResourceRegistry::FlushMappedBuffer(target.handle, 0, static_cast<gpu::DeviceSize>(sizeof(table)));
			fc.resourceTableAddr = static_cast<std::uint64_t>(target.address);
		}

		if (lighting != nullptr && m_lightView == kInvalidLightView)
		{
			m_lightView = lighting->RegisterView(m_name);
			m_lighting = lighting;
		}
		const bool lit = lighting != nullptr && m_lightView != kInvalidLightView && request.enabled && lighting->PrepareView(m_lightView, frameIdx, fc.view, fc.proj, request.nearPlane, m_extent, fc);
		if (!lit)
		{
			fc.tiledLightGridInfo = glm::uvec4(0u);
			fc.tiledLightBufferOffsets = glm::uvec4(0u);
		}

		fc.RefreshDerived();
		m_constants.Write(frameIdx, fc);
	}

	void CameraPreviewService::RegisterComputePasses(RenderGraph& graph, CullPass& cullPass)
	{
		if (!IsBuilt())
		{
			return;
		}
		m_color = graph.CreateTransientColor(m_colorFormat, m_extent, gpu::ImageUsage::Sampled);
		m_colorBindlessSlot = graph.EnsureBindlessSampled(m_color);
		m_tonemapped = graph.CreateTransientColor(gpu::Format::R8G8B8A8Unorm, m_extent, gpu::ImageUsage::Sampled);
		m_tonemappedSlot = graph.EnsureBindlessSampled(m_tonemapped);
		m_depth = graph.CreateTransientDepth(m_depthFormat, m_extent);
		m_colorLdr = graph.RegisterImage(gpu::ResourceRegistry::ResolveTextureImage(m_colorLdrHandle), m_colorLdrView, gpu::ImageAspect::Color);
		m_draws = graph.CreatePreparedDrawList(m_name + "Draws");

		graph.AddQueuePreparePass({
		                                  .name = "$" + m_name + "Cull",
		                                  .produces = m_draws,
		                                  .sideEffectReason = "prepares an extra view's draw queue",
		                          })
		        .ExecuteCompute([this, &cullPass](PassContext& ctx) { m_queue.PrepareAndDispatch(ctx.recorder, m_constants.GetDeviceAddress(ctx.frameSlot), cullPass.GetSinglePipeline(), ctx.frameSlot); })
		        .OnDebugDisabled([this](PassContext& ctx) { m_queue.DiscardPending(ctx.frameSlot); });
	}

	void CameraPreviewService::RegisterGraphicsPasses(RenderGraph& graph,
	        LightingManager* lighting,
	        BindlessManager& bindless,
	        const PostProcessStack& postProcess,
	        gpu::PipelineView skyboxPipeline,
	        Renderer2D& renderer2D,
	        BillboardParticleRenderer& particles,
	        PhysicsDebugRenderer& physicsDebug,
	        ui::UiRenderer* canvasUi)
	{
		if (!IsBuilt())
		{
			return;
		}

		graph.AddFullscreenPass({
		                                .name = "$" + m_name + "Skybox",
		                                .color = m_color,
		                                .extent = m_extent,
		                                .loadOp = gpu::LoadOp::Clear,
		                        })
		        .Execute(
		                [this, skyboxPipeline](PassContext& ctx)
		                {
			                const Request& request = FrameRequest(ctx.frameSlot);
			                if (!request.enabled || !request.skybox || request.mode != SceneViewMode::Lit)
			                {
				                return;
			                }
			                gpu::CommandList& cmd = ctx.recorder;
			                cmd.BindPipeline(skyboxPipeline);
			                const gpu::DeviceAddress frameAddr = m_constants.GetDeviceAddress(ctx.frameSlot);
			                std::byte bytes[sizeof(gpu::DeviceAddress)];
			                std::memcpy(bytes, &frameAddr, sizeof(bytes));
			                cmd.PushDataRaw(0, std::span<const std::byte>(bytes, sizeof(bytes)));
			                cmd.Draw(3);
		                });

		std::vector<RenderGraph::FrameProductRef> consumes;
		if (lighting != nullptr)
		{
			consumes.push_back(RenderGraph::Product<LightBuffersProduct>(kFrameProductLightBuffers));
		}
		auto pass = graph.AddDrawQueuePass({
		        .name = "$" + m_name + "Forward",
		        .color = m_color,
		        .depth = m_depth,
		        .draws = m_draws,
		        .extent = m_extent,
		        .colorLoadOp = gpu::LoadOp::Load,
		        .depthLoadOp = gpu::LoadOp::Clear,
		        .consumes = std::move(consumes),
		});
		// The shadow services only publish their products when their targets exist, and a
		// scene with nothing to shadow has none. Consuming an undeclared product would
		// leave the pass with a logical dependency no producer can satisfy.
		if (graph.GetBlackboard().TryGet<FrameTextureArrayProduct>(kFrameProductDirectionalShadows) != nullptr)
		{
			pass.ConsumeTextureProduct<FrameTextureArrayProduct>(kFrameProductDirectionalShadows, FrameResourceId::DirectionalShadowC0);
		}
		if (graph.GetBlackboard().TryGet<LocalShadowProduct>(kFrameProductLocalShadows) != nullptr)
		{
			pass.ConsumeTextureProduct<LocalShadowProduct>(kFrameProductLocalShadows, FrameResourceId::LocalShadowAtlas);
		}
		// Read when this view shares the main view's picture, see BuildFrameConstants.
		constexpr std::pair<std::string_view, FrameResourceId> kScreenProducts[] = {
		        {kFrameProductSceneDepth, FrameResourceId::SceneDepth},
		        {kFrameProductGtao, FrameResourceId::Gtao},
		        {kFrameProductSceneBaseColor, FrameResourceId::SceneBaseColor},
		};
		for (const auto& [product, id]: kScreenProducts)
		{
			if (graph.GetBlackboard().TryGet<FrameTextureProduct>(product) != nullptr)
			{
				pass.ConsumeTextureProduct<FrameTextureProduct>(product, id);
			}
		}
		if (lighting != nullptr)
		{
			pass.ReadBuffer(lighting->GetLightsBufferHandle());
			pass.ReadBuffer(lighting->GetTileHeadersBufferHandle());
			pass.ReadBuffer(lighting->GetTileIndicesBufferHandle());
		}
		pass.Execute(
		        [this, lighting, &bindless](PassContext& ctx)
		        {
			        const Request& request = FrameRequest(ctx.frameSlot);
			        if (!request.enabled)
			        {
				        return;
			        }
			        const DrawContracts::LightingAddresses lightingAddr = lighting != nullptr && m_lightView != kInvalidLightView ? lighting->GetLightingAddresses(m_lightView, ctx.frameSlot) : DrawContracts::LightingAddresses{};
			        bindless.CmdBindGlobalResources(ctx.recorder);
			        m_queue.FlushDrawWithFrameAddr(ctx.recorder, ctx.frameSlot, &lightingAddr, m_constants.GetDeviceAddress(ctx.frameSlot), nullptr, 0, nullptr, request.mode == SceneViewMode::Wireframe);
		        });

		renderer2D.RegisterPass(graph, m_color, m_extent, bindless, "$" + m_name + "Renderer2D", &m_constants, &m_frameEnabled);
		particles.RegisterPass(graph, m_color, m_depth, m_extent, bindless, "$" + m_name + "Particles", &m_constants, &m_frameEnabled);

		graph.AddFullscreenPass({
		                                .name = "$" + m_name + "Tonemap",
		                                .color = m_tonemapped,
		                                .extent = m_extent,
		                                .loadOp = gpu::LoadOp::DontCare,
		                        })
		        .ReadTexture(m_color)
		        .Execute(
		                [this, &bindless, &postProcess](PassContext& ctx)
		                {
			                gpu::CommandList& cmd = ctx.recorder;
			                bindless.CmdBindGlobalResources(cmd);
			                cmd.BindPipeline(postProcess.GetTonemapPipeline());
			                // Everything left at its default is off: no bloom or lens here.
			                TonemapContracts::PushConstants push{};
			                push.hdrSlot = m_colorBindlessSlot;
			                push.screenWidth = m_extent.width;
			                push.screenHeight = m_extent.height;
			                const Request& request = FrameRequest(ctx.frameSlot);
			                if (request.mode == SceneViewMode::Lit)
			                {
				                push.backgroundParamsAddr = request.skybox ? postProcess.GetBackgroundParamsAddress(ctx.frameSlot) : 0;
				                push.mode = static_cast<std::uint32_t>(postProcess.GetTonemapMode());
				                push.exposure = postProcess.GetExposure() * (postProcess.IsAutoExposureEnabled() ? postProcess.GetAutoExposureValue() : 1.0f);
				                push.gradeContrast = postProcess.GetGradeContrast();
				                push.gradeSaturation = postProcess.GetGradeSaturation();
				                push.gradeTemperature = postProcess.GetGradeTemperature();
				                push.gradeTint = postProcess.GetGradeTint();
			                }
			                else
			                {
				                push.mode = static_cast<std::uint32_t>(TonemapMode::Linear);
			                }
			                cmd.PushDataRaw(0, gpu::AsPushConstantBytes(push));
			                cmd.Draw(3, 1, 0, 0);
		                });

		graph.AddFullscreenPass({
		                                .name = "$" + m_name + "Fxaa",
		                                .color = m_colorLdr,
		                                .extent = m_extent,
		                                .loadOp = gpu::LoadOp::DontCare,
		                        })
		        .ReadTexture(m_tonemapped)
		        .Execute(
		                [this, &bindless, &postProcess](PassContext& ctx)
		                {
			                gpu::CommandList& cmd = ctx.recorder;
			                bindless.CmdBindGlobalResources(cmd);
			                cmd.BindPipeline(postProcess.GetFxaaPipeline());
			                const float rcpWidth = 1.0f / static_cast<float>(m_extent.width);
			                const float rcpHeight = 1.0f / static_cast<float>(m_extent.height);
			                // A view of one buffer shows its values as they are.
			                const SceneViewMode mode = FrameRequest(ctx.frameSlot).mode;
			                const bool picture = mode == SceneViewMode::Lit || mode == SceneViewMode::Unlit || mode == SceneViewMode::Wireframe;
			                const FxaaPushConstants push{
			                        .ldrSlot = m_tonemappedSlot,
			                        .fxaaEnabled = picture && postProcess.IsFxaaEnabled() ? 1u : 0u,
			                        .rcpWidth = rcpWidth,
			                        .rcpHeight = rcpHeight,
			                        .sharpness = mode == SceneViewMode::Lit ? postProcess.GetSharpness() : 0.0f,
			                        .outputRcpWidth = rcpWidth,
			                        .outputRcpHeight = rcpHeight,
			                };
			                cmd.PushDataRaw(0, gpu::AsPushConstantBytes(push));
			                cmd.Draw(3, 1, 0, 0);
		                });

		physicsDebug.RegisterPass(graph, m_colorLdr, m_depth, m_extent, "$" + m_name + "Debug", &m_constants, &m_frameDebugLines, &m_frameDebugShapes);
		if (canvasUi != nullptr)
		{
			canvasUi->RegisterPass(graph, m_colorLdr, m_extent, bindless, ui::UiRenderer::View::Canvas);
		}

		graph.AddPass("$" + m_name + "Ready").ReadTexture(m_colorLdr).Execute([](PassContext&) {});
	}
} // namespace aether
