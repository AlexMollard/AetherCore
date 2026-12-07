#include "WebGpuDevice.hpp"
#include "WebGpuRequirements.hpp"
#include "WebMeshRenderer.hpp"
#include "WebHdrRenderer.hpp"
#include "WebLight2DRenderer.hpp"
#include "WebPostRenderer.hpp"
#include "WebBillboardRenderer.hpp"
#include "WebCustomPassRenderer.hpp"
#include "WebDebugRenderer.hpp"
#include "WebUiRenderer.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>
#include <TextureMips.hpp>
#include <emscripten.h>
#include <emscripten/html5.h>
#include <webgpu/webgpu.h>
#include "gpu/SpritePass.hpp"
#include "streaming/StreamingBudget.hpp"
#include "rendering/RenderFramePacket.hpp"

namespace aether::webgpu
{
	namespace
	{
		WGPUStringView Text(const char* text)
		{
			return {text, std::strlen(text)};
		}

		// clang-format off
  EM_JS(void, Diagnostic, (const char* code, const char* text, size_t length), {
   const item={code:UTF8ToString(code),message:UTF8ToString(text,length)};
   globalThis.aetherRuntime.diagnostics.push(item);
   globalThis.aetherRuntime.status='failed';
   if(!globalThis.aetherRuntime.terminalState || item.code==='WEBGPU_DEVICE_LOST') { globalThis.aetherRuntime.terminalState=item.code==='WEBGPU_DEVICE_LOST'?'device-lost':'failed'; }
   if(globalThis.aetherRuntime.state!=='stopped') { globalThis.aetherRuntime.state=globalThis.aetherRuntime.terminalState; }
  });
  EM_JS(void, AdapterReport, (const char* vendor, size_t vendorSize, const char* architecture, size_t architectureSize, const char* text, size_t size, int type), {
   globalThis.aetherRuntime.adapter={vendor:UTF8ToString(vendor,vendorSize),architecture:UTF8ToString(architecture,architectureSize),description:UTF8ToString(text,size),adapterType:type,isFallbackAdapter:type===3};
  });
  EM_JS(void, Pixels, (const unsigned char* bytes, unsigned width, unsigned height, unsigned row, double frameIndex, double temporalFrameIndex, double simulationTick, double generation, double exposureUsed, unsigned renderWidth, unsigned renderHeight), {
   if(globalThis.aetherRuntime.capture?.frameIndex>frameIndex) { return; }
   const pixels=[];
   for(let y=0;y<height;++y) { pixels.push(...HEAPU8.subarray(bytes+y*row,bytes+y*row+width*4)); }
   globalThis.aetherRuntime.capture={width,height,pixels,frameIndex,temporalFrameIndex,simulationTick,generation,exposureUsed,renderWidth,renderHeight};
  });
		// clang-format on
	} // namespace

	struct WebGpuDevice::Impl
	{
		gpu::AsyncRenderLifecycle lifecycle;
		std::shared_ptr<Impl> callbackLifetime;
		bool started = false, deviceLostPending = false;
		WGPUInstance instance = nullptr;
		WGPUAdapter adapter = nullptr;
		WGPUDevice device = nullptr;
		WGPUQueue queue = nullptr;
		WGPUSurface surface = nullptr;
		std::array<WGPURenderPipeline, 8> pipelines{};
		WGPUSampler sampler = nullptr;
		int samplerAnisotropy = 1;
		std::vector<WGPUTexture> textures;
		std::vector<std::size_t> textureSizes;
		std::vector<std::uint32_t> completedTextureRetirements;
		std::size_t textureBytes = 0;
		std::string textureUploadError;
		WebMeshRenderer meshes;
		WebHdrRenderer hdr;
		WebLight2DRenderer lights2D;
		WebPostRenderer post;
		WebBillboardRenderer billboards;
		WebCustomPassRenderer customPasses;
		WebDebugRenderer debug;
		WebUiRenderer ui;
		unsigned width = 0, height = 0;
		bool released = false;
		unsigned callbacks = 0;
		unsigned pendingFrames = 0;
		unsigned pendingMeshRetirements = 0;
		unsigned pendingTextureRetirements = 0;
		unsigned pendingStreamingUploads = 0;
		bool streamingUploadBlocked = false;
		std::vector<std::uint32_t> completedMeshRetirements;
		struct StreamingCharge
		{
			std::shared_ptr<streaming::BudgetLedger> ledger;
			std::uint64_t bytes = 0;
			streaming::MemoryClass category = streaming::MemoryClass::GpuPending;
		};
		std::unordered_map<std::uint32_t, StreamingCharge> meshCharges, textureCharges, fontCharges;
		StreamingCharge grassCharge;
		std::shared_ptr<streaming::BudgetLedger> meshBudget = std::make_shared<streaming::BudgetLedger>();
		struct UploadJob
		{
			struct Level { std::size_t offset; std::uint32_t width, height; };
			std::shared_ptr<streaming::BudgetLedger> ledger;
			std::vector<std::byte> payload;
			std::array<Level, 13> levels{};
			std::uint32_t slot = 0, levelCount = 0, level = 0;
			std::size_t cursor = 0, vertexBytes = 0;
			bool texture = false, font = false, cancelled = false;
			~UploadJob() { if (ledger) ledger->Release(streaming::MemoryClass::CpuPending, payload.size()); }
		};
		std::vector<std::shared_ptr<UploadJob>> uploadJobs;

		void CancelUploads(bool texture, bool font, std::span<const std::uint32_t> slots)
		{
			for (auto it = uploadJobs.begin(); it != uploadJobs.end();)
			{
				auto& job = *it;
				if (job->texture == texture && job->font == font && std::find(slots.begin(), slots.end(), job->slot) != slots.end())
				{
					job->cancelled = true;
					--pendingStreamingUploads;
					it = uploadJobs.erase(it);
				}
				else ++it;
			}

		}

		void Fail(const char* code, WGPUStringView message, bool lost = false)
		{
			lifecycle.Fail(lost);
			Diagnostic(code, message.data ? message.data : "", message.data ? message.length : 0);
		}

		void Release()
		{
			auto hold = callbackLifetime;
			if (callbacks || pendingFrames || lifecycle.State() != gpu::RenderState::Stopped)
			{
				return;
			}
			if (!released)
			{
				released = true;
				meshes.Shutdown();
				hdr.Shutdown();
				lights2D.Shutdown();
				post.Shutdown();
				billboards.Shutdown();
				customPasses.Shutdown();
				debug.Shutdown();
				ui.Shutdown();
				for (auto& [slot, charge]: meshCharges) charge.ledger->Release(charge.category, charge.bytes);
				for (auto& [slot, charge]: textureCharges) charge.ledger->Release(charge.category, charge.bytes);
				for (auto& [slot, charge]: fontCharges) charge.ledger->Release(charge.category, charge.bytes);
				if (grassCharge.ledger) grassCharge.ledger->Release(grassCharge.category, grassCharge.bytes);
				grassCharge = {};
				meshCharges.clear();
				textureCharges.clear();
				fontCharges.clear();
				for (auto texture: textures)
				{
					if (texture)
					{
						wgpuTextureDestroy(texture);
						wgpuTextureRelease(texture);
					}
				}
				textures.clear();
				for (auto pipeline: pipelines)
				{
					if (pipeline)
					{
						wgpuRenderPipelineRelease(pipeline);
					}
				}
				if (sampler)
				{
					wgpuSamplerRelease(sampler);
				}
				if (surface)
				{
					wgpuSurfaceUnconfigure(surface);
					wgpuSurfaceRelease(surface);
				}
				if (queue)
				{
					wgpuQueueRelease(queue);
				}
				if (device)
				{
					wgpuDeviceDestroy(device);
					wgpuDeviceRelease(device);
				}
				if (adapter)
				{
					wgpuAdapterRelease(adapter);
				}
				if (instance)
				{
					wgpuInstanceRelease(instance);
				}
			}
			if (deviceLostPending)
			{
				return;
			}
			EM_ASM({ globalThis.aetherRuntime.state = 'stopped'; });
			callbackLifetime.reset();
		}

		void Configure()
		{
			if (!surface || !width || !height)
			{
				return;
			}
			emscripten_set_canvas_element_size("#canvas", width, height);
			WGPUSurfaceConfiguration config = WGPU_SURFACE_CONFIGURATION_INIT;
			config.device = device;
			config.format = WGPUTextureFormat_RGBA8Unorm;
			config.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
			config.width = width;
			config.height = height;
			config.alphaMode = WGPUCompositeAlphaMode_Opaque;
			wgpuSurfaceConfigure(surface, &config);
		}

		void CreateResources()
		{
			queue = wgpuDeviceGetQueue(device);
			WGPULimits limits = WGPU_LIMITS_INIT;
			wgpuDeviceGetLimits(device, &limits);
			if (limits.maxStorageBufferBindingSize < 128 * 65536 || limits.maxSampledTexturesPerShaderStage < 1 || limits.maxBindingsPerBindGroup < 4
			        || (AE_WEB_TEST_BRIDGE && EM_ASM_INT({ return new URLSearchParams(location.search).has('forceLimits'); })))
			{
				Fail("WEBGPU_LIMITS", Text("Device lacks the supported sprite pass limits"));
				return;
			}
			std::ifstream input("/assets/sprite.wgsl");
			const std::string code(std::istreambuf_iterator<char>(input), {});
			if (code.empty())
			{
				Fail("WEBGPU_SHADER", Text("Missing sprite WGSL"));
				return;
			}
			wgpuDevicePushErrorScope(device, WGPUErrorFilter_Validation);
			WGPUShaderSourceWGSL source = WGPU_SHADER_SOURCE_WGSL_INIT;
			source.code = {code.data(), code.size()};
			WGPUShaderModuleDescriptor shaderDesc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
			shaderDesc.nextInChain = &source.chain;
			auto shader = wgpuDeviceCreateShaderModule(device, &shaderDesc);
			for (unsigned variant = 0; variant < 8; ++variant)
			{
				const auto blend = variant % 4;
				WGPUBlendState blending = WGPU_BLEND_STATE_INIT;
				blending.color.operation = WGPUBlendOperation_Add;
				blending.alpha.operation = WGPUBlendOperation_Add;
				blending.color.srcFactor = blend == 2 ? WGPUBlendFactor_Dst : WGPUBlendFactor_SrcAlpha;
				blending.color.dstFactor = blend == 1 ? WGPUBlendFactor_One : blend == 2 ? WGPUBlendFactor_Zero : WGPUBlendFactor_OneMinusSrcAlpha;
				blending.alpha.srcFactor = WGPUBlendFactor_One;
				blending.alpha.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
				WGPUColorTargetState target = WGPU_COLOR_TARGET_STATE_INIT;
				target.format = variant < 4 ? WGPUTextureFormat_RGBA8Unorm : WGPUTextureFormat_RGBA16Float;
				target.blend = blend == 3 ? nullptr : &blending;
				WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
				fragment.module = shader;
				fragment.entryPoint = Text("fragmentMain");
				fragment.targetCount = 1;
				fragment.targets = &target;
				WGPURenderPipelineDescriptor pipeline = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
				pipeline.vertex.module = shader;
				pipeline.vertex.entryPoint = Text("vertexMain");
				pipeline.fragment = &fragment;
				pipeline.primitive.topology = WGPUPrimitiveTopology_TriangleList;
				pipelines[variant] = wgpuDeviceCreateRenderPipeline(device, &pipeline);
			}
			wgpuShaderModuleRelease(shader);
			if (!meshes.Initialize(device))
			{
				Fail("WEBGPU_MESH_SHADER", Text(meshes.error.c_str()));
			}
			if (!hdr.Initialize(device))
			{
				Fail("WEBGPU_HDR_SHADER", Text(hdr.error.c_str()));
			}
			if (!lights2D.Initialize(device))
			{
				Fail("WEBGPU_LIGHT2D_SHADER", Text(lights2D.error.c_str()));
			}
			if (!post.Initialize(device, queue))
			{
				Fail("WEBGPU_EFFECT_SHADER", Text(post.error.c_str()));
			}
			if (!billboards.Initialize(device))
			{
				Fail("WEBGPU_BILLBOARD_SHADER", Text(billboards.error.c_str()));
			}
			if (!customPasses.Initialize(device))
			{
				Fail("WEBGPU_CUSTOM_PASS_SHADER", Text(customPasses.error.c_str()));
			}
			if (!debug.Initialize(device))
			{
				Fail("WEBGPU_DEBUG_SHADER", Text(debug.error.c_str()));
			}
			if (!ui.Initialize(device, queue))
			{
				Fail("WEBGPU_UI_SHADER", Text(ui.error.c_str()));
			}
			WGPUSamplerDescriptor sample = WGPU_SAMPLER_DESCRIPTOR_INIT;
			sample.magFilter = WGPUFilterMode_Linear;
			sample.mipmapFilter = WGPUMipmapFilterMode_Linear;
			sample.minFilter = WGPUFilterMode_Linear;
			sampler = wgpuDeviceCreateSampler(device, &sample);
			WGPUEmscriptenSurfaceSourceCanvasHTMLSelector canvas = {};
			canvas.chain.sType = WGPUSType_EmscriptenSurfaceSourceCanvasHTMLSelector;
			canvas.selector = Text("#canvas");
			WGPUSurfaceDescriptor descriptor = WGPU_SURFACE_DESCRIPTOR_INIT;
			descriptor.nextInChain = &canvas.chain;
			surface = wgpuInstanceCreateSurface(instance, &descriptor);
			Configure();
			++callbacks;
			WGPUPopErrorScopeCallbackInfo callback = WGPU_POP_ERROR_SCOPE_CALLBACK_INFO_INIT;
			callback.mode = WGPUCallbackMode_AllowSpontaneous;
			callback.userdata1 = this;
			callback.callback = [](WGPUPopErrorScopeStatus status, WGPUErrorType type, WGPUStringView message, void* data, void*)
			{
				auto& self = *static_cast<Impl*>(data);
				--self.callbacks;
				if (status != WGPUPopErrorScopeStatus_Success || type != WGPUErrorType_NoError)
				{
					self.Fail("WEBGPU_VALIDATION", message);
				}
				else if (self.lifecycle.Ready())
				{
					EM_ASM({ globalThis.aetherRuntime.state = 'ready'; });
				}
				self.Release();
			};
			wgpuDevicePopErrorScope(device, callback);
		}

		WGPUBuffer Buffer(WGPUBufferUsage usage, const void* data, size_t bytes)
		{
			WGPUBufferDescriptor desc = WGPU_BUFFER_DESCRIPTOR_INIT;
			desc.size = bytes;
			desc.usage = usage | WGPUBufferUsage_CopyDst;
			auto buffer = wgpuDeviceCreateBuffer(device, &desc);
			if (data)
			{
				wgpuQueueWriteBuffer(queue, buffer, 0, data, bytes);
			}
			return buffer;
		}

		struct Frame
		{
			Impl* owner;
			WGPUBuffer uniform = nullptr, displayUniform = nullptr, instances = nullptr, readback = nullptr;
			std::vector<WGPUBindGroup> bindings;
			std::unique_ptr<WebMeshFrame> meshes;
			std::vector<std::unique_ptr<WebMeshFrame>> renderTextureMeshes;
			std::unique_ptr<WebHdrFrame> hdr;
			std::unique_ptr<WebLight2DFrame> lights2D;
			std::unique_ptr<WebPostFrame> post;
			std::unique_ptr<WebBillboardFrame> billboards;
			std::unique_ptr<WebCustomPassFrame> customPasses;
			std::unique_ptr<WebDebugFrame> debug;
			std::unique_ptr<WebUiFrame> ui;
			unsigned width, height, row;
			unsigned renderWidth = 0, renderHeight = 0;
			std::uint64_t frameIndex = 0, temporalFrameIndex = 0, simulationTick = 0, generation = 0;
			float exposure = 1;
			bool autoExposure = false;

			void Finish()
			{
				debug.reset();
				ui.reset();
				post.reset();
				billboards.reset();
				customPasses.reset();
				meshes.reset();
				renderTextureMeshes.clear();
				lights2D.reset();
				hdr.reset();
				for (auto binding: bindings)
				{
					wgpuBindGroupRelease(binding);
				}
				for (auto buffer: {uniform, displayUniform, instances, readback})
				{
					if (buffer)
					{
						wgpuBufferDestroy(buffer);
						wgpuBufferRelease(buffer);
					}
				}
				--owner->pendingFrames;
				EM_ASM(
				        {
					        aetherRuntime.inFlight = $0;
					        aetherRuntime.retired = (aetherRuntime.retired || 0) + 1;
				        },
				        owner->pendingFrames);
				owner->lifecycle.Complete();
				owner->Release();
				delete this;
			}
		};
	};

	WebGpuDevice::WebGpuDevice()
	      : m_impl(std::make_shared<Impl>())
	{
	}

	WebGpuDevice::~WebGpuDevice()
	{
		Stop();
	}

	gpu::RenderState WebGpuDevice::State() const
	{
		return m_impl->lifecycle.State();
	}

	void WebGpuDevice::Initialize()
	{
		auto& self = *m_impl;
		if (self.started || self.lifecycle.State() != gpu::RenderState::Initializing)
		{
			return;
		}
		self.started = true;
		self.callbackLifetime = m_impl;
#if AE_WEB_TEST_BRIDGE
		const bool gpuAvailable = EM_ASM_INT({ return !!navigator.gpu && !new URLSearchParams(location.search).has('forceNoAdapter'); });
#else
		const bool gpuAvailable = EM_ASM_INT({ return !!navigator.gpu; });
#endif
		if (!gpuAvailable)
		{
			self.Fail("WEBGPU_UNAVAILABLE", Text("WebGPU requires a supported adapter and secure context"));
			return;
		}
		self.instance = wgpuCreateInstance(nullptr);
		++self.callbacks;
		WGPURequestAdapterOptions options = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
		options.powerPreference = WGPUPowerPreference_HighPerformance;
		WGPURequestAdapterCallbackInfo callback = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
		callback.mode = WGPUCallbackMode_AllowSpontaneous;
		callback.userdata1 = &self;
		callback.callback = [](WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message, void* data, void*)
		{
			auto& self = *static_cast<Impl*>(data);
			--self.callbacks;
			if (self.lifecycle.State() != gpu::RenderState::Initializing)
			{
				if (adapter)
				{
					wgpuAdapterRelease(adapter);
				}
				self.Release();
				return;
			}
			if (status != WGPURequestAdapterStatus_Success || !adapter)
			{
				self.Fail("WEBGPU_UNAVAILABLE", message);
				return;
			}
			self.adapter = adapter;
			WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
			wgpuAdapterGetInfo(adapter, &info);
			AdapterReport(info.vendor.data, info.vendor.length, info.architecture.data, info.architecture.length, info.description.data, info.description.length, info.adapterType);
			wgpuAdapterInfoFreeMembers(info);
			WGPUDeviceDescriptor descriptor = WGPU_DEVICE_DESCRIPTOR_INIT;
			WGPULimits required = WGPU_LIMITS_INIT;
			const bool profile3D = EM_ASM_INT({
				return !globalThis.aetherProject || globalThis.aetherProject.profile === 'webgpu-3d-v1';
			});
			if (profile3D)
			{
				WGPULimits supported = WGPU_LIMITS_INIT;
				if (wgpuAdapterGetLimits(adapter, &supported) != WGPUStatus_Success)
				{
					self.Fail("WEBGPU_LIMITS", Text("Could not read adapter limits"));
					return;
				}
				if (AE_WEB_TEST_BRIDGE && EM_ASM_INT({ return new URLSearchParams(location.search).has('forceAdapterLimit'); }))
				{
					supported.maxTextureDimension2D = 1;
				}
				const auto unmet = UnmetAdapter3DLimits([&](std::string_view name) -> std::uint64_t {
#define AE_WEBGPU_LIMIT(field, value) if (name == #field) { return supported.field; }
#define AE_WEBGPU_FEATURE(name)
#define AE_WEBGPU_FORMAT(name)
#include "WebGpuRequirements.inc"
#undef AE_WEBGPU_LIMIT
#undef AE_WEBGPU_FEATURE
#undef AE_WEBGPU_FORMAT
					return 0;
				});
				if (!unmet.empty())
				{
					self.Fail("WEBGPU_LIMITS", {unmet.data(), unmet.size()});
					return;
				}
#define AE_WEBGPU_LIMIT(field, value) required.field = value;
#define AE_WEBGPU_FEATURE(name)
#define AE_WEBGPU_FORMAT(name)
#include "WebGpuRequirements.inc"
#undef AE_WEBGPU_LIMIT
#undef AE_WEBGPU_FEATURE
#undef AE_WEBGPU_FORMAT
				// Content-sized shadow atlases and light lists may exceed the profile minima.
				// A device otherwise exposes only the explicitly requested limits.
				required.maxTextureDimension2D = supported.maxTextureDimension2D;
				required.maxStorageBufferBindingSize = supported.maxStorageBufferBindingSize;
				required.maxBufferSize = supported.maxBufferSize;
				descriptor.requiredLimits = &required;
			}
			descriptor.uncapturedErrorCallbackInfo.userdata1 = &self;
			descriptor.uncapturedErrorCallbackInfo.callback = [](const WGPUDevice*, WGPUErrorType, WGPUStringView message, void* data, void*)
			{
				static_cast<Impl*>(data)->Fail("WEBGPU_VALIDATION", message);
			};
			self.deviceLostPending = true;
			descriptor.deviceLostCallbackInfo.userdata1 = &self;
			descriptor.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
			descriptor.deviceLostCallbackInfo.callback = [](const WGPUDevice*, WGPUDeviceLostReason, WGPUStringView message, void* data, void*)
			{
				auto& self = *static_cast<Impl*>(data);
				auto hold = self.callbackLifetime;
				self.deviceLostPending = false;
				if (self.lifecycle.State() != gpu::RenderState::Stopped && self.lifecycle.State() != gpu::RenderState::Stopping)
				{
					self.Fail("WEBGPU_DEVICE_LOST", message, true);
					EM_ASM({ globalThis.aetherRuntime.state = 'device-lost'; });
				}
				self.Release();
			};
			++self.callbacks;
			WGPURequestDeviceCallbackInfo deviceCallback = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
			deviceCallback.mode = WGPUCallbackMode_AllowSpontaneous;
			deviceCallback.userdata1 = &self;
			deviceCallback.callback = [](WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void* data, void*)
			{
				auto& self = *static_cast<Impl*>(data);
				--self.callbacks;
				if (self.lifecycle.State() != gpu::RenderState::Initializing)
				{
					if (device)
					{
						wgpuDeviceDestroy(device);
						wgpuDeviceRelease(device);
					}
					self.Release();
					return;
				}
				if (status != WGPURequestDeviceStatus_Success || !device)
				{
					self.Fail("WEBGPU_DEVICE", message);
					return;
				}
				self.device = device;
				self.CreateResources();
			};
			wgpuAdapterRequestDevice(adapter, &descriptor, deviceCallback);
		};
		wgpuInstanceRequestAdapter(self.instance, &options, callback);
	}

	bool WebGpuDevice::SetMeshBudget(std::shared_ptr<streaming::BudgetLedger> budget)
	{
		auto& self = *m_impl;
		if (!budget || ((!self.meshCharges.empty() || self.grassCharge.ledger) && budget != self.meshBudget)) { return false; }
		self.meshBudget = std::move(budget);
		return true;
	}

	bool WebGpuDevice::UploadMesh(std::uint32_t slot, std::span<const MeshVertex> vertices, std::span<const std::uint32_t> indices, std::shared_ptr<streaming::BudgetLedger> budget, bool sliced)
	{
		auto& self = *m_impl;
		if (State() != gpu::RenderState::Ready) { self.meshes.error = "Mesh upload requires a ready WebGPU device"; return false; }
		if (vertices.size_bytes() > SIZE_MAX - indices.size_bytes()) { self.meshes.error = "Mesh upload size overflow"; return false; }
		if (!budget) { budget = self.meshBudget; sliced = false; }
		if (budget != self.meshBudget) { self.meshes.error = "Mesh uploads must share the configured resource ledger"; return false; }
		const auto bytes = vertices.size_bytes() + indices.size_bytes();
		if (budget && !budget->TryReserve(streaming::MemoryClass::GpuPending, bytes))
		{
			self.meshes.error = "Streaming GPU budget exceeded";
			return false;
		}
		if (budget && sliced)
		{
			if (!budget->TryReserve(streaming::MemoryClass::CpuPending, bytes))
			{
				budget->Release(streaming::MemoryClass::GpuPending, bytes);
				self.meshes.error = "Streaming CPU budget exceeded";
				return false;
			}
			auto job = std::make_shared<Impl::UploadJob>();
			job->payload.resize(bytes);
			job->ledger = budget;
			job->slot = slot;
			job->vertexBytes = vertices.size_bytes();
			std::memcpy(job->payload.data(), vertices.data(), vertices.size_bytes());
			std::memcpy(job->payload.data() + vertices.size_bytes(), indices.data(), indices.size_bytes());
			if (!self.meshes.Allocate(self.device, self.queue, slot, vertices, indices))
			{
				budget->Release(streaming::MemoryClass::GpuPending, bytes);
				return false;
			}
			self.meshCharges.emplace(slot, Impl::StreamingCharge{budget, bytes});
			self.uploadJobs.push_back(std::move(job));
			++self.pendingStreamingUploads;
			return true;
		}
		if (!self.meshes.Upload(self.device, self.queue, slot, vertices, indices))
		{
			if (budget) budget->Release(streaming::MemoryClass::GpuPending, bytes);
			return false;
		}
		const bool streamingUpload = static_cast<bool>(budget);
		if (budget) { self.meshCharges.emplace(slot, Impl::StreamingCharge{std::move(budget), bytes}); ++self.pendingStreamingUploads; }
		struct UploadCompletion { Impl* owner; std::uint32_t slot; bool streaming; };
		++self.callbacks;
		WGPUQueueWorkDoneCallbackInfo uploaded = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
		uploaded.mode = WGPUCallbackMode_AllowSpontaneous;
		uploaded.userdata1 = new UploadCompletion{&self, slot, streamingUpload};
		uploaded.callback = [](WGPUQueueWorkDoneStatus status, WGPUStringView message, void* data, void*)
		{
			auto* completion = static_cast<UploadCompletion*>(data);
			auto& self = *completion->owner;
			if (auto it = self.meshCharges.find(completion->slot); it != self.meshCharges.end() && it->second.category == streaming::MemoryClass::GpuPending)
			{
				auto& charge = it->second;
				if (charge.ledger->Transfer(charge.category, streaming::MemoryClass::GpuResident, charge.bytes))
					charge.category = streaming::MemoryClass::GpuResident;
			}
			if (completion->streaming) --self.pendingStreamingUploads;
			delete completion;
			--self.callbacks;
			if (status != WGPUQueueWorkDoneStatus_Success) { self.Fail("WEBGPU_MESH_UPLOAD", message); }
			self.Release();
		};
		wgpuQueueOnSubmittedWorkDone(self.queue, uploaded);
		return true;
	}

	void WebGpuDevice::RetireTextures(std::vector<std::uint32_t> slots)
	{
		if (slots.empty()) return;
		auto& self = *m_impl;
		self.CancelUploads(true, false, slots);
		for (const auto slot: slots)
			if (auto it = self.textureCharges.find(slot); it != self.textureCharges.end())
			{
				auto& charge = it->second;
				if (charge.ledger->Transfer(charge.category, streaming::MemoryClass::GpuRetiring, charge.bytes))
					charge.category = streaming::MemoryClass::GpuRetiring;
			}
		struct Retirement
		{
			Impl* owner;
			std::vector<std::uint32_t> slots;
		};
		auto* retirement = new Retirement{&self, std::move(slots)};
		++self.callbacks;
		++self.pendingTextureRetirements;
		WGPUQueueWorkDoneCallbackInfo done = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
		done.mode = WGPUCallbackMode_AllowSpontaneous;
		done.userdata1 = retirement;
		done.callback = [](WGPUQueueWorkDoneStatus status, WGPUStringView message, void* data, void*)
		{
			auto* retirement = static_cast<Retirement*>(data);
			auto& self = *retirement->owner;
			for (const auto slot: retirement->slots)
			{
				if (slot < self.textures.size() && self.textures[slot])
				{
					wgpuTextureDestroy(self.textures[slot]);
					wgpuTextureRelease(self.textures[slot]);
					self.textures[slot] = nullptr;
					self.textureBytes -= self.textureSizes[slot];
					self.textureSizes[slot] = 0;
					self.completedTextureRetirements.push_back(slot);
				}
				if (auto it = self.textureCharges.find(slot); it != self.textureCharges.end())
				{
					it->second.ledger->Release(it->second.category, it->second.bytes);
					self.textureCharges.erase(it);
				}
			}
			--self.callbacks;
			--self.pendingTextureRetirements;
			if (status != WGPUQueueWorkDoneStatus_Success) self.Fail("WEBGPU_TEXTURE_RETIRE", message);
			delete retirement;
			self.Release();
		};
		wgpuQueueOnSubmittedWorkDone(self.queue, done);
	}

	bool WebGpuDevice::TextureRetirementPending() const
	{
		return m_impl->pendingTextureRetirements != 0;
	}

	bool WebGpuDevice::StreamingUploadsPending() const
	{
		return m_impl->pendingStreamingUploads != 0;
	}
	bool WebGpuDevice::StreamingUploadBlocked() const
	{
		return m_impl->streamingUploadBlocked;
	}


	void WebGpuDevice::PumpStreamingUploads()
	{
		auto& self = *m_impl;
		self.streamingUploadBlocked = false;
		if (State() != gpu::RenderState::Ready || self.uploadJobs.empty()) return;
		std::uint64_t remaining = self.uploadJobs.front()->ledger->Limits().uploadBytesPerFrame;
		while (remaining >= 4 && !self.uploadJobs.empty())
		{
			auto job = self.uploadJobs.front();
			const auto& limits = job->ledger->Limits();
			const auto stagingUsed = job->ledger->Bytes(streaming::MemoryClass::Staging);
			if (stagingUsed >= limits.stagingBytes) break;
			const std::size_t alignment = job->font ? 16 : 4;
			if (remaining < alignment) break;
			std::size_t amount = static_cast<std::size_t>(std::min(remaining, limits.stagingBytes - stagingUsed)) & ~(alignment - 1);
			if (job->texture)
			{
				const auto& level = job->levels[job->level];
				const auto rowBytes = std::size_t(level.width) * alignment;
				if (job->cursor % rowBytes || amount < rowBytes) amount = std::min(amount, rowBytes - job->cursor % rowBytes);
				else amount = std::min(amount / rowBytes, std::size_t(level.height) - job->cursor / rowBytes) * rowBytes;
			}
			else
			{
				const auto end = job->cursor < job->vertexBytes ? job->vertexBytes : job->payload.size();
				amount = std::min(amount, end - job->cursor);
			}
			while (amount && !job->ledger->TryReserve(streaming::MemoryClass::Staging, amount))
			{
				amount = (amount / 2) & ~(alignment - 1);
				if (job->texture)
				{
					const auto rowBytes = std::size_t(job->levels[job->level].width) * alignment;
					if (amount >= rowBytes) amount = amount / rowBytes * rowBytes;
				}
			}
			if (!amount) { self.streamingUploadBlocked = stagingUsed == 0; break; }
			if (job->texture)
			{
				const auto& level = job->levels[job->level];
				const auto rowBytes = std::size_t(level.width) * alignment;
				WGPUTexelCopyTextureInfo destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
				destination.texture = job->font ? self.ui.FontTexture(job->slot) : self.textures[job->slot];
				destination.mipLevel = job->level;
				destination.origin = {static_cast<std::uint32_t>((job->cursor % rowBytes) / alignment), static_cast<std::uint32_t>(job->cursor / rowBytes), 0};
				WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
				const auto rows = amount >= rowBytes && job->cursor % rowBytes == 0 ? amount / rowBytes : 1;
				const auto row = rows > 1 ? rowBytes : amount;
				layout.bytesPerRow = static_cast<std::uint32_t>(row);
				layout.rowsPerImage = static_cast<std::uint32_t>(rows);
				const WGPUExtent3D extent{static_cast<std::uint32_t>(row / alignment), static_cast<std::uint32_t>(rows), 1};
				wgpuQueueWriteTexture(self.queue, &destination, job->payload.data() + level.offset + job->cursor, amount, &layout, &extent);
				job->cursor += amount;
				if (job->cursor == rowBytes * level.height) { job->cursor = 0; ++job->level; }
			}
			else
			{
				const bool indices = job->cursor >= job->vertexBytes;
				self.meshes.WriteSlice(self.queue, job->slot, indices, indices ? job->cursor - job->vertexBytes : job->cursor, job->payload.data() + job->cursor, amount);
				job->cursor += amount;
			}
			remaining -= amount;
			const bool final = job->texture ? job->level == job->levelCount : job->cursor == job->payload.size();
			if (final) self.uploadJobs.erase(self.uploadJobs.begin());
			struct Completion { Impl* owner; std::shared_ptr<Impl::UploadJob> job; std::size_t bytes; bool final; };
			++self.callbacks;
			WGPUQueueWorkDoneCallbackInfo done = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
			done.mode = WGPUCallbackMode_AllowSpontaneous;
			done.userdata1 = new Completion{&self, job, amount, final};
			done.callback = [](WGPUQueueWorkDoneStatus status, WGPUStringView message, void* data, void*)
			{
				auto* completion = static_cast<Completion*>(data);
				auto& self = *completion->owner;
				auto& job = *completion->job;
				job.ledger->Release(streaming::MemoryClass::Staging, completion->bytes);
				if (completion->final)
				{
					auto& charges = job.font ? self.fontCharges : job.texture ? self.textureCharges : self.meshCharges;
					if (auto it = charges.find(job.slot); it != charges.end() && it->second.category == streaming::MemoryClass::GpuPending && status == WGPUQueueWorkDoneStatus_Success)
					{
						auto& charge = it->second;
						if (charge.ledger->Transfer(charge.category, streaming::MemoryClass::GpuResident, charge.bytes)) charge.category = streaming::MemoryClass::GpuResident;
					}
					--self.pendingStreamingUploads;
				}
				delete completion;
				--self.callbacks;
				if (status != WGPUQueueWorkDoneStatus_Success) self.Fail("WEBGPU_UPLOAD", message);
				self.Release();
			};
			wgpuQueueOnSubmittedWorkDone(self.queue, done);
		}
	}

	void WebGpuDevice::CollectRetiredTextures(std::vector<std::uint32_t>& slots)
	{
		auto& completed = m_impl->completedTextureRetirements;
		slots.insert(slots.end(), completed.begin(), completed.end());
		completed.clear();
	}

	void WebGpuDevice::RetireMeshes(std::vector<std::uint32_t> slots)
	{
		if (slots.empty()) { return; }
		auto& self = *m_impl;
		self.CancelUploads(false, false, slots);
		for (const auto slot: slots)
			if (auto it = self.meshCharges.find(slot); it != self.meshCharges.end())
			{
				auto& charge = it->second;
				if (charge.ledger->Transfer(charge.category, streaming::MemoryClass::GpuRetiring, charge.bytes))
					charge.category = streaming::MemoryClass::GpuRetiring;
			}
		struct Retirement
		{
			Impl* owner;
			std::vector<std::uint32_t> slots;
		};
		auto* retirement = new Retirement{&self, std::move(slots)};
		++self.callbacks;
		++self.pendingMeshRetirements;
		WGPUQueueWorkDoneCallbackInfo done = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
		done.mode = WGPUCallbackMode_AllowSpontaneous;
		done.userdata1 = retirement;
		done.callback = [](WGPUQueueWorkDoneStatus status, WGPUStringView message, void* data, void*)
		{
			auto* retirement = static_cast<Retirement*>(data);
			auto& self = *retirement->owner;
			for (const auto slot: retirement->slots)
			{
				self.meshes.Release(slot);
				if (auto it = self.meshCharges.find(slot); it != self.meshCharges.end())
				{
					it->second.ledger->Release(it->second.category, it->second.bytes);
					self.meshCharges.erase(it);
				}
			}
			self.completedMeshRetirements.insert(self.completedMeshRetirements.end(), retirement->slots.begin(), retirement->slots.end());
			--self.pendingMeshRetirements;
			--self.callbacks;
			if (status != WGPUQueueWorkDoneStatus_Success) { self.Fail("WEBGPU_MESH_RETIRE", message); }
			delete retirement;
			self.Release();
		};
		wgpuQueueOnSubmittedWorkDone(self.queue, done);
	}

	bool WebGpuDevice::MeshRetirementPending() const
	{
		return m_impl->pendingMeshRetirements != 0;
	}

	void WebGpuDevice::CollectRetiredMeshes(std::vector<std::uint32_t>& slots)
	{
		auto& completed = m_impl->completedMeshRetirements;
		slots.insert(slots.end(), completed.begin(), completed.end());
		completed.clear();
	}

	std::optional<std::uint32_t> WebGpuDevice::UploadGrassTile(std::span<const std::byte> tile)
	{
		auto& self = *m_impl;
		if (State() != gpu::RenderState::Ready) { self.meshes.error = "Grass upload requires a ready WebGPU device"; return std::nullopt; }
		if (!self.meshes.HasGrassPool())
		{
			const auto bytes = WebMeshRenderer::GrassPoolBytes();
			if (!self.meshBudget->TryReserve(streaming::MemoryClass::GpuResident, bytes))
			{
				self.meshes.error = "Streaming GPU budget exceeded";
				return std::nullopt;
			}
			self.grassCharge = {self.meshBudget, bytes, streaming::MemoryClass::GpuResident};
		}
		auto slot = self.meshes.UploadGrassTile(self.device, self.queue, tile);
		if (!slot && !self.meshes.HasGrassPool() && self.grassCharge.ledger)
		{
			self.grassCharge.ledger->Release(self.grassCharge.category, self.grassCharge.bytes);
			self.grassCharge = {};
		}
		return slot;
	}

	void WebGpuDevice::RetireGrassTiles(std::span<const std::uint32_t> slots)
	{
		for (const auto slot: slots) m_impl->meshes.FreeGrassTile(slot);
	}

	void WebGpuDevice::ReleaseGrassPool()
	{
		auto& self = *m_impl;
		if (!self.meshes.HasGrassPool()) { return; }
		struct Retirement
		{
			Impl* owner;
			std::array<WGPUBuffer, 2> buffers;
			Impl::StreamingCharge charge;
		};
		auto* retirement = new Retirement{&self, self.meshes.TakeGrassPool(), std::exchange(self.grassCharge, {})};
		if (auto& charge = retirement->charge; charge.ledger && charge.ledger->Transfer(charge.category, streaming::MemoryClass::GpuRetiring, charge.bytes))
			charge.category = streaming::MemoryClass::GpuRetiring;
		++self.callbacks;
		WGPUQueueWorkDoneCallbackInfo done = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
		done.mode = WGPUCallbackMode_AllowSpontaneous;
		done.userdata1 = retirement;
		done.callback = [](WGPUQueueWorkDoneStatus status, WGPUStringView message, void* data, void*)
		{
			auto* retirement = static_cast<Retirement*>(data);
			auto& self = *retirement->owner;
			for (auto buffer: retirement->buffers)
				if (buffer)
				{
					wgpuBufferDestroy(buffer);
					wgpuBufferRelease(buffer);
				}
			if (auto& charge = retirement->charge; charge.ledger) charge.ledger->Release(charge.category, charge.bytes);
			--self.callbacks;
			if (status != WGPUQueueWorkDoneStatus_Success) { self.Fail("WEBGPU_GRASS_RETIRE", message); }
			delete retirement;
			self.Release();
		};
		wgpuQueueOnSubmittedWorkDone(self.queue, done);
	}

	bool WebGpuDevice::HasMeshUploadCapacity(std::size_t bytes) const
	{
		return bytes <= m_impl->meshBudget->Available(streaming::MemoryClass::GpuPending);
	}

	std::size_t WebGpuDevice::AvailableMeshUploadBytes() const
	{
		return static_cast<std::size_t>(std::min<std::uint64_t>(SIZE_MAX, m_impl->meshBudget->Available(streaming::MemoryClass::GpuPending)));
	}

	const std::string& WebGpuDevice::MeshUploadError() const
	{
		return m_impl->meshes.error;
	}

	const std::string& WebGpuDevice::CustomPassError() const
	{
		return m_impl->customPasses.error;
	}
	bool WebGpuDevice::UploadUiFont(ui::FontAsset& font, std::shared_ptr<streaming::BudgetLedger> budget)
	{
		auto& self = *m_impl;
		self.textureUploadError.clear();
		if (State() != gpu::RenderState::Ready) return false;
		if (!budget || font.curveBindlessSlot != 0xffffffffu) return self.ui.UploadFont(self.device, self.queue, font);
		const auto bytes = font.texels.size() * sizeof(glm::vec4);
		if (!bytes || !font.textureWidth || !font.textureHeight || font.texels.size() != std::uint64_t(font.textureWidth) * font.textureHeight)
		{
			self.textureUploadError = "Invalid UI font curve payload"; return false;
		}
		if (!budget->TryReserve(streaming::MemoryClass::GpuPending, bytes))
		{
			self.textureUploadError = "Streaming GPU budget exceeded"; return false;
		}
		if (!budget->TryReserve(streaming::MemoryClass::CpuPending, bytes))
		{
			budget->Release(streaming::MemoryClass::GpuPending, bytes);
			self.textureUploadError = "Streaming CPU budget exceeded"; return false;
		}
		auto job = std::make_shared<Impl::UploadJob>();
		job->payload.resize(bytes);
		job->ledger = budget;
		std::memcpy(job->payload.data(), font.texels.data(), bytes);
		if (!self.ui.AllocateFont(self.device, font))
		{
			budget->Release(streaming::MemoryClass::GpuPending, bytes);
			self.textureUploadError = "UI font curve allocation failed"; return false;
		}
		job->texture = true; job->font = true; job->slot = font.curveBindlessSlot;
		job->levelCount = 1; job->levels[0] = {0, font.textureWidth, font.textureHeight};
		self.fontCharges.emplace(job->slot, Impl::StreamingCharge{budget, bytes});
		self.uploadJobs.push_back(std::move(job));
		++self.pendingStreamingUploads;
		return true;
	}

	bool WebGpuDevice::UiFontReady(std::uint32_t slot) const
	{
		const auto& self = *m_impl;
		const auto it = self.fontCharges.find(slot);
		return self.ui.FontTexture(slot) && (it == self.fontCharges.end() || it->second.category == streaming::MemoryClass::GpuResident);
	}

	void WebGpuDevice::RetireUiFont(ui::FontAsset& font)
	{
		auto& self = *m_impl;
		const auto slot = font.curveBindlessSlot;
		if (slot == 0xffffffffu) return;
		auto it = self.fontCharges.find(slot);
		if (it == self.fontCharges.end()) return;
		font.curveBindlessSlot = 0xffffffffu;
		const std::array<std::uint32_t, 1> slots{slot};
		self.CancelUploads(true, true, slots);
		auto& charge = it->second;
		if (charge.ledger->Transfer(charge.category, streaming::MemoryClass::GpuRetiring, charge.bytes)) charge.category = streaming::MemoryClass::GpuRetiring;
		struct Retirement { Impl* owner; std::uint32_t slot; };
		++self.callbacks;
		WGPUQueueWorkDoneCallbackInfo done = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
		done.mode = WGPUCallbackMode_AllowSpontaneous;
		done.userdata1 = new Retirement{&self, slot};
		done.callback = [](WGPUQueueWorkDoneStatus status, WGPUStringView message, void* data, void*)
		{
			auto* retirement = static_cast<Retirement*>(data);
			auto& self = *retirement->owner;
			self.ui.ReleaseFont(retirement->slot);
			if (auto it = self.fontCharges.find(retirement->slot); it != self.fontCharges.end())
			{
				it->second.ledger->Release(it->second.category, it->second.bytes);
				self.fontCharges.erase(it);
			}
			delete retirement;
			--self.callbacks;
			if (status != WGPUQueueWorkDoneStatus_Success) self.Fail("WEBGPU_FONT_RETIRE", message);
			self.Release();
		};
		wgpuQueueOnSubmittedWorkDone(self.queue, done);
	}

	bool WebGpuDevice::HasUiShader(std::string_view stem, bool effect, bool glyph) const
	{
		return m_impl->ui.HasShader(stem, effect, glyph);
	}

	bool WebGpuDevice::UploadUiShader(std::string_view stem, bool effect, bool glyph, std::string_view wgsl)
	{
		return State() == gpu::RenderState::Ready && m_impl->ui.UploadShader(m_impl->device, stem, effect, glyph, wgsl);
	}


	bool WebGpuDevice::UploadShader(std::uint32_t slot, std::string_view wgsl)
	{
		if (State() != gpu::RenderState::Ready)
		{
			m_impl->meshes.error = "WEB_SHADER_DEVICE: shader upload requires a ready WebGPU device";
			return false;
		}
		return m_impl->meshes.UploadShader(m_impl->device, slot, wgsl);
	}

	bool WebGpuDevice::UploadCustomPassShader(std::string_view stem, std::string_view wgsl)
	{
		if (State() != gpu::RenderState::Ready)
		{
			m_impl->customPasses.error = "WEB_CUSTOM_PASS_SHADER: custom pass shader upload requires a ready WebGPU device";
			return false;
		}
		return m_impl->customPasses.UploadShader(m_impl->device, stem, wgsl);
	}

	bool WebGpuDevice::CreateRenderTexture(std::uint32_t slot, std::uint32_t width, std::uint32_t height)
	{
		auto& self = *m_impl;
		const std::size_t bytes = std::size_t(width) * height * 8;
		if (State() != gpu::RenderState::Ready || slot > 255 || !width || !height || width > 4096 || height > 4096 || (slot < self.textures.size() && self.textures[slot])
		        || self.textureBytes + bytes > 256ull * 1024 * 1024)
		{
			return false;
		}
		WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
		descriptor.dimension = WGPUTextureDimension_2D;
		descriptor.size = {width, height, 1};
		descriptor.format = WGPUTextureFormat_RGBA16Float;
		descriptor.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
		auto texture = wgpuDeviceCreateTexture(self.device, &descriptor);
		if (!texture) return false;
		if (self.textures.size() <= slot) { self.textures.resize(slot + 1); self.textureSizes.resize(slot + 1); }
		self.textures[slot] = texture; self.textureSizes[slot] = bytes; self.textureBytes += bytes;
		return true;
	}

	bool WebGpuDevice::UploadTexture(unsigned slot, unsigned width, unsigned height, std::span<const std::uint8_t> rgba, bool srgb, bool mipmapped, std::shared_ptr<streaming::BudgetLedger> streamBudget)
	{
		auto& self = *m_impl;
		self.textureUploadError.clear();
		if (State() != gpu::RenderState::Ready || slot > 255 || !width || !height || width > 4096 || height > 4096 || rgba.size() != std::uint64_t(width) * height * 4
		        || self.textureBytes > 256 * 1024 * 1024)
		{
			return false;
		}
		const auto budget = 256 * 1024 * 1024 - self.textureBytes;
		const auto plan = PlanRgbaTextureMips(width, height, mipmapped, budget);
		if (!plan || (slot < self.textures.size() && self.textures[slot]))
		{
			return false;
		}
		if (streamBudget)
		{
			if (mipmapped) { self.textureUploadError = "Streamed mipmapped texture requires prepared mips"; return false; }
			if (!streamBudget->TryReserve(streaming::MemoryClass::GpuPending, plan->totalBytes))
			{
				self.textureUploadError = "Streaming GPU budget exceeded"; return false;
			}
			if (!streamBudget->TryReserve(streaming::MemoryClass::CpuPending, rgba.size()))
			{
				streamBudget->Release(streaming::MemoryClass::GpuPending, plan->totalBytes);
				self.textureUploadError = "Streaming CPU budget exceeded"; return false;
			}
			auto job = std::make_shared<Impl::UploadJob>();
			job->payload.resize(rgba.size());
			job->ledger = streamBudget;
			std::memcpy(job->payload.data(), rgba.data(), rgba.size());
			job->texture = true; job->slot = slot; job->levelCount = 1;
			job->levels[0] = {0, width, height};
			WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
			descriptor.dimension = WGPUTextureDimension_2D;
			descriptor.size = {width, height, 1};
			descriptor.mipLevelCount = 1;
			descriptor.format = srgb ? WGPUTextureFormat_RGBA8UnormSrgb : WGPUTextureFormat_RGBA8Unorm;
			descriptor.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
			auto texture = wgpuDeviceCreateTexture(self.device, &descriptor);
			if (!texture) { streamBudget->Release(streaming::MemoryClass::GpuPending, plan->totalBytes); return false; }
			if (self.textures.size() <= slot) { self.textures.resize(slot + 1); self.textureSizes.resize(slot + 1); }
			self.textures[slot] = texture; self.textureSizes[slot] = plan->totalBytes; self.textureBytes += plan->totalBytes;
			self.textureCharges.emplace(slot, Impl::StreamingCharge{streamBudget, plan->totalBytes});
			self.uploadJobs.push_back(std::move(job));
			++self.pendingStreamingUploads;
			return true;
		}
		struct Reservation
		{
			std::shared_ptr<streaming::BudgetLedger> ledger;
			std::uint64_t bytes;
			bool gpu = false, staging = false;
			~Reservation()
			{
				if (gpu) ledger->Release(streaming::MemoryClass::GpuPending, bytes);
				if (staging) ledger->Release(streaming::MemoryClass::Staging, bytes);
			}
		} reservation{streamBudget, plan->totalBytes};
		if (streamBudget)
		{
			reservation.gpu = streamBudget->TryReserve(streaming::MemoryClass::GpuPending, plan->totalBytes);
			if (!reservation.gpu) { self.textureUploadError = "Streaming GPU budget exceeded"; return false; }
			reservation.staging = streamBudget->TryReserve(streaming::MemoryClass::Staging, plan->totalBytes);
			if (!reservation.staging) { self.textureUploadError = "Streaming staging budget exceeded"; return false; }
		}
		const auto levels = BuildRgbaTextureMips(rgba, width, height, mipmapped, budget, srgb);
		if (!levels)
		{
			return false;
		}
		if (self.textures.size() <= slot)
		{
			self.textures.resize(slot + 1);
			self.textureSizes.resize(slot + 1);
		}
		if (self.textures[slot])
		{
			return false;
		} // Immutable slots: replacement must wait for retirement.
		WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
		descriptor.dimension = WGPUTextureDimension_2D;
		descriptor.size = {width, height, 1};
		descriptor.mipLevelCount = plan->levelCount;
		descriptor.format = srgb ? WGPUTextureFormat_RGBA8UnormSrgb : WGPUTextureFormat_RGBA8Unorm;
		descriptor.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
		auto texture = wgpuDeviceCreateTexture(self.device, &descriptor);
		if (!texture) { return false; }
		for (std::uint32_t index = 0; index < levels->size(); ++index)
		{
			const auto& level = (*levels)[index];
			WGPUTexelCopyTextureInfo destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
			destination.texture = texture;
			destination.mipLevel = index;
			WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
			layout.bytesPerRow = level.width * 4;
			layout.rowsPerImage = level.height;
			const WGPUExtent3D extent{level.width, level.height, 1};
			wgpuQueueWriteTexture(self.queue, &destination, level.pixels.data(), level.pixels.size(), &layout, &extent);
		}
		self.textures[slot] = texture;
		self.textureSizes[slot] = plan->totalBytes;
		self.textureBytes += plan->totalBytes;
		if (streamBudget)
		{
			self.textureCharges.emplace(slot, Impl::StreamingCharge{streamBudget, plan->totalBytes});
			reservation.gpu = false;
		}
		const bool streamingUpload = static_cast<bool>(streamBudget);
		if (streamingUpload) ++self.pendingStreamingUploads;
		struct UploadCompletion { Impl* owner; std::uint32_t slot; bool streaming; };
		++self.callbacks;
		WGPUQueueWorkDoneCallbackInfo uploaded = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
		uploaded.mode = WGPUCallbackMode_AllowSpontaneous;
		uploaded.userdata1 = new UploadCompletion{&self, slot, streamingUpload};
		uploaded.callback = [](WGPUQueueWorkDoneStatus status, WGPUStringView message, void* data, void*)
		{
			auto* completion = static_cast<UploadCompletion*>(data);
			auto& self = *completion->owner;
			if (auto it = self.textureCharges.find(completion->slot); it != self.textureCharges.end() && it->second.category == streaming::MemoryClass::GpuPending)
			{
				auto& charge = it->second;
				if (charge.ledger->Transfer(charge.category, streaming::MemoryClass::GpuResident, charge.bytes))
					charge.category = streaming::MemoryClass::GpuResident;
			}
			if (completion->streaming) --self.pendingStreamingUploads;
			delete completion;
			--self.callbacks;
			if (status != WGPUQueueWorkDoneStatus_Success)
			{
				self.Fail("WEBGPU_UPLOAD", message);
			}
			else
			{
				EM_ASM({ aetherRuntime.uploadsCompleted = (aetherRuntime.uploadsCompleted || 0) + 1; });
			}
			self.Release();
		};
		wgpuQueueOnSubmittedWorkDone(self.queue, uploaded);

		return true;
	}

	bool WebGpuDevice::UploadPreparedTexture(std::uint32_t slot, std::span<const std::byte> data, bool srgb, std::shared_ptr<streaming::BudgetLedger> budget)
	{
		auto& self = *m_impl;
		self.textureUploadError.clear();
		auto invalid = [&]() { self.textureUploadError = "Invalid prepared browser texture"; return false; };
		if (State() != gpu::RenderState::Ready || slot > 255 || data.size() < 20 || std::memcmp(data.data(), "AEMI", 4) != 0)
			return invalid();
		auto number = [&](std::size_t offset) { std::uint32_t value; std::memcpy(&value, data.data() + offset, 4); return value; };
		const auto version = number(4), width = number(8), height = number(12), count = number(16);
		if (version != 1 || !width || !height || width > 4096 || height > 4096 || !count || count > 13 ||
		        (slot < self.textures.size() && self.textures[slot])) return invalid();
		struct Level { std::uint32_t width, height; std::span<const std::byte> pixels; };
		std::array<Level, 13> levels{};
		std::size_t offset = 20;
		std::uint64_t bytes = 0;
		for (unsigned chain = 0; chain < 2; ++chain)
		{
			std::uint32_t w = width, h = height;
			for (unsigned i = 0; i < count; ++i)
			{
				if (offset > data.size() || data.size() - offset < 12) return invalid();
				const auto lw = number(offset), lh = number(offset + 4), size = number(offset + 8);
				offset += 12;
				if (lw != w || lh != h || size != std::uint64_t(w) * h * 4 || size > data.size() - offset || (w == 1 && h == 1 && i + 1 < count)) return invalid();
				if (chain == static_cast<unsigned>(srgb)) { levels[i] = {w, h, data.subspan(offset, size)}; bytes += size; }
				offset += size;
				w = std::max(1u, w / 2); h = std::max(1u, h / 2);
			}
		}
		if (offset != data.size() || self.textureBytes > 256ull * 1024 * 1024 || bytes > 256ull * 1024 * 1024 - self.textureBytes) return invalid();
		if (budget && !budget->TryReserve(streaming::MemoryClass::GpuPending, bytes))
		{
			self.textureUploadError = "Streaming GPU budget exceeded";
			return false;
		}
		std::shared_ptr<Impl::UploadJob> job;
		if (budget)
		{
			if (!budget->TryReserve(streaming::MemoryClass::CpuPending, bytes))
			{
				budget->Release(streaming::MemoryClass::GpuPending, bytes);
				self.textureUploadError = "Streaming CPU budget exceeded";
				return false;
			}
			job = std::make_shared<Impl::UploadJob>();
			job->payload.resize(bytes);
			job->ledger = budget;
			job->texture = true;
			job->slot = slot;
			job->levelCount = count;
			std::size_t target = 0;
			for (unsigned i = 0; i < count; ++i)
			{
				job->levels[i] = {target, levels[i].width, levels[i].height};
				std::memcpy(job->payload.data() + target, levels[i].pixels.data(), levels[i].pixels.size());
				target += levels[i].pixels.size();
			}
		}
		WGPUTextureDescriptor descriptor = WGPU_TEXTURE_DESCRIPTOR_INIT;
		descriptor.dimension = WGPUTextureDimension_2D;
		descriptor.size = {width, height, 1};
		descriptor.mipLevelCount = count;
		descriptor.format = srgb ? WGPUTextureFormat_RGBA8UnormSrgb : WGPUTextureFormat_RGBA8Unorm;
		descriptor.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
		auto texture = wgpuDeviceCreateTexture(self.device, &descriptor);
		if (!texture)
		{
			if (budget) budget->Release(streaming::MemoryClass::GpuPending, bytes);
			return false;
		}
		if (self.textures.size() <= slot) { self.textures.resize(slot + 1); self.textureSizes.resize(slot + 1); }
		if (job)
		{
			self.textures[slot] = texture; self.textureSizes[slot] = bytes; self.textureBytes += bytes;
			self.textureCharges.emplace(slot, Impl::StreamingCharge{budget, bytes});
			self.uploadJobs.push_back(std::move(job));
			++self.pendingStreamingUploads;
			return true;
		}
		for (unsigned i = 0; i < count; ++i)
		{
			WGPUTexelCopyTextureInfo destination = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
			destination.texture = texture; destination.mipLevel = i;
			WGPUTexelCopyBufferLayout layout = WGPU_TEXEL_COPY_BUFFER_LAYOUT_INIT;
			layout.bytesPerRow = levels[i].width * 4; layout.rowsPerImage = levels[i].height;
			const WGPUExtent3D extent{levels[i].width, levels[i].height, 1};
			wgpuQueueWriteTexture(self.queue, &destination, levels[i].pixels.data(), levels[i].pixels.size(), &layout, &extent);
		}
		self.textures[slot] = texture; self.textureSizes[slot] = bytes; self.textureBytes += bytes;
		const bool streamingUpload = static_cast<bool>(budget);
		if (budget) { self.textureCharges.emplace(slot, Impl::StreamingCharge{std::move(budget), bytes}); ++self.pendingStreamingUploads; }
		struct Completion { Impl* owner; std::uint32_t slot; bool streaming; };
		++self.callbacks;
		WGPUQueueWorkDoneCallbackInfo done = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
		done.mode = WGPUCallbackMode_AllowSpontaneous;
		done.userdata1 = new Completion{&self, slot, streamingUpload};
		done.callback = [](WGPUQueueWorkDoneStatus status, WGPUStringView message, void* data, void*)
		{
			auto* completion = static_cast<Completion*>(data);
			auto& self = *completion->owner;
			if (auto it = self.textureCharges.find(completion->slot); it != self.textureCharges.end() && it->second.category == streaming::MemoryClass::GpuPending)
			{
				auto& charge = it->second;
				if (charge.ledger->Transfer(charge.category, streaming::MemoryClass::GpuResident, charge.bytes)) charge.category = streaming::MemoryClass::GpuResident;
			}
			if (completion->streaming) --self.pendingStreamingUploads;
			delete completion;
			--self.callbacks;
			if (status != WGPUQueueWorkDoneStatus_Success) self.Fail("WEBGPU_UPLOAD", message);
			self.Release();
		};
		wgpuQueueOnSubmittedWorkDone(self.queue, done);
		return true;
	}

	const std::string& WebGpuDevice::TextureUploadError() const
	{
		return m_impl->textureUploadError;
	}

	void WebGpuDevice::Resize(unsigned width, unsigned height)
	{
		auto& self = *m_impl;
		if (width > 4096 || height > 4096)
		{
			self.Fail("WEBGPU_EXTENT", Text("Canvas exceeds supported 4096 extent"));
			return;
		}
		if (self.width != width || self.height != height)
		{
			self.width = width;
			self.height = height;
			if (State() == gpu::RenderState::Ready)
			{
				self.Configure();
			}
		}
	}

	bool WebGpuDevice::CanDraw() const
	{
		return m_impl->lifecycle.CanSubmit(3) && m_impl->width && m_impl->height;
	}

	std::uint32_t WebGpuDevice::PendingFrameCount() const
	{
		return m_impl->pendingFrames;
	}

	bool WebGpuDevice::Draw(const RenderFramePacket& packet, bool capture)
	{
		auto& self = *m_impl;
#if AE_WEB_TEST_BRIDGE
		// Exercise the same retry path as the bounded in-flight frame limit.
		if (capture && EM_ASM_INT({
			if (!globalThis.aetherTestInternal?.rejectCaptureOnce) { return 0; }
			aetherTestInternal.rejectCaptureOnce = false;
			aetherRuntime.captureDeferred = (aetherRuntime.captureDeferred || 0) + 1;
			return 1;
		}))
		{
			return false;
		}
#endif
		if (!CanDraw())
		{
			return false;
		}
		const int anisotropy = ClampTextureAnisotropy(packet.anisotropy);
		if (anisotropy != self.samplerAnisotropy)
		{
			WGPUSamplerDescriptor sample = WGPU_SAMPLER_DESCRIPTOR_INIT;
			sample.magFilter = sample.minFilter = WGPUFilterMode_Linear;
			sample.mipmapFilter = WGPUMipmapFilterMode_Linear;
			sample.maxAnisotropy = static_cast<std::uint16_t>(anisotropy);
			const auto replacement = wgpuDeviceCreateSampler(self.device, &sample);
			if (!replacement) { self.Fail("WEBGPU_SAMPLER", Text("Sprite sampler creation failed")); return false; }
			wgpuSamplerRelease(self.sampler);
			self.sampler = replacement;
			self.samplerAnisotropy = anisotropy;
		}
		auto plan = gpu::PlanSpritePass(packet.render2D, 1024, 65536);
		if (!plan)
		{
			self.Fail("WEBGPU_SPRITES", Text(plan.error().c_str()));
			return false;
		}
		for (const auto& batch: plan->batches)
		{
			if (batch.texture >= self.textures.size() || !self.textures[batch.texture])
			{
				self.Fail("WEBGPU_TEXTURE", Text("Sprite references an unregistered texture"));
				return false;
			}
		}
		std::vector<gpu::MeshGpuInstance> meshInstances;
		const auto billboardPlan = self.billboards.Prepare(packet, self.textures);
		if (!billboardPlan)
		{
			self.Fail("WEBGPU_BILLBOARDS", Text(billboardPlan.error().c_str()));
			return false;
		}
		const auto customPlan = self.customPasses.Prepare(packet);
		if (!customPlan)
		{
			self.Fail("WEBGPU_CUSTOM_PASS", Text(customPlan.error().c_str()));
			return false;
		}
		std::optional<gpu::HdrPlan> hdrPlan;
		std::optional<gpu::PostEffectsPlan> postPlan;
		unsigned sceneWidth = self.width, sceneHeight = self.height;
		bool light2DActive = false;
		if (packet.renderLightingEnabled)
		{
			auto effects = gpu::PlanPostEffects(packet.postEffects, self.width, self.height, packet.dofParams.w > .5f);
			if (!effects)
			{
				self.Fail("WEBGPU_EFFECTS", Text(effects.error().c_str()));
				return false;
			}
			postPlan = *effects;
			sceneWidth = effects->width;
			sceneHeight = effects->height;
			auto prepared = self.hdr.Prepare(packet, sceneWidth, sceneHeight);
			if (!prepared)
			{
				self.Fail("WEBGPU_HDR", Text(prepared.error().c_str()));
				return false;
			}
			hdrPlan = *prepared;
			auto lights = self.lights2D.Prepare(packet, self.textures, sceneWidth, sceneHeight);
			if (!lights)
			{
				self.Fail("WEBGPU_LIGHT2D", Text(lights.error().c_str()));
				return false;
			}
			light2DActive = *lights;
		}
		if (!packet.render3D.meshes.empty())
		{
			auto meshPlan = self.meshes.Prepare(packet, self.textures);
			if (!meshPlan)
			{
				self.Fail("WEBGPU_MESH", Text(meshPlan.error().c_str()));
				return false;
			}
			meshInstances = std::move(*meshPlan);
		}
		// Camera render textures: the scene's sun, sky ambient and object lights through the lit HDR
		// mesh path, without shadows or local lights, into a transparent RGBA16Float slot.
		std::vector<RenderFramePacket> textureViews(packet.renderTextures.size());
		std::vector<std::vector<gpu::MeshGpuInstance>> textureInstances(packet.renderTextures.size());
		for (std::size_t i = 0; i < packet.renderTextures.size(); ++i)
		{
			const auto& source = packet.renderTextures[i];
			auto& target = textureViews[i];
			target.view = source.view;
			target.proj = source.proj;
			target.cameraWorldPos = source.cameraWorldPos;
			target.cameraNearPlane = source.cameraNearPlane;
			target.render3D = source.render3D;
			target.renderLightingEnabled = true;
			target.sunDirectionIntensity = packet.sunDirectionIntensity;
			target.sunColor = packet.sunColor;
			target.ambientColor = packet.ambientColor;
			target.skyHorizonColor = packet.skyHorizonColor;
			target.skyZenithColor = packet.skyZenithColor;
			target.skyVoidColor = packet.skyVoidColor;
			target.fogParams = packet.fogParams;
			target.skyParams = packet.skyParams;
			target.shadingParams = packet.shadingParams;
			target.objectAmbient = packet.objectAmbient;
			target.objectLight0Direction = packet.objectLight0Direction;
			target.objectLight0Color = packet.objectLight0Color;
			target.objectLight1Direction = packet.objectLight1Direction;
			target.objectLight1Color = packet.objectLight1Color;
			target.blobShadows = packet.blobShadows;
			target.blobCharacterCount = packet.blobCharacterCount;
			target.darknessVolumes = packet.darknessVolumes;
			target.grassBenders = packet.grassBenders;
			target.postEffects = packet.postEffects;
			target.anisotropy = packet.anisotropy;
			target.mipLodBias = packet.mipLodBias;
			target.elapsedTime = packet.elapsedTime;
			if (target.render3D.meshes.empty()) continue;
			auto prepared = self.meshes.Prepare(target, self.textures);
			if (!prepared)
			{
				self.Fail("WEBGPU_RENDER_TEXTURE", Text(prepared.error().c_str()));
				return false;
			}
			textureInstances[i] = std::move(*prepared);
		}
		if (!self.lifecycle.Submit())
		{
			return false;
		}
		++self.pendingFrames;
		EM_ASM(
		        {
			        aetherRuntime.inFlight = $0;
			        aetherRuntime.peakInFlight = Math.max(aetherRuntime.peakInFlight || 0, $0);
			        aetherRuntime.draws = $1;
			        aetherRuntime.instances = $2;
			        aetherRuntime.meshDraws = $3;
		        },
		        self.pendingFrames,
		        plan->batches.size(),
		        plan->instances.size(),
		        packet.render3D.meshes.size());
		EM_ASM({ aetherRuntime.customPassDraws = $0; }, packet.renderCustom.passes.size());
		EM_ASM({ aetherRuntime.renderTextures = $0; }, packet.renderTextures.size());
		auto* frame = new Impl::Frame{.owner = &self, .width = self.width, .height = self.height, .row = ((self.width * 4 + 255) / 256) * 256};
		frame->frameIndex = packet.frameIndex;
		frame->temporalFrameIndex = packet.temporalFrameIndex == UINT64_MAX ? packet.frameIndex : packet.temporalFrameIndex;
		frame->simulationTick = packet.simulationTick;
		frame->generation = packet.renderSceneGeneration;
		frame->renderWidth = sceneWidth;
		frame->renderHeight = sceneHeight;
		frame->exposure = hdrPlan ? packet.tonemapExposure : 1.0f;
		frame->autoExposure = packet.postEffects.autoExposure;
		const auto clip = glm::transpose(packet.proj * packet.view);
		const std::array<glm::vec4, 5> constants{clip[0], clip[1], clip[2], clip[3], glm::vec4(sceneWidth, sceneHeight, hdrPlan ? 1 : 0, ClampTextureLodBias(packet.mipLodBias))};
		frame->uniform = self.Buffer(WGPUBufferUsage_Uniform, constants.data(), sizeof(constants));
		const std::array<glm::vec4, 5> displayConstants{clip[0], clip[1], clip[2], clip[3], glm::vec4(self.width, self.height, 0, ClampTextureLodBias(packet.mipLodBias))};
		frame->displayUniform = self.Buffer(WGPUBufferUsage_Uniform, displayConstants.data(), sizeof(displayConstants));
		frame->instances = self.Buffer(WGPUBufferUsage_Storage, plan->instances.empty() ? nullptr : plan->instances.data(), std::max(size_t(128), plan->instances.size() * 128));
		WGPUSurfaceTexture current = WGPU_SURFACE_TEXTURE_INIT;
		wgpuSurfaceGetCurrentTexture(self.surface, &current);
		if (!current.texture)
		{
			self.Fail("WEBGPU_SURFACE", Text("No canvas texture available"));
			frame->Finish();
			return false;
		}
		auto view = wgpuTextureCreateView(current.texture, nullptr);
		if (hdrPlan)
		{
			auto allocated = self.hdr.Allocate(self.device, self.queue, *hdrPlan);
			if (!allocated)
			{
				self.Fail("WEBGPU_HDR", Text(allocated.error().c_str()));
				wgpuTextureViewRelease(view);
				wgpuTextureRelease(current.texture);
				frame->Finish();
				return false;
			}
			frame->hdr = std::move(*allocated);
			auto effects = self.post.Allocate(self.device, self.queue, *postPlan, packet, self.width, self.height);
			if (!effects)
			{
				self.Fail("WEBGPU_EFFECTS", Text(effects.error().c_str()));
				wgpuTextureViewRelease(view);
				wgpuTextureRelease(current.texture);
				frame->Finish();
				return false;
			}
			frame->post = std::move(*effects);
		}
		const auto sceneView = frame->hdr ? frame->hdr->view : view;
		WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
		color.view = sceneView;
		color.loadOp = hdrPlan || !packet.render3D.meshes.empty() ? WGPULoadOp_Load : WGPULoadOp_Clear;
		color.storeOp = WGPUStoreOp_Store;
		color.clearValue = {0, 0, 0, 1};
		WGPURenderPassDescriptor passDesc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
		passDesc.colorAttachmentCount = 1;
		passDesc.colorAttachments = &color;
		auto encoder = wgpuDeviceCreateCommandEncoder(self.device, nullptr);
		if (frame->hdr)
		{
			self.hdr.EncodeBackground(encoder, *frame->hdr);
		}
		if (!packet.render3D.meshes.empty())
		{
			WebMeshInputs inputs;
			if (frame->post)
			{
				const auto opaque = frame->post->OpaqueInputs();
				self.meshes.EncodeAuxiliary(self.device, self.queue, encoder, sceneWidth, sceneHeight, packet, meshInstances, self.textures, opaque, frame->meshes);
				if (!frame->meshes)
				{
					self.Fail("WEBGPU_SAMPLER", Text(self.meshes.error.c_str()));
					wgpuCommandEncoderRelease(encoder);
					wgpuTextureViewRelease(view);
					wgpuTextureRelease(current.texture);
					frame->Finish();
					return false;
				}
				self.post.EncodeAmbient(self.device, self.queue, encoder, packet, *frame->post, frame->meshes->directional);
				inputs = frame->post->OpaqueInputs();
			}
			self.meshes.Encode(self.device, self.queue, encoder, sceneView, sceneWidth, sceneHeight, packet, meshInstances, self.textures, frame->meshes, hdrPlan.has_value(), inputs);
			if (!frame->meshes)
			{
				self.Fail("WEBGPU_SAMPLER", Text(self.meshes.error.c_str()));
				wgpuCommandEncoderRelease(encoder);
				wgpuTextureViewRelease(view);
				wgpuTextureRelease(current.texture);
				frame->Finish();
				return false;
			}
		}
		else if (frame->post)
		{
			self.post.ClearOpaque(encoder, *frame->post);
			self.post.EncodeAmbient(self.device, self.queue, encoder, packet, *frame->post, {});
		}
		EM_ASM(
		        {
			        aetherRuntime.meshCameraVisible = $0;
			        aetherRuntime.meshFrustumCulled = $1;
			        aetherRuntime.meshDistanceCulled = $2;
			        aetherRuntime.renderWidth = $3;
			        aetherRuntime.renderHeight = $4;
			        aetherRuntime.meshSubmittedTriangles = $5;
			        aetherRuntime.meshCameraVisibleTriangles = $6;
		        },
		        frame->meshes ? frame->meshes->cameraVisibleCount : 0,
		        frame->meshes ? frame->meshes->frustumCulledCount : 0,
		        frame->meshes ? frame->meshes->distanceCulledCount : 0,
		        frame->renderWidth,
		        frame->renderHeight,
		        frame->meshes ? frame->meshes->submittedTriangles : 0,
		        frame->meshes ? frame->meshes->cameraVisibleTriangles : 0);
		if (frame->post)
		{
			self.post.EncodeScene(self.device, self.queue, encoder, sceneView, packet, *frame->post,
			        frame->meshes ? frame->meshes->directional : WebShadowInputs{});
			self.billboards.Encode(self.device, self.queue, encoder, sceneView, sceneWidth, sceneHeight, packet, self.textures,
			        frame->post->depth->view, frame->billboards, false);
		}
		const auto drawSprites = [&](WGPURenderPassEncoder pass, bool displaySpace)
		{
		for (const auto& batch: plan->batches)
		{
			if (frame->hdr && batch.displaySpace != displaySpace)
			{
				continue;
			}
			auto pipeline = self.pipelines[batch.blend + (frame->hdr && !displaySpace ? 4 : 0)];
			auto textureView = wgpuTextureCreateView(self.textures[batch.texture], nullptr);
			WGPUBindGroupEntry entries[4] = {};
			entries[0].binding = 0;
			entries[0].buffer = displaySpace ? frame->displayUniform : frame->uniform;
			entries[0].size = sizeof(constants);
			entries[1].binding = 1;
			entries[1].buffer = frame->instances;
			entries[1].size = std::max(size_t(128), plan->instances.size() * 128);
			entries[2].binding = 2;
			entries[2].textureView = textureView;
			entries[3].binding = 3;
			entries[3].sampler = self.sampler;
			auto layout = wgpuRenderPipelineGetBindGroupLayout(pipeline, 0);
			WGPUBindGroupDescriptor bind = WGPU_BIND_GROUP_DESCRIPTOR_INIT;
			bind.layout = layout;
			bind.entryCount = 4;
			bind.entries = entries;
			auto group = wgpuDeviceCreateBindGroup(self.device, &bind);
			frame->bindings.push_back(group);
			wgpuTextureViewRelease(textureView);
			wgpuBindGroupLayoutRelease(layout);
			wgpuRenderPassEncoderSetPipeline(pass, pipeline);
			wgpuRenderPassEncoderSetBindGroup(pass, 0, group, 0, nullptr);
			wgpuRenderPassEncoderDraw(pass, 6, batch.count, 0, batch.first);
		}
		};
		const bool customBehind = std::any_of(packet.renderCustom.passes.begin(),
		        packet.renderCustom.passes.end(),
		        [](const CustomPassDraw& draw) { return draw.stage == CustomPassStage::BehindScene2D; });
		const bool customClears = customBehind && !hdrPlan && packet.render3D.meshes.empty();
		self.customPasses.Encode(self.device, self.queue, encoder, sceneView, sceneWidth, sceneHeight, packet, CustomPassStage::BehindScene2D, hdrPlan.has_value(), customClears, frame->customPasses);
		if (customClears)
		{
			color.loadOp = WGPULoadOp_Load;
		}
		auto pass = wgpuCommandEncoderBeginRenderPass(encoder, &passDesc);
		drawSprites(pass, false);
		wgpuRenderPassEncoderEnd(pass);
		wgpuRenderPassEncoderRelease(pass);
		self.customPasses.Encode(self.device, self.queue, encoder, sceneView, sceneWidth, sceneHeight, packet, CustomPassStage::OverScene2D, hdrPlan.has_value(), false, frame->customPasses);
		if (!frame->hdr)
		{
			self.customPasses.Encode(self.device, self.queue, encoder, sceneView, sceneWidth, sceneHeight, packet, CustomPassStage::EmissiveOverLight2D, false, false, frame->customPasses);
		}
		const auto drawDebug = [&]()
		{
			const auto depth = frame->post ? frame->post->depthAttachment->view : (frame->meshes ? frame->meshes->depthView : nullptr);
			return self.debug.Encode(self.device, self.queue, encoder, view, self.width, self.height, packet, depth, frame->post != nullptr, frame->debug);
		};
		bool debugOk = true;
		if (frame->hdr)
		{
			if (light2DActive)
			{
				self.lights2D.Encode(self.device, self.queue, encoder, sceneView, sceneWidth, sceneHeight, packet, self.textures, frame->lights2D);
			}
			self.customPasses.Encode(self.device, self.queue, encoder, sceneView, sceneWidth, sceneHeight, packet, CustomPassStage::EmissiveOverLight2D, true, false, frame->customPasses);
			self.post.EncodeDisplay(self.device, self.queue, encoder, sceneView, view, self.width, self.height, packet, *frame->post,
			        frame->meshes ? frame->meshes->directional : WebShadowInputs{},
			        [&](WGPUTextureView displayTarget, unsigned displayWidth, unsigned displayHeight)
			        {
				        self.billboards.Encode(self.device, self.queue, encoder, displayTarget, displayWidth, displayHeight, packet, self.textures,
				                frame->post->depth->view, frame->billboards, true);
			        });
			debugOk = drawDebug();
			color.view = view;
			color.loadOp = WGPULoadOp_Load;
			pass = wgpuCommandEncoderBeginRenderPass(encoder, &passDesc);
			drawSprites(pass, true);
			wgpuRenderPassEncoderEnd(pass);
			wgpuRenderPassEncoderRelease(pass);
		}
		else
		{
			debugOk = drawDebug();
		}
		if (!debugOk)
		{
			self.Fail("WEBGPU_DEBUG", Text(self.debug.error.c_str()));
			wgpuCommandEncoderRelease(encoder);
			wgpuTextureViewRelease(view);
			wgpuTextureRelease(current.texture);
			frame->Finish();
			return false;
		}
		if (!self.billboards.error.empty())
		{
			self.Fail("WEBGPU_BILLBOARDS", Text(self.billboards.error.c_str()));
			wgpuCommandEncoderRelease(encoder);
			wgpuTextureViewRelease(view);
			wgpuTextureRelease(current.texture);
			frame->Finish();
			return false;
		}
		frame->renderTextureMeshes.resize(textureViews.size());
		for (std::size_t i = 0; i < textureViews.size(); ++i)
		{
			const auto& source = packet.renderTextures[i];
			if (source.slot >= self.textures.size() || !self.textures[source.slot]) continue;
			const auto targetView = wgpuTextureCreateView(self.textures[source.slot], nullptr);
			WGPURenderPassColorAttachment clear = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
			clear.view = targetView;
			clear.loadOp = WGPULoadOp_Clear;
			clear.storeOp = WGPUStoreOp_Store;
			clear.clearValue = {0, 0, 0, 0};
			WGPURenderPassDescriptor clearPass = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
			clearPass.colorAttachmentCount = 1;
			clearPass.colorAttachments = &clear;
			const auto clearEncoder = wgpuCommandEncoderBeginRenderPass(encoder, &clearPass);
			wgpuRenderPassEncoderEnd(clearEncoder);
			wgpuRenderPassEncoderRelease(clearEncoder);
			if (!textureInstances[i].empty())
			{
				self.meshes.Encode(self.device, self.queue, encoder, targetView, source.width, source.height, textureViews[i], textureInstances[i], self.textures, frame->renderTextureMeshes[i], true);
			}
			wgpuTextureViewRelease(targetView);
			if (!textureInstances[i].empty() && !frame->renderTextureMeshes[i])
			{
				self.Fail("WEBGPU_RENDER_TEXTURE", Text(self.meshes.error.c_str()));
				wgpuCommandEncoderRelease(encoder);
				wgpuTextureViewRelease(view);
				wgpuTextureRelease(current.texture);
				frame->Finish();
				return false;
			}
		}
		if (!self.ui.Encode(self.device, self.queue, encoder, view, self.width, self.height, packet.renderUi, self.textures, self.sampler, frame->ui))
		{
			self.Fail("WEBGPU_UI", Text(self.ui.error.c_str()));
			wgpuCommandEncoderRelease(encoder);
			wgpuTextureViewRelease(view);
			wgpuTextureRelease(current.texture);
			frame->Finish();
			return false;
		}
		if (capture)
		{
			frame->readback = self.Buffer(WGPUBufferUsage_MapRead, nullptr, frame->row * frame->height + 16);
			WGPUTexelCopyTextureInfo source = WGPU_TEXEL_COPY_TEXTURE_INFO_INIT;
			source.texture = current.texture;
			WGPUTexelCopyBufferInfo destination = WGPU_TEXEL_COPY_BUFFER_INFO_INIT;
			destination.buffer = frame->readback;
			destination.layout.bytesPerRow = frame->row;
			destination.layout.rowsPerImage = frame->height;
			WGPUExtent3D extent = {frame->width, frame->height, 1};
			wgpuCommandEncoderCopyTextureToBuffer(encoder, &source, &destination, &extent);
			if (frame->post && frame->autoExposure)
			{
				wgpuCommandEncoderCopyBufferToBuffer(encoder, frame->post->exposureState->buffer, 0, frame->readback, frame->row * frame->height, 16);
			}
		}
		auto commands = wgpuCommandEncoderFinish(encoder, nullptr);
		wgpuQueueSubmit(self.queue, 1, &commands);
		const auto uiGlyphs = std::count_if(packet.renderUi.commands.begin(), packet.renderUi.commands.end(),
		        [](const auto& command) { return command.type == ui::kShapeGlyph; });
		EM_ASM({ aetherRuntime.uiGlyphs = $0; }, static_cast<unsigned>(uiGlyphs));
		self.post.Commit(packet, frame->post.get());
		wgpuCommandBufferRelease(commands);
		wgpuCommandEncoderRelease(encoder);
		wgpuTextureViewRelease(view);
		wgpuTextureRelease(current.texture);
		WGPUQueueWorkDoneCallbackInfo done = WGPU_QUEUE_WORK_DONE_CALLBACK_INFO_INIT;
		done.mode = WGPUCallbackMode_AllowSpontaneous;
		done.userdata1 = frame;
		done.callback = [](WGPUQueueWorkDoneStatus status, WGPUStringView message, void* data, void*)
		{
			auto* frame = static_cast<Impl::Frame*>(data);
			if (status != WGPUQueueWorkDoneStatus_Success)
			{
				frame->owner->Fail("WEBGPU_QUEUE", message);
				frame->Finish();
				return;
			}
			if (!frame->readback)
			{
				frame->Finish();
				return;
			}
			WGPUBufferMapCallbackInfo map = WGPU_BUFFER_MAP_CALLBACK_INFO_INIT;
			map.mode = WGPUCallbackMode_AllowSpontaneous;
			map.userdata1 = frame;
			map.callback = [](WGPUMapAsyncStatus status, WGPUStringView message, void* data, void*)
			{
				auto* frame = static_cast<Impl::Frame*>(data);
				if (status != WGPUMapAsyncStatus_Success)
				{
					frame->owner->Fail("WEBGPU_READBACK", message);
				}
				else
				{
					const auto* bytes = static_cast<const std::uint8_t*>(wgpuBufferGetConstMappedRange(frame->readback, 0, frame->row * frame->height + 16));
					float adaptation = 1;
					if (frame->post && frame->autoExposure)
					{
						std::memcpy(&adaptation, bytes + frame->row * frame->height, sizeof(adaptation));
					}
					Pixels(bytes, frame->width, frame->height, frame->row, double(frame->frameIndex), double(frame->temporalFrameIndex), double(frame->simulationTick), double(frame->generation), frame->exposure * adaptation, frame->renderWidth, frame->renderHeight);
					wgpuBufferUnmap(frame->readback);
				}
				frame->Finish();
			};
			wgpuBufferMapAsync(frame->readback, WGPUMapMode_Read, 0, frame->row * frame->height + 16, map);
		};
		wgpuQueueOnSubmittedWorkDone(self.queue, done);
		return true;
	}

	void WebGpuDevice::Stop()
	{
		for (auto& job: m_impl->uploadJobs) job->cancelled = true;
		m_impl->pendingStreamingUploads -= static_cast<unsigned>(m_impl->uploadJobs.size());
		m_impl->uploadJobs.clear();
		m_impl->lifecycle.Stop();
		m_impl->Release();
	}

#if AE_WEB_TEST_BRIDGE
	void WebGpuDevice::LoseDeviceForTest()
	{
		if (m_impl->device && !m_impl->released)
		{
			wgpuDeviceDestroy(m_impl->device);
		}
	}

#endif
} // namespace aether::webgpu
