#include "PakWriter.hpp"

#include "AssetPipeline.hpp"
#include "AssetProcessor.hpp"
#include "BakeOutputs.hpp"
#include "CookCache.hpp"
#include "PakLog.hpp"
#include "PakManifest.hpp"
#include "TextureUsage.hpp"
#include "ThreadPool.hpp"
#include "UnusedAssets.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <optional>
#include <set>
#include <sstream>
#include <system_error>
#include <unordered_map>

#include <PakFormat.hpp>

namespace aether::assetpipeline
{
	namespace fs = std::filesystem;

	namespace
	{
		// PakEntry::pathOffset is 32-bit; beyond this the pak index cannot address its path table.
		constexpr uint64_t kMaxPathDataSize = 0xFFFFFFFFu;

		bool IsExcludedProjectDirectory(const fs::path& rel)
		{
			const auto it = rel.begin();
			if (it == rel.end())
			{
				return false;
			}
			const std::string first = it->generic_string();
			// ".aether" is the editor's own corner of a project: the launcher thumbnail and
			// crash-recovery autosaves. Packing it shipped several megabytes of dead weight
			// AND put snapshots of the developer's in-progress scenes in the players' build.
			return first == "Builds" || first == "artifacts" || first == "playtest" || first == "scripts" || first == "tests" || first == "tools" || (first.starts_with('.') && first != ".project");
		}

		bool IsExcludedProjectFile(const fs::path& rel)
		{
			auto it = rel.begin();
			if (it == rel.end())
			{
				return false;
			}
			const std::string first = it->generic_string();
			++it;
			if (it == rel.end())
			{
				// Files for whoever makes the game. ".mcp.json" even names folders on their machine.
				return first.starts_with('.') || rel.extension() == ".md" || rel.extension() == ".slnx" || rel.extension() == ".sln";
			}
			const std::string second = it->generic_string();
			return first == ".project" && second == "publish.toml";
		}

		std::string ApplyPrefix(std::string_view prefix, const fs::path& rel)
		{
			std::string relStr = PathUtf8(rel);
			std::string p(prefix);
			while (!p.empty() && p.back() == '/')
			{
				p.pop_back();
			}
			if (p.empty())
			{
				return relStr;
			}
			return p + "/" + relStr;
		}

		// The game trusts a packed .scene.bin / .prefab.bin over its TOML, and a pak has no file times to
		// tell it which is newer, so a cook older than its source must not ship. Web reads the TOML only.
		bool IsUnusedCookedScene(const fs::path& path, bool web)
		{
			const std::string name = PathUtf8(path.filename());
			if (!name.ends_with(".scene.bin") && !name.ends_with(".prefab.bin"))
			{
				return false;
			}
			auto source = path;
			source.replace_extension(".toml");
			std::error_code ec;
			const auto sourceTime = fs::last_write_time(source, ec);
			return !ec && (web || sourceTime > fs::last_write_time(path));
		}

		constexpr std::size_t kMaxListedFailures = 5;
	} // namespace

	void PakWriter::AddFile(std::string virtualPath, const fs::path& diskPath, const fs::path& sourceDir)
	{
		const ManifestEntry stamp{fs::last_write_time(diskPath).time_since_epoch().count(), fs::file_size(diskPath)};
		m_files.push_back({std::move(virtualPath), diskPath, sourceDir, stamp});
	}

	void PakWriter::AddDirectory(const fs::path& sourceDir, const fs::path& outPath)
	{
		m_sourceDir = sourceDir;
		const bool web = m_target != "desktop";

		std::error_code ec;
		const std::string ownPak = outPath.empty() ? std::string{} : PathUtf8(fs::relative(outPath, sourceDir, ec));

		std::vector<fs::path> files;
		std::set<fs::path> modelBuffers;
		for (fs::recursive_directory_iterator it(sourceDir), end; it != end; ++it)
		{
			const auto& entry = *it;
			const auto rel = entry.path().lexically_relative(sourceDir);
			if (entry.is_directory() && IsExcludedProjectDirectory(rel))
			{
				it.disable_recursion_pending();
				continue;
			}
			if (!entry.is_regular_file() || IsExcludedProjectFile(rel) || rel.generic_string() == "ProjectSettings.toml" || rel.extension() == ".slang" || rel.extension() == ".uid")
			{
				continue;
			}
			if (!ownPak.empty())
			{
				const std::string vpath = PathUtf8(rel);
				if (vpath == ownPak || vpath == ownPak + ".manifest" || vpath == ownPak + ".log" || vpath == ownPak + ".tmp")
				{
					continue;
				}
			}
			if (IsModelSource(entry.path()))
			{
				for (const auto& dependency: MeshProcessor::CollectExternalSourceFiles(entry.path()))
				{
					if (LowerExtension(dependency) == ".bin")
					{
						modelBuffers.insert(dependency);
					}
				}
				if (HasCurrentModelBake(entry.path(), sourceDir))
				{
					continue; // Source, settings, dependencies and ALL output bytes verified.
				}
			}
			files.push_back(entry.path());
		}

		for (const auto& path: files)
		{
			// A glTF's buffers are already inside its cooked mesh and clips.
			if (modelBuffers.contains(path.lexically_normal()) || IsUnusedCookedScene(path, web))
			{
				continue;
			}
			AddFile(PathUtf8(path.lexically_relative(sourceDir)), path, sourceDir);
		}

		std::sort(m_files.begin(), m_files.end(), [](const FileRecord& a, const FileRecord& b) { return a.virtualPath < b.virtualPath; });
	}

	void PakWriter::AddDirectoryAs(const fs::path& sourceDir, std::string_view vpathPrefix)
	{
		for (fs::recursive_directory_iterator it(sourceDir), end; it != end; ++it)
		{
			const auto& entry = *it;
			if (!entry.is_regular_file())
			{
				continue;
			}

			// diagnostic artifact that must not leak into the shipped pak.
			if (entry.path().extension() != ".spv")
			{
				continue;
			}

			const auto rel = entry.path().lexically_relative(sourceDir);
			AddFile(ApplyPrefix(vpathPrefix, rel), entry.path(), sourceDir);
		}

		std::sort(m_files.begin(), m_files.end(), [](const FileRecord& a, const FileRecord& b) { return a.virtualPath < b.virtualPath; });
	}

	bool PakWriter::Write(const fs::path& outPath, std::string* error, std::string* unused) const
	{
		const auto fail = [error](std::string message)
		{
			if (error != nullptr)
			{
				*error = std::move(message);
			}
			return false;
		};
		const auto wallStart = std::chrono::steady_clock::now();
		const auto manifestPath = fs::path(outPath.string() + ".manifest");
		const auto logPath = fs::path(outPath.string() + ".log");

		const ManifestMap manifest = LoadManifest(manifestPath, m_target, m_compressionLevel);
		// Model cooking/receipts use content identity. The legacy package shortcut only
		// compares times and sizes and must not bypass those stronger checks.
		const bool hasModels = std::any_of(m_files.begin(), m_files.end(), [](const FileRecord& file)
		{
			return IsModelSource(file.diskPath) || LowerExtension(file.diskPath) == ".mesh";
		});
		if (!hasModels && IsUpToDate(outPath, manifest, m_files))
		{
			std::cout << "AssetPacker: " << outPath.filename().string() << " is up to date, skipping.\n";
			return true;
		}

		if (m_compressionLevel > 0)
		{
			std::cout << "AssetPacker: reading and compressing " << m_files.size() << " file(s) (zstd level " << m_compressionLevel << ")...\n";
		}
		else
		{
			std::cout << "AssetPacker: reading " << m_files.size() << " file(s) (compression disabled)...\n";
		}

		// Cooking stays at the level the editor cooks images at, so both share one cache. Stronger levels
		// compress the cooked data again below.
		std::optional<CookCache> cache;
		std::optional<CookCache> strongCache;
		int cookLevel = m_compressionLevel;
		if (!m_cacheRoot.empty())
		{
			cookLevel = std::min(m_compressionLevel, PackOptions{}.compressionLevel);
			cache.emplace(m_cacheRoot, m_target, cookLevel);
			if (cookLevel != m_compressionLevel)
			{
				strongCache.emplace(m_cacheRoot, m_target, m_compressionLevel);
			}
		}
		std::atomic<std::size_t> reused{0};
		const bool webTarget = m_target == "webgpu-2d-v1" || m_target == "webgpu-3d-v1";
		const auto cook = [cookLevel, webTarget, &cache, &reused](const FileRecord& file)
		{
			if (!cache || !CookCache::Covers(file.diskPath))
			{
				return ProcessFile(file.virtualPath, file.diskPath, file.sourceDir, cookLevel, webTarget);
			}
			PakFileResult result{.virtualPath = file.virtualPath};
			std::vector<std::byte> source;
			if (!ReadWholeFile(file.diskPath, source))
			{
				result.errorMsg = "cannot read '" + PathUtf8(file.diskPath) + "'";
				return result;
			}
			const std::string key = cache->Key(file.virtualPath, source);
			if (cache->Load(key, result))
			{
				++reused;
				return result;
			}
			result = ProcessBytes(std::move(source), file.virtualPath, file.diskPath, file.sourceDir, cookLevel, webTarget);
			if (result.ok)
			{
				cache->Store(key, result);
			}
			return result;
		};

		std::vector<std::future<PakFileResult>> futures;
		futures.reserve(m_files.size());
		ThreadPool pool;
		for (const auto& file: m_files)
		{
			futures.push_back(pool.submit([&cook, &file]() { return cook(file); }));
		}

		std::vector<PakFileResult> allResults;
		allResults.reserve(futures.size());
		std::string failures;
		std::size_t failed = 0;

		for (std::size_t i = 0; i < futures.size(); ++i)
		{
			PakFileResult res = futures[i].get();
			if (!res.ok && ++failed <= kMaxListedFailures)
			{
				failures += (failures.empty() ? "" : "; ") + m_files[i].virtualPath + ": " + res.errorMsg;
			}
			allResults.push_back(std::move(res));
		}
		if (failed > 0)
		{
			if (failed > kMaxListedFailures)
			{
				failures += "; and " + std::to_string(failed - kMaxListedFailures) + " more";
			}
			return fail(std::to_string(failed) + " file(s) could not be packed: " + failures);
		}

		struct PackItem
		{
			std::string virtualPath;
			std::vector<std::byte> data;
			uint32_t flags = 0;
			uint64_t rawSize = 0;
			uint64_t contentHash = 0;
			int sourcePriority = 0;
			std::string folded; // the game ignores case in paths, so "A.png" and "a.png" are one entry
		};

		std::vector<PackItem> items;
		items.reserve(allResults.size() * 2);

		for (std::size_t sourceIndex = 0; sourceIndex < allResults.size(); ++sourceIndex)
		{
			auto& res = allResults[sourceIndex];

			if (res.hasPrimary)
			{
				// Authored material overrides outrank fresh cooks, which outrank baked caches.
				const int priority = res.virtualPath == m_files[sourceIndex].virtualPath ? 0 : res.virtualPath.ends_with(".material") ? 2 : 1;
				items.push_back({res.virtualPath, std::move(res.data), res.flags, res.rawSize, res.contentHash, priority});
			}

			for (auto& extra: res.extraFiles)
			{
				if (extra.data.empty())
				{
					continue;
				}
				items.push_back({extra.virtualPath, std::move(extra.data), extra.flags, extra.rawSize, extra.contentHash, 1});
			}
		}

		for (auto& item: items)
		{
			item.folded.resize(item.virtualPath.size());
			std::ranges::transform(item.virtualPath, item.folded.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		}
		std::sort(items.begin(), items.end(), [](const PackItem& a, const PackItem& b)
		        {
			        const int order = a.folded.compare(b.folded);
			        if (order != 0)
			        {
				        return order < 0;
			        }
			        if (a.sourcePriority != b.sourcePriority)
			        {
				        return a.sourcePriority > b.sourcePriority;
			        }
			        return a.data.size() < b.data.size();
		        });
		std::size_t uniqueCount = 0;
		for (std::size_t i = 0; i < items.size(); ++i)
		{
			auto& item = items[i];
			if (uniqueCount > 0 && items[uniqueCount - 1].folded == item.folded)
			{
				const auto& winner = items[uniqueCount - 1];
				if (winner.sourcePriority == item.sourcePriority && (winner.contentHash != item.contentHash || winner.rawSize != item.rawSize))
				{
					return fail("conflicting sources for package path '" + item.virtualPath + "'" + (winner.virtualPath == item.virtualPath ? "" : ": '" + winner.virtualPath + "' differs only in upper and lower case"));
				}
				continue;
			}
			if (uniqueCount != i)
			{
				items[uniqueCount] = std::move(item);
			}
			++uniqueCount;
		}
		items.resize(uniqueCount);
		std::ranges::sort(items, {}, &PackItem::virtualPath);

		// An image cooks to a colour and a data version. Ship only the one the game reads, under the name
		// the engine falls back to: either version can be sampled either way, so an unforeseen use still works.
		std::size_t droppedCopies = 0;
		uint64_t droppedBytes = 0;
		if (!webTarget)
		{
			constexpr std::string_view kColorSuffix = ".texture";
			constexpr std::string_view kDataSuffix = ".linear.texture";
			TextureUsage usage(m_sourceDir);
			std::unordered_map<std::string_view, PackItem*> byPath;
			for (PackItem& item: items)
			{
				byPath.emplace(item.folded, &item);
				if (item.folded.ends_with(kDataSuffix))
				{
					usage.AddImage(std::string_view(item.folded).substr(0, item.folded.size() - kDataSuffix.size()));
				}
			}
			for (const PackItem& item: items)
			{
				const bool material = item.folded.ends_with(".material");
				if (!material && !item.folded.ends_with(".toml"))
				{
					continue;
				}
				std::vector<std::byte> raw;
				std::span<const std::byte> bytes = item.data;
				if ((item.flags & PAK_FLAG_ZSTD) != 0u)
				{
					raw.resize(static_cast<std::size_t>(item.rawSize));
					if (ZSTD_isError(ZSTD_decompress(raw.data(), raw.size(), item.data.data(), item.data.size())) != 0u)
					{
						return fail("cannot read back '" + item.virtualPath + "'");
					}
					bytes = raw;
				}
				if (material)
				{
					usage.AddMaterial(item.virtualPath, bytes);
				}
				else
				{
					usage.AddToml(item.virtualPath, {reinterpret_cast<const char*>(bytes.data()), bytes.size()});
				}
			}
			for (PackItem& item: items)
			{
				if (item.sourcePriority != 1 || !item.folded.ends_with(kDataSuffix))
				{
					continue;
				}
				const std::string stem = item.folded.substr(0, item.folded.size() - kDataSuffix.size());
				const auto color = byPath.find(stem + std::string(kColorSuffix));
				const auto uses = usage.Of(stem);
				if (color == byPath.end() || color->second->sourcePriority != 1 || !uses || (uses->color && uses->data))
				{
					continue;
				}
				++droppedCopies;
				droppedBytes += uses->data ? color->second->data.size() : item.data.size();
				if (uses->data)
				{
					color->second->data = std::move(item.data);
					color->second->flags = item.flags;
					color->second->rawSize = item.rawSize;
					color->second->contentHash = item.contentHash;
				}
				item.virtualPath.clear();
			}
			std::erase_if(items, [](const PackItem& item) { return item.virtualPath.empty(); });
		}

		if (strongCache)
		{
			const auto recompress = [this, &strongCache](PackItem& item)
			{
				const std::string key = strongCache->Key(item.virtualPath, item.data);
				PakFileResult result;
				if (!strongCache->Load(key, result))
				{
					std::vector<std::byte> data(static_cast<std::size_t>(item.rawSize));
					if (ZSTD_isError(ZSTD_decompress(data.data(), data.size(), item.data.data(), item.data.size())) != 0u)
					{
						return;
					}
					const ZstdCCtxPtr cctx(ZSTD_createCCtx());
					if (!CompressForPak(cctx.get(), data, m_compressionLevel) || data.size() > item.data.size())
					{
						data = std::move(item.data);
					}
					result = {.virtualPath = item.virtualPath, .data = std::move(data), .flags = item.flags, .rawSize = item.rawSize, .contentHash = item.contentHash, .ok = true};
					strongCache->Store(key, result);
				}
				item.data = std::move(result.data);
			};
			std::vector<std::future<void>> recompressed;
			ThreadPool workers; // after items, so it finishes first if a task throws
			for (PackItem& item: items)
			{
				if ((item.flags & PAK_FLAG_ZSTD) != 0u)
				{
					recompressed.push_back(workers.submit([&recompress, &item] { recompress(item); }));
				}
			}
			for (auto& task: recompressed)
			{
				task.get();
			}
		}

		std::vector<UnusedAsset> unusedAssets;
		if (std::error_code ec; fs::is_regular_file(m_sourceDir / "ProjectSettings.toml", ec))
		{
			std::vector<PackedFile> packed;
			packed.reserve(items.size());
			for (const PackItem& item: items)
			{
				packed.push_back({item.virtualPath, item.data.size()});
			}
			unusedAssets = FindUnusedAssets(m_sourceDir, packed, [&items](std::size_t index)
			{
				const PackItem& item = items[index];
				std::vector<std::byte> raw = item.data;
				if ((item.flags & PAK_FLAG_ZSTD) != 0u)
				{
					raw.resize(static_cast<std::size_t>(item.rawSize));
					if (ZSTD_isError(ZSTD_decompress(raw.data(), raw.size(), item.data.data(), item.data.size())) != 0u)
					{
						raw.clear();
					}
				}
				return raw;
			});
		}

		{
			std::ostringstream manifest;
			manifest << "format=AetherPakManifest\n";
			manifest << "target=" << m_target << "\n";
			manifest << "pakVersion=" << PAK_VERSION << "\n";
			manifest << "pipelineVersion=" << PAK_PIPELINE_VERSION << "\n";
			manifest << "sourceFileCount=" << m_files.size() << "\n";
			manifest << "entryCount=" << items.size() << "\n";

			const std::string manifestText = manifest.str();
			std::vector<std::byte> manifestData(manifestText.size());
			std::memcpy(manifestData.data(), manifestText.data(), manifestText.size());
			const uint64_t manifestHash = XXH3_64bits(manifestData.data(), manifestData.size());
			const auto position = std::lower_bound(items.begin(), items.end(), std::string_view(PAK_MANIFEST_PATH),
			        [](const PackItem& item, std::string_view path) { return item.virtualPath < path; });
			if (position != items.end() && position->virtualPath == PAK_MANIFEST_PATH)
			{
				return fail("reserved package manifest path is present in source assets");
			}
			items.insert(position, PackItem{PAK_MANIFEST_PATH, std::move(manifestData), 0, static_cast<uint64_t>(manifestText.size()), manifestHash});
		}

		std::vector<std::byte> pathData;
		uint64_t assetDataSize = 0;
		uint64_t sharedBytes = 0;
		std::vector<const PackItem*> stored; // in file order, without the copies
		std::unordered_multimap<uint64_t, std::size_t> storedByHash; // content hash -> index into items and entries
		std::vector<PakEntry> entries;
		std::vector<LogEntry> logEntries;
		entries.reserve(items.size());
		logEntries.reserve(items.size());

		auto PushPathString = [&](std::string_view s)
		{
			const auto* const p = reinterpret_cast<const std::byte*>(s.data());
			pathData.insert(pathData.end(), p, p + s.size());
			pathData.push_back(std::byte{0});
		};

		uint64_t totalRawBytes = 0;

		for (const auto& item: items)
		{
			totalRawBytes += item.rawSize;
			const uint64_t onDisk = static_cast<uint64_t>(item.data.size());

			PakEntry entry;
			if (pathData.size() > kMaxPathDataSize)
			{
				return fail("path data exceeds 4 GiB (too many entries)");
			}
			entry.pathOffset = static_cast<uint32_t>(pathData.size());
			entry.pathLen = static_cast<uint32_t>(item.virtualPath.size());
			entry.flags = item.flags;
			entry.dataOffset = assetDataSize;
			entry.dataSize = onDisk;
			entry.contentHash = item.contentHash;

			const auto [first, last] = storedByHash.equal_range(item.contentHash);
			const auto twin = std::find_if(first, last, [&](const auto& candidate)
			{
				const PackItem& other = items[candidate.second];
				return other.flags == item.flags && other.data == item.data;
			});
			if (twin != last)
			{
				entry.dataOffset = entries[twin->second].dataOffset;
				sharedBytes += onDisk;
			}
			else
			{
				storedByHash.emplace(item.contentHash, entries.size());
				stored.push_back(&item);
				assetDataSize += onDisk;
			}
			entries.push_back(entry);

			logEntries.push_back({item.virtualPath, item.rawSize, onDisk, item.contentHash, item.flags});

			PushPathString(item.virtualPath);

			const bool compressed = (item.flags & PAK_FLAG_ZSTD) != 0;
			std::cout << "  + " << std::left << std::setw(52) << item.virtualPath;
			if (compressed)
			{
				const double ratio = 100.0 * (1.0 - static_cast<double>(onDisk) / static_cast<double>(item.rawSize));
				std::cout << FormatSize(item.rawSize) << " -> " << FormatSize(onDisk) << "  (" << std::fixed << std::setprecision(1) << ratio << "% smaller)\n";
			}
			else
			{
				std::cout << FormatSize(item.rawSize) << "  (stored raw)\n";
			}
		}

		const uint64_t entryTableSize = sizeof(PakEntry) * entries.size();
		const uint64_t pathDataOffset = sizeof(PakHeader) + entryTableSize;
		const uint64_t assetDataOffset = pathDataOffset + static_cast<uint64_t>(pathData.size());

		XXH3_state_t* xstate = XXH3_createState();
		XXH3_64bits_reset(xstate);
		XXH3_64bits_update(xstate, entries.data(), static_cast<size_t>(entryTableSize));
		XXH3_64bits_update(xstate, pathData.data(), pathData.size());
		const uint64_t indexHash = XXH3_64bits_digest(xstate);
		XXH3_freeState(xstate);

		PakHeader header;
		header.numEntries = static_cast<uint32_t>(entries.size());
		header.pathDataOffset = pathDataOffset;
		header.pathDataSize = static_cast<uint64_t>(pathData.size());
		header.assetDataOffset = assetDataOffset;
		header.assetDataSize = assetDataSize;
		header.indexHash = indexHash;

		if (outPath.has_parent_path())
		{
			fs::create_directories(outPath.parent_path());
		}

		const auto wallEnd = std::chrono::steady_clock::now();
		const double elapsedSecs = std::chrono::duration<double>(wallEnd - wallStart).count();

		const uint64_t pakBytes = sizeof(PakHeader) + static_cast<uint64_t>(entryTableSize) + static_cast<uint64_t>(pathData.size()) + assetDataSize;

		const fs::path tmpPath = outPath.string() + ".tmp";

		std::cout << "AssetPacker: writing " << outPath.generic_string() << "...\n";

		{
			std::ofstream out(tmpPath, std::ios::binary);
			if (!out)
			{
				return fail("cannot create output file " + PathUtf8(tmpPath));
			}

			out.write(reinterpret_cast<const char*>(&header), sizeof(header));
			out.write(reinterpret_cast<const char*>(entries.data()), static_cast<std::streamsize>(entryTableSize));
			out.write(reinterpret_cast<const char*>(pathData.data()), static_cast<std::streamsize>(pathData.size()));
			for (const PackItem* item: stored)
			{
				out.write(reinterpret_cast<const char*>(item->data.data()), static_cast<std::streamsize>(item->data.size()));
			}

			out.flush();
			if (!out)
			{
				out.close();
				std::error_code ec;
				fs::remove(tmpPath, ec);
				return fail("write error on " + PathUtf8(tmpPath));
			}
		}

		std::error_code ec;
		fs::rename(tmpPath, outPath, ec);
		if (ec)
		{
			const std::string reason = ec.message();
			fs::remove(tmpPath, ec);
			return fail("cannot replace " + PathUtf8(outPath) + ": " + reason);
		}

		if (cache)
		{
			cache->RemoveUnused();
		}
		if (strongCache)
		{
			strongCache->RemoveUnused();
		}
		SaveManifest(manifestPath, m_files, m_target, m_compressionLevel);
		SaveLog(logPath, m_sourceDir, outPath, m_compressionLevel, logEntries, totalRawBytes, pakBytes, elapsedSecs, DescribeUnusedAssets(unusedAssets, unusedAssets.size()));
		constexpr std::size_t kMostListed = 20;
		const std::string unusedSummary = DescribeUnusedAssets(unusedAssets, kMostListed);
		if (unused != nullptr)
		{
			*unused = unusedSummary;
		}

		const double savings = totalRawBytes > 0 ? 100.0 * (1.0 - static_cast<double>(pakBytes) / static_cast<double>(totalRawBytes)) : 0.0;

		std::cout << "AssetPacker: done.\n";
		std::cout << "  Entries:  " << entries.size() << "\n";
		std::cout << "  Raw size: " << FormatSize(totalRawBytes) << "\n";
		std::cout << "  Pak size: " << FormatSize(pakBytes);
		if (totalRawBytes > 0)
		{
			std::cout << "  (" << std::fixed << std::setprecision(1) << savings << "% smaller)";
		}
		std::cout << "\n";
		if (sharedBytes > 0)
		{
			std::cout << "  Shared:   " << FormatSize(sharedBytes) << " of repeated data stored once\n";
		}
		if (droppedCopies > 0)
		{
			std::cout << "  Left out: " << FormatSize(droppedBytes) << " in " << droppedCopies << " image version(s) the game does not read\n";
		}
		if (reused > 0)
		{
			std::cout << "  Reused:   " << reused << " image(s) cooked earlier\n";
		}
		std::cout << "  Time:     " << FormatDuration(elapsedSecs) << "\n";
		std::cout << "  Log:      " << logPath.generic_string() << "\n";
		if (!unusedSummary.empty())
		{
			std::cout << "\n" << unusedSummary;
		}

		return true;
	}
} // namespace aether::assetpipeline
