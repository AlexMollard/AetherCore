#pragma once

#include <string_view>

#include <toml++/toml.hpp>

namespace aether::assetpipeline
{
	template<typename Visit>
	void VisitStrings(const toml::node& node, std::string_view key, const Visit& visit)
	{
		if (const auto* table = node.as_table())
		{
			for (const auto& [childKey, child]: *table)
			{
				VisitStrings(child, childKey.str(), visit);
			}
		}
		else if (const auto* array = node.as_array())
		{
			for (const auto& child: *array)
			{
				VisitStrings(child, key, visit);
			}
		}
		else if (const auto* text = node.as_string())
		{
			visit(key, std::string_view(text->get()));
		}
	}

	// Calls visit(key, value) for every string a game file holds. Throws toml::parse_error.
	template<typename Visit>
	void VisitTomlStrings(std::string_view text, const Visit& visit)
	{
		toml::table root = toml::parse(text);
		// A scene lists every file it has here, whatever it does with them.
		if (root["assets"].is_array_of_tables())
		{
			root.erase("assets");
		}
		VisitStrings(root, {}, visit);
	}
} // namespace aether::assetpipeline
