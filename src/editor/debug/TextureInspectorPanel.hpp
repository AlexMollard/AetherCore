#pragma once

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "debug/DebugPanel.hpp"
#include "gpu/GpuTypes.hpp"
#include "gpu/ResourceRegistry.hpp"

namespace aether::editor
{
	class TextureInspectorPanel final : public DebugPanel
	{
	public:
		TextureInspectorPanel() = default;
		~TextureInspectorPanel() override;
		TextureInspectorPanel(const TextureInspectorPanel&) = delete;
		TextureInspectorPanel& operator=(const TextureInspectorPanel&) = delete;
		TextureInspectorPanel(TextureInspectorPanel&&) = delete;
		TextureInspectorPanel& operator=(TextureInspectorPanel&&) = delete;

		std::string_view GetName() const override
		{
			return "Textures";
		}

		// Name a texture here and the window shows it the next time it draws.
		static std::string& ShowRequest();

		void OnDetach(app::LayerContext& context) override;
		void OnUpdate(app::LayerContext& context) override;
		void OnImGui(app::LayerContext& context) override;
		void OnRenderTargetsInvalidated(app::LayerContext& context) override;
		void LoadSettings(TomlConfig& config, app::LayerContext& context) override;
		void SaveSettings(TomlConfig& config, app::LayerContext& context) const override;

	private:
		static const char* FormatName(gpu::Format format) noexcept;
		static std::string ImageUsageText(gpu::ImageUsage usage);
		static std::string ImageAspectText(gpu::ImageAspect aspect);

		void KeepShownTarget(app::LayerContext& context);
		void ReleaseTextures(app::LayerContext& context);
		void RefreshSources(app::LayerContext& context, const std::vector<gpu::DebugTextureInfo>& textures);
		static void RetainForFrame(app::LayerContext& context, const gpu::DebugTextureInfo& texture);
		std::uint64_t PictureId(app::LayerContext& context, const gpu::DebugTextureInfo& texture);
		static void DrawDetailTooltip(const gpu::DebugTextureInfo& texture);
		void DrawList(app::LayerContext& context, const std::vector<const gpu::DebugTextureInfo*>& rows, bool sideBySide);

		// Where a texture that came from a file came from, and what in the scene shows it.
		struct Source
		{
			std::string file;
			std::string name;
			std::string usedBy;
			std::string kind;
		};
		std::unordered_map<std::uint32_t, Source> m_sources;
		double m_refreshAt = 0.0;
		std::size_t m_refreshedCount = 0;

		std::unordered_map<std::uint32_t, std::uint64_t> m_textureInspectorTextureIds;
		std::unordered_map<std::uint32_t, std::string> m_writers; // the pass that writes each transient
		std::uint32_t m_selectedTextureBits = 0;
		std::optional<std::uint32_t> m_selectedTransient;
		std::optional<std::uint32_t> m_shownTransient;
		std::optional<std::uint32_t> m_keptTransient;
		bool m_scrollToSelected = false;
		int m_list = 0; // files, or render targets
		int m_texturePreviewChannel = 0;
		float m_texturePreviewZoom = 1.0f;
		bool m_texturePreviewFit = true;
		char m_texSearch[128] = {};
		float m_previewExposure = 1.0f;
		bool m_previewTonemap = false;
		std::uint64_t m_previewTextureId = 0;
		std::uint32_t m_previewGeneration = 0;
	};
} // namespace aether::editor
