#include "debug/TilePalettePanel.hpp"
#include "debug/EditorChrome.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <utility>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include "assets/AssetManager.hpp"
#include "assets/SpriteAssetStore.hpp"
#include "assets/TileAssetStore.hpp"
#include "debug/EditorShortcuts.hpp"
#include "Icons.hpp"
#include "debug/InspectorWidgets.hpp"
#include "debug/EditorCommand.hpp"
#include "SceneSelection.hpp"
#include "editor/UndoStack.hpp"
#include "debug/SpriteAuthoringUi.hpp"
#include "debug/TilePaintingState.hpp"
#include "debug/ViewportWidgets.hpp"
#include "gpu/ResourceRegistry.hpp"
#include "imgui/ImguiSubsystem.hpp"
#include "io/FileSystem.hpp"
#include "layers/AppLayer.hpp"
#include "material/TextureRegistry.hpp"
#include "physics2d/Physics2DSystem.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"
#include "utils/Logger.hpp"

namespace aether::editor
{

	std::uint64_t TilePalettePanel::AcquirePreviewTexture(app::LayerContext& context, const std::string& texturePath)
	{
		if (const auto it = m_previews.find(texturePath); it != m_previews.end())
		{
			return it->second.imguiId;
		}
		auto& textures = context.Get<AssetManager>().GetTextureRegistry();
		const TextureHandle handle = textures.Acquire(texturePath);
		const std::uint32_t slot = textures.ResolveSlot(handle);
		Preview preview;
		if (auto* imgui = context.TryGet<ImguiSubsystem>())
		{
			for (const gpu::DebugTextureInfo& info: gpu::ResourceRegistry::ListDebugTextures())
			{
				if (!info.hasBindlessSampled || info.bindlessSampledSlot != slot || info.view == nullptr)
				{
					continue;
				}
				const ImTextureID id = imgui->RegisterTexture(info.view, gpu::ImageLayout::ShaderReadOnly);
				if (id != ImTextureID_Invalid)
				{
					preview.imguiId = static_cast<std::uint64_t>(id);
					preview.width = static_cast<std::int32_t>(info.extent.width);
					preview.height = static_cast<std::int32_t>(info.extent.height);
				}
				break;
			}
		}
		m_previews.emplace(texturePath, preview);
		return preview.imguiId;
	}

	void TilePalettePanel::ReleasePreviews(app::LayerContext& context)
	{
		if (auto* imgui = context.TryGet<ImguiSubsystem>())
		{
			for (const auto& [path, preview]: m_previews)
			{
				if (preview.imguiId != 0)
				{
					imgui->UnregisterTexture(static_cast<ImTextureID>(preview.imguiId));
				}
			}
		}
		m_previews.clear();
	}

	bool TilePalettePanel::AddTileImage(app::LayerContext& context, const TileDefinition& tile, const ImVec2 min, const ImVec2 max, const bool flipX, const bool flipY)
	{
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, chrome::U32(m_darkBackdrop ? chrome::kPanelHi : spriteui::kArtBacking), 2.0f);
		auto* sprites = context.TryGet<SpriteAssetStore>();
		if (sprites == nullptr)
		{
			return false;
		}
		const auto atlas = sprites->LoadAtlas(tile.atlasPath);
		const SpriteRegion* region = atlas.has_value() ? (*atlas)->Find(tile.spriteId) : nullptr;
		const std::uint64_t textureId = region != nullptr ? AcquirePreviewTexture(context, (*atlas)->texturePath) : 0;
		if (textureId == 0)
		{
			return false;
		}
		glm::vec4 uv = region->uvRect;
		if (flipX)
		{
			std::swap(uv.x, uv.z);
		}
		if (flipY)
		{
			std::swap(uv.y, uv.w);
		}
		const spriteui::CrispPixels crisp(drawList);
		spriteui::AddSprite(drawList, textureId, uv, region->pixelSize, min, max);
		return true;
	}

	void TilePalettePanel::OnDetach(app::LayerContext& context)
	{
		ReleasePreviews(context);
	}

	void TilePalettePanel::OnImGui(app::LayerContext& context)
	{
		ImGui::SetNextWindowSizeConstraints(ImVec2(300.0f, 320.0f), ImVec2(FLT_MAX, FLT_MAX));
		ImGui::SetNextWindowSize(ImVec2(500.0f, 830.0f), ImGuiCond_FirstUseEver);
		BeginWindow();

		auto* state = context.TryGet<TilePaintingState>();
		auto* tiles = context.TryGet<TileAssetStore>();
		auto* selection = context.TryGet<SceneSelection>();
		World& world = context.Get<World>();
		if (state == nullptr || tiles == nullptr || selection == nullptr)
		{
			ImGui::TextDisabled("Tile services unavailable.");
			ImGui::End();
			return;
		}

		const Entity entity = selection->Primary();
		auto* component = entity.IsValid() && world.GetRegistry().valid(World::ToEntt(entity)) ? world.TryGet<TileMapComponent>(entity) : nullptr;
		if (component == nullptr)
		{
			chrome::EmptyState(ICON_FA_TABLE_CELLS_LARGE, "No tile map selected", "Select an entity with a Tile Map, or make one in the Scene window with + > 2D > Tile Map.");
			state->tool = TileTool::None;
			ImGui::End();
			return;
		}
		if (component->tilemapPath.empty())
		{
			DrawNewMap(context, *tiles, *component);
			ImGui::End();
			return;
		}

		TileMapAsset* map = tiles->MutableTileMap(component->tilemapPath);
		const auto tileSet = map != nullptr ? tiles->LoadTileSet(map->tileSetPath) : decltype(tiles->LoadTileSet(component->tilemapPath)){};
		if (map == nullptr || !tileSet.has_value())
		{
			const std::string& missing = map == nullptr ? component->tilemapPath : map->tileSetPath;
			chrome::EmptyState(ICON_FA_TRIANGLE_EXCLAMATION, map == nullptr ? "The tile map could not be opened" : "The map's tile set could not be opened", missing.c_str());
			ImGui::End();
			return;
		}

		// Image-editor tool hotkeys, while not typing into a field. The keys live in the
		// shortcut table so the F1 reference lists them; Ctrl is excluded here so Ctrl+Y
		// stays redo and Ctrl+X stays cut.
		if (const ImGuiIO& io = ImGui::GetIO(); !io.WantTextInput && !io.KeyCtrl && !io.KeyAlt)
		{
			for (const auto& [binding, tool]: {std::pair(shortcuts::kTilePencil, TileTool::Pencil), std::pair(shortcuts::kTileRectangle, TileTool::Rectangle), std::pair(shortcuts::kTileFill, TileTool::Fill), std::pair(shortcuts::kTileErase, TileTool::Erase), std::pair(shortcuts::kTilePicker, TileTool::Picker)})
			{
				if (ImGui::IsKeyPressed(binding.key, false))
				{
					state->tool = tool;
				}
			}
			if (ImGui::IsKeyPressed(shortcuts::kTileFlipX.key, false))
			{
				state->flipX = !state->flipX;
			}
			if (io.KeyShift && ImGui::IsKeyPressed(shortcuts::kTileFlipY.key, false))
			{
				state->flipY = !state->flipY;
			}
		}

		const auto* name = world.TryGet<NameComponent>(entity);
		DrawHeader(*tiles, *component, *map, name != nullptr ? name->name : std::string{});
		DrawTools(*state);
		const float footer = std::floor(ImGui::GetFontSize() * 3.4f) + ImGui::GetStyle().ItemSpacing.y * 2.0f + 6.0f;
		ImGui::BeginChild("##palette", ImVec2(0.0f, std::max(80.0f, ImGui::GetContentRegionAvail().y - footer)));
		DrawLayers(context, *component, *map, *state);
		DrawTiles(context, **tileSet, *state);
		DrawTileCollision(*tiles, *map, *state);
		ImGui::EndChild();
		ImGui::Separator();
		ImGui::Dummy(ImVec2(0.0f, 1.0f));
		DrawFooter(context, **tileSet, *state);
		ImGui::End();
	}

	void TilePalettePanel::DrawNewMap(app::LayerContext& context, TileAssetStore& tiles, TileMapComponent& component)
	{
		chrome::EmptyState(ICON_FA_TABLE_CELLS_LARGE, "Make a tile map", "Pick a sprite atlas. Every sprite in it becomes a tile to paint with.");
		if (const auto atlas = spriteui::DrawAssetSlot(context, "tileAtlas", ICON_FA_IMAGE, "Atlas", m_atlasInput, spriteui::AssetRole::Atlas, "Choose a sprite atlas...", true); atlas.changed)
		{
			m_atlasInput = atlas.path;
		}
		ImGui::BeginDisabled(m_atlasInput.empty());
		const bool create = chrome::PrimaryButton(ICON_FA_PLUS "  Create tile map", ImVec2(-1.0f, 0.0f));
		ImGui::EndDisabled();
		spriteui::DrawStatus(m_error, true);
		if (!create)
		{
			return;
		}

		const auto atlas = context.Get<SpriteAssetStore>().LoadAtlas(m_atlasInput);
		if (!atlas.has_value())
		{
			m_error = atlas.error().ToString();
			return;
		}
		// A name neither file has yet, so a second map from the same atlas leaves the first alone.
		const std::string stem = "project://assets/tilemaps/" + std::filesystem::path(m_atlasInput).stem().stem().generic_string();
		std::string base = stem;
		for (int number = 2; io::FileSystem::Exists(base + ".tilemap") || io::FileSystem::Exists(base + ".tileset.toml"); ++number)
		{
			base = std::format("{}-{}", stem, number);
		}
		TileSetAsset tileSet;
		tileSet.name = std::filesystem::path(base).filename().generic_string();
		tileSet.cellSize = 1.0f;
		for (const SpriteRegion& region: (*atlas)->sprites)
		{
			tileSet.AddTile(m_atlasInput, region.id, region.name);
		}
		TileMapAsset map;
		map.tileSetPath = base + ".tileset.toml";
		map.cellSize = tileSet.cellSize;
		map.layers.emplace_back();
		const std::string setPath = map.tileSetPath;
		auto saved = tiles.SaveTileSet(setPath, std::move(tileSet));
		if (saved.has_value())
		{
			saved = tiles.SaveTileMap(base + ".tilemap", std::move(map));
		}
		if (!saved.has_value())
		{
			m_error = saved.error().ToString();
			return;
		}
		component.tilemapPath = base + ".tilemap";
		m_error.clear();
	}

	void TilePalettePanel::DrawHeader(TileAssetStore& tiles, const TileMapComponent& component, const TileMapAsset& map, const std::string& entityName)
	{
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(chrome::kAccentHi, ICON_FA_LAYER_GROUP);
		ImGui::SameLine();
		ImGui::TextUnformatted(std::filesystem::path(component.tilemapPath).filename().generic_string().c_str());
		ImGui::SetItemTooltip("%s\nTiles from %s", component.tilemapPath.c_str(), map.tileSetPath.c_str());
		if (!entityName.empty())
		{
			ImGui::SameLine();
			ImGui::TextDisabled("on %s", entityName.c_str());
		}
		if (map.dirty)
		{
			const char* save = ICON_FA_FLOPPY_DISK "  Save";
			chrome::SameLineOrWrap(chrome::ButtonWidth(save));
			ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - chrome::ButtonWidth(save)));
			if (chrome::PrimaryButton(save))
			{
				const auto saved = tiles.SaveTileMap(component.tilemapPath, TileMapAsset(map));
				m_error = saved.has_value() ? std::string{} : saved.error().ToString();
			}
			ImGui::SetItemTooltip("Saving the scene saves this too");
		}
		else
		{
			const float width = ImGui::CalcTextSize(ICON_FA_CIRCLE_CHECK "  Saved").x + 4.0f;
			chrome::SameLineOrWrap(width);
			ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - width));
			ImGui::TextColored(chrome::kSuccess, ICON_FA_CIRCLE_CHECK);
			ImGui::SameLine(0.0f, ImGui::CalcTextSize("  ").x);
			ImGui::TextDisabled("Saved");
		}
		spriteui::DrawStatus(m_error, true);
	}

	void TilePalettePanel::DrawTools(TilePaintingState& state)
	{
		struct Entry
		{
			TileTool tool;
			const char* icon;
			const char* name;
			const char* key;
			const char* tip;
		};
		constexpr Entry kTools[] = {
		        {TileTool::Pencil, ICON_FA_PEN, "Pencil", shortcuts::kTilePencil.display, "Paint cells, dragging to stroke"},
		        {TileTool::Rectangle, ICON_FA_VECTOR_SQUARE, "Box", shortcuts::kTileRectangle.display, "Drag out a filled box"},
		        {TileTool::Fill, ICON_FA_FILL_DRIP, "Fill", shortcuts::kTileFill.display, "Fill an area of matching tiles"},
		        {TileTool::Erase, ICON_FA_ERASER, "Erase", shortcuts::kTileErase.display, "Clear cells"},
		        {TileTool::Picker, ICON_FA_EYE_DROPPER, "Pick", shortcuts::kTilePicker.display, "Take a tile from the map"},
		};
		constexpr float kGap = 4.0f;
		const float count = static_cast<float>(std::size(kTools));
		const float width = std::floor((ImGui::GetContentRegionAvail().x - kGap * (count - 1.0f)) / count);
		for (const Entry& entry: kTools)
		{
			if (&entry != kTools)
			{
				ImGui::SameLine(0.0f, kGap);
			}
			const bool active = state.tool == entry.tool;
			if (spriteui::ToolTile(entry.icon, entry.name, entry.key, active, width))
			{
				state.tool = active ? TileTool::None : entry.tool;
			}
			ImGui::SetItemTooltip("%s", entry.tip);
		}
	}

	void TilePalettePanel::DrawLayers(app::LayerContext& context, const TileMapComponent& component, TileMapAsset& map, TilePaintingState& state)
	{
		auto* undo = context.TryGet<UndoStack>();
		const bool open = iw::SectionHeader(ICON_FA_LAYER_GROUP "  Layers", ImGuiTreeNodeFlags_DefaultOpen);
		if (iw::SectionButton(ICON_FA_PLUS "  Add"))
		{
			TileMapLayer layer;
			layer.name = std::format("Layer {}", map.layers.size() + 1);
			if (undo != nullptr)
			{
				undo->Record(std::make_unique<AddTileLayerCommand>(component.tilemapPath, map.layers.size(), layer));
			}
			map.layers.push_back(std::move(layer));
			state.activeLayer = map.layers.size() - 1;
			map.dirty = true;
		}
		if (!open)
		{
			return;
		}

		const float font = ImGui::GetFontSize();
		const float height = ImGui::GetFrameHeight() + 4.0f;
		const float opacityWidth = font * 5.6f;
		int remove = -1;
		for (std::size_t i = 0; i < map.layers.size(); ++i)
		{
			TileMapLayer& layer = map.layers[i];
			const TileLayerOptions before = TileLayerOptions::Of(layer);
			ImGui::PushID(static_cast<int>(i));
			const ImVec2 min = ImGui::GetCursorScreenPos();
			const float width = ImGui::GetContentRegionAvail().x;
			const ImVec2 max(min.x + width, min.y + height);
			ImGui::SetNextItemAllowOverlap();
			if (ImGui::InvisibleButton("##layer", ImVec2(width, height)))
			{
				state.activeLayer = i;
			}
			if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
			{
				m_renaming = static_cast<int>(i);
			}
			const bool active = state.activeLayer == i;
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			if (active || ImGui::IsItemHovered())
			{
				drawList->AddRectFilled(min, max, chrome::U32(active ? chrome::kSelectionBg : chrome::kHoverBg));
			}
			if (active)
			{
				drawList->AddRectFilled(min, ImVec2(min.x + 3.0f, max.y), chrome::U32(chrome::kSelectionBar));
			}
			const bool menu = viewportui::BeginContextMenu("##layerMenu");
			if (menu)
			{
				if (viewportui::MenuRow(ICON_FA_PEN, "Rename"))
				{
					m_renaming = static_cast<int>(i);
				}
				if (viewportui::MenuRow(ICON_FA_TRASH, "Delete layer", {.enabled = map.layers.size() > 1, .danger = true}))
				{
					remove = static_cast<int>(i);
				}
			}
			viewportui::EndMenu(menu);
			const ImVec2 after = ImGui::GetCursorScreenPos();

			const float edge = ImGui::GetFrameHeight();
			ImGui::SetCursorScreenPos(ImVec2(min.x + 8.0f, min.y + 2.0f));
			if (chrome::GhostIconButton(layer.visible ? ICON_FA_EYE : ICON_FA_EYE_SLASH, "##visible", ImVec2(edge, edge), layer.visible ? chrome::kText : chrome::kFaint))
			{
				layer.visible = !layer.visible;
				map.dirty = true;
			}
			ImGui::SetItemTooltip("%s", layer.visible ? "Hide this layer" : "Show this layer");

			const char* solid = layer.collision ? ICON_FA_WEIGHT_HANGING "  Solid" : "No collision";
			const float solidWidth = chrome::ButtonWidth(solid);
			const float solidX = max.x - opacityWidth - 8.0f - solidWidth;
			const ImVec2 nameAt(min.x + edge + 16.0f, min.y + 2.0f);
			const float nameRoom = std::max(font * 2.0f, solidX - nameAt.x - 4.0f);
			ImGui::SetCursorScreenPos(nameAt);
			if (m_renaming == static_cast<int>(i))
			{
				if (!ImGui::IsAnyItemActive())
				{
					ImGui::SetKeyboardFocusHere();
				}
				ImGui::SetNextItemWidth(nameRoom);
				if (ImGui::InputText("##name", &layer.name, ImGuiInputTextFlags_AutoSelectAll))
				{
					map.dirty = true;
				}
				if (ImGui::IsItemDeactivated())
				{
					m_renaming = -1;
				}
			}
			else
			{
				ImGui::PushClipRect(nameAt, ImVec2(nameAt.x + nameRoom, max.y), true);
				drawList->AddText(ImVec2(nameAt.x, min.y + (height - font) * 0.5f), chrome::U32(layer.visible ? chrome::kText : chrome::kMuted), layer.name.c_str());
				ImGui::PopClipRect();
			}

			ImGui::SetCursorScreenPos(ImVec2(solidX, min.y + 2.0f));
			if (chrome::GhostButton(solid, ImVec2(0.0f, 0.0f), layer.collision ? chrome::kAccentHi : chrome::kMuted))
			{
				layer.collision = !layer.collision;
				map.dirty = true;
			}
			ImGui::SetItemTooltip("%s", layer.collision ? "Things bump into its solid tiles. Click to turn that off." : "Nothing bumps into this layer. Click to make it solid.");

			ImGui::SetCursorScreenPos(ImVec2(max.x - opacityWidth - 4.0f, min.y + 2.0f));
			ImGui::SetNextItemWidth(opacityWidth);
			float percent = layer.opacity * 100.0f;
			if (ImGui::SliderFloat("##opacity", &percent, 0.0f, 100.0f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp))
			{
				layer.opacity = percent / 100.0f;
				map.dirty = true;
			}
			ImGui::SetItemTooltip("Opacity");
			ImGui::SetCursorScreenPos(after);
			ImGui::Dummy(ImVec2(0.0f, 0.0f));
			ImGui::PopID();
			if (!m_layerEdit && TileLayerOptions::Of(layer) != before)
			{
				m_layerEdit = LayerEdit{component.tilemapPath, i, before};
			}
		}
		if (m_layerEdit && !ImGui::IsAnyItemActive())
		{
			if (undo != nullptr && m_layerEdit->tilemapPath == component.tilemapPath && m_layerEdit->index < map.layers.size())
			{
				TileLayerOptions after = TileLayerOptions::Of(map.layers[m_layerEdit->index]);
				if (after != m_layerEdit->before)
				{
					undo->Record(std::make_unique<TileLayerOptionsCommand>(component.tilemapPath, m_layerEdit->index, std::move(m_layerEdit->before), std::move(after)));
				}
			}
			m_layerEdit.reset();
		}
		if (remove >= 0)
		{
			// Capture the layer before erasing it - it owns its chunks, so this is every
			// tile painted on it. Without this the delete was permanent.
			const auto index = static_cast<std::size_t>(remove);
			if (undo != nullptr)
			{
				undo->Record(std::make_unique<RemoveTileLayerCommand>(component.tilemapPath, index, map.layers[index]));
			}
			map.layers.erase(map.layers.begin() + remove);
			state.activeLayer = std::min(state.activeLayer, map.layers.size() - 1);
			m_renaming = -1;
			map.dirty = true;
		}
	}

	void TilePalettePanel::DrawTiles(app::LayerContext& context, const TileSetAsset& tileSet, TilePaintingState& state)
	{
		const bool open = iw::SectionHeader(ICON_FA_TABLE_CELLS_LARGE "  Tiles", ImGuiTreeNodeFlags_DefaultOpen);
		const float edge = ImGui::GetFrameHeight();
		iw::SectionNote(std::format("{} {}", tileSet.tiles.size(), tileSet.tiles.size() == 1 ? "tile" : "tiles").c_str(), edge + 2.0f);
		const ImVec2 headerMin = ImGui::GetItemRectMin();
		const ImVec2 headerMax = ImGui::GetItemRectMax();
		const ImVec2 after = ImGui::GetCursorScreenPos();
		ImGui::SetCursorScreenPos(ImVec2(headerMax.x - edge - 4.0f, headerMin.y + (headerMax.y - headerMin.y - edge) * 0.5f));
		if (chrome::GhostIconButton(ICON_FA_SUN, "##backdrop", ImVec2(edge, edge), m_darkBackdrop ? chrome::kMuted : chrome::kAccentHi))
		{
			m_darkBackdrop = !m_darkBackdrop;
		}
		ImGui::SetItemTooltip("%s", m_darkBackdrop ? "Light backdrop, for dark art" : "Dark backdrop, for light art");
		ImGui::SetCursorScreenPos(after);
		if (!open)
		{
			return;
		}
		if (tileSet.tiles.empty())
		{
			ImGui::TextDisabled("This tile set has no tiles.");
			return;
		}

		constexpr float kGap = 4.0f;
		const float least = ImGui::GetFontSize() * 3.0f;
		const float room = ImGui::GetContentRegionAvail().x;
		const int columns = std::max(1, static_cast<int>((room + kGap) / (least + kGap)));
		const float side = std::floor((room - kGap * static_cast<float>(columns - 1)) / static_cast<float>(columns));
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(kGap, kGap));
		for (std::size_t i = 0; i < tileSet.tiles.size(); ++i)
		{
			if (i % static_cast<std::size_t>(columns) != 0)
			{
				ImGui::SameLine();
			}
			const TileDefinition& tile = tileSet.tiles[i];
			ImGui::PushID(static_cast<int>(i));
			app::NameNextWidget(tile.name);
			if (ImGui::InvisibleButton("##tile", ImVec2(side, side)))
			{
				state.selectedTile = tile.id;
				if (state.tool == TileTool::None || state.tool == TileTool::Erase || state.tool == TileTool::Picker)
				{
					state.tool = TileTool::Pencil;
				}
			}
			if (ImGui::IsItemVisible())
			{
				const ImVec2 min = ImGui::GetItemRectMin();
				const ImVec2 max = ImGui::GetItemRectMax();
				if (!AddTileImage(context, tile, min, max))
				{
					drawList->AddText(ImVec2(min.x + 4.0f, min.y + 4.0f), chrome::U32(chrome::kBg), "?");
				}
				if (state.selectedTile == tile.id)
				{
					drawList->AddRect(ImVec2(min.x - 2.0f, min.y - 2.0f), ImVec2(max.x + 2.0f, max.y + 2.0f), chrome::U32(chrome::kAccentHi), 3.0f, 0, 3.0f);
				}
				else if (ImGui::IsItemHovered())
				{
					drawList->AddRect(min, max, chrome::U32(chrome::kAccentHi), 2.0f);
				}
				ImGui::SetItemTooltip("%s", tile.name.c_str());
			}
			ImGui::PopID();
		}
		ImGui::PopStyleVar();
	}

	void TilePalettePanel::DrawTileCollision(TileAssetStore& tiles, const TileMapAsset& map, const TilePaintingState& state)
	{
		TileSetAsset* tileSet = tiles.MutableTileSet(map.tileSetPath);
		TileDefinition* tile = tileSet != nullptr ? tileSet->Find(state.selectedTile) : nullptr;
		if (tile == nullptr || !iw::SectionHeader(std::format("{}  Collision of {}###collision", ICON_FA_WEIGHT_HANGING, tile->name).c_str()))
		{
			return;
		}

		bool commit = false;
		int kind = static_cast<int>(tile->collision);
		constexpr const char* kKinds[] = {"None", "Full cell", "Part of the cell"};
		if (iw::PropCombo("Shape", &kind, kKinds, static_cast<int>(std::size(kKinds))))
		{
			tile->collision = static_cast<TileCollisionKind>(std::clamp(kind, 0, 2));
			commit = true;
		}
		if (tile->collision == TileCollisionKind::Rect)
		{
			// Cell fractions, y-up from the cell's bottom-left.
			iw::PropLabel("Left, bottom, size");
			ImGui::DragFloat4("##rect", &tile->collisionRect.x, 0.01f, 0.0f, 1.0f, "%.2f");
			commit |= ImGui::IsItemDeactivatedAfterEdit();
			tile->collisionRect.x = std::clamp(tile->collisionRect.x, 0.0f, 0.99f);
			tile->collisionRect.y = std::clamp(tile->collisionRect.y, 0.0f, 0.99f);
			tile->collisionRect.z = std::clamp(tile->collisionRect.z, 0.01f, 1.0f - tile->collisionRect.x);
			tile->collisionRect.w = std::clamp(tile->collisionRect.w, 0.01f, 1.0f - tile->collisionRect.y);
			ImGui::SetItemTooltip("Parts of the cell, where 1 is all of it. Neighbours with the same shape join up.");
		}
		if (tile->collision != TileCollisionKind::None)
		{
			int oneWay = static_cast<int>(tile->oneWay);
			constexpr const char* kOneWay[] = {"Every side", "Top, like a platform", "Bottom", "Left", "Right"};
			if (iw::PropCombo("Blocks from", &oneWay, kOneWay, static_cast<int>(std::size(kOneWay))))
			{
				tile->oneWay = static_cast<TileOneWay>(std::clamp(oneWay, 0, 4));
				commit = true;
			}
			ImGui::SetItemTooltip("From one side only, things pass through from the others");
		}
		ImGui::TextDisabled("Changes here are saved to the tile set, for every map that uses it.");
		if (commit)
		{
			const auto saved = tiles.SaveTileSet(map.tileSetPath, TileSetAsset(*tileSet));
			m_error = saved.has_value() ? std::string{} : saved.error().ToString();
		}
	}

	void TilePalettePanel::DrawFooter(app::LayerContext& context, const TileSetAsset& tileSet, TilePaintingState& state)
	{
		const float font = ImGui::GetFontSize();
		const float side = std::floor(font * 3.4f);
		const ImVec2 min = ImGui::GetCursorScreenPos();
		ImGui::Dummy(ImVec2(side, side));
		const ImVec2 max(min.x + side, min.y + side);
		const TileDefinition* tile = tileSet.Find(state.selectedTile);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		if (tile != nullptr)
		{
			AddTileImage(context, *tile, min, max, state.flipX, state.flipY);
		}
		else
		{
			chrome::CornerBrackets(drawList, min, max, 8.0f, 1.0f, chrome::WithAlpha(chrome::kMuted, 0.55f));
		}

		const float flips = chrome::ButtonWidth("Flip X") + chrome::ButtonWidth("Flip Y") + ImGui::GetStyle().ItemSpacing.x;
		const float right = min.x + ImGui::GetContentRegionAvail().x;
		const float textX = max.x + 12.0f;
		const bool erasing = state.tool == TileTool::Erase;
		const char* title = erasing ? "Erase" : tile != nullptr ? tile->name.c_str() : "No tile picked";
		const char* detail = erasing                                                ? "Clears cells on the lit layer."
		                     : tile == nullptr                                      ? "Pick one above. Right-click erases."
		                     : tile->collision == TileCollisionKind::Full ? "Full collision. Right-click erases."
		                     : tile->collision == TileCollisionKind::Rect ? "Part collision. Right-click erases."
		                                                                  : "No collision. Right-click erases.";
		ImGui::PushClipRect(ImVec2(textX, min.y), ImVec2(std::max(textX + 1.0f, right - flips - 8.0f), max.y), true);
		drawList->AddText(ImVec2(textX, min.y + font * 0.5f), chrome::U32(chrome::kText), title);
		chrome::TextSized(drawList, font * 0.9f, ImVec2(textX, min.y + font * 1.8f), chrome::kMuted, detail);
		ImGui::PopClipRect();

		ImGui::SetCursorScreenPos(ImVec2(right - flips, min.y + (side - ImGui::GetFrameHeight()) * 0.5f));
		const auto flip = [](const char* label, bool& value, const char* tip)
		{
			if (value ? chrome::PrimaryButton(label) : chrome::OutlineButton(label))
			{
				value = !value;
			}
			ImGui::SetItemTooltip("%s", tip);
		};
		flip("Flip X", state.flipX, "Mirror the tile left to right (X)");
		ImGui::SameLine();
		flip("Flip Y", state.flipY, "Mirror the tile top to bottom (Shift+Y)");
	}
} // namespace aether::editor
