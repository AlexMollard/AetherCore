#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <PakFormat.hpp>

#include "IFileBackend.hpp"

namespace aether::io
{
	// The on-disk format is defined in include/PakFormat.hpp (shared with AssetPacker). A patch beside
	// the pak is laid over it, so the game sees one set of files.
	class PakBackend final : public IFileBackend
	{
	public:
		// (e.g. tooling that must report the mismatch rather than reject the pak).
		explicit PakBackend(std::filesystem::path pakPath, bool enforceVersion = true);

		[[nodiscard]] std::optional<uint32_t> DeclaredPipelineVersion() const
		{
			return m_declaredPipelineVersion;
		}

		[[nodiscard]] bool Exists(std::string_view relativePath) const override;
		[[nodiscard]] Expected<std::vector<std::byte>> Read(std::string_view relativePath) const override;
		[[nodiscard]] Expected<std::vector<std::byte>> ReadReserved(std::string_view relativePath, const std::function<bool(std::size_t)>& reserve) const override;
		[[nodiscard]] Expected<std::unique_ptr<std::istream>> OpenStream(std::string_view relativePath) const override;
		[[nodiscard]] Expected<std::vector<std::string>> Glob(std::string_view pattern, const FileGlobOptions& options) const override;
		[[nodiscard]] std::uint64_t ContentStamp(std::string_view relativePath) const override;
		[[nodiscard]] Expected<void> Write(std::string_view relativePath, std::span<const std::byte> data) const override;

	private:
		struct EntryInfo
		{
			uint64_t offset;
			uint64_t size; // bytes on disk (compressed size when PAK_FLAG_ZSTD is set)
			uint64_t hash;
			uint32_t flags;
			bool patched = false; // the data is in the patch
		};

		// Lookups ignore case; the keys keep the packed spelling.
		struct PathHash
		{
			using is_transparent = void;
			std::size_t operator()(std::string_view path) const;
		};

		struct PathEqual
		{
			using is_transparent = void;
			bool operator()(std::string_view a, std::string_view b) const;
		};

		using Index = std::unordered_map<std::string, EntryInfo, PathHash, PathEqual>;

		[[nodiscard]] std::string ClosestPath(std::string_view path) const;

		std::filesystem::path m_pakPath;
		uint64_t m_assetDataBase{0};
		std::filesystem::path m_patchPath;
		uint64_t m_patchDataBase{0};
		Index m_index;
		std::unordered_set<std::string, PathHash, PathEqual> m_folders;
		std::optional<uint32_t> m_declaredPipelineVersion;
	};
} // namespace aether::io
