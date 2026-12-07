#include "AetherCore.hpp"
#include "rendering/ExclusiveMutation.hpp"
#include "scene/GrassBenderExtraction.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <stdexcept>
#include <span>
#include <vector>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <limits>

#include "animation/AnimationCompiler.hpp"
#include "animation/AnimationDatabase.hpp"

#include "audio/AudioSubsystem.hpp"

#include "assets/GltfAsset.hpp"
#include "assets/AssetSubsystem.hpp"
#include "camera/CameraSubsystem.hpp"
#include "gpu/AsyncComputeContext.hpp"
#include "gpu/BindlessManager.hpp"
#include "gpu/GpuDevice.hpp"
#include "gpu/GpuProfiler.hpp"
#include "gpu/GpuTypes.hpp"
#include "gpu/CommandList.hpp"
#include "io/FileSystem.hpp"
#include "material/MaterialBuffer.hpp"
#include "material/MaterialRegistry.hpp"
#include "material/EffectParamBuffer.hpp"
#include "platform/PlatformSubsystem.hpp"
#include "rendering/FrameConstants.hpp"
#include "rendering/RenderFramePacket.hpp"
#include "rendering/RenderQueue.hpp"
#include "rendering/RenderingSubsystem.hpp"
#include "rendering/ShadowService.hpp"
#include "rendering/WorldRenderer.hpp"
#include "rendering/SceneEffectExtraction.hpp"
#include "particles/ParticleSystem.hpp"
#include "physics2d/Physics2DDebugDraw.hpp"
#include "scene/CameraComponents.hpp"
#include "scene/EcsHelpers.hpp"
#include "scene/LightComponents.hpp"
#include "scene/SceneSubsystem.hpp"
#include "scene/World.hpp"
#include "vulkan/PresentTimingTracker.hpp"
#include "vulkan/Swapchain.hpp"
#include "utils/Expected.hpp"
#include "utils/Logger.hpp"
#include "memory/MemoryBackend.hpp"
#include "utils/FrameDelta.hpp"
#include "utils/FrameStats.hpp"
#include "utils/LatencyPacer.hpp"
#include "utils/Profiler.hpp"

namespace aether
{
	namespace
	{
		struct PacketMaterialRefs
		{
			MaterialRegistry* registry;
			std::vector<MaterialHandle> handles;
			~PacketMaterialRefs() { for (auto handle: handles) registry->Release(handle); }
		};

		struct PacketTextureRefs
		{
			TextureRegistry* registry;
			std::vector<TextureHandle> handles;
			~PacketTextureRefs() { for (auto handle: handles) registry->Release(handle); }
		};
	}

	AetherCore::AetherCore(const Config& config)
	      : AetherCore(config, EngineSettingsIO::LoadOrCreate(config.settingsFile))
	{
	}

	AetherCore::AetherCore(const Config& config, const EngineSettings& settings)
	      : m_profile(config.profile), m_settings(settings)
	{
		io::FileSystem::InitializeDefaultMounts();

		m_settings.window.width = config.width;
		m_settings.window.height = config.height;

		const bool fullRuntime = m_profile == RuntimeProfile::Full;

		m_services.Register<AetherCore>(*this);
		m_services.Register<FrameTimeline>(m_frameTimeline);
		m_services.RegisterOwned(std::make_unique<PlatformSubsystem>());
		m_services.RegisterOwned(std::make_unique<SceneSubsystem>());
		m_services.RegisterOwned(std::make_unique<AssetSubsystem>());
		m_services.RegisterOwned(std::make_unique<AsyncComputeContext>());
		m_gpu = std::make_unique<GpuDevice>();
		m_services.Register<GpuDevice>(*m_gpu);
		m_services.Register<ScreenshotService>(m_screenshotService);
		m_services.Register<CustomPassRegistry>(m_customPasses);
		m_services.Register<Light2DSubmissionRegistry>(m_light2DSubmissions);
		m_services.Register<ui::CursorService>(m_cursor);

		// A project turns its own pointer on and names its art in ProjectSettings.toml - no code.
		m_cursor.Configure(m_settings.cursor.custom,
		        {
		                .texture = m_settings.cursor.texture,
		                .hotspot = {m_settings.cursor.hotspotX, m_settings.cursor.hotspotY},
		                .size = m_settings.cursor.size,
		                .pixelArt = m_settings.cursor.pixelArt,
		        });
		if (fullRuntime)
		{
			m_cameras = std::make_unique<CameraSubsystem>();
		}
		m_rendering = std::make_unique<RenderingSubsystem>();
		// Before Init: that is where the post-process chain is first sized, and a scale applied
		// afterwards only takes effect on the next swapchain recreate - which a correct run
		// never performs.
		m_rendering->SetRenderScale(m_settings.graphics.renderScale);

		auto& platform = m_services.Get<PlatformSubsystem>();
		auto& sceneSub = m_services.Get<SceneSubsystem>();
		auto& assetsSub = m_services.Get<AssetSubsystem>();

		platform.Init({.appName = config.appName, .width = config.width, .height = config.height, .mode = config.windowMode, .startHidden = config.startWindowHidden});
		m_services.Register<Window>(platform.GetWindow());
		m_services.Register<Input>(platform.GetInput());

		AE_EXPECT_OR_THROW_VOID(m_gpu->Init(m_services, {.appName = config.appName, .presentMode = config.presentMode, .enableGpuDiagnostics = config.enableGpuDiagnostics, .enableValidation = config.enableValidation, .maxAnisotropy = static_cast<std::uint32_t>(std::max(m_settings.graphics.anisotropy, 1))}));
		m_screenshotService.Init(m_gpu->GetDevice(), m_gpu->GetGraphicsQueueFamily(), m_gpu->GetGraphicsQueue());
		// Settings already contain the authored value, so the setter's equality guard
		// would skip it. Queue nonzero startup bias before the first quiesced frame.
		if (m_settings.graphics.mipLodBias != 0.0f)
		{
			m_pendingMipLodBias.store(static_cast<int>(std::clamp(m_settings.graphics.mipLodBias, -4.0f, 4.0f) * 1000.0f), std::memory_order_release);
		}
		m_gpu->GetSwapchain().SetPrePresentCapture([this](void* cmd, void* image, gpu::Extent2D extent) { m_screenshotService.RecordFrameCapture(cmd, image, extent, m_gpu->GetSwapchainColorFormat()); });

		aether::SceneSubsystem::Init();
		m_services.Register<World>(sceneSub.GetWorld());

		assetsSub.Init(m_services);
		m_services.Register<AssetManager>(assetsSub.GetAssetManager());
		m_services.Register<MaterialBuffer>(assetsSub.GetMaterialBuffer());
		m_services.Register<EffectParamBuffer>(assetsSub.GetEffectParamBuffer());
		m_services.Register<MaterialRegistry>(assetsSub.GetMaterialRegistry());
		m_services.Register<AssetSubsystem>(assetsSub);

		// never references camera/light state (see RenderingSubsystem::Init).
		if (fullRuntime)
		{
			m_cameras->Init(m_services);
			m_services.Register<CameraManager>(m_cameras->GetCameraManager());
			m_services.Register<LightingManager>(m_cameras->GetLightingManager());
		}

		m_rendering->Init(m_services, m_profile);
		m_rendering->SetFrameIndexProvider([this]() { return m_frameIndex; });
		m_services.Register<RenderingSubsystem>(*m_rendering);
		m_services.Register<Renderer>(m_rendering->GetRenderer());
		m_services.Register<RenderQueue>(m_rendering->GetRenderQueue());
		m_services.Register<RenderGraph>(m_rendering->GetRenderGraph());
		m_services.Register<ShadowService>(m_rendering->GetShadowService());
		m_services.Register<RenderTargetService>(m_rendering->GetRenderTargetService());

		// shipped GameRuntime never installs one, so m_uiOverlay stays null and

		if (fullRuntime)
		{
			m_cameras->GetLightingManager().LinkRenderer(m_rendering->GetRenderer());
			assetsSub.LinkRenderingDeps(m_services);

			auto& cameras = m_services.Get<CameraManager>();
			const CameraHandle mainCam = cameras.Create(CameraDesc{});
			cameras.SetMainCamera(mainCam);

			const bool enableAsyncCompute = m_settings.graphics.asyncCompute && m_gpu->HasDedicatedComputeQueue();
			if (!m_settings.graphics.asyncCompute)
			{
				AE_INFO(LogCategory::Engine, "Async compute disabled by settings.");
			}
			if (!enableAsyncCompute)
			{
				AE_WARN(LogCategory::Engine, "Async compute disabled: no dedicated compute queue available.");
			}

			if (enableAsyncCompute)
			{
				m_services.Get<AsyncComputeContext>().Init(*m_gpu);
				m_rendering->GetRenderGraph().EnableAsyncCompute(m_gpu->GetComputeQueue(), m_gpu->GetComputeQueueFamily());
			}

			m_cameras->GetLightingManager().RegisterPasses(m_rendering->GetRenderGraph());
		}

		m_rendering->RegisterPasses(m_services);

		m_gpu->SetSwapchainRecreatedCallback([this]() { m_rendering->RecreateSwapchainResources(m_services); });

		// Audio is Full-runtime only (the Launcher's UiShell profile must not
		// open a device). It needs no GPU and no window - just the VFS mounts
		// made at the top of this constructor - so it can come up last. It must
		// shut down FIRST in the destructor, before the VFS its clips loaded
		// through goes away.
		if (fullRuntime)
		{
			m_audio = std::make_unique<audio::AudioSubsystem>();
			if (const Expected<void> audioInit = m_audio->Init({.headless = false}); !audioInit.has_value())
			{
				// Init never throws and falls back to the null backend; reaching
				// here means something genuinely broke. Log and continue silent
				// rather than taking the whole engine down over no audio.
				AE_ERROR(LogCategory::Audio, "Audio failed to initialize: {}", audioInit.error().ToString());
				m_audio.reset();
			}
			else
			{
				m_services.Register<audio::AudioSubsystem>(*m_audio);
			}
		}
		assetsSub.GetAssetManager().GetStreaming().SetDocumentStores(&assetsSub.GetSpriteAssetStore(), &assetsSub.GetTileAssetStore(), &m_rendering->GetUiRenderer(), m_audio.get());

		// Referencing the anchor is what pulls the override translation unit out of
		// Engine.lib. Without it the linker discards an object file nothing names, and every
		// allocation silently falls back to the CRT while the build still succeeds.
		aether_memory_force_link();
		AE_INFO(LogCategory::Engine, "CPU allocator: {}", aether::memory::IsMimallocActive() ? "mimalloc" : "system CRT (replacement NOT active)");

		AE_INFO(LogCategory::Engine, "Engine core initialized. Bindless sampled-image capacity: {}", m_gpu->GetBindlessManager().GetCapacity());
	}

	AetherCore::~AetherCore()
	{
		// Audio first: its voices reference clip bytes and VFS paths, and its
		// device thread mixes into buffers we are about to free. Nothing below
		// reads audio state.
		if (m_audio)
		{
			m_audio->Shutdown();
		}

		// Ensure the render thread is joined before we tear anything down. Stop()
		m_renderThread.Stop();
		m_services.Get<AssetSubsystem>().GetAssetManager().GetStreaming().Shutdown();

		m_gpu->WaitIdle();
		m_screenshotService.Shutdown();

		m_services.Get<AsyncComputeContext>().Shutdown(*m_gpu);

		m_rendering->Shutdown(m_services);
		if (m_uiOverlay)
		{
			m_uiOverlay->Shutdown(m_services);
		}
		if (m_cameras)
		{
			m_cameras->Shutdown();
		}
		m_services.Get<AssetSubsystem>().Shutdown();

		m_gpu->Shutdown();
		m_services.Get<PlatformSubsystem>().Shutdown();

		m_services.Clear();
		io::FileSystem::Shutdown();
	}

	void AetherCore::WaitIdle()
	{
		m_gpu->WaitIdle();
	}

	void AetherCore::StartRenderThread()
	{
		m_renderThread.Start(*this);
		m_services.Register<RenderThread>(m_renderThread);
		m_services.Register<IEngineRuntime>(static_cast<IEngineRuntime&>(*this));
	}

	void AetherCore::StopRenderThread()
	{
		if (m_producerFrameIndex > 0)
		{
			m_renderThread.WaitUntilFrameCompleted(m_producerFrameIndex - 1);
		}
		// Join the render thread, THEN drain the GPU. RenderThread::Stop() does not
		m_renderThread.Stop();
		m_gpu->WaitIdle();
	}

	void AetherCore::RunExclusive(QuiesceMode mode, std::function<void()> mutation)
	{
		// main thread. A mutation that transitively re-enters would prematurely
		AE_ASSERT_ALWAYS(!m_renderThread.IsReloadInProgress(), "RunExclusive is non-reentrant");

		//     this cannot hang. Discard mode skips this: the render thread drops
		if (mode == QuiesceMode::Drain && m_producerFrameIndex > 0)
		{
			m_renderThread.WaitUntilFrameCompleted(m_producerFrameIndex - 1);
		}

		RunPausedMutation(m_renderThread, [this]
		{
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
			try
			{
#endif
				WaitIdle();
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
			}
			catch (...)
			{
				// Device-idle failure cannot establish safe resource lifetimes. Do not
				// return through a script exception barrier and continue rendering.
				AE_ASSERT_ALWAYS(false, "RunExclusive: GPU idle failed; safe mutation/resume is impossible");
			}
#endif
		}, [&]
		{
			if (mutation) { mutation(); }
		});
	}

	void AetherCore::QueueGrassStreaming(GrassStreamingCommands commands)
	{
		auto& pending = m_pendingGrassStreaming;
		pending.uploads.insert(pending.uploads.end(), std::make_move_iterator(commands.uploads.begin()), std::make_move_iterator(commands.uploads.end()));
		pending.materials.insert(pending.materials.end(), std::make_move_iterator(commands.materials.begin()), std::make_move_iterator(commands.materials.end()));
		pending.retired.insert(pending.retired.end(), std::make_move_iterator(commands.retired.begin()), std::make_move_iterator(commands.retired.end()));
		pending.retiredMaterials.insert(pending.retiredMaterials.end(), std::make_move_iterator(commands.retiredMaterials.begin()), std::make_move_iterator(commands.retiredMaterials.end()));
	}

	void AetherCore::DeferGrassStreaming(RenderFramePacket& packet)
	{
		const std::lock_guard lock(m_grassDeferredMutex);
		auto& target = m_deferredGrassStreaming;
		auto& source = packet.grassStreaming;
		target.uploads.insert(target.uploads.end(), std::make_move_iterator(source.uploads.begin()), std::make_move_iterator(source.uploads.end()));
		target.materials.insert(target.materials.end(), std::make_move_iterator(source.materials.begin()), std::make_move_iterator(source.materials.end()));
		target.retired.insert(target.retired.end(), std::make_move_iterator(source.retired.begin()), std::make_move_iterator(source.retired.end()));
		target.retiredMaterials.insert(target.retiredMaterials.end(), std::make_move_iterator(source.retiredMaterials.begin()), std::make_move_iterator(source.retiredMaterials.end()));
		source.uploads.clear();
		source.materials.clear();
		source.retired.clear();
		source.retiredMaterials.clear();
	}

	void AetherCore::ProcessGrassStreaming(RenderFramePacket& packet)
	{
		auto& assets = m_services.Get<AssetSubsystem>();
		auto& upload = assets.GetUploadContext();
		auto& commands = packet.grassStreaming;
		{
			const std::lock_guard lock(m_grassDeferredMutex);
			auto& deferred = m_deferredGrassStreaming;
			commands.uploads.insert(commands.uploads.begin(), std::make_move_iterator(deferred.uploads.begin()), std::make_move_iterator(deferred.uploads.end()));
			commands.materials.insert(commands.materials.begin(), std::make_move_iterator(deferred.materials.begin()), std::make_move_iterator(deferred.materials.end()));
			commands.retired.insert(commands.retired.begin(), std::make_move_iterator(deferred.retired.begin()), std::make_move_iterator(deferred.retired.end()));
			commands.retiredMaterials.insert(commands.retiredMaterials.begin(), std::make_move_iterator(deferred.retiredMaterials.begin()), std::make_move_iterator(deferred.retiredMaterials.end()));
			deferred.uploads.clear();
			deferred.materials.clear();
			deferred.retired.clear();
			deferred.retiredMaterials.clear();
		}
		upload.CollectAsyncUploads();
		std::erase_if(m_grassTransfers, [&](auto& transfer)
		{
			if (!upload.IsUploadComplete(transfer.ticket)) return false;
			transfer.chunk->ready.store(true, std::memory_order_release);
			return true;
		});
		for (auto& request: packet.grassStreaming.uploads)
		{
			auto& chunk = *request.chunk;
			std::uint64_t ticket = 0;
			if (!request.mesh.vertices.empty() && !request.mesh.indices.empty())
			{
				glm::vec3 lo(std::numeric_limits<float>::max());
				glm::vec3 hi(std::numeric_limits<float>::lowest());
				float height = 0.0f;
				for (const auto& vertex: request.mesh.vertices)
				{
					lo = glm::min(lo, vertex.position);
					hi = glm::max(hi, vertex.position);
					height = std::max(height, vertex.uv2.y);
				}
				const float margin = 1.25f * height + 0.05f;
				chunk.worldDisplacement = margin;
				lo -= glm::vec3(margin);
				hi += glm::vec3(margin);
				const glm::vec3 center = (lo + hi) * 0.5f;
				chunk.mesh = Mesh::Create(upload, request.mesh.vertices, request.mesh.indices, glm::value_ptr(lo), glm::value_ptr(hi), glm::value_ptr(center), glm::length(hi - center), &ticket);
				chunk.failed = !chunk.mesh.IsValid() || !chunk.mesh.IsIndexed() || ticket == 0;
				if (chunk.failed) AE_WARN(LogCategory::Render, "Grass mesh upload failed; retrying.");
			}
			if (ticket != 0)
			{
				m_grassTransfers.push_back({request.chunk, ticket});
			}
			else
			{
				chunk.ready.store(true, std::memory_order_release);
			}
		}
		auto& retiredMaterials = m_retiredGrassMaterials[packet.frameIndex % m_retiredGrassMaterials.size()];
		for (const auto handle: retiredMaterials) assets.GetMaterialRegistry().Release(handle);
		retiredMaterials.clear();
		for (auto& request: packet.grassStreaming.materials)
		{
			auto pipeline = request.material.templateDesc;
			pipeline.cullMode = gpu::CullMode::None;
			pipeline.blendEnable = false;
			pipeline.depthWriteEnable = true;
			request.state->pipeline = assets.GetPipelineCache().Acquire(pipeline);
			for (std::uint32_t lod = 0; lod < 3; ++lod)
			{
				request.material.distanceFade = request.fades[lod];
				request.state->handles[lod] = assets.GetMaterialRegistry().Acquire(request.material);
				request.state->slots[lod] = assets.GetMaterialRegistry().ResolveSlot(request.state->handles[lod]);
			}
			if (request.sourceKeepalive.IsValid()) retiredMaterials.push_back(request.sourceKeepalive);
			request.state->ready.store(true, std::memory_order_release);
		}
		for (const auto& state: packet.grassStreaming.retiredMaterials)
		{
			for (const auto handle: state->handles) retiredMaterials.push_back(handle);
		}
		// Release every packet keepalive on the registry-owning render thread.
		packet.grassStreaming.uploads.clear();
		packet.grassStreaming.materials.clear();
		packet.grassStreaming.retired.clear();
		packet.grassStreaming.retiredMaterials.clear();
	}

	void AetherCore::FlushGrassStreaming()
	{
		RenderFramePacket packet;
		packet.grassStreaming = std::move(m_pendingGrassStreaming);
		ProcessGrassStreaming(packet);
		auto& upload = m_services.Get<AssetSubsystem>().GetUploadContext();
		for (const auto& transfer: m_grassTransfers) upload.WaitForUpload(transfer.ticket);
		ProcessGrassStreaming(packet);
		for (auto& handles: m_retiredGrassMaterials)
		{
			for (const auto handle: handles) m_services.Get<AssetSubsystem>().GetMaterialRegistry().Release(handle);
			handles.clear();
		}
	}

	int AetherCore::RunFrameLoop(EngineClient& client)
	{
		AE_PROFILE_ZONE();
		auto previousFrameTime = std::chrono::steady_clock::now();

		// endpoint and of screen-lock state (the ScreenshotService captures the
		std::string screenshotPath;
		std::uint64_t screenshotFrame = 120;
		bool screenshotRequested = false;
		const auto readEnvironmentVariable = [](const char* name) -> std::string
		{
#ifdef _MSC_VER
			char* value = nullptr;
			std::size_t size = 0;
			if (_dupenv_s(&value, &size, name) != 0 || value == nullptr)
			{
				return {};
			}

			std::string result(value);
			std::free(value);
			return result;
#else
			const char* value = std::getenv(name);
			return value != nullptr ? value : "";
#endif
		};

		const std::string envPath = readEnvironmentVariable("AETHER_SCREENSHOT");
		if (!envPath.empty())
		{
			screenshotPath = envPath;
			const std::string envFrame = readEnvironmentVariable("AETHER_SCREENSHOT_FRAME");
			if (!envFrame.empty())
			{
				try
				{
					screenshotFrame = static_cast<std::uint64_t>(std::stoull(envFrame));
				}
				catch (const std::exception&)
				{
					AE_WARN(LogCategory::Engine, "Ignoring invalid AETHER_SCREENSHOT_FRAME value: {}", envFrame);
				}
			}
		}

		// Periodic frame-timing report, for measuring a build that has no Performance panel
		// - above all the shipped GameRuntime. Set AETHER_FRAME_REPORT to an interval in
		// seconds. Measuring the editor instead means measuring its ImGui, its extra
		// viewport presents, and Windows throttling it whenever it is not focused; none of
		// that is in the game, and all of it moves the numbers.
		double frameReportInterval = 0.0;
		if (const std::string env = readEnvironmentVariable("AETHER_FRAME_REPORT"); !env.empty())
		{
			try
			{
				frameReportInterval = std::stod(env);
			}
			catch (const std::exception&)
			{
				AE_WARN(LogCategory::Engine, "Ignoring invalid AETHER_FRAME_REPORT value: {}", env);
			}
		}
		DeltaCadenceSnapper deltaSnapper;
		auto lastFrameReport = std::chrono::steady_clock::now();
		std::vector<FrameTiming> reportFrames(FrameTimeline::kCapacity);
		std::vector<float> reportWall;
		reportWall.reserve(FrameTimeline::kCapacity);

		// The cap is only ever pushed in when the SETTING CHANGES, so without this the pacer
		// starts at 0 - uncapped - however the settings were configured.
		m_framePacer.SetTargetFps(m_settings.app.targetFps);

		std::uint32_t reportedFocusChanges = 0;
		std::chrono::steady_clock::time_point previousFrameEnd{};
		LatencyPacer latencyPacer;
		std::uint64_t pacedFrames = 0;
		std::uint64_t missedFlips = 0;

		// Coarse sleep then a short spin: sleep_for routinely overshoots by a millisecond or
		// more, and overshooting here means missing the very flip this is aiming at.
		const auto idleUntil = [](const std::chrono::steady_clock::time_point deadline)
		{
			constexpr auto kSpin = std::chrono::milliseconds(1);
			if (const auto remaining = deadline - std::chrono::steady_clock::now(); remaining > kSpin)
			{
				std::this_thread::sleep_for(remaining - kSpin);
			}
			while (std::chrono::steady_clock::now() < deadline)
			{ /* spin */
			}
		};

		while (!ShouldClose())
		{
			AE_PROFILE_ZONE_N("Frame");

			const auto frameStart = std::chrono::steady_clock::now();
			const float loopTailMs = previousFrameEnd.time_since_epoch().count() == 0
			        ? 0.0f
			        : static_cast<float>(std::chrono::duration<double, std::milli>(frameStart - previousFrameEnd).count());

			// An untouched editor redraws a screen nobody is looking at. Drop to a low rate
			// until something happens - the same bargain Unity's Interaction Mode makes.
			//
			// The wait is on the OS EVENT QUEUE, not a timer, so a mouse movement returns from
			// it immediately. A timed sleep would hold that first movement for the whole idle
			// interval (100 ms at 10 fps), which is precisely the lag this is meant to save.
			{
				const float idleFps = m_settings.app.idleFps;
				const auto sinceActivity = std::chrono::duration<float>(frameStart - m_lastActivity).count();
				// An unfocused window idles at once. The linger exists to cover the gap between
				// two keystrokes, and there is no such gap to cover when the user has gone to
				// another application entirely.
				const bool focusedNow = m_services.Get<PlatformSubsystem>().GetWindow().IsFocused();
				if (focusedNow != m_lastFocused)
				{
					m_lastFocused = focusedNow;
					++m_focusChanges;
				}
				const float sinceInput = std::chrono::duration<float>(frameStart - m_lastInputActivity).count();
				const float linger = m_settings.app.idleAfterSeconds;
				// Work keeps the editor awake regardless of focus. Input keeps it awake only
				// while focused - an unfocused window sees mouse movement made in other
				// applications, and waking for that is what made the editor run flat out in
				// the background.
				const bool working = sinceActivity <= linger;
				const bool interacting = focusedNow && sinceInput <= linger;
				m_idleThrottled = m_idleAllowed && idleFps > 0.0f && !working && !interacting;
				if (m_idleThrottled)
				{
					Window::WaitEventsTimeout(1.0 / static_cast<double>(idleFps));
				}
			}

			m_framePacer.Wait();
			const auto afterPacer = std::chrono::steady_clock::now();

			client.OnFrameBegin();
			Logger::SetFrameNumber(m_producerFrameIndex);

			// rawDt is CLAMPED so a hitch cannot explode physics. wallSeconds is the same
			// interval unclamped, and is what the Performance panel reports - reporting the
			// clamped value made every frame worse than 30 fps look identical.
			//
			// It is also SNAPPED to the display's flip cadence, which is what actually removes
			// stutter from a vsync-locked build. This interval is when the PRODUCER ran, and
			// the producer is released by an in-flight semaphore and a sleep - not by the flip.
			// The two average out to the same rate while disagreeing frame by frame, so a body
			// at constant velocity advances a different distance in each equally-spaced frame
			// the player is shown. Measured here: an even 16.85 ms flip period with 5 missed
			// flips in 600, against a per-frame delta ranging 14.53 - 19.95 ms. See
			// SnapDeltaToPresentCadence - it does nothing at all when the cadence is unknown.
			constexpr double kMaxDeltaTime = 1.0 / 30.0;
			const auto now = std::chrono::steady_clock::now();
			const double wallSeconds = std::chrono::duration<double>(now - previousFrameTime).count();
			const double rawDt = deltaSnapper.Snap(std::min(wallSeconds, kMaxDeltaTime), m_gpu->GetPresentTiming().PeriodMs() / 1000.0);
			previousFrameTime = now;

			// Block for a free in-flight slot BEFORE latching input, not after. This wait is
			// the bulk of the frame - a published build measured 0.12 ms of game work against
			// a 16.7 ms wait - so polling first meant Tick() simulated input that was already
			// a full vsync interval old, for no reason. Sampling on the far side of the wait
			// is the standard late-latch and costs nothing.
			//
			// Waiting before servicing a pending swapchain recreate is safe: RunExclusive's
			// Drain below has to wait for these same in-flight frames anyway, so a frame that
			// could never complete would already hang there.
			// Throttling the producer to fewer frames than there are resource slots is always
			// safe - drawSlot still cycles modulo kMaxFramesInFlight, so a shorter run-ahead
			// only widens the gap between reuses of a slot.
			const auto framesInFlight = static_cast<std::uint64_t>(
			        std::clamp(m_settings.graphics.framesInFlight, 1, static_cast<int>(Swapchain::kMaxFramesInFlight)));
			const auto beforeInFlightWait = std::chrono::steady_clock::now();
			if (m_producerFrameIndex >= framesInFlight)
			{
				m_renderThread.WaitUntilFrameCompleted(m_producerFrameIndex - framesInFlight);
			}
			const auto afterInFlightWait = std::chrono::steady_clock::now();

			// Idle until just before the flip that will actually show this frame. Gated on a
			// MEASURED phase: with no present-timing estimate the engine keeps its previous
			// behaviour rather than pacing against an inferred one.
			const PresentTimingTracker& presentTiming = m_gpu->GetPresentTiming();
			latencyPacer.SetSlackMs(m_settings.graphics.syncSlackMs);
			// No warmup gate: the slack is a constant, so there is nothing to learn. The only
			// thing that has to settle is the flip timebase, which HasEstimate already covers.
			if (m_settings.graphics.latencyPacing && presentTiming.HasEstimate())
			{
				const auto flip = presentTiming.PredictNextFlip(afterInFlightWait);
				const float slackMs = latencyPacer.ReserveMs(static_cast<float>(presentTiming.PeriodMs()));
				const auto latchAt = flip - std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<float, std::milli>(slackMs));
				if (latchAt > afterInFlightWait)
				{
					AE_PROFILE_ZONE_N("LatencyPacer::Idle");
					idleUntil(latchAt);
					++pacedFrames;
				}
			}

			const auto latchStart = std::chrono::steady_clock::now();
			const float pacerIdleMs = std::chrono::duration<float, std::milli>(latchStart - afterInFlightWait).count();
			PumpEvents();
			const auto afterPump = std::chrono::steady_clock::now();

			// so the channel is provably empty when the render thread is parked.
			if (NeedsSwapchainOrViewportRecreate())
			{
				RunExclusive(QuiesceMode::Drain,
				        [this, &client]()
				        {
					        client.OnRenderTargetsInvalidated();
					        FlushImguiPendingTextureReleases();
					        RecreateSwapchainAndResources();
				        });
			}

			const auto beforeTick = std::chrono::steady_clock::now();

			client.OnBeforeInput();
			const double simulationDt = client.GetSimulationDelta(rawDt);
			Tick(static_cast<float>(simulationDt));
			const double gameDt = simulationDt * client.GetTimeScale();
			m_gameElapsedSeconds += gameDt;
			m_realElapsedSeconds += rawDt; // advances even when the game is paused (time scale 0)

			const auto drawSlot = static_cast<std::uint32_t>(m_producerFrameIndex % Swapchain::kMaxFramesInFlight);
			if (m_profile == RuntimeProfile::Full)
			{
				auto& renderQueue = m_services.Get<RenderQueue>();
				renderQueue.SetWriteSlot(drawSlot);
				renderQueue.Clear(drawSlot);
				m_services.Get<ShadowService>().PrepareWriteSlot(drawSlot);
			}

			client.OnUpdate(gameDt, m_producerFrameIndex);

			if (m_uiOverlay)
			{
				m_uiOverlay->BeginFrame(m_services, static_cast<float>(rawDt));
			}
			client.OnBuildUI(gameDt, m_producerFrameIndex);

			std::unique_ptr<IUiOverlayFrameData> overlayFrame;
			if (m_uiOverlay)
			{
				overlayFrame = m_uiOverlay->AcquireFrameData();
				m_uiOverlay->Render();

				// Structural viewport DESTROY (re-dock / close / toggle-off) must retire the
				const std::vector<std::uint32_t> departedViewports = m_uiOverlay->SecondaryViewportIdsWithPendingDestroy();
				if (!departedViewports.empty() || m_uiOverlay->HasPendingTextureUpdates())
				{
					// Release the ImGui frame lock BEFORE quiescing: RunExclusive drains and
					m_uiOverlay->EndFrameLock();
					RunExclusive(QuiesceMode::Drain,
					        [this, &departedViewports]()
					        {
						        m_uiOverlay->RetireViewports(departedViewports);
						        m_uiOverlay->UpdatePlatformWindows();
					        });
					m_uiOverlay->SnapshotFrame(*overlayFrame); // render thread idle post-quiesce
				}
				else
				{
					m_uiOverlay->UpdatePlatformWindows();
					m_uiOverlay->SnapshotFrame(*overlayFrame);
					m_uiOverlay->EndFrameLock();
				}
			}

			RenderFramePacket packet = PrepareFrame(drawSlot, m_producerFrameIndex);
			packet.elapsedTime = static_cast<float>(m_gameElapsedSeconds);
			// The instant this frame's input was sampled. Travels with the frame to the
			// present, where the flip time is finally known.
			packet.latchTimeNs = latchStart.time_since_epoch().count();
			packet.uiOverlay = std::move(overlayFrame);

			// Resolve the scene UI (canvases -> draw commands) HERE, on the producer,
			// which owns the ECS - never on the render thread, which runs concurrently
			// and would race a structural registry change (script attach on Play). The
			// draw commands land in this slot's buffer; the render graph's $UiOverlay
			// pass reads that same slot when it executes the submitted packet.
			if (m_rendering && m_profile == RuntimeProfile::Full)
			{
				ui::UiRenderer& uiRenderer = m_rendering->GetUiRenderer();
				uiRenderer.SetWorld(&m_services.Get<SceneSubsystem>().GetWorld());
				uiRenderer.SetCursorService(&m_cursor);
				// NOTE: this is the ONE place the producer thread fills a GPU-visible buffer.
				// Every other per-slot GPU write in the engine - Renderer2D, CustomPassRenderer,
				// Light2DCompositor, RenderQueue, the shadow and lighting services - happens
				// inside ExecuteRenderFrame, which begins by waiting on the swapchain fence for
				// this same slot and therefore knows the GPU has finished the frame that last
				// used it. BuildFrame has no such guarantee: the producer is throttled against
				// frame SUBMISSION, not GPU completion.
				//
				// It has to stay here, because it walks the ECS and the render thread must never
				// touch that. UiRenderer covers the gap on its own by rotating between several
				// command buffers per slot, so a rebuild never lands on memory still being read.
				// If anything else ever writes GPU memory from this thread, it needs the same.
				uiRenderer.BuildFrame({static_cast<float>(packet.uiExtent.width), static_cast<float>(packet.uiExtent.height)}, packet.drawSlot);
				auto& assets = m_services.Get<AssetSubsystem>();
				auto& textures = assets.GetTextureRegistry();
				auto& streaming = assets.GetAssetManager().GetStreaming();
				std::shared_ptr<PacketTextureRefs> textureRefs;
				std::unordered_set<std::uint32_t> seenTextures;
				const auto retainTexture = [&](std::uint32_t slot)
				{
					if (!seenTextures.insert(slot).second) return;
					auto handle = textures.FindAndAcquireSlot(slot);
					if (!handle.IsValid()) return;
					if (!textureRefs)
					{
						textureRefs = std::make_shared<PacketTextureRefs>();
						textureRefs->registry = &textures;
						packet.assetLeases.push_back(textureRefs);
					}
					textureRefs->handles.push_back(handle);
				};
				if (packet.texturePreview.enabled) retainTexture(packet.texturePreview.slot);
				for (const auto& sprite: packet.render2D.sprites) retainTexture(sprite.textureIndex);
				for (const auto& particle: packet.render2D.billboards) retainTexture(particle.textureIndex);
				for (const auto& occluder: packet.render2D.occluders)
				{
					if ((occluder.flags & kOccluder2DCapsule) == 0) retainTexture(occluder.textureIndex);
				}
				std::unordered_set<std::uint32_t> seenFonts;
				for (const auto& command: uiRenderer.BuiltCommands())
				{
					if (command.type == ui::kShapeTexturedRect) retainTexture(command.textureSlot);
					else if (command.type == ui::kShapeGlyph && seenFonts.insert(command.textureSlot).second)
					{
						if (auto lease = streaming.AcquireFontLeaseBySlot(command.textureSlot))
						{
							packet.assetLeases.push_back(std::move(lease));
						}
					}
				}
			}

			m_renderThread.SubmitFrame(std::move(packet));

			if (!screenshotPath.empty() && !screenshotRequested && m_producerFrameIndex >= screenshotFrame && m_screenshotService.IsInitialized())
			{
				(void) m_screenshotService.Request(screenshotPath);
				screenshotRequested = true;
				AE_INFO(LogCategory::Engine, "Self-screenshot requested (frame {}) -> {}", m_producerFrameIndex, screenshotPath);
			}

			{
				const auto frameEnd = std::chrono::steady_clock::now();
				const auto ms = [](const auto a, const auto b)
				{
					return static_cast<float>(std::chrono::duration<double, std::milli>(b - a).count());
				};
				FrameTiming timing;
				timing.frameIndex = m_producerFrameIndex;
				timing.wallMs = static_cast<float>(wallSeconds * 1000.0);
				timing.simDtMs = static_cast<float>(rawDt * 1000.0);
				timing.pacerWaitMs = ms(frameStart, afterPacer);
				timing.inFlightWaitMs = ms(beforeInFlightWait, afterInFlightWait);
				timing.inputStaleMs = ms(afterPump, beforeTick);
				timing.latchToSubmitMs = ms(latchStart, frameEnd);
				// Everything the game thread did that was not spent waiting.
				// The latency pacer's idle is a wait like any other; leaving it in reported a loop
				// doing 0.1 ms of work as 10 ms. (The pacer is fed latchToSubmitMs, which starts
				// after the idle, so it never sees its own sleep.)
				timing.pacerIdleMs = pacerIdleMs;
				timing.tailMs = loopTailMs;
				previousFrameEnd = frameEnd;
				timing.gameWorkMs = std::max(0.0f, ms(frameStart, frameEnd) - timing.pacerWaitMs - timing.inFlightWaitMs - pacerIdleMs);
				m_frameTimeline.RecordGameFrame(timing);

				// Feed the pacer the MEASURED display period, not the loop period: the loop can
				// be dragged off the display cadence by exactly the mistiming this exists to
				// prevent, which would have the controller chasing its own error.
				{
					const auto periodMs = static_cast<float>(presentTiming.PeriodMs());
					const bool missed = periodMs > 0.0f && timing.wallMs > periodMs * 1.5f;
					missedFlips += missed ? 1 : 0;
					// Nothing to feed back: the slack is fixed, as it is in Unreal.
				}

				if (frameReportInterval > 0.0 && std::chrono::duration<double>(frameEnd - lastFrameReport).count() >= frameReportInterval)
				{
					lastFrameReport = frameEnd;

					const std::size_t count = m_frameTimeline.Snapshot(reportFrames);

					// Aggregate wall time and phase costs together for the frame report.
					reportWall.clear();
					float gameWork = 0.0f;
					float inFlight = 0.0f;
					float present = 0.0f;
					float inputStale = 0.0f;
					// Where a frame's wall time actually goes: the frame cap's sleep and the latency
					// pacer's idle are both invisible otherwise, so a loop pinned to the wrong rate
					// looks identical to one doing real work.
					float capWait = 0.0f;
					float pacerIdle = 0.0f;
					float tail = 0.0f;
					std::size_t clamped = 0;
					std::size_t unthrottled = 0;
					// The occlusion heuristic below compares against the display period, which is
					// only what the tracker reports when presents are display-paced.
					const bool fifoPresent = DesiredPresentMode(m_settings) == gpu::PresentMode::Fifo;
					const auto flipPeriodMs = static_cast<float>(presentTiming.PeriodMs());
					for (std::size_t i = 0; i < count; ++i)
					{
						const FrameTiming& frame = reportFrames[i];
						reportWall.push_back(frame.wallMs);
						gameWork += frame.gameWorkMs;
						inFlight += frame.inFlightWaitMs;
						present += frame.presentWaitMs;
						inputStale += frame.inputStaleMs;
						capWait += frame.pacerWaitMs;
						pacerIdle += frame.pacerIdleMs;
						tail += frame.tailMs;
						if (frame.wallMs > frame.simDtMs + 0.01f)
						{
							++clamped;
						}
						// A vsync-locked frame cannot legitimately be much shorter than the display
						// period. When it is, the window is occluded or minimised and the compositor
						// has stopped throttling us, so the sample says nothing about the engine.
						// Two separate conclusions in this area were drawn from runs like this
						// before the counter existed, and both were wrong.
						//
						// Only meaningful under FIFO. Under MAILBOX the tracker reports the PRESENT
						// period rather than the display period, so a loop running faster than the
						// screen makes every frame look "unthrottled" - or, once the two converge,
						// none of them. A "240 fps, unthrottled=0" sample read as trustworthy on
						// exactly that mistake, and MAILBOX is now the default.
						if (fifoPresent && flipPeriodMs > 0.0f && frame.wallMs < flipPeriodMs * 0.5f)
						{
							++unthrottled;
						}
					}
					if (!reportWall.empty())
					{
						std::ranges::sort(reportWall);
						const auto n = static_cast<float>(reportWall.size());
						const auto at = [&](const double fraction)
						{
							const auto last = reportWall.size() - 1;
							return reportWall[std::min(static_cast<std::size_t>(std::llround(static_cast<double>(last) * fraction)), last)];
						};
						float total = 0.0f;
						for (const float value: reportWall)
						{
							total += value;
						}
						AE_INFO(LogCategory::Engine,
						        "FrameReport n={} avg={:.2f} median={:.2f} p95={:.2f} p99={:.2f} max={:.2f} | game={:.3f} inflight={:.3f} present={:.3f} inputstale={:.3f} latch2flip={:.2f}/{:.2f} cap={:.3f} pacer={:.3f} tail={:.3f} | flipPeriod={:.3f} flips={} slack={:.2f} paced={} missed={} est={} vrr={} | clamped={} unthrottled={} focused={} focusflips={}{}{}",
						        count, total / n, at(0.5), at(0.95), at(0.99), reportWall.back(),
						        gameWork / n, inFlight / n, present / n, inputStale / n, m_gpu->GetPresentTiming().LatchToFlipMs(), m_gpu->GetPresentTiming().TakeWorstLatchToFlipMs(), capWait / n, pacerIdle / n, tail / n,
					        m_gpu->GetPresentTiming().PeriodMs(), m_gpu->GetPresentTiming().ObservedFlips(), latencyPacer.ReserveMs(static_cast<float>(m_gpu->GetPresentTiming().PeriodMs())), pacedFrames, missedFlips,
					        // paced=0 has three quite different causes and the number alone cannot tell
					        // them apart: no timebase, a display judged variable, or a pacer that has
					        // not warmed up. Print which.
					        m_gpu->GetPresentTiming().HasEstimate() ? 1 : 0, m_gpu->GetPresentTiming().IsVariableRate() ? 1 : 0,
					        clamped, unthrottled, m_lastFocused ? 1 : 0, m_focusChanges - reportedFocusChanges,
					        (fifoPresent && unthrottled > count / 20) ? "  <-- SAMPLE UNRELIABLE, window was occluded" : "",
					        // Focus decides whether DWM throttles this window at all, so a sample
					        // that spans a change is two different measurements averaged together.
					        m_focusChanges > reportedFocusChanges ? "  <-- SAMPLE UNRELIABLE, focus changed mid-sample" : "");
					        reportedFocusChanges = m_focusChanges;
					}
				}
			}

			++m_producerFrameIndex;
		}

		Logger::ClearFrameNumber();
		return 0;
	}

	bool AetherCore::ShouldClose()
	{
		return m_services.Get<PlatformSubsystem>().GetWindow().ShouldClose();
	}

	bool AetherCore::IsWindowFocused()
	{
		auto* platform = m_services.TryGet<PlatformSubsystem>();
		return platform != nullptr && platform->GetWindow().IsFocused();
	}

	float AetherCore::LatchToFlipMs() const
	{
		return m_gpu != nullptr ? m_gpu->GetPresentTiming().LatchToFlipMs() : 0.0f;
	}

	float AetherCore::MedianFrameMs() const
	{
		std::array<FrameTiming, 120> frames{};
		const std::size_t count = m_frameTimeline.Snapshot(frames);
		if (count == 0)
		{
			return 0.0f;
		}
		std::array<float, 120> wall{};
		for (std::size_t i = 0; i < count; ++i)
		{
			wall[i] = frames[i].wallMs;
		}
		const auto mid = wall.begin() + static_cast<std::ptrdiff_t>(count / 2);
		std::nth_element(wall.begin(), mid, wall.begin() + static_cast<std::ptrdiff_t>(count));
		return *mid;
	}

	void AetherCore::PumpEvents()
	{
		aether::Window::PollEvents();
	}

	void AetherCore::Tick(const float dt)
	{
		AE_PROFILE_ZONE();
		auto& platform = m_services.Get<PlatformSubsystem>();
		auto& input = platform.GetInput();
		input.Update();

		// The engine's own activity source. Anything that must keep the editor awake for a
		// reason other than input calls RequestActivity itself.
		//
		// Gated on FOCUS: GLFW reports the cursor position across the whole desktop, so an
		// unfocused editor would otherwise see every mouse movement made in another
		// application as interaction and run flat out in the background.
		if (platform.GetWindow().IsFocused() && input.HadActivityThisFrame())
		{
			NoteInputActivity();
		}

		// Feed the engine cursor and keep the OS pointer in step with it. Done here, once, off the same
		// Input the game reads, so a project never has to remember to hide the real cursor when it turns
		// its own on - or to put it back when it turns it off.
		m_cursor.SetPosition(input.GetMousePos());
		// Suppression is not inferred here: only a host tool knows whether the game is actually presenting
		// (see ViewportPanel). A game running for real is never suppressed, which is the default.
		input.SetOsCursorVisible(m_cursor.WantsOsCursor());

		if (m_uiOverlay)
		{
			input.SetMouseCaptured(m_uiOverlay->WantsInputCapture() && !input.IsMouseViewportInputActive());
		}
		if (m_cameras)
		{
			m_cameras->GetCameraManager().Update(input, dt);
		}
	}

	void AetherCore::BeginFrame()
	{
		AE_PROFILE_ZONE();
		// the producer (main) thread via NeedsSwapchainOrViewportRecreate() +
		m_gpu->BeginSwapchainFrame();
		// BeginSwapchainFrame has waited the next swapchain slot's GPU fence,
		// even when image acquisition fails. Recycle one destruction ring slot
		// only here, once per distinct successive fence wait, before recording.
		m_gpu->AdvanceResourceRegistryFrame();
		m_currentCmdList = gpu::CommandList(m_gpu->GetSwapchain().GetCurrentCommandBuffer());
	}

	bool AetherCore::NeedsSwapchainOrViewportRecreate()
	{
		const bool framebufferResized = m_services.Get<PlatformSubsystem>().GetWindow().PeekFramebufferResized();
		const bool swapchainOutOfDate = m_gpu->SwapchainNeedsRecreation();
		const bool viewportPending = m_rendering != nullptr && m_rendering->IsSceneViewportRebuildPending();
		// A lazily-allocated target wants creating or releasing. The rebuild rides the
		// same quiesced path as a viewport change: render thread parked, GPU idle, graph
		// rebuilt around what exists afterwards.
		const bool lazyTargetsPending = m_rendering != nullptr && m_rendering->IsLazyTargetRebuildPending();
		// Same reason: the sampler rewrite needs the GPU idle, which is only true on that path.
		const bool anisotropyPending = m_pendingAnisotropy.load(std::memory_order_acquire) != 0;
		const bool lodBiasPending = m_pendingMipLodBias.load(std::memory_order_acquire) != INT_MAX;
		const bool asyncComputePending = m_pendingAsyncCompute.load(std::memory_order_acquire) != 0;
		return framebufferResized || swapchainOutOfDate || viewportPending || lazyTargetsPending || anisotropyPending || lodBiasPending || asyncComputePending;
	}

	void AetherCore::RecreateSwapchainAndResources()
	{
		// First, because it only needs the quiesced state this function is already called in
		// - not a swapchain rebuild. A change of anisotropy on its own leaves everything
		// below with nothing to do.
		(void) ApplyPendingAnisotropy();
		(void) ApplyPendingMipLodBias();

		// Before the rebuild below, because the graph only picks up the change when its
		// passes are registered again.
		const bool asyncComputeCommitted = ApplyPendingAsyncCompute();

		const bool framebufferResized = m_services.Get<PlatformSubsystem>().GetWindow().ConsumeFramebufferResized();
		const bool swapchainDirty = framebufferResized || m_gpu->SwapchainNeedsRecreation();

		const bool viewportCommitted = m_rendering != nullptr && m_rendering->CommitPendingSceneViewportSettings();
		const bool lazyTargetsCommitted = m_rendering != nullptr && m_rendering->CommitPendingLazyTargets();

		if (swapchainDirty)
		{
			RecreateSwapchain();
		}
		else if ((viewportCommitted || lazyTargetsCommitted || asyncComputeCommitted) && m_rendering != nullptr)
		{
			m_rendering->RecreateSwapchainResources(m_services);
		}
	}

	void AetherCore::FlushImguiPendingTextureReleases()
	{
		if (m_uiOverlay)
		{
			m_uiOverlay->FlushPendingTextureReleasesImmediate();
		}
	}

	std::vector<std::string> AetherCore::GetRenderPassNames() const
	{
		if (!m_rendering)
		{
			return {};
		}
		const auto passes = m_rendering->GetRenderGraph().GetPasses();
		std::vector<std::string> names;
		names.reserve(passes.size());
		for (const auto& pass: passes)
		{
			names.push_back(pass.name);
		}
		return names;
	}

	std::size_t AetherCore::GetRenderPassCount() const
	{
		if (!m_rendering)
		{
			return 0;
		}
		return m_rendering->GetRenderGraph().GetPasses().size();
	}

	void AetherCore::SetRenderScale(float scale)
	{
		const float clamped = std::clamp(scale, 0.25f, 2.0f);
		if (m_settings.graphics.renderScale == clamped)
		{
			return;
		}
		m_settings.graphics.renderScale = clamped;
		if (m_rendering)
		{
			// The scale only feeds the extent calculation, so the new value is picked up
			// when the targets are next resolved - which is exactly what the rebuild does.
			m_rendering->SetRenderScale(clamped);
			m_rendering->RequestResourceRebuild();
		}
	}

	void AetherCore::SetWindowMode(Window::Mode mode)
	{
		if (m_settings.window.mode == WindowModeToString(mode))
		{
			return;
		}
		m_settings.window.mode = WindowModeToString(mode);

		auto* platform = m_services.TryGet<PlatformSubsystem>();
		if (platform == nullptr)
		{
			return;
		}
		// Window::SetMode flags a framebuffer resize, and the existing swapchain recreate
		// path picks it up on the next poll - the same route a user dragging the window
		// edge already takes. Nothing here has to touch the GPU directly.
		platform->GetWindow().SetMode(mode);
	}

	void AetherCore::SetAnisotropy(const int anisotropy)
	{
		const int clamped = std::clamp(anisotropy, 1, 16);
		if (m_settings.graphics.anisotropy == clamped)
		{
			return;
		}
		m_settings.graphics.anisotropy = clamped;

		// Recorded, not applied. Rewriting the sampler descriptor means waiting for the
		// device to go idle, and vkDeviceWaitIdle requires every queue to be externally
		// synchronised - so calling it here, on whichever thread changed the setting, races
		// the render thread's own submits. Validation says so plainly: "VkQueue is
		// simultaneously used in current thread N and thread M", once per change.
		//
		// So it rides the same quiesced path as a viewport rebuild instead, which runs with
		// the render thread parked and the GPU already idle.
		m_pendingAnisotropy.store(clamped, std::memory_order_release);
	}

	void AetherCore::SetMipLodBias(const float bias)
	{
		const float clamped = std::clamp(bias, -4.0f, 4.0f);
		if (m_settings.graphics.mipLodBias == clamped)
		{
			return;
		}
		m_settings.graphics.mipLodBias = clamped;

		// Recorded, applied on the quiesced frame - same reason as anisotropy: rewriting the
		// sampler needs the GPU idle. Zero is a valid request, distinct from INT_MAX.
		m_pendingMipLodBias.store(static_cast<int>(clamped * 1000.0f), std::memory_order_release);
	}

	bool AetherCore::ApplyPendingMipLodBias()
	{
		const int pending = m_pendingMipLodBias.exchange(INT_MAX, std::memory_order_acq_rel);
		if (pending == INT_MAX || !m_gpu)
		{
			return false;
		}
		m_gpu->WaitIdle();
		if (m_gpu->GetBindlessManager().SetMipLodBias(static_cast<float>(pending) / 1000.0f))
		{
			AE_INFO(LogCategory::Engine, "Texture LOD bias set to {}.", static_cast<float>(pending) / 1000.0f);
		}
		return true;
	}

	void AetherCore::SetAsyncCompute(const bool enabled)
	{
		if (m_settings.graphics.asyncCompute == enabled)
		{
			return;
		}
		m_settings.graphics.asyncCompute = enabled;

		// Recorded, applied on the quiesced frame - the same reason as anisotropy. Turning
		// it off destroys the cross-queue timeline and the compute command pools, which
		// submitted work may still hold, and turning it on changes how the render graph
		// schedules passes, so the graph has to be rebuilt around the new answer.
		m_pendingAsyncCompute.store(enabled ? 1 : -1, std::memory_order_release);
	}

	bool AetherCore::ApplyPendingAsyncCompute()
	{
		const int pending = m_pendingAsyncCompute.exchange(0, std::memory_order_acq_rel);
		if (pending == 0 || !m_gpu || !m_rendering)
		{
			return false;
		}

		const bool wanted = pending > 0;
		auto& graph = m_rendering->GetRenderGraph();

		// A machine with no dedicated compute queue cannot do this at all, and says so once
		// rather than pretending the setting took.
		if (wanted && !m_gpu->HasDedicatedComputeQueue())
		{
			AE_WARN(LogCategory::Engine, "Async compute requested, but this device has no dedicated compute queue.");
			return false;
		}
		if (wanted == graph.IsAsyncComputeEnabled())
		{
			return false;
		}

		m_gpu->WaitIdle();
		if (wanted)
		{
			m_services.Get<AsyncComputeContext>().Init(*m_gpu);
			graph.EnableAsyncCompute(m_gpu->GetComputeQueue(), m_gpu->GetComputeQueueFamily());
		}
		else
		{
			graph.ShutdownAsyncCompute();
			m_services.Get<AsyncComputeContext>().Shutdown(*m_gpu);
		}
		AE_INFO(LogCategory::Engine, "Async compute {}.", wanted ? "enabled" : "disabled");

		// The caller rebuilds the graph: queue assignment is decided when passes are
		// registered, so the change is inert until they are registered again.
		return true;
	}

	bool AetherCore::ApplyPendingAnisotropy()
	{
		const int pending = m_pendingAnisotropy.exchange(0, std::memory_order_acq_rel);
		if (pending == 0 || !m_gpu)
		{
			return false;
		}
		m_gpu->WaitIdle();
		if (m_gpu->GetBindlessManager().SetMaxAnisotropy(static_cast<std::uint32_t>(pending)))
		{
			AE_INFO(LogCategory::Engine, "Anisotropic filtering set to {}x.", pending);
		}
		return true;
	}

	void AetherCore::SetVsync(bool enabled)
	{
		if (m_settings.graphics.vsync == enabled)
		{
			return;
		}
		m_settings.graphics.vsync = enabled;
		if (m_gpu)
		{
			// recreate makes the producer thread pick up the new present mode.
			m_gpu->RequestSwapchainRecreation();
		}
		AE_INFO(LogCategory::Engine, "VSync {}.", enabled ? "enabled" : "disabled");
	}

	void AetherCore::SetLowLatencyPresent(bool enabled)
	{
		if (m_settings.graphics.lowLatencyPresent == enabled)
		{
			return;
		}
		m_settings.graphics.lowLatencyPresent = enabled;
		if (m_gpu)
		{
			// PresentModeFor() is read when the swapchain is built, so the recreate is what
			// makes the producer thread pick the new mode up - exactly as for vsync.
			m_gpu->RequestSwapchainRecreation();
		}
		AE_INFO(LogCategory::Engine, "Low-latency present (MAILBOX) {}.", enabled ? "enabled" : "disabled");
	}

	void AetherCore::SetImguiViewportsEnabled(bool enabled)
	{
		if (m_profile != RuntimeProfile::Full)
		{
			enabled = false;
		}
		m_settings.graphics.imguiViewports = enabled;
		if (m_uiOverlay)
		{
			m_uiOverlay->SetViewportsEnabled(enabled);
		}
	}

	void AetherCore::SetUiScale(float uiScale)
	{
		m_settings.graphics.uiScale = uiScale;
		if (m_uiOverlay)
		{
			m_uiOverlay->SetUiScale(uiScale);
		}
	}

	void AetherCore::SetUiOverlay(std::unique_ptr<IUiOverlay> overlay)
	{
		m_uiOverlay = std::move(overlay);
		if (m_uiOverlay)
		{
			m_uiOverlay->Init(m_services);
		}
	}

	void AetherCore::RecycleUiOverlayFrameData(std::unique_ptr<IUiOverlayFrameData> frame)
	{
		if (m_uiOverlay && frame)
		{
			m_uiOverlay->RecycleFrameData(std::move(frame));
		}
	}

	void AetherCore::RecreateSwapchain()
	{
		auto& platform = m_services.Get<PlatformSubsystem>();
		auto size = platform.GetWindow().WaitForValidFramebufferSize();
		m_gpu->RecreateSwapchain(platform.GetWindow(), DesiredPresentMode(m_settings));

		AE_INFO(LogCategory::Engine, "Swapchain recreated ({}x{}).", size.width, size.height);
	}

	RenderFramePacket AetherCore::PrepareFrame(std::uint32_t drawSlot, std::uint64_t frameIndex)
	{
		AE_PROFILE_ZONE();

		if (m_profile != RuntimeProfile::Full)
		{
			RenderFramePacket packet;
			packet.frameIndex = frameIndex;
			packet.drawSlot = drawSlot;
			packet.renderExtent = m_gpu->GetSwapchainExtent();
			packet.uiExtent = packet.renderExtent;
			return packet;
		}

		auto& assetsSub = m_services.Get<AssetSubsystem>();

		gpu::Extent2D extent = m_rendering->ResolveRequestedSceneViewportExtent(m_gpu->GetSwapchainExtent());
		if (extent.width == 0 || extent.height == 0)
		{
			extent = m_gpu->GetSwapchainExtent();
		}
		RenderQueue& renderQueue = m_rendering->GetRenderQueue();
		World& world = m_services.Get<SceneSubsystem>().GetWorld();
		RenderTargetService& rttService = m_rendering->GetRenderTargetService();
		ShadowService& shadowService = m_rendering->GetShadowService();
		LocalShadowService& localShadowService = m_rendering->GetLocalShadowService();
		const MaterialBuffer& materialBuffer = assetsSub.GetMaterialBuffer();
		const EffectParamBuffer& effectParamBuffer = assetsSub.GetEffectParamBuffer();
		CameraManager& cameras = m_cameras->GetCameraManager();
		const Renderer& renderer = m_rendering->GetRenderer();

		// Collision-only view: leave the queue and 2D packet empty so nothing
		// but the clear colour and the collider wireframes reaches the screen.
		const bool collisionOnly = IsCollisionOnlyViewEnabled();

		renderQueue.SetWriteSlot(drawSlot);
		const Entity renderRoot = ecs::CameraRenderRootForBacking(world, cameras.GetMainCamera().id);
		const Camera* const mainCam = cameras.TryGetMainCamera();
		const glm::vec3 eyeWorldPos = mainCam ? mainCam->GetPosition() : glm::vec3(0.0f);
		if (!collisionOnly)
		{
			// The eye transparent geometry is ordered against. No main camera means nothing is
			// being viewed from anywhere in particular, and the ordering is moot.
			WorldRenderer::Flush(world, renderQueue, eyeWorldPos, false, renderRoot);
		}

		{
			// Camera render textures carry the main view's tonemap to the UI that shows them.
			const auto& post = m_rendering->GetPostProcessStack();
			const float exposure = post.GetExposure() * (post.IsAutoExposureEnabled() ? post.GetAutoExposureValue() : 1.0f);
			const glm::vec4 grade{post.GetGradeContrast(), post.GetGradeSaturation(), post.GetGradeTemperature(), post.GetGradeTint()};
			rttService.PrepareQueues(drawSlot, world, static_cast<std::uint32_t>(post.GetTonemapMode()), exposure, grade);
		}

		const glm::vec4 sunDirIntensity = renderer.GetDirectionalLightVector();
		const bool directionalShadowEnabled = sunDirIntensity.w > 0.001f;
		shadowService.SetDirectionalShadowEnabled(directionalShadowEnabled);
		// What the world actually submitted this frame, measured after the flush. This is
		// what the shadow, AO and preview targets are allocated against - never a scene
		// feature flag, which every scene carries whether or not it has the content.
		const bool directionalShadowCasters = shadowService.PrepareQueues(drawSlot, world, renderRoot, eyeWorldPos);
		const bool localShadowCasters = localShadowService.PrepareQueues(drawSlot, world, renderRoot, eyeWorldPos);
		m_rendering->GetCameraPreview().PrepareQueue(drawSlot, world);
		m_rendering->GetModelPreview().PrepareQueue(drawSlot);
		m_rendering->GetMaterialThumbnailBaker().PrepareQueue(drawSlot);

		RenderFramePacket packet;
		packet.texturePreview = m_rendering->GetTexturePreviewRequest();
		// The queued draws borrow CPU wrappers. Keep only the streamed owners
		// actually referenced by this packet until render-side recording ends.
		auto& streaming = assetsSub.GetAssetManager().GetStreaming();
		std::unordered_set<const Mesh*> seenMeshes;
		std::unordered_set<const AnimationDatabase*> seenAnimations;
		std::unordered_set<std::uint32_t> seenMaterials;
		std::shared_ptr<PacketMaterialRefs> materialRefs;
		const auto keepLease = [&packet](std::shared_ptr<const void> lease)
		{
			if (lease && std::find(packet.assetLeases.begin(), packet.assetLeases.end(), lease) == packet.assetLeases.end())
			{
				packet.assetLeases.push_back(std::move(lease));
			}
		};
		m_rendering->ForEachRenderQueue([&](RenderQueue& queue)
		{
			queue.ForEachPendingDraw(drawSlot, [&](const DrawCommand& draw)
			{
				if (draw.mesh && seenMeshes.insert(draw.mesh).second)
				{
					keepLease(streaming.AcquireMeshLease(draw.mesh));
				}
				if (draw.animDb && seenAnimations.insert(draw.animDb).second)
				{
					keepLease(streaming.AcquireAnimationLease(draw.animDb));
				}
				if (draw.materialIndex != 0xFFFFFFFFu && seenMaterials.insert(draw.materialIndex).second)
				{
					auto& registry = assetsSub.GetMaterialRegistry();
					auto handle = registry.FindAndAcquireSlot(draw.materialIndex);
					if (handle.IsValid())
					{
						if (!materialRefs)
						{
							materialRefs = std::make_shared<PacketMaterialRefs>();
							materialRefs->registry = &registry;
							packet.assetLeases.push_back(materialRefs);
						}
						materialRefs->handles.push_back(handle);
					}
				}
			});
		});
		packet.grassStreaming = std::move(m_pendingGrassStreaming);
		packet.frameIndex = frameIndex;
		packet.drawSlot = drawSlot;
		packet.renderExtent = extent;
		// UI is never upscaled: outside the editor viewport it draws straight to the
		// swapchain, on top of the scene, so it lays out against the full output.
		packet.uiExtent = m_rendering->IsSceneViewportEnabled() ? extent : m_gpu->GetSwapchainExtent();
		packet.materialBufferAddr = materialBuffer.GetDeviceAddressU64();
		packet.effectParamBufferAddr = effectParamBuffer.GetDeviceAddressU64();
		packet.sceneFeatures = world.GetSceneFeatures();
		if (!collisionOnly)
		{
			assetsSub.GetSpriteSystem().Extract(world, packet.render2D);
		}

		View2DBounds tileView; // invalid = no chunk culling (non-ortho views)
		if (const Camera* cam = cameras.TryGetMainCamera())
		{
			packet.hasCameraData = true;
			packet.view = cam->GetViewMatrix();
			const float aspect = static_cast<float>(extent.width) / static_cast<float>(extent.height);
			packet.proj = cam->GetProjectionMatrix(aspect);
			packet.cameraWorldPos = glm::vec4(cam->GetPosition(), 1.0f);
			packet.cameraNearPlane = cam->GetNearPlane();
			if (cam->GetProjection() == CameraProjection::Orthographic)
			{
				const glm::vec2 halfExtent{cam->GetOrthographicHeight() * aspect * 0.5f, cam->GetOrthographicHeight() * 0.5f};
				tileView.min = glm::vec2(cam->GetPosition()) - halfExtent;
				tileView.max = glm::vec2(cam->GetPosition()) + halfExtent;
				tileView.valid = true;
			}
		}
		// Tiles append into the same instance stream as sprites; one shared sort
		// interleaves them by sort key.
		if (!collisionOnly)
		{
			assetsSub.GetTileMapSystem().Extract(world, tileView, static_cast<float>(m_gameElapsedSeconds), packet.render2D);
		}
		// Live particles append into the same 2D instance stream; 3D emitters append into the
		// billboard stream carried by the same packet.
		if (!collisionOnly)
		{
			if (auto* particles = static_cast<ParticleSystem*>(world.FindSystem("ParticleSystem")))
			{
				particles->SetBillboardTarget(&packet.render2D.billboards);
				particles->Extract(world, packet.render2D, renderRoot);
				particles->SetBillboardTarget(nullptr);
			}
		}
		Finalize2DFrame(packet.render2D);

		// Project custom passes: scripts submit their pass buffers into m_customPasses during the
		// update; hand this frame's submissions to the render packet, then clear for the next frame.
		if (!collisionOnly)
		{
			packet.renderCustom = std::move(m_customPasses.frame);
			m_customPasses.frame.passes.clear();
		}

		packet.sunDirectionIntensity = sunDirIntensity;
		packet.directionalShadowEnabled = directionalShadowEnabled;
		packet.ambientColor = renderer.GetAmbientLightVector();

		// 2D light-map settings: default to the shared ambient + engine shadow defaults; the first
		// Light2DSettingsComponent in the scene (if any) overrides for authored per-scene mood.
		packet.light2DAmbient = packet.ambientColor;
		packet.light2DShadowParams = glm::vec4(0.94f, 1.0f, 0.0f, 0.0f);
		for (const auto e: world.GetRegistry().view<Light2DSettingsComponent>())
		{
			const auto& s = world.GetRegistry().get<Light2DSettingsComponent>(e);
			packet.light2DAmbient = glm::vec4(s.ambientColor * s.ambientIntensity, 1.0f);
			packet.light2DShadowParams = glm::vec4(s.shadowStrength, s.shadowSoftness, s.shaftStrength, s.shaftNoise);
			packet.light2DHasSettings = true;
			break;
		}

		packet.sunColor = renderer.GetSunColorVector();
		packet.objectAmbient = renderer.GetObjectAmbientVector();
		packet.objectLight0Direction = renderer.GetObjectLight0DirectionVector();
		packet.objectLight0Color = renderer.GetObjectLight0ColorVector();
		packet.objectLight1Direction = renderer.GetObjectLight1DirectionVector();
		packet.objectLight1Color = renderer.GetObjectLight1ColorVector();
		if (!collisionOnly)
		{
			const Camera* const blobEye = cameras.TryGetMainCamera();
			packet.blobCharacterCount = static_cast<std::uint32_t>(WorldRenderer::GatherBlobShadows(world, assetsSub.GetMaterialRegistry(), blobEye ? blobEye->GetPosition() : glm::vec3(0.0f), packet.blobShadows, renderRoot));
			WorldRenderer::GatherDarknessVolumes(world, blobEye ? blobEye->GetPosition() : glm::vec3(0.0f), packet.darknessVolumes);
			packet.grassBenders = ExtractGrassBenders(world, blobEye ? blobEye->GetPosition() : glm::vec3(0.0f));
			rttService.ExtractGrassFrames(world, packet.targetGrassBenders);
			glm::vec3 previewPosition;
			if (m_rendering->GetCameraPreview().TryGetCameraPosition(previewPosition))
			{
				packet.previewGrassBenders = ExtractGrassBenders(world, previewPosition);
			}
		}
		packet.skyHorizonColor = renderer.GetSkyHorizonColorVector();
		packet.skyZenithColor = renderer.GetSkyZenithColorVector();
		packet.skyVoidColor = renderer.GetSkyVoidColorVector();
		packet.fogParams = renderer.GetFogParams();
		packet.skyParams = renderer.GetSkyParams();
		packet.shadingParams = renderer.GetShadingParams();
		packet.contactShadows = renderer.AreContactShadowsEnabled();
		packet.shadowSplitLambda = renderer.GetShadowSplitLambda();

		// The scene background is owned by the main camera. Solid/Gradient are
		// composited WYSIWYG in the tonemap pass (see PostProcessStack); only the
		// SkyGradient mode uses the procedural sky above.
		if (const Entity mainCamera = ecs::GetMainCameraEntity(world); mainCamera.IsValid())
		{
			if (const auto* cam = world.TryGet<CameraComponent>(mainCamera); cam != nullptr)
			{
				packet.dofParams = ExtractDepthOfFieldParams(cam->focusDistance, cam->focalLengthMm, cam->aperture, cam->depthOfField, cam->projection == CameraProjection::Perspective);

				packet.backgroundMode = static_cast<std::uint32_t>(cam->background);
				packet.backgroundAngleRadians = glm::radians(cam->gradientAngleDegrees);
				packet.backgroundStopCount = 0;
				// skyVoidColor.w carries the sky-vs-WYSIWYG flag for the skybox
				// pass: >= 0.5 draws the procedural sky, < 0.5 emits transparent
				// coverage so the tonemap compositor fills those pixels.
				packet.skyVoidColor.w = (cam->background == CameraBackground::SkyGradient) ? 1.0f : 0.0f;
				if (cam->background == CameraBackground::SolidColour)
				{
					packet.backgroundStopCount = 1;
					packet.backgroundStops[0] = glm::vec4(cam->clearColor, 0.0f);
				}
				else if (cam->background == CameraBackground::Gradient)
				{
					const std::uint32_t n = std::min<std::uint32_t>(static_cast<std::uint32_t>(cam->gradientStops.size()), RenderFramePacket::kMaxBackgroundStops);
					packet.backgroundStopCount = n;
					for (std::uint32_t i = 0; i < n; ++i)
					{
						packet.backgroundStops[i] = glm::vec4(cam->gradientStops[i].colour, cam->gradientStops[i].position);
					}
				}
			}
		}

		packet.pointLights.assign(renderer.GetPointLights().begin(), renderer.GetPointLights().end());

		// Script-submitted transient 2D lights/occluders (a drawn ink stroke, an effect): appended after
		// the ECS lights so they light and cast shadows like any other, then cleared for the next frame.
		// A script that stops submitting simply stops lighting - no entity lifetime to manage.
		if (!m_light2DSubmissions.lights.empty())
		{
			packet.pointLights.insert(packet.pointLights.end(), m_light2DSubmissions.lights.begin(), m_light2DSubmissions.lights.end());
		}
		if (!m_light2DSubmissions.occluders.empty())
		{
			packet.render2D.occluders.insert(packet.render2D.occluders.end(), m_light2DSubmissions.occluders.begin(), m_light2DSubmissions.occluders.end());
		}
		m_light2DSubmissions.Clear();

		// Hand the game-thread debug vertex buffer to the packet. This is the
		packet.debugVertices = std::move(m_pendingDebugVertices);
		m_pendingDebugVertices.clear();
		packet.spotLights.assign(renderer.GetSpotLights().begin(), renderer.GetSpotLights().end());

		// presence-or-absence. The render thread reads neither global.
		packet.debugRenderingEnabled = IsDebugRenderingEnabled() || collisionOnly;
		m_rendering->GetPhysicsDebugRenderer().ExtractShapes(world, packet.physicsDebugShapes);
		// 2D collider wireframes ride the immediate-mode line channel, gated by
		// the same physics-debug toggle as the 3D shapes.
		if (IsPhysicsDebugShapesEnabled() || collisionOnly)
		{
			ExtractPhysics2DDebugLines(world, packet.debugVertices);
		}
		if (renderRoot.IsValid()) { packet.debugVertices.clear(); packet.physicsDebugShapes.clear(); }

		packet.hasSceneDraws = !renderQueue.IsEmpty(drawSlot);

		const auto anyCastsShadow = [](const auto& lights) { return std::ranges::any_of(lights, [](const auto& light) { return light.castsShadow; }); };
		m_rendering->PublishContentSignals(RenderContentSignals{
		        .sceneDraws = packet.hasSceneDraws,
		        .shadowCasterDraws = directionalShadowCasters || localShadowCasters,
		        .directionalLight = directionalShadowEnabled,
		        .localShadowLights = anyCastsShadow(packet.pointLights) || anyCastsShadow(packet.spotLights),
		        .texturePreview = packet.texturePreview.enabled,
		        // Asked after every queue for this slot has been filled - the main flush, the
		        // two shadow services, both previews and the render-to-texture targets above.
		        .skinnedDraws = m_rendering->HasSkinnedDrawsQueued(drawSlot),
		});

		return packet;
	}

	void AetherCore::ExecuteRenderFrame(RenderFramePacket& packet)
	{
		AE_PROFILE_ZONE();
		const auto execStart = std::chrono::steady_clock::now();
		m_frameIndex = packet.frameIndex;
		// Rides along to the present so the present-wait thread can pair the flip with the
		// input that produced it. Set once here, where the packet enters the render thread,
		// rather than at each of the present call sites.
		m_gpu->SetFrameLatchTime(packet.latchTimeNs);
		const auto acquireStart = std::chrono::steady_clock::now();
		BeginFrame();
		const auto acquireEnd = std::chrono::steady_clock::now();

		// INVARIANT: the render thread reads ONLY `packet`, never the live ECS. All
		if (m_rendering)
		{
			m_rendering->SetSceneFeatures(packet.sceneFeatures);
			m_rendering->SetFrameSceneDraws(packet.hasSceneDraws);
			m_rendering->SetFrameTexturePreview(packet.texturePreview);
			m_rendering->SetBackgroundParams(packet.backgroundMode, packet.backgroundAngleRadians, packet.backgroundStopCount, packet.backgroundStops);
			m_rendering->SetDepthOfFieldParams(packet.dofParams);
			PhysicsDebugRenderer& debugRenderer = m_rendering->GetPhysicsDebugRenderer();
			debugRenderer.SetFrameDebugVertices(&packet.debugVertices);
			debugRenderer.SetFramePhysicsShapes(&packet.physicsDebugShapes);
			debugRenderer.SetFrameDebugEnabled(packet.debugRenderingEnabled);
			if (m_profile == RuntimeProfile::Full)
			{
				m_rendering->GetRenderer2D().BeginFrame(packet.render2D, packet.drawSlot);
				m_rendering->GetBillboardParticles().BeginFrame(packet.render2D, glm::vec3(packet.cameraWorldPos), packet.drawSlot);
				m_rendering->GetCustomPassRenderer().BeginFrame(packet.renderCustom, packet.drawSlot);
				m_rendering->GetLight2DCompositor().BeginFrame(packet, packet.drawSlot);
			}
		}

		const auto presentStart = std::chrono::steady_clock::now();
		EndFrame(packet);
		const auto presentEnd = std::chrono::steady_clock::now();
		// Submit this frame before issuing optional grass transfers: they are not drawable yet.
		if (m_profile == RuntimeProfile::Full) ProcessGrassStreaming(packet);
		if (m_rendering && m_profile == RuntimeProfile::Full)
		{
			m_rendering->GetRenderer2D().EndFrame();
			m_rendering->GetBillboardParticles().EndFrame();
			m_rendering->GetCustomPassRenderer().EndFrame();
		}

		// (render thread owns the queue; the readback is self-contained).
		if (m_screenshotService.IsInitialized())
		{
			m_screenshotService.ProcessPending(static_cast<void*>(m_gpu->GetSwapchain().GetCurrentImage()), m_gpu->GetSwapchainExtent(), m_gpu->GetSwapchainColorFormat());
		}

		AE_PROFILE_PLOT("Frame/RenderThreadExecNs", static_cast<int64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - execStart).count()));

		{
			const auto ms = [](const auto a, const auto b)
			{
				return static_cast<float>(std::chrono::duration<double, std::milli>(b - a).count());
			};
			const auto execEnd = std::chrono::steady_clock::now();
			// presentWait is both places the render thread can block on the swapchain:
			// acquiring an image, and submitting/presenting it. With FIFO vsync this is
			// where the refresh cadence actually enters the frame.
			const float presentWaitMs = ms(acquireStart, acquireEnd) + ms(presentStart, presentEnd);
			// Report render EXEC with the present block taken out. The two are nested, and a
			// phase breakdown whose rows overlap cannot be read as a breakdown - it would
			// show the same blocked refresh interval twice and never sum to a frame.
			const float renderWorkMs = std::max(0.0f, ms(execStart, execEnd) - presentWaitMs);
			m_frameTimeline.RecordRenderFrame(packet.frameIndex, renderWorkMs, presentWaitMs);
		}
	}

	void AetherCore::DiscardPendingFrameQueues(const RenderFramePacket& packet)
	{
		if (m_rendering)
		{
			m_rendering->DiscardPendingFrameQueues(packet.drawSlot);
		}
	}

	void AetherCore::DiscardAllPendingFrameQueues()
	{
		if (!m_rendering)
		{
			return;
		}

		for (std::uint32_t slot = 0; slot < kMaxFramesInFlight; ++slot)
		{
			m_rendering->DiscardPendingFrameQueues(slot);
		}
	}

	void AetherCore::EndFrame(const RenderFramePacket& packet)
	{
		AE_PROFILE_ZONE();
		const auto frameIdx = static_cast<std::uint32_t>(packet.drawSlot % kMaxFramesInFlight);
		AE_ASSERT_ALWAYS(frameIdx == static_cast<std::uint32_t>(packet.frameIndex % kMaxFramesInFlight), "Render frame packet slot/index mismatch.");

		if (!m_gpu->IsSwapchainFrameValid())
		{
			DiscardPendingFrameQueues(packet);
			m_gpu->SubmitAndPresent();
			AE_PROFILE_FRAME;
			++m_frameIndex;
			m_gpu->GetBindlessManager().AdvanceFrame(m_frameIndex);
			m_services.Get<AssetSubsystem>().AdvanceFrame(m_frameIndex);
			return;
		}

		FrameConstants fc = m_gpu->ComposeBaseFrameConstants(packet, glm::mat4(1.0f));

		if (m_profile == RuntimeProfile::Full)
		{
			BuildShadowsAndRunLighting(packet, frameIdx, fc);

			if (packet.hasCameraData)
			{
				PatchShadowIndices(frameIdx);
			}
		}
		else
		{
			aether::GpuDevice::ApplyNoCameraLightingFallback(fc);
		}

		UploadFrameConstantsAndExecuteRenderGraph(frameIdx, fc, packet);
		float exposureUsed = 1;
		if (m_rendering)
		{
			const auto& post = m_rendering->GetPostProcessStack();
			exposureUsed = post.GetExposure() * (post.IsAutoExposureEnabled() ? post.GetAutoExposureValue() : 1.0f);
		}
		const auto renderExtent = m_rendering ? m_rendering->GetPostProcessStack().GetExtent() : m_gpu->GetSwapchainExtent();
		m_screenshotService.SetFrameEvidence({packet.frameIndex, packet.elapsedTime, exposureUsed, renderExtent.width, renderExtent.height});
		if (m_uiOverlay && packet.uiOverlay)
		{
			m_uiOverlay->RenderFrame(*packet.uiOverlay, m_currentCmdList, m_gpu->BuildFrameTarget());
		}

		SubmitAndAdvance(frameIdx);

		// Secondary (torn-out) viewports render + present on the render thread, after the
		if (m_uiOverlay && packet.uiOverlay)
		{
			m_uiOverlay->RenderViewports(*packet.uiOverlay);
		}
	}

	void AetherCore::BuildShadowsAndRunLighting(const RenderFramePacket& packet, std::uint32_t frameIdx, FrameConstants& fc)
	{
		m_rendering->GetShadowService().BuildFrameShadowData(packet, frameIdx, m_cameras->GetCameraManager(), fc);
		m_rendering->GetLocalShadowService().BuildFrameShadowData(packet, frameIdx, m_cameras->GetCameraManager(), fc);

		if (packet.hasCameraData)
		{
			auto& lightingMgr = m_cameras->GetLightingManager();
			const gpu::Extent2D lightingExtent = packet.renderExtent.width != 0 && packet.renderExtent.height != 0 ? packet.renderExtent : m_gpu->GetSwapchainExtent();
			const bool lightDataReady = lightingMgr.PrepareForRenderGraph(frameIdx, packet.view, packet.proj, packet.cameraNearPlane, lightingExtent, fc, packet.pointLights, packet.spotLights);

			if (!lightDataReady)
			{
				aether::GpuDevice::ApplyNoCameraLightingFallback(fc);
			}

			lightingMgr.UpdateBufferHandles(m_rendering->GetRenderGraph(), frameIdx);
		}
		else
		{
			aether::GpuDevice::ApplyNoCameraLightingFallback(fc);
		}
	}

	void AetherCore::PatchShadowIndices(const std::uint32_t frameIdx)
	{
		m_cameras->GetLightingManager().ApplyShadowIndices(frameIdx, m_rendering->GetLocalShadowService().GetLightShadowIndices());
	}

	void AetherCore::UploadFrameConstantsAndExecuteRenderGraph(std::uint32_t frameIdx, FrameConstants fc, const RenderFramePacket& packet)
	{
		const bool fullRuntime = m_profile == RuntimeProfile::Full;

		if (fullRuntime)
		{
			m_rendering->GetPostProcessStack().UpdateBufferHandles(m_rendering->GetRenderGraph(), frameIdx);
		}

		const FrameTarget frameTarget = m_gpu->BuildFrameTarget();
		const std::uint64_t frameAddr = m_rendering->GetFrameConstantsBuffer().GetDeviceAddressU64(frameIdx);
		const FrameResourceContext frameContext{
		        .target = frameTarget,
		        .extent = frameTarget.extent,
		        .frameIndex = m_frameIndex,
		        .frameSlot = frameIdx,
		        .swapchainImageIndex = m_gpu->GetCurrentSwapchainImageIndex(),
		        .frameConstantsAddr = frameAddr,
		};
		auto& blackboard = m_rendering->GetRenderGraph().GetBlackboard();
		(void) blackboard.SetFrameProduct<MainViewProduct>(std::string{kFrameProductMainView},
		        MainViewProduct{
		                .extent = frameTarget.extent,
		                .frameIndex = m_frameIndex,
		                .frameSlot = frameIdx,
		                .frameConstantsAddr = frameAddr,
		        },
		        FrameBlackboard::ProductMetadata{
		                .frameSlot = frameIdx,
		                .extent = frameTarget.extent,
		        });

		m_currentCmdList.BeginDebugLabel("Frame.RenderGraph", 0.35f, 0.55f, 0.95f, 1.0f);
		m_rendering->GetRenderGraph().BeginFrame(frameIdx);
		fc.resourceTableAddr = static_cast<std::uint64_t>(m_rendering->PublishFrameResourceTable(frameIdx));
		m_rendering->GetFrameConstantsBuffer().Write(frameIdx, fc);
		if (fullRuntime)
		{
			m_rendering->GetRenderTargetService().SetGrassFrame(fc, packet.targetGrassBenders);
			m_rendering->GetCameraPreview().BuildFrameConstants(fc, frameIdx, &m_cameras->GetLightingManager(), packet.previewGrassBenders);
			m_rendering->GetModelPreview().BuildFrameConstants(fc, frameIdx);
			m_rendering->GetMaterialThumbnailBaker().BuildFrameConstants(fc, frameIdx);
		}
		m_currentCmdList.PipelineMemoryBarrier(gpu::PipelineStage::Host, gpu::AccessFlags::HostWrite, gpu::PipelineStage::AllCommands, gpu::AccessFlags::ShaderRead | gpu::AccessFlags::ShaderWrite);
		m_rendering->GetRenderGraph().Execute(m_currentCmdList, frameContext);
		m_currentCmdList.EndDebugLabel();
	}

	void AetherCore::SubmitAndAdvance(const std::uint32_t frameIdx)
	{
		auto& renderGraph = m_rendering->GetRenderGraph();

		renderGraph.SubmitComputeWork(frameIdx);

		const gpu::TimelineSemaphoreHandle graphAsyncSem = renderGraph.HasAsyncComputeWork() ? renderGraph.GetComputeTimelineSemaphore() : nullptr;
		const std::uint64_t graphAsyncVal = renderGraph.HasAsyncComputeWork() ? renderGraph.GetComputeTimelineValue() : 0;

		m_gpu->SubmitAndPresent(graphAsyncSem, graphAsyncVal);

		gpu::GpuProfiler::Get().Collect(nullptr);

		AE_PROFILE_FRAME;
		++m_frameIndex;
		m_gpu->GetBindlessManager().AdvanceFrame(m_frameIndex);
		m_services.Get<AssetSubsystem>().AdvanceFrame(m_frameIndex);
	}

	GpuFormat AetherCore::GetForwardColorFormat()
	{
		return GpuDevice::GetForwardColorFormat();
	}

} // namespace aether
