#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace aether::editor
{
	// The scenes opened lately in every project, newest first, kept as one settings string of
	// "project root|scene" pairs. '|' cannot be in a path on Windows.
	struct RecentScene
	{
		std::string root;
		std::string scene;

		bool operator==(const RecentScene&) const = default;
	};

	[[nodiscard]] inline std::vector<RecentScene> ParseRecentScenes(std::string_view text)
	{
		std::vector<std::string> parts;
		while (!text.empty())
		{
			const std::size_t end = text.find('|');
			parts.emplace_back(text.substr(0, end));
			text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
		}
		std::vector<RecentScene> scenes;
		for (std::size_t i = 0; i + 1 < parts.size(); i += 2)
		{
			scenes.push_back({std::move(parts[i]), std::move(parts[i + 1])});
		}
		return scenes;
	}

	// `text` with this scene moved to the front.
	[[nodiscard]] inline std::string RememberRecentScene(std::string_view text, RecentScene opened)
	{
		constexpr std::size_t kMost = 40;
		std::vector<RecentScene> scenes = ParseRecentScenes(text);
		std::erase(scenes, opened);
		scenes.insert(scenes.begin(), std::move(opened));
		if (scenes.size() > kMost)
		{
			scenes.resize(kMost);
		}
		std::string out;
		for (const RecentScene& entry: scenes)
		{
			out += (out.empty() ? "" : "|") + entry.root + "|" + entry.scene;
		}
		return out;
	}
} // namespace aether::editor
