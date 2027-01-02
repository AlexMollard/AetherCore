#include "PakBackend.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <zstd.h>

#include <PakIndex.hpp>

#include "GlobMatch.hpp"
#include "PlatformPaths.hpp"
#include "utils/AetherExceptions.hpp"
#include "utils/Expected.hpp"
#include "utils/Logger.hpp"
#include "utils/StringUtils.hpp"

namespace aether::io
{
	PakBackend::PakBackend(std::filesystem::path pakPath, bool enforceVersion)
	      : m_pakPath(std::move(pakPath))
	{
		const auto readIndex = [](const std::filesystem::path& path)
		{
			PakIndex index;
			if (const std::string problem = ReadPakIndex(path, index); !problem.empty())
			{
				throw FileSystemError(problem + " in: " + path.string());
			}
			return index;
		};

		const PakIndex base = readIndex(m_pakPath);
		if ((base.header.flags & PAK_HEADER_FLAG_PATCH) != 0u)
		{
			throw FileSystemError("This pak only updates another one: " + m_pakPath.string());
		}
		m_assetDataBase = base.header.assetDataOffset;
		m_index.reserve(base.entries.size());
		for (const PakEntry& e: base.entries)
		{
			if (!m_index.emplace(base.Path(e), EntryInfo{.offset = e.dataOffset, .size = e.dataSize, .hash = e.contentHash, .flags = e.flags}).second)
			{
				throw FileSystemError("Corrupt pak index (duplicate path) in: " + m_pakPath.string());
			}
		}

		std::filesystem::path patchPath = m_pakPath;
		patchPath.replace_extension(PAK_PATCH_EXTENSION);
		if (std::error_code ec; std::filesystem::exists(patchPath, ec))
		{
			const PakIndex patch = readIndex(patchPath);
			if ((patch.header.flags & PAK_HEADER_FLAG_PATCH) == 0u)
			{
				throw FileSystemError("Not a patch: " + patchPath.string());
			}
			if (patch.header.patchedIndexHash != base.header.indexHash)
			{
				// Left behind by a full install over an updated game, or meant for another release.
				AE_ERROR(LogCategory::FileSystem, "Ignoring '{}': it updates a different release of '{}'.", PlatformPaths::PathToUtf8(patchPath), PlatformPaths::PathToUtf8(m_pakPath.filename()));
			}
			else
			{
				for (const PakEntry& e: patch.entries)
				{
					std::string path(patch.Path(e));
					m_index.erase(path); // its spelling may have changed too
					if ((e.flags & PAK_FLAG_REMOVED) == 0u)
					{
						m_index.emplace(std::move(path), EntryInfo{.offset = e.dataOffset, .size = e.dataSize, .hash = e.contentHash, .flags = e.flags, .patched = true});
					}
				}
				m_patchPath = std::move(patchPath);
				m_patchDataBase = patch.header.assetDataOffset;
				AE_INFO(LogCategory::FileSystem, "Applied '{}' ({} changes)", PlatformPaths::PathToUtf8(m_patchPath), patch.entries.size());
			}
		}

		for (const auto& [path, info]: m_index)
		{
			for (std::size_t slash = path.rfind('/'); slash != std::string::npos && slash != 0; slash = path.rfind('/', slash - 1))
			{
				if (!m_folders.emplace(path, 0, slash).second)
				{
					break; // its parents are already in
				}
			}
		}

		const auto manifest = Read(PAK_MANIFEST_PATH);
		if (!manifest.has_value())
		{
			throw FileSystemError("Pak missing " + std::string(PAK_MANIFEST_PATH) + " metadata; rebuild assets with the current AssetPacker: " + m_pakPath.string());
		}

		const std::string manifestText(reinterpret_cast<const char*>(manifest->data()), manifest->size());

		if (const auto pos = manifestText.find("pipelineVersion="); pos != std::string::npos)
		{
			std::size_t cursor = pos + std::string_view("pipelineVersion=").size();
			uint32_t value = 0;
			bool anyDigit = false;
			while (cursor < manifestText.size() && manifestText[cursor] >= '0' && manifestText[cursor] <= '9')
			{
				value = value * 10u + static_cast<uint32_t>(manifestText[cursor] - '0');
				++cursor;
				anyDigit = true;
			}
			if (anyDigit)
			{
				m_declaredPipelineVersion = value;
			}
		}

		if (enforceVersion && m_declaredPipelineVersion != PAK_PIPELINE_VERSION)
		{
			throw FileSystemError("Pak pipeline version mismatch in " + m_pakPath.string() + "; expected pipelineVersion=" + std::to_string(PAK_PIPELINE_VERSION) + ". Rebuild assets with the current AssetPacker.");
		}
	}

	bool PakBackend::Exists(std::string_view relativePath) const
	{
		return m_index.contains(relativePath) || m_folders.contains(relativePath);
	}

	Expected<std::vector<std::byte>> PakBackend::Read(std::string_view relativePath) const
	{
		return ReadReserved(relativePath, [](std::size_t) { return true; });
	}

	Expected<std::vector<std::byte>> PakBackend::ReadReserved(std::string_view relativePath, const std::function<bool(std::size_t)>& reserve) const
	{
		const auto it = m_index.find(relativePath);
		if (it == m_index.end())
		{
			std::string msg = "asset not found in pak: " + std::string(relativePath);
			if (const std::string closest = ClosestPath(relativePath); !closest.empty())
			{
				msg += ". Did you mean '" + closest + "'?";
			}
			AE_UNEXPECTED(AetherError::FileSystem(std::move(msg)));
		}

		const auto& info = it->second;

		const std::filesystem::path& file = info.patched ? m_patchPath : m_pakPath;
		std::ifstream pak(file, std::ios::binary);
		if (!pak)
		{
			AE_UNEXPECTED(AetherError::FileSystem("cannot open pak file for read: " + file.string()));
		}

		pak.seekg(static_cast<std::streamoff>((info.patched ? m_patchDataBase : m_assetDataBase) + info.offset));

		if (info.size > std::numeric_limits<std::size_t>::max() || !reserve || !reserve(static_cast<std::size_t>(info.size)))
			AE_UNEXPECTED(AetherError::FileSystem("Pak read reservation rejected: " + std::string(relativePath)));
		std::vector<std::byte> onDisk(static_cast<std::size_t>(info.size));
		pak.read(reinterpret_cast<char*>(onDisk.data()), static_cast<std::streamsize>(info.size));

		if (!pak)
		{
			AE_UNEXPECTED(AetherError::FileSystem("read error for asset: " + std::string(relativePath)));
		}

		if ((info.flags & PAK_FLAG_ZSTD) == 0u)
		{
			const uint64_t actual = XXH3_64bits(onDisk.data(), onDisk.size());
			if (actual != info.hash)
			{
				AE_UNEXPECTED(AetherError::FileSystem("hash mismatch (corrupt pak data) for asset: " + std::string(relativePath)));
			}
			return onDisk;
		}

		const unsigned long long decompSize = ZSTD_getFrameContentSize(onDisk.data(), onDisk.size());
		if (decompSize == ZSTD_CONTENTSIZE_ERROR || decompSize == ZSTD_CONTENTSIZE_UNKNOWN)
		{
			AE_UNEXPECTED(AetherError::FileSystem("corrupt zstd frame for asset: " + std::string(relativePath)));
		}

		// The declared content size is untrusted: bound it against the entry's
		// on-disk size times a generous compression ratio plus a hard cap, so a
		// corrupt or hostile frame cannot drive an unbounded allocation - an
		// uncaught bad_alloc would abort the app straight out of this
		// Expected-returning function.
		if (!IsPakCompressedSizeAllowed(decompSize, info.size))
		{
			AE_UNEXPECTED(AetherError::FileSystem("implausible decompressed size for asset: " + std::string(relativePath)));
		}
		if (decompSize > std::numeric_limits<std::size_t>::max() || !reserve(static_cast<std::size_t>(decompSize)))
			AE_UNEXPECTED(AetherError::FileSystem("Pak decompression reservation rejected: " + std::string(relativePath)));

		std::vector<std::byte> result(static_cast<std::size_t>(decompSize));
		const std::size_t written = ZSTD_decompress(result.data(), result.size(), onDisk.data(), onDisk.size());

		if (ZSTD_isError(written) != 0u)
		{
			AE_UNEXPECTED(AetherError::FileSystem(std::string("zstd decompress failed for '") + std::string(relativePath) + "': " + ZSTD_getErrorName(written)));
		}

		const uint64_t actual = XXH3_64bits(result.data(), result.size());
		if (actual != info.hash)
		{
			AE_UNEXPECTED(AetherError::FileSystem("hash mismatch (corrupt pak data) for asset: " + std::string(relativePath)));
		}

		return result;
	}

	Expected<std::unique_ptr<std::istream>> PakBackend::OpenStream(std::string_view relativePath) const
	{
		AE_TRY(bytes, Read(relativePath));
		std::string buf(reinterpret_cast<const char*>(bytes->data()), bytes->size());
		return std::make_unique<std::istringstream>(std::move(buf), std::ios::binary);
	}

	// Content hash + size from the pak index: a re-packed entry with different content
	// gets a different stamp, identical content keeps the same one.
	std::uint64_t PakBackend::ContentStamp(std::string_view relativePath) const
	{
		const auto it = m_index.find(relativePath);
		if (it == m_index.end())
		{
			return 0;
		}
		return it->second.hash ^ (it->second.size * 0x9E3779B97F4A7C15ull);
	}

	Expected<std::vector<std::string>> PakBackend::Glob(std::string_view pattern, const FileGlobOptions& options) const
	{
		const auto regexFlags = options.caseSensitive ? std::regex::ECMAScript : std::regex::ECMAScript | std::regex::icase;

		const std::regex re(GlobToRegex(pattern), regexFlags);

		std::vector<std::string> results;
		for (const auto& [path, info]: m_index)
		{
			if (std::regex_search(path, re))
			{
				results.push_back(path);
			}
		}
		std::ranges::sort(results);
		return results;
	}

	std::size_t PakBackend::PathHash::operator()(std::string_view path) const
	{
		std::uint64_t hash = 0xCBF29CE484222325ull; // FNV-1a over the lower-case path
		for (const char c: path)
		{
			hash = (hash ^ static_cast<std::uint64_t>(std::tolower(static_cast<unsigned char>(c)))) * 0x100000001B3ull;
		}
		return static_cast<std::size_t>(hash);
	}

	bool PakBackend::PathEqual::operator()(std::string_view a, std::string_view b) const
	{
		return utils::IEq(a, b);
	}

	std::string PakBackend::ClosestPath(std::string_view path) const
	{
		std::string closest;
		int bestDistance = static_cast<int>(path.size()) / 2 + 2;
		for (const auto& [candidate, info]: m_index)
		{
			// The edit distance is never less than the difference in length.
			const int lengthDifference = std::abs(static_cast<int>(candidate.size()) - static_cast<int>(path.size()));
			if (lengthDifference >= bestDistance)
			{
				continue;
			}
			if (const int distance = utils::Levenshtein(path, candidate); distance < bestDistance)
			{
				bestDistance = distance;
				closest = candidate;
			}
		}
		return closest;
	}

	Expected<void> PakBackend::Write(std::string_view, std::span<const std::byte>) const
	{
		AE_UNEXPECTED(AetherError::FileSystem("pak backends are read-only"));
	}

} // namespace aether::io
