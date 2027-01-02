#pragma once

#include "MaterialProcessor.hpp"
#include "MeshProcessor.hpp"
#include "PipelineUtils.hpp"
#include "SpirvProcessor.hpp"
#include "TextureProcessor.hpp"
#include "WebAssetFormat.hpp"
#include "PakFormat.hpp"

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#define XXH_INLINE_ALL
#include <xxhash.h>
#include <zstd.h>

namespace aether::assetpipeline
{
	namespace fs = std::filesystem;

	inline constexpr std::size_t kMinCompressSize = 64;

	struct ZstdCCtxDeleter
	{
		void operator()(ZSTD_CCtx* ctx) const
		{
			ZSTD_freeCCtx(ctx);
		}
	};

	using ZstdCCtxPtr = std::unique_ptr<ZSTD_CCtx, ZstdCCtxDeleter>;

	inline bool IsAlreadyCompressed(const fs::path& path)
	{
		const std::string lower = LowerExtension(path);

		static constexpr std::string_view kSkip[] = {
		        ".jpg",
		        ".jpeg",
		        ".png",
		        ".ktx",
		        ".ktx2",
		        ".basis",
		        ".ogg",
		        ".mp3",
		        ".opus",
		        ".flac",
		        ".aac",
		        ".zip",
		        ".gz",
		        ".br",
		        ".zst",
		};
		for (const auto& s: kSkip)
		{
			if (lower == s)
			{
				return true;
			}
		}
		return false;
	}

	struct PakFileData
	{
		std::string virtualPath;
		std::vector<std::byte> data;
		uint32_t flags = 0;
		uint64_t rawSize = 0;
		uint64_t contentHash = 0;
	};

	struct ProcessAssetResult
	{
		std::vector<std::byte> data;
		std::string outExt;
		std::vector<PakFileData> extraFiles;
		bool skipSource = false;
		std::string error;
	};

	inline ProcessAssetResult ProcessAsset(const std::vector<std::byte>& raw, const fs::path& diskPath, const std::string& virtualPath, const fs::path& sourceDir, bool webTarget = false, const std::atomic_bool* cancel = nullptr)
	{
		const std::string ext = LowerExtension(diskPath);

		if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp" || ext == ".webp")
		{
			if (webTarget)
			{
				auto d = TextureProcessor::ToRGBA8(raw);
				if (!d.empty()) { return {std::move(d), ".texture", {}}; }
			}
			else
			{
				auto color = TextureProcessor::ToDDS(raw, diskPath, true, TextureProcessor::BC7Quality::Normal, cancel);
				auto linear = TextureProcessor::ToDDS(raw, diskPath, false, TextureProcessor::BC7Quality::Normal, cancel);
				if (!color.empty() && !linear.empty())
				{
					auto variant = Utf8Path(virtualPath);
					variant.replace_extension(".linear.texture");
					return {std::move(color), ".texture", {{PathUtf8(variant), std::move(linear)}}};
				}
			}
			if (webTarget)
			{
				return {.error = "WEB_ASSET_TEXTURE: invalid image or unsupported texture extent"};
			}
			return {.error = ext == ".webp" ? "WebP images are not supported; convert it to PNG" : "the image is damaged or in a format that is not supported"};
		}
		if (webTarget && (ext == ".dds" || ext == ".texture" || ext == ".ktx" || ext == ".ktx2"))
		{
			WebTextureHeader header;
			if (!ReadWebTextureHeader(raw, header))
			{
				return {.error = "WEB_ASSET_FORMAT: desktop/compressed texture offered to webgpu-2d-v1"};
			}
		}

		if (ext == ".toml")
		{
			// Two material source forms:
			// - <name>.material/properties.toml (the original directory form - cannot coexist on
			//   disk with the baked <name>.material FILE of the same name, so it only works for
			//   materials the bake never generates);
			// - <name>.material.override.toml (a FILE next to the baked ones - publishes under
			//   the same materials/<name>.material virtual path, which is what makes an override
			//   of an AUTO-GENERATED material possible at all).
			const std::string filename = diskPath.filename().string();
			constexpr std::string_view kOverrideSuffix = ".override.toml";
			const bool isMaterialOverride = filename.size() > kOverrideSuffix.size() && filename.substr(filename.size() - kOverrideSuffix.size()) == kOverrideSuffix;
			if (diskPath.filename() == "properties.toml" || isMaterialOverride)
			{
				std::string error;
				auto d = MaterialProcessor::Process(raw, diskPath, sourceDir, &error);
				if (!d.empty())
				{
					return {std::move(d), ".material", {}};
				}
				return {.error = std::move(error)};
			}
			return {};
		}

		if (ext == ".spv")
		{
			auto d = SpirvProcessor::Strip(raw);
			return {std::move(d), {}, {}};
		}

		if (IsModelSource(diskPath))
		{
			auto meshResult = MeshProcessor::Process(raw, diskPath, virtualPath, sourceDir);
			if (!meshResult.error.empty())
				return {.error = meshResult.error};

			const std::string stem = Stem(diskPath);
			const std::string dir = Utf8Path(virtualPath).parent_path().generic_string();

			std::vector<PakFileData> extraFiles;

			if (!meshResult.skelData.empty())
			{
				const std::string skelPath = dir.empty() ? (stem + ".skel") : (dir + "/" + stem + ".skel");
				extraFiles.push_back({skelPath, std::move(meshResult.skelData)});
			}
			if (!meshResult.animsetData.empty())
			{
				const std::string animsetPath = dir.empty() ? (stem + ".animset") : (dir + "/" + stem + ".animset");
				extraFiles.push_back({animsetPath, std::move(meshResult.animsetData)});
			}
			for (auto& [fileName, animData]: meshResult.animFiles)
			{
				if (!animData.empty())
				{
					extraFiles.push_back({"animations/" + fileName, std::move(animData)});
				}
			}
			for (auto& [matVfsPath, matData]: meshResult.materialFiles)
			{
				if (!matData.empty())
				{
					extraFiles.push_back({matVfsPath, std::move(matData)});
				}
			}
			for (const auto& [texturePath, imageData]: meshResult.textureFiles)
			{
				auto cooked = ProcessAsset(imageData, Utf8Path(texturePath), texturePath, sourceDir, webTarget);
				if (!cooked.error.empty())
				{
					return {.error = texturePath + ": " + cooked.error};
				}
				extraFiles.push_back({PathUtf8(Utf8Path(texturePath).replace_extension(cooked.outExt)), std::move(cooked.data)});
				std::ranges::move(cooked.extraFiles, std::back_inserter(extraFiles));
			}

			if (!meshResult.meshData.empty())
			{
				return {std::move(meshResult.meshData), ".mesh", std::move(extraFiles)};
			}

			return {{}, {}, std::move(extraFiles), /*skipSource=*/true};
		}

		return {};
	}

	struct PakFileResult
	{
		std::string virtualPath;
		std::vector<std::byte> data;
		uint32_t flags = 0;
		uint64_t rawSize = 0;
		uint64_t contentHash = 0;
		bool ok = false;
		bool hasPrimary = true;
		std::string errorMsg;
		std::vector<PakFileData> extraFiles;
	};

	// Replaces data with a zstd frame when that is smaller. Readers reject frames past kPakMaxCompressionRatio,
	// so near-constant assets are padded up to the limit with a skippable frame instead of being stored raw.
	inline bool CompressForPak(ZSTD_CCtx* cctx, std::vector<std::byte>& data, int compressionLevel)
	{
		const std::size_t rawSize = data.size();
		std::vector<std::byte> compressed(ZSTD_compressBound(rawSize));
		const std::size_t frameSize = ZSTD_compressCCtx(cctx, compressed.data(), compressed.size(), data.data(), rawSize, compressionLevel);
		if (ZSTD_isError(frameSize) != 0u || frameSize >= rawSize)
		{
			return false;
		}
		compressed.resize(frameSize);
		if (!IsPakCompressedSizeAllowed(rawSize, frameSize))
		{
			const std::size_t minimum = rawSize / kPakMaxCompressionRatio + 1;
			if (frameSize >= minimum || rawSize > kPakMaxDecompressedBytes)
			{
				return false;
			}
			const std::uint32_t skippable[2] = {ZSTD_MAGIC_SKIPPABLE_START, static_cast<std::uint32_t>(minimum - frameSize)};
			compressed.resize(frameSize + sizeof(skippable) + skippable[1]);
			std::memcpy(compressed.data() + frameSize, skippable, sizeof(skippable));
			if (compressed.size() >= rawSize)
			{
				return false;
			}
		}
		data = std::move(compressed);
		return true;
	}

	// Setting cancel, when given, makes an image being cooked fail soon after.
	inline PakFileResult ProcessBytes(std::vector<std::byte> rawData, const std::string& virtualPath, const fs::path& diskPath, const fs::path& sourceDir, int compressionLevel, bool webTarget = false, const std::atomic_bool* cancel = nullptr)
	{
		PakFileResult result;
		result.virtualPath = virtualPath;
		result.rawSize = static_cast<uint64_t>(rawData.size());

		const ZstdCCtxPtr cctx((compressionLevel > 0) ? ZSTD_createCCtx() : nullptr);

		auto procResult = ProcessAsset(rawData, diskPath, virtualPath, sourceDir, webTarget, cancel);
		if (!procResult.error.empty())
		{
			result.errorMsg = procResult.error;
			return result;
		}

		if (procResult.skipSource)
		{
			result.hasPrimary = false;
			result.ok = true;

			for (auto& extra: procResult.extraFiles)
			{
				if (extra.data.empty())
				{
					continue;
				}
				extra.contentHash = XXH3_64bits(extra.data.data(), extra.data.size());
				extra.rawSize = static_cast<uint64_t>(extra.data.size());
				if (compressionLevel > 0 && extra.rawSize >= kMinCompressSize)
				{
					if (CompressForPak(cctx.get(), extra.data, compressionLevel))
					{
						extra.flags |= PAK_FLAG_ZSTD;
					}
				}
				result.extraFiles.push_back(std::move(extra));
			}

			result.rawSize = 0;
			result.contentHash = 0;
			return result;
		}

		if (!procResult.data.empty())
		{
			rawData = std::move(procResult.data);
			if (!procResult.outExt.empty())
			{
				const auto stem = PathUtf8(Utf8Path(virtualPath).stem());
				const auto parent = PathUtf8(Utf8Path(virtualPath).parent_path());
				result.virtualPath = parent.empty() ? stem + procResult.outExt : parent + "/" + stem + procResult.outExt;
			}

			if (procResult.outExt == ".material")
			{
				const std::string sourceName = diskPath.filename().string();
				constexpr std::string_view kOverrideSuffix = ".override.toml";
				if (sourceName.size() > kOverrideSuffix.size() && sourceName.substr(sourceName.size() - kOverrideSuffix.size()) == kOverrideSuffix)
				{
					// <name>.material.override.toml replaces the generated material in place:
					// publish under the exact materials/<name>.material path loaders look up.
					auto dir = Utf8Path(virtualPath).parent_path();
					result.virtualPath = (dir / sourceName.substr(0, sourceName.size() - kOverrideSuffix.size())).generic_string();
				}
				else
				{
					auto dir = Utf8Path(virtualPath).parent_path();
					const std::string dirName = dir.filename().string();
					if (dirName.size() < 9 || dirName.substr(dirName.size() - 9) != ".material")
					{
						dir += ".material";
					}
					result.virtualPath = dir.generic_string();
				}
			}
		}

		// Textures cook to BC7 blocks or raw pixels, so the source image extension says nothing about them.
		const bool skipCompression = IsAlreadyCompressed(diskPath) && procResult.outExt != ".texture";

		for (auto& extra: procResult.extraFiles)
		{
			if (extra.data.empty())
			{
				continue;
			}

			extra.contentHash = XXH3_64bits(extra.data.data(), extra.data.size());
			extra.rawSize = static_cast<uint64_t>(extra.data.size());

			if (compressionLevel > 0 && extra.rawSize >= kMinCompressSize && !skipCompression)
			{
				if (CompressForPak(cctx.get(), extra.data, compressionLevel))
				{
					extra.flags |= PAK_FLAG_ZSTD;
				}
			}

			result.extraFiles.push_back(std::move(extra));
		}

		result.contentHash = XXH3_64bits(rawData.data(), rawData.size());

		const std::size_t processedSize = rawData.size();
		result.rawSize = static_cast<uint64_t>(processedSize);

		if (compressionLevel > 0 && processedSize >= kMinCompressSize && !skipCompression && CompressForPak(cctx.get(), rawData, compressionLevel))
		{
			result.flags = PAK_FLAG_ZSTD;
		}

		result.data = std::move(rawData);
		result.ok = true;
		return result;
	}

	inline PakFileResult ProcessFile(const std::string& virtualPath, const fs::path& diskPath, const fs::path& sourceDir, int compressionLevel, bool webTarget = false)
	{
		std::vector<std::byte> rawData;
		if (!ReadWholeFile(diskPath, rawData))
		{
			return {.virtualPath = virtualPath, .errorMsg = "cannot read '" + PathUtf8(diskPath) + "'"};
		}
		return ProcessBytes(std::move(rawData), virtualPath, diskPath, sourceDir, compressionLevel, webTarget);
	}
} // namespace aether::assetpipeline
