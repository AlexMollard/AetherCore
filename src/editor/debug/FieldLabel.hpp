#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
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

	// Decimals to show a value with: one on a wide range, two on a narrow one, and up to four
	// when fewer would hide part of the value.
	[[nodiscard]] inline int FieldDecimals(const float value, const float range)
	{
		constexpr int kMost = 4;
		int decimals = range >= 50.0f ? 1 : 2;
		for (double scale = decimals == 1 ? 10.0 : 100.0; decimals < kMost; ++decimals, scale *= 10.0)
		{
			const double exact = value;
			if (std::abs(std::round(exact * scale) / scale - exact) <= std::max(5e-6, std::abs(exact) * 1e-6))
			{
				break;
			}
		}
		return decimals;
	}
} // namespace aether::editor
