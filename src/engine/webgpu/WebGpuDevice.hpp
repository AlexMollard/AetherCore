#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <cstdint>
#include <string>
#include <vector>
#include <string_view>
#include "gpu/AsyncRenderLifecycle.hpp"
#include "mesh/MeshVertex.hpp"

namespace aether
{
	struct RenderFramePacket;
}
namespace aether::streaming
{
	class BudgetLedger;
}
namespace aether::ui { struct FontAsset; }

namespace aether::webgpu
{
	// Browser owner-thread backend. GPU completion callbacks own transient resources.
	class WebGpuDevice
	{
	public:
		WebGpuDevice();
		~WebGpuDevice();
		WebGpuDevice(const WebGpuDevice&) = delete;
		WebGpuDevice& operator=(const WebGpuDevice&) = delete;
		void Initialize();
		[[nodiscard]] gpu::RenderState State() const;
		[[nodiscard]] bool CanDraw() const;
		[[nodiscard]] std::uint32_t PendingFrameCount() const;
		[[nodiscard]] bool Draw(const RenderFramePacket& packet, bool capture = false);
		[[nodiscard]] bool UploadTexture(std::uint32_t slot, std::uint32_t width, std::uint32_t height, std::span<const std::uint8_t> rgba, bool srgb = false, bool mipmapped = false, std::shared_ptr<streaming::BudgetLedger> budget = {});
		[[nodiscard]] bool UploadPreparedTexture(std::uint32_t slot, std::span<const std::byte> data, bool srgb, std::shared_ptr<streaming::BudgetLedger> budget);
		// An RGBA16Float texture the mesh renderer draws into each frame (camera render textures). Retire like any slot.
		[[nodiscard]] bool CreateRenderTexture(std::uint32_t slot, std::uint32_t width, std::uint32_t height);
		[[nodiscard]] const std::string& TextureUploadError() const;
		void RetireTextures(std::vector<std::uint32_t> slots);
		[[nodiscard]] bool TextureRetirementPending() const;
		[[nodiscard]] bool StreamingUploadsPending() const;
		void PumpStreamingUploads();
		[[nodiscard]] bool StreamingUploadBlocked() const;
		void CollectRetiredTextures(std::vector<std::uint32_t>& slots);
		[[nodiscard]] bool SetMeshBudget(std::shared_ptr<streaming::BudgetLedger> budget);
		[[nodiscard]] bool UploadMesh(std::uint32_t slot, std::span<const MeshVertex> vertices, std::span<const std::uint32_t> indices, std::shared_ptr<streaming::BudgetLedger> budget = {}, bool sliced = true);
		// Retire slots after all previously submitted queue work has completed.
		void RetireMeshes(std::vector<std::uint32_t> slots);
		[[nodiscard]] bool MeshRetirementPending() const;
		// Collect only batches whose submitted GPU work has completed.
		void CollectRetiredMeshes(std::vector<std::uint32_t>& slots);
		[[nodiscard]] bool HasMeshUploadCapacity(std::size_t bytes) const;
		[[nodiscard]] std::size_t AvailableMeshUploadBytes() const;
		// Grass ring tiles live in one pooled buffer charged to the mesh ledger once, when the first tile arrives;
		// failures leave the reason in MeshUploadError().
		[[nodiscard]] std::optional<std::uint32_t> UploadGrassTile(std::span<const std::byte> tile);
		void RetireGrassTiles(std::span<const std::uint32_t> slots);
		// Frees the pool and its charge after submitted work completes; retire every tile first.
		void ReleaseGrassPool();
		[[nodiscard]] bool UploadShader(std::uint32_t slot, std::string_view wgsl);
		[[nodiscard]] const std::string& MeshUploadError() const;
		[[nodiscard]] bool UploadCustomPassShader(std::string_view stem, std::string_view wgsl);
		[[nodiscard]] bool UploadUiFont(ui::FontAsset& font, std::shared_ptr<streaming::BudgetLedger> budget = {});
		[[nodiscard]] bool UiFontReady(std::uint32_t slot) const;
		void RetireUiFont(ui::FontAsset& font);
		[[nodiscard]] bool HasUiShader(std::string_view stem, bool effect, bool glyph) const;
		[[nodiscard]] bool UploadUiShader(std::string_view stem, bool effect, bool glyph, std::string_view wgsl);
		[[nodiscard]] const std::string& CustomPassError() const;
		void Resize(std::uint32_t width, std::uint32_t height);
		void Stop();
#if AE_WEB_TEST_BRIDGE
		void LoseDeviceForTest();
#endif

	private:
		struct Impl;
		std::shared_ptr<Impl> m_impl;
	};
} // namespace aether::webgpu
