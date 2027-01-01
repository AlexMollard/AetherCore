#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace aether::editor
{
	// A piece of a tilemap as text: one string per row, the top row first, one character per
	// cell. `legend` maps a character to a tile index, or to null to erase. A space leaves its
	// cell alone. Returns the cells tiles.paint takes, or {"error"}.
	inline nlohmann::json TileCellsFromRows(const nlohmann::json& rows, const nlohmann::json& legend, int left, int top)
	{
		using nlohmann::json;
		for (const auto& [symbol, tile]: legend.items())
		{
			if (symbol.size() != 1 || symbol == " " || !(tile.is_null() || tile.is_number_integer()))
			{
				return json{{"error", "legend entry '" + symbol + "' must be one ASCII character other than a space, with a tile index or null"}};
			}
		}
		json cells = json::array();
		for (std::size_t row = 0; row < rows.size(); ++row)
		{
			const auto& text = rows[row].get_ref<const std::string&>();
			for (std::size_t column = 0; column < text.size(); ++column)
			{
				if (text[column] == ' ')
				{
					continue;
				}
				const auto tile = legend.find(std::string(1, text[column]));
				if (tile == legend.end())
				{
					return json{{"error", "rows[" + std::to_string(row) + "] column " + std::to_string(column) + " has a character the legend does not list"}};
				}
				json cell{{"x", left + static_cast<int>(column)}, {"y", top - static_cast<int>(row)}};
				if (!tile->is_null())
				{
					cell["tile"] = *tile;
				}
				cells.push_back(std::move(cell));
			}
		}
		return cells;
	}

	// The way back, in the same form. `cells` are {x, y, tile} inside the rect. Flips are not shown.
	inline nlohmann::json TileRowsFromCells(const nlohmann::json& cells, int left, int bottom, int right, int top)
	{
		using nlohmann::json;
		constexpr std::string_view kSymbols = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
		std::vector<std::string> rows(static_cast<std::size_t>(top - bottom + 1), std::string(static_cast<std::size_t>(right - left + 1), ' '));
		json legend = json::object();
		for (const json& cell: cells)
		{
			const int tile = cell["tile"].get<int>();
			if (tile < 0 || tile >= static_cast<int>(kSymbols.size()))
			{
				return json{{"error", "tile " + std::to_string(tile) + " has no character; read these cells without rows"}};
			}
			const char symbol = kSymbols[static_cast<std::size_t>(tile)];
			rows[static_cast<std::size_t>(top - cell["y"].get<int>())][static_cast<std::size_t>(cell["x"].get<int>() - left)] = symbol;
			legend[std::string(1, symbol)] = tile;
		}
		return json{{"rows", std::move(rows)}, {"legend", std::move(legend)}, {"topLeft", json::array({left, top})}};
	}
} // namespace aether::editor
