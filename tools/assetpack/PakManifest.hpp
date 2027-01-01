#pragma once

#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <PakFormat.hpp>

namespace aether::assetpipeline
{
	namespace fs = std::filesystem;

	inline constexpr int kManifestVersion = 8;

	// Names everything besides the sources that decides a pak's bytes, so changing any of it repacks.
	inline std::string ManifestHeaderLine(std::string_view target, int compressionLevel)
	{
		return "# AetherPak manifest v" + std::to_string(kManifestVersion) + " pak" + std::to_string(PAK_VERSION) + " pipeline" + std::to_string(PAK_PIPELINE_VERSION) + " level" + std::to_string(compressionLevel) + " target=" + std::string(target);
	}

	struct ManifestEntry
	{
		int64_t mtime = 0;
		uint64_t size = 0;
		bool operator==(const ManifestEntry&) const = default;
	};

	using ManifestMap = std::unordered_map<std::string, ManifestEntry>;

	inline ManifestMap LoadManifest(const fs::path& manifestPath, std::string_view target, int compressionLevel)
	{
		ManifestMap map;
		std::ifstream in(manifestPath);
		std::string line;
		if (!std::getline(in, line) || line != ManifestHeaderLine(target, compressionLevel))
		{
			return map;
		}

		while (std::getline(in, line))
		{
			const auto t1 = line.find('\t');
			const auto t2 = t1 == std::string::npos ? t1 : line.find('\t', t1 + 1);
			if (t2 == std::string::npos)
			{
				continue;
			}
			ManifestEntry e;
			std::from_chars(line.data() + t1 + 1, line.data() + t2, e.mtime);
			std::from_chars(line.data() + t2 + 1, line.data() + line.size(), e.size);
			map.emplace(line.substr(0, t1), e);
		}
		return map;
	}

	template<typename FileRecord>
	inline void SaveManifest(const fs::path& manifestPath, const std::vector<FileRecord>& files, std::string_view target, int compressionLevel)
	{
		std::ofstream out(manifestPath);
		out << ManifestHeaderLine(target, compressionLevel) << "\n";
		for (const auto& file: files)
		{
			out << file.virtualPath << '\t' << file.stamp.mtime << '\t' << file.stamp.size << '\n';
		}
	}

	template<typename FileRecord>
	inline bool IsUpToDate(const fs::path& pakPath, const ManifestMap& manifest, const std::vector<FileRecord>& files)
	{
		if (!fs::exists(pakPath) || manifest.size() != files.size())
		{
			return false;
		}
		for (const auto& file: files)
		{
			const auto it = manifest.find(file.virtualPath);
			if (it == manifest.end() || it->second != file.stamp)
			{
				return false;
			}
		}
		return true;
	}
} // namespace aether::assetpipeline
