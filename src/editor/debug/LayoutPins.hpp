#pragma once

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace aether::editor
{
	// The layouts with a tab on the top bar, in order, kept as one settings string of names with
	// '|' between them. '|' cannot be in a saved layout's name: it is a file name.
	inline constexpr std::string_view kDefaultLayoutPins = "3D / Scene|Materials / Shading|UI / HUD|Scripting / Debug";

	[[nodiscard]] inline std::vector<std::string> ParseLayoutPins(std::string_view text)
	{
		std::vector<std::string> names;
		while (!text.empty())
		{
			const std::size_t end = text.find('|');
			if (const std::string_view name = text.substr(0, end); !name.empty() && !std::ranges::contains(names, name))
			{
				names.emplace_back(name);
			}
			text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
		}
		return names;
	}

	[[nodiscard]] inline std::string JoinLayoutPins(const std::vector<std::string>& names)
	{
		std::string text;
		for (const std::string& name: names)
		{
			text += (text.empty() ? "" : "|") + name;
		}
		return text;
	}

	// What a built-in layout is called on its tab, where there is room for a word.
	[[nodiscard]] constexpr std::string_view LayoutTabLabel(const std::string_view name)
	{
		if (name == "3D / Scene")
		{
			return "Scene";
		}
		if (name == "Scripting / Debug")
		{
			return "Scripts";
		}
		return name.substr(0, name.find(" / "));
	}
} // namespace aether::editor
