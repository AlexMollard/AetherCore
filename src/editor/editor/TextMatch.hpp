#pragma once

#include <algorithm>
#include <cctype>
#include <optional>
#include <string_view>

#include "utils/FuzzyMatch.hpp"

namespace aether::editor
{
	struct TextMatch
	{
		int score = 0;
		// Where the typed text stands in the label. Zero length when only its letters are there, in
		// order but apart.
		std::size_t begin = 0;
		std::size_t length = 0;
	};

	// Text found in one piece outranks scattered letters, and the start of a word outranks its middle.
	[[nodiscard]] inline std::optional<TextMatch> MatchText(std::string_view query, std::string_view label)
	{
		constexpr int kWhole = 1000;
		const auto same = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); };
		std::optional<TextMatch> best;
		for (auto at = std::ranges::search(label, query, same); !query.empty() && !at.empty(); at = std::ranges::search(at.begin() + 1, label.end(), query.begin(), query.end(), same))
		{
			const auto begin = static_cast<std::size_t>(at.begin() - label.begin());
			const bool wordStart = begin == 0 || !std::isalnum(static_cast<unsigned char>(label[begin - 1]));
			// Much shorter labels win; a letter or two more keeps the order they came in.
			const int score = kWhole + (wordStart ? 200 : 0) + (begin == 0 ? 50 : 0) - std::min(static_cast<int>(label.size() / 8), 99);
			if (!best || score > best->score)
			{
				best = TextMatch{score, begin, query.size()};
			}
		}
		if (best)
		{
			return best;
		}
		if (const auto letters = FuzzyMatch(query, label))
		{
			return TextMatch{.score = *letters};
		}
		return std::nullopt;
	}
} // namespace aether::editor
