#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "PakFormat.hpp"
#include "PakManifest.hpp"

namespace aether::assetpipeline
{
	namespace fs = std::filesystem;

	class PakWriter
	{
	public:
		// cacheRoot, when given, is the project that keeps cooked images between packs.
		explicit PakWriter(int compressionLevel = 3, std::string target = "desktop", fs::path cacheRoot = {})
		      : m_compressionLevel(compressionLevel), m_target(std::move(target)), m_cacheRoot(std::move(cacheRoot))
		{
		}

		// outPath, when it lies inside sourceDir, keeps the pak from packing its own previous output.
		void AddDirectory(const fs::path& sourceDir, const fs::path& outPath = {});

		// ship (no project-layout exclusion rules apply otherwise).
		void AddDirectoryAs(const fs::path& sourceDir, std::string_view vpathPrefix);

		// On failure the previous pak is untouched and `error`, when given, says which files and why.
		// `unused`, when given, lists what the game seems not to use. An up-to-date pak leaves it empty.
		bool Write(const fs::path& outPath, std::string* error = nullptr, std::string* unused = nullptr) const;

		std::size_t FileCount() const
		{
			return m_files.size();
		}

		struct FileRecord
		{
			std::string virtualPath;
			fs::path diskPath;
			fs::path sourceDir;
			ManifestEntry stamp; // taken before the file is read, so an edit during a pack repacks next time
		};

	private:
		void AddFile(std::string virtualPath, const fs::path& diskPath, const fs::path& sourceDir);

		std::vector<FileRecord> m_files;
		fs::path m_sourceDir;
		int m_compressionLevel;
		std::string m_target;
		fs::path m_cacheRoot;
	};
} // namespace aether::assetpipeline
