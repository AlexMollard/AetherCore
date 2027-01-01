#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include <imgui.h>

#include "debug/DebugPanel.hpp"
#include "debug/EditorCommand.hpp"

namespace aether
{
	class TileAssetStore;
	struct TileDefinition;
	struct TileMapAsset;
	struct TileMapComponent;
	struct TileSetAsset;
} // namespace aether

namespace aether::editor
{
	struct TilePaintingState;

	// Tile authoring hub for the selected Tile Map entity: tileset browser with
	// atlas previews, paint tools, layer list, chunk-local undo/redo, and asset
	// saving. Painting itself happens in the viewport (HandleTilePainting).
	class TilePalettePanel final : public DebugPanel
	{
	public:
		std::string_view GetName() const override
		{
			return "Tile Palette";
		}

		void OnImGui(app::LayerContext& context) override;
		void OnDetach(app::LayerContext& context) override;

	private:
		[[nodiscard]] std::uint64_t AcquirePreviewTexture(app::LayerContext& context, const std::string& texturePath);
		void ReleasePreviews(app::LayerContext& context);

		// Shown until the entity has a map: makes one from a sprite atlas.
		void DrawNewMap(app::LayerContext& context, TileAssetStore& tiles, TileMapComponent& component);
		void DrawHeader(TileAssetStore& tiles, const TileMapComponent& component, const TileMapAsset& map, const std::string& entityName);
		void DrawTools(TilePaintingState& state);
		void DrawLayers(app::LayerContext& context, const TileMapComponent& component, TileMapAsset& map, TilePaintingState& state);
		void DrawTiles(app::LayerContext& context, const TileSetAsset& tileSet, TilePaintingState& state);
		void DrawTileCollision(TileAssetStore& tiles, const TileMapAsset& map, const TilePaintingState& state);
		// What the next click paints, with the flips applied.
		void DrawFooter(app::LayerContext& context, const TileSetAsset& tileSet, TilePaintingState& state);
		// Draws a tile's sprite into a square. False when its picture cannot be found.
		bool AddTileImage(app::LayerContext& context, const TileDefinition& tile, ImVec2 min, ImVec2 max, bool flipX = false, bool flipY = false);

		struct Preview
		{
			std::uint64_t imguiId = 0;
			std::int32_t width = 0;
			std::int32_t height = 0;
		};
		std::unordered_map<std::string, Preview> m_previews; // texture path -> registered preview
		std::string m_atlasInput;
		std::string m_error;
		// The layer whose name is being typed, or -1.
		int m_renaming = -1;
		// A layer edit still in hand, recorded as one undo step once the mouse or keyboard lets go.
		struct LayerEdit
		{
			std::string tilemapPath;
			std::size_t index = 0;
			TileLayerOptions before;
		};
		std::optional<LayerEdit> m_layerEdit;
		bool m_darkBackdrop = false;
	};
} // namespace aether::editor
