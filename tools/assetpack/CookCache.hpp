#pragma once

#include <filesystem>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <string_view>

#include "AssetProcessor.hpp"

namespace aether::assetpipeline
{
	// Work kept between packs, so a repack only redoes what changed: cooked images, and any file compressed
	// again at a stronger level. Each entry is named after everything that decides its bytes. A damaged or
	// missing entry is simply made again.
	class CookCache
	{
	public:
		CookCache(fs::path projectRoot, std::string_view target, int compressionLevel);

		static bool Covers(const fs::path& diskPath);

		[[nodiscard]] std::string Key(std::string_view virtualPath, std::span<const std::byte> source) const;
		bool Load(const std::string& key, PakFileResult& result);
		void Store(const std::string& key, const PakFileResult& result);

		// Deletes the entries this pack did not use.
		void RemoveUnused() const;

	private:
		fs::path m_projectRoot;
		fs::path m_directory;
		std::mutex m_mutex;
		std::set<std::string> m_used;
	};
} // namespace aether::assetpipeline
