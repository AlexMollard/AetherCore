#pragma once

#include <cctype>
#include <string>
#include <string_view>

namespace aether::editor
{
	// "minDistance" and "cone_inner_degrees" as a person would write them. Runs of capitals
	// are kept, so "castAO" stays "Cast AO".
	[[nodiscard]] inline std::string FieldLabel(std::string_view name)
	{
		const auto upper = [&](std::size_t i) { return i < name.size() && std::isupper(static_cast<unsigned char>(name[i])) != 0; };
		std::string label;
		for (std::size_t i = 0; i < name.size(); ++i)
		{
			const char c = name[i];
			if (c == '_')
			{
				label += ' ';
				continue;
			}
			const bool acronym = upper(i) && (upper(i + 1) || (i > 0 && upper(i - 1)));
			if (upper(i) && i > 0 && !upper(i - 1) && name[i - 1] != '_' && name[i - 1] != ' ')
			{
				label += ' ';
			}
			label += static_cast<char>(label.empty() ? std::toupper(static_cast<unsigned char>(c)) : (upper(i) && !acronym) ? std::tolower(static_cast<unsigned char>(c)) : c);
		}
		return label;
	}
} // namespace aether::editor
