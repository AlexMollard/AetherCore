#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>

namespace aether::editor
{
	// "lowLatencyPresent" as it should read on screen: "Low latency present".
	[[nodiscard]] inline std::string SettingLabel(const std::string_view key)
	{
		constexpr std::array<std::string_view, 17> kInitials{"FXAA", "MSAA", "TAA", "GTAO", "SSR", "HDR", "FPS", "GPU", "CPU", "UI", "LOD", "FOV", "STUN", "TURN", "VSync", "IBL", "SFX"};
		const auto upper = [](const char c) { return std::isupper(static_cast<unsigned char>(c)) != 0; };
		const auto toLower = [](const char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); };

		std::string label;
		for (std::size_t begin = 0; begin < key.size();)
		{
			if (const std::string_view unit = key.substr(begin, 3); unit == "KiB" || unit == "MiB")
			{
				label += " (" + std::string(unit) + ")";
				begin += unit.size();
				continue;
			}

			// A run of capitals is one word (targetFPS), and so is a capital and what follows it.
			std::size_t end = begin + 1;
			while (end < key.size() && upper(key[begin]) && upper(key[end]))
			{
				++end;
			}
			while (end < key.size() && !upper(key[end]))
			{
				++end;
			}

			std::string word(key.substr(begin, end - begin));
			const auto sameWord = [&](const std::string_view initials)
			{
				return std::ranges::equal(word, initials, [&](const char a, const char b) { return toLower(a) == toLower(b); });
			};
			if (const auto known = std::ranges::find_if(kInitials, sameWord); known != kInitials.end())
			{
				word = *known;
			}
			else if (word == "Ms")
			{
				word = "(ms)";
			}
			else
			{
				std::ranges::transform(word, word.begin(), toLower);
				if (begin == 0)
				{
					word[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(word[0])));
				}
			}
			label += (label.empty() ? "" : " ") + word;
			begin = end;
		}
		return label;
	}
} // namespace aether::editor
