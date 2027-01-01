// Managed Tiles surface: read and change the cells of a tilemap entity while the game runs.

#include "scripting/interop/InteropCommon.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <optional>

#include "assets/TileAssetStore.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"
#include "utils/ServiceContainer.hpp"

using namespace aether::app::scripting;
using namespace aether::app::scripting::interop;

namespace
{
	// Box2D refuses vertices further out than this, so a tile there could not be solid.
	constexpr float kMaxTileDistance = 100000.0f;

	struct TileTarget
	{
		aether::TileAssetStore* store = nullptr;
		const std::string* path = nullptr;
		const aether::TileMapAsset* map = nullptr;
		const aether::TileSetAsset* tileSet = nullptr;
		glm::ivec2 cell{0};
		std::size_t layer = 0;
	};

	std::optional<TileTarget> Resolve(std::uint32_t id, Vec2 point, std::int32_t layer)
	{
		auto* services = ActiveContext().services;
		auto* store = services != nullptr ? services->TryGet<aether::TileAssetStore>() : nullptr;
		if (store == nullptr || !EntityAlive(id))
		{
			return std::nullopt;
		}
		const auto* component = ActiveWorld().TryGet<aether::TileMapComponent>(aether::Entity{id});
		const auto* transform = ActiveWorld().TryGet<aether::TransformComponent>(aether::Entity{id});
		if (component == nullptr || transform == nullptr)
		{
			return std::nullopt;
		}
		const auto map = store->LoadTileMap(component->tilemapPath);
		if (!map.has_value() || layer < 0 || static_cast<std::size_t>(layer) >= (*map)->layers.size())
		{
			return std::nullopt;
		}
		const auto tileSet = store->LoadTileSet((*map)->tileSetPath);
		if (!tileSet.has_value())
		{
			return std::nullopt;
		}
		const float cellSize = (*map)->cellSize > 0.0f ? (*map)->cellSize : (*tileSet)->cellSize;
		const glm::vec2 local = glm::vec2(glm::inverse(transform->localToWorld) * glm::vec4(ToGlm(point), 0.0f, 1.0f));
		// Written so that NaN fails too.
		if (!(cellSize > 0.0f && std::abs(local.x) < kMaxTileDistance && std::abs(local.y) < kMaxTileDistance))
		{
			return std::nullopt;
		}
		return TileTarget{store, &component->tilemapPath, *map, *tileSet, glm::ivec2(glm::floor(local / cellSize)), static_cast<std::size_t>(layer)};
	}
} // namespace

// The tileset index at a world point, or -1 where there is no tile.
AE_SCRIPT_API std::int32_t aether_tiles_get(std::uint32_t id, Vec2 point, std::int32_t layer)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto target = Resolve(id, point, layer);
	const std::uint32_t cell = target.has_value() ? target->map->GetCell(target->layer, target->cell) : aether::tilecell::kEmpty;
	if (aether::tilecell::Empty(cell) || aether::tilecell::PaletteIndex(cell) >= target->map->tilePalette.size())
	{
		return -1;
	}
	const auto& tiles = target->tileSet->tiles;
	const auto found = std::ranges::find(tiles, target->map->tilePalette[aether::tilecell::PaletteIndex(cell)], &aether::TileDefinition::id);
	return found != tiles.end() ? static_cast<std::int32_t>(std::distance(tiles.begin(), found)) : -1;
	});
}

// Puts a tile at a world point; -1 clears it. 0 when there is no such map, layer or tile.
AE_SCRIPT_API std::int32_t aether_tiles_set(std::uint32_t id, Vec2 point, std::int32_t tile, std::int32_t layer)
{
	return SafeExport([&] -> std::int32_t
	{
	const auto target = Resolve(id, point, layer);
	if (!target.has_value() || tile < -1 || tile >= static_cast<std::int32_t>(target->tileSet->tiles.size()))
	{
		return 0;
	}
	auto* map = target->store->EditTileMapInPlay(*target->path);
	if (map == nullptr)
	{
		return 0;
	}
	map->SetCell(target->layer, target->cell, tile < 0 ? aether::tilecell::kEmpty : aether::tilecell::Make(map->PaletteIndexFor(target->tileSet->tiles[static_cast<std::size_t>(tile)].id)));
	return 1;
	});
}
