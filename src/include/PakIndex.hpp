#pragma once

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#define XXH_INLINE_ALL
#include <xxhash.h>

#include "PakFormat.hpp"

struct PakIndex
{
	PakHeader header;
	std::vector<PakEntry> entries;
	std::vector<char> paths;

	[[nodiscard]] std::string_view Path(const PakEntry& entry) const
	{
		return {paths.data() + entry.pathOffset, entry.pathLen};
	}
};

[[nodiscard]] inline uint64_t HashPakIndex(const PakIndex& index)
{
	XXH3_state_t* state = XXH3_createState();
	XXH3_64bits_reset(state);
	XXH3_64bits_update(state, index.entries.data(), index.entries.size() * sizeof(PakEntry));
	XXH3_64bits_update(state, index.paths.data(), index.paths.size());
	const uint64_t hash = XXH3_64bits_digest(state);
	XXH3_freeState(state);
	return hash;
}

// Reads a pak's list of files. Returns what is wrong with the pak, or nothing.
[[nodiscard]] inline std::string ReadPakIndex(const std::filesystem::path& pakPath, PakIndex& index)
{
	std::ifstream pak(pakPath, std::ios::binary);
	if (!pak)
	{
		return "Cannot open pak file";
	}

	PakHeader& header = index.header;
	pak.read(reinterpret_cast<char*>(&header), sizeof(header));
	if (!pak || std::string_view(header.magic, 4) != "AEPK")
	{
		return "Invalid pak magic";
	}
	if (header.version != PAK_VERSION)
	{
		return "Unsupported pak version (" + std::to_string(header.version) + ", expected " + std::to_string(PAK_VERSION) + ")";
	}

	std::error_code sizeEc;
	const std::uintmax_t fileSize = std::filesystem::file_size(pakPath, sizeEc);
	if (sizeEc)
	{
		return "Cannot stat pak file";
	}

	constexpr uint32_t kMaxEntries = 8u * 1024u * 1024u;
	if (header.numEntries > kMaxEntries)
	{
		return "Corrupt pak index (entry count out of range)";
	}
	const uint64_t entryTableSize = static_cast<uint64_t>(header.numEntries) * sizeof(PakEntry);
	const uint64_t indexEnd = sizeof(PakHeader) + entryTableSize;
	if (indexEnd > fileSize || header.pathDataOffset != indexEnd || header.pathDataSize > fileSize - header.pathDataOffset || header.assetDataOffset != header.pathDataOffset + header.pathDataSize || header.assetDataOffset > fileSize
	        || header.assetDataSize > fileSize - header.assetDataOffset)
	{
		return "Corrupt pak index (offsets out of range)";
	}

	index.entries.resize(header.numEntries);
	pak.read(reinterpret_cast<char*>(index.entries.data()), static_cast<std::streamsize>(entryTableSize));
	index.paths.resize(static_cast<std::size_t>(header.pathDataSize));
	pak.read(index.paths.data(), static_cast<std::streamsize>(header.pathDataSize));
	if (!pak)
	{
		return "Failed to read pak index";
	}
	if (HashPakIndex(index) != header.indexHash)
	{
		return "Corrupt pak index (hash mismatch)";
	}
	for (const PakEntry& e: index.entries)
	{
		if (e.pathOffset > header.pathDataSize || e.pathLen > header.pathDataSize - e.pathOffset || e.dataOffset > header.assetDataSize || e.dataSize > header.assetDataSize - e.dataOffset)
		{
			return "Corrupt pak entry (range out of bounds)";
		}
	}
	return {};
}
