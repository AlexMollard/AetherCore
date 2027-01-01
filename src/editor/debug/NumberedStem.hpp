#pragma once

#include <string_view>

namespace aether::editor
{
	// The part of a name its numbered copies share: "Shop Light 12", "Shop Light (12)" and
	// "Shop Light" all give "Shop Light". A name that is only a number is its own stem.
	[[nodiscard]] constexpr std::string_view NumberedStem(const std::string_view name)
	{
		const auto isDigit = [](const char c) { return c >= '0' && c <= '9'; };
		std::string_view stem = name;
		const bool bracketed = stem.ends_with(')');
		if (bracketed)
		{
			stem.remove_suffix(1);
		}
		const std::size_t beforeDigits = stem.size();
		while (!stem.empty() && isDigit(stem.back()))
		{
			stem.remove_suffix(1);
		}
		if (stem.size() == beforeDigits || (bracketed && !stem.ends_with('(')))
		{
			return name;
		}
		if (bracketed)
		{
			stem.remove_suffix(1);
		}
		while (!stem.empty() && (stem.back() == ' ' || stem.back() == '_' || stem.back() == '-' || stem.back() == '.' || stem.back() == '#'))
		{
			stem.remove_suffix(1);
		}
		return stem.empty() ? name : stem;
	}
} // namespace aether::editor
