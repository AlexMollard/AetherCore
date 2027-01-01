#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "assets/SpriteAtlasAsset.hpp"
#include "debug/DebugPanel.hpp"
#include "debug/SpriteAuthoringUi.hpp"
#include "material/TextureHandle.hpp"

namespace aether::editor
{
	class SpriteSlicerPanel final : public DebugPanel
	{
	public:
		std::string_view GetName() const override
		{
			return "Sprite Slicer";
		}

		[[nodiscard]] bool DefaultVisible() const override
		{
			return false;
		}

		void OnDetach(app::LayerContext& context) override;
		void OnImGui(app::LayerContext& context) override;

	public:
		[[nodiscard]] bool HasUnsavedWork(app::LayerContext& context) const override;
		bool SaveUnsavedWork(app::LayerContext& context) override;

	private:
		// What the atlas looked like when it was last loaded or saved. Compared structurally
		// rather than by a flag set at each mutation site: regions are added, duplicated,
		// deleted, re-sliced and edited field by field, and a flag that misses one of those
		// reports "saved" over work that is not.
		[[nodiscard]] std::uint64_t AtlasSignature() const;
		[[nodiscard]] bool AtlasDirty() const;
		void DrawUnsavedAtlasPrompt(app::LayerContext& context);

		// Opens an atlas, or a texture with the atlas it already has.
		void Open(app::LayerContext& context, std::string path);
		void SetSource(app::LayerContext& context, std::string path);
		void LoadAtlas(app::LayerContext& context, std::string path);
		void ImportAseprite(app::LayerContext& context, std::string path);
		void SaveAtlas(app::LayerContext& context);
		void ReleasePreview(app::LayerContext& context);
		void Recut(const SpriteSliceSettings& settings);
		void UseAtlas(SpriteAtlasAsset atlas);

		void DrawHeader(app::LayerContext& context);
		void DrawPreview(float mostHeight);
		void DrawGridSections();
		void DrawSelectedSprite();
		void DrawFileSections(app::LayerContext& context);
		void DrawFooter(app::LayerContext& context);

		std::string m_texturePath;
		std::string m_atlasPath;
		std::string m_asepritePath;
		std::string m_pendingPath;
		SpriteAtlasAsset m_atlas;
		SpriteAtlasAsset m_saved;
		std::uint64_t m_savedSignature = 0;
		// The atlas before the grid was changed, until one of its sprites is edited by hand.
		std::optional<SpriteAtlasAsset> m_uncut;
		std::uint64_t m_cutSignature = 0;
		SpriteAtlasReimportDiagnostics m_diagnostics;
		std::uint64_t m_diagnosedSignature = 0;
		std::vector<std::uint8_t> m_rgbaPixels;
		TextureHandle m_previewTexture{};
		std::uint64_t m_previewTextureId = 0;
		std::int32_t m_textureWidth = 1;
		std::int32_t m_textureHeight = 1;
		std::int32_t m_selectedRegion = -1;
		spriteui::ArtView m_view;
		int m_preset = 1;
		std::string m_error;
	};
} // namespace aether::editor
