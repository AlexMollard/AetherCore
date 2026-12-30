#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <webgpu/webgpu.h>

#include "mesh/MeshVertex.hpp"
#include "gpu/MeshPass.hpp"

namespace aether
{
	struct RenderFramePacket;
}

namespace aether::webgpu
{
	struct WebMeshInputs
	{
		WGPUTextureView sceneDepth = nullptr;
		WGPUTextureView normalRoughness = nullptr;
		WGPUTextureView albedo = nullptr;
		WGPUTextureView ambientOcclusion = nullptr;
	};

	struct WebOpaqueInputs : WebMeshInputs
	{
		WGPUTextureView depthAttachment = nullptr;
	};

	struct WebMeshPreparedData;
	struct WebShadowInputs
	{
		WGPUTextureView atlas = nullptr;
		std::array<glm::mat4, 3> viewProj{};
		std::array<glm::vec4, 3> regions{}; // Pixel x/y/width/height in the shadow atlas.
		glm::vec4 depthBias{}, normalOffset{}, penumbraScale{}, splits{};
		bool enabled = false;
	};
	struct WebShadowTargets
	{
		unsigned width = 0, height = 0;
		WGPUTexture color = nullptr, depth = nullptr;
		WGPUTextureView sample = nullptr;
		WGPUTextureView sceneSample = nullptr;
		~WebShadowTargets();
	};

	// Owned by one submitted frame; destruction happens after queue retirement.
	struct WebMeshFrame
	{
		WGPUBuffer uniform = nullptr, instances = nullptr, skin = nullptr, lights = nullptr;
		WGPUBuffer tileCullUniform = nullptr, lightTiles = nullptr;
		WGPUBindGroup tileCullBindings = nullptr;
		unsigned tilesX = 0, tilesY = 0;
		bool tilesEncoded = false;
		WGPUBindGroup bindings = nullptr;
		std::vector<WGPUBindGroup> materials; // Per-draw references, owned by materialBindings.
		std::vector<WGPUBindGroup> materialBindings;
		WGPUTexture depth = nullptr;
		WGPUTextureView depthView = nullptr;
		std::shared_ptr<WebShadowTargets> shadowTargets;
		WGPUBuffer shadows = nullptr, effects = nullptr;
		std::vector<WGPUBuffer> shadowUniforms;
		std::vector<WGPUBindGroup> shadowBindings;
		std::unique_ptr<WebMeshPreparedData> prepared;
		WGPUBindGroup auxiliaryBindings = nullptr, inputBindings = nullptr;
		WGPUTextureView opaqueDepthAttachment = nullptr;
		WebShadowInputs directional;
		std::uint32_t cameraVisibleCount = 0, frustumCulledCount = 0, distanceCulledCount = 0;
		std::uint32_t submittedTriangles = 0, cameraVisibleTriangles = 0;
		~WebMeshFrame();
	};

	class WebMeshRenderer
	{
	public:
		~WebMeshRenderer();
		bool Initialize(WGPUDevice device);
		bool UploadShader(WGPUDevice device, std::uint32_t slot, std::string_view wgsl);
		bool Upload(WGPUDevice device, WGPUQueue queue, std::uint32_t slot, std::span<const MeshVertex> vertices, std::span<const std::uint32_t> indices);
		bool Allocate(WGPUDevice device, WGPUQueue queue, std::uint32_t slot, std::span<const MeshVertex> vertices, std::span<const std::uint32_t> indices);
		void WriteSlice(WGPUQueue queue, std::uint32_t slot, bool indices, std::size_t offset, const void* data, std::size_t bytes);
		void Release(std::uint32_t slot);
		// Grass ring tiles (MeshGen::GrassTileHeader + blade records) share one pooled storage buffer and index buffer,
		// created by the first upload; draws name a slot through MeshRenderInstance::grassTile.
		static constexpr std::uint32_t kGrassSlots = 1024;
		[[nodiscard]] static std::uint64_t GrassPoolBytes();
		[[nodiscard]] std::optional<std::uint32_t> UploadGrassTile(WGPUDevice device, WGPUQueue queue, std::span<const std::byte> tile);
		void FreeGrassTile(std::uint32_t slot);
		[[nodiscard]] bool HasGrassPool() const { return m_grass_tiles != nullptr; }
		// Hands over the pool buffers (tiles, indices) for destruction once queued work completes; every slot must be free
		[[nodiscard]] std::array<WGPUBuffer, 2> TakeGrassPool();
		[[nodiscard]] std::expected<std::vector<gpu::MeshGpuInstance>, std::string> Prepare(const RenderFramePacket& packet, std::span<const WGPUTexture> textures) const;
		void EncodeAuxiliary(WGPUDevice device,
		        WGPUQueue queue,
		        WGPUCommandEncoder encoder,
		        unsigned width,
		        unsigned height,
		        const RenderFramePacket& packet,
		        std::span<const gpu::MeshGpuInstance> instances,
		        std::span<const WGPUTexture> textures,
		        const WebOpaqueInputs& inputs,
		        std::unique_ptr<WebMeshFrame>& frame);
		void Encode(WGPUDevice device,
		        WGPUQueue queue,
		        WGPUCommandEncoder encoder,
		        WGPUTextureView color,
		        unsigned width,
		        unsigned height,
		        const RenderFramePacket& packet,
		        std::span<const gpu::MeshGpuInstance> instances,
		        std::span<const WGPUTexture> textures,
		        std::unique_ptr<WebMeshFrame>& frame,
		        bool hdr = false,
		        const WebMeshInputs& inputs = {});
		void Shutdown();
		std::string error;

	private:
		void PrepareFrame(WGPUDevice device, WGPUQueue queue, unsigned width, unsigned height,
		        const RenderFramePacket& packet, std::span<const gpu::MeshGpuInstance> instances,
		        std::span<const WGPUTexture> textures, std::unique_ptr<WebMeshFrame>& frame, bool hdr);
		struct MeshSlot
		{
			WGPUBuffer vertices = nullptr, indices = nullptr;
			std::uint32_t indexCount = 0;
			std::uint32_t jointCount = 0;
			bool skinReady = false;
			glm::vec3 boundsMin{0.0f}, boundsMax{0.0f};
			std::size_t bytes = 0;
		};
		// Grass tiles have no mesh slot, so they read as an empty one here
		[[nodiscard]] const MeshSlot& Slot(const MeshRenderInstance& instance) const;
		[[nodiscard]] std::uint32_t Triangles(const MeshRenderInstance& instance) const;
		void Draw(WGPURenderPassEncoder pass, const MeshRenderInstance& instance, std::uint32_t drawIndex) const;
		[[nodiscard]] WGPUBuffer GrassTileBinding() const { return m_grass_tiles ? m_grass_tiles : m_grass_fallback; }

		std::vector<MeshSlot> m_meshes;
		WGPUBuffer m_grass_tiles = nullptr, m_grass_indices = nullptr, m_grass_fallback = nullptr;
		std::vector<std::uint32_t> m_grass_free;
		std::array<WGPURenderPipeline, 2> m_grass_pipelines{};
		WGPURenderPipeline m_grass_shadow_pipeline = nullptr, m_grass_auxiliary_pipeline = nullptr;
		std::array<WGPURenderPipeline, 18> m_pipelines{};
		std::vector<std::array<WGPURenderPipeline, 18>> m_custom_pipelines;
		std::vector<std::array<WGPURenderPipeline, 3>> m_custom_auxiliary;
		WGPURenderPipeline m_shadow_pipeline = nullptr;
		WGPUComputePipeline m_tile_cull_pipeline = nullptr;
		WGPUBindGroupLayout m_tile_cull_layout = nullptr;
		std::array<WGPURenderPipeline, 3> m_auxiliary_pipelines{};
		std::array<WGPURenderPipeline, 3> m_outline_pipelines{};
		WGPUBindGroupLayout m_input_layout = nullptr;
		WGPUBindGroupLayout m_frame_layout = nullptr, m_material_layout = nullptr;
		WGPUBindGroupLayout m_shadow_frame_layout = nullptr;
		WGPUTexture m_white = nullptr;
		WGPUSampler m_sampler = nullptr, m_scene_sampler = nullptr;
		int m_sampler_anisotropy = 1;
		std::size_t m_bytes = 0;
		unsigned m_max_texture_dimension = 0;
		std::uint64_t m_max_storage_binding_size = 0;
		std::uint64_t m_max_buffer_size = 0;
		unsigned m_max_compute_workgroups = 0;
		std::size_t m_dropped_shadow_casters = 0;
		std::shared_ptr<WebShadowTargets> m_shadow_targets;
		std::shared_ptr<WebShadowTargets> m_shadow_fallback;
	};
} // namespace aether::webgpu
