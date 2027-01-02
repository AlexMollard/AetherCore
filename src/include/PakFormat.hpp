#pragma once

#include <cstdint>

// On-disk structures for the .pak binary format.

inline constexpr uint32_t PAK_VERSION = 2;
inline constexpr uint32_t PAK_FLAG_ZSTD = 1u << 0;
inline constexpr uint32_t PAK_PIPELINE_VERSION = 10;
inline constexpr const char* PAK_MANIFEST_PATH = "__aetherpak/manifest.txt";

// A patch sits beside the pak it updates, "project.patch.pak" beside "project.pak". It holds the
// files that changed, and an entry without data for each one that is gone.
inline constexpr const char* PAK_PATCH_EXTENSION = ".patch.pak";
inline constexpr uint32_t PAK_HEADER_FLAG_PATCH = 1u << 0;
inline constexpr uint32_t PAK_FLAG_REMOVED = 1u << 1; // only in a patch

// Shared writer/reader admission contract. Excessively compressible assets are
// stored raw, preserving the runtime's defense against hostile declared sizes.
inline constexpr uint64_t kPakMaxCompressionRatio = 256;
inline constexpr uint64_t kPakMaxDecompressedBytes = 4ull * 1024ull * 1024ull * 1024ull;

[[nodiscard]] inline constexpr bool IsPakCompressedSizeAllowed(uint64_t rawSize, uint64_t storedSize)
{
	return storedSize != 0 && rawSize <= kPakMaxDecompressedBytes
	        && storedSize >= rawSize / kPakMaxCompressionRatio + (rawSize % kPakMaxCompressionRatio != 0 ? 1 : 0);
}

#pragma pack(push, 1)

struct PakHeader
{
	char magic[4] = {'A', 'E', 'P', 'K'};
	uint32_t version = PAK_VERSION;
	uint32_t numEntries = 0;
	uint32_t flags = 0; // PAK_HEADER_FLAG_*
	uint64_t pathDataOffset = 0;
	uint64_t pathDataSize = 0;
	uint64_t assetDataOffset = 0;
	uint64_t assetDataSize = 0;
	uint64_t indexHash = 0;
	uint64_t patchedIndexHash = 0; // in a patch, the indexHash of the pak it updates; else 0
};

static_assert(sizeof(PakHeader) == 64);

struct PakEntry
{
	uint32_t pathOffset = 0;
	uint32_t pathLen = 0;
	uint32_t flags = 0;
	uint32_t _pad = 0; // reserved, must be 0
	uint64_t dataOffset = 0;
	uint64_t dataSize = 0; // bytes on disk (compressed size when PAK_FLAG_ZSTD is set)
	uint64_t contentHash = 0;
};

static_assert(sizeof(PakEntry) == 40);

#pragma pack(pop)
