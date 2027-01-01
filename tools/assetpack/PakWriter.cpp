#include "PakWriter.hpp"

#include "AssetProcessor.hpp"
#include "BakeOutputs.hpp"
#include "PakLog.hpp"
#include "PakManifest.hpp"
#include "ThreadPool.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <set>
#include <sstream>
#include <system_error>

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
			return first == "Builds" || first == "artifacts" || first == "scripts" || first == "tests" || first == "tools" || (first.starts_with('.') && first != ".project");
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

	bool PakWriter::Write(const fs::path& outPath, std::string* error) const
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

		std::vector<std::future<PakFileResult>> futures;
		futures.reserve(m_files.size());
		ThreadPool pool;
		for (const auto& file: m_files)
		{
			futures.push_back(pool.submit([virtualPath = file.virtualPath, diskPath = file.diskPath, sourceDir = file.sourceDir, compressionLevel = m_compressionLevel, webTarget = m_target == "webgpu-2d-v1" || m_target == "webgpu-3d-v1"]()
			        { return ProcessFile(virtualPath, diskPath, sourceDir, compressionLevel, webTarget); }));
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

		std::sort(items.begin(), items.end(), [](const PackItem& a, const PackItem& b)
		        {
			        const int order = a.virtualPath.compare(b.virtualPath);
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
			if (uniqueCount > 0 && items[uniqueCount - 1].virtualPath == item.virtualPath)
			{
				const auto& winner = items[uniqueCount - 1];
				if (winner.sourcePriority == item.sourcePriority && (winner.contentHash != item.contentHash || winner.rawSize != item.rawSize))
				{
					return fail("conflicting sources for package path '" + item.virtualPath + "'");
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
		std::vector<std::byte> assetData;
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
			entry.dataOffset = static_cast<uint64_t>(assetData.size());
			entry.dataSize = onDisk;
			entry.contentHash = item.contentHash;
			entries.push_back(entry);

			logEntries.push_back({item.virtualPath, item.rawSize, onDisk, item.contentHash, item.flags});

			PushPathString(item.virtualPath);
			assetData.insert(assetData.end(), item.data.begin(), item.data.end());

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
		header.assetDataSize = static_cast<uint64_t>(assetData.size());
		header.indexHash = indexHash;

		if (outPath.has_parent_path())
		{
			fs::create_directories(outPath.parent_path());
		}

		const auto wallEnd = std::chrono::steady_clock::now();
		const double elapsedSecs = std::chrono::duration<double>(wallEnd - wallStart).count();

		const uint64_t pakBytes = sizeof(PakHeader) + static_cast<uint64_t>(entryTableSize) + static_cast<uint64_t>(pathData.size()) + static_cast<uint64_t>(assetData.size());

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
			out.write(reinterpret_cast<const char*>(assetData.data()), static_cast<std::streamsize>(assetData.size()));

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

		SaveManifest(manifestPath, m_files, m_target, m_compressionLevel);
		SaveLog(logPath, m_sourceDir, outPath, m_compressionLevel, logEntries, totalRawBytes, pakBytes, elapsedSecs);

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
		std::cout << "  Time:     " << FormatDuration(elapsedSecs) << "\n";
		std::cout << "  Log:      " << logPath.generic_string() << "\n";

		return true;
	}
} // namespace aether::assetpipeline
