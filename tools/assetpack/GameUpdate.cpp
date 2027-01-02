#include "GameUpdate.hpp"

#include "PipelineUtils.hpp"

#include <algorithm>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <PakIndex.hpp>

namespace aether::assetpipeline
{
	namespace
	{
		constexpr std::size_t kBlockSize = std::size_t{1} << 20;

		PakIndex ReadIndex(const fs::path& path)
		{
			PakIndex index;
			if (const std::string problem = ReadPakIndex(path, index); !problem.empty())
			{
				throw std::runtime_error(problem + " in: " + PathUtf8(path));
			}
			if ((index.header.flags & PAK_HEADER_FLAG_PATCH) != 0u)
			{
				throw std::runtime_error("Expected a whole pak, not a patch: " + PathUtf8(path));
			}
			return index;
		}

		bool SameContents(const fs::path& a, const fs::path& b)
		{
			if (!fs::is_regular_file(a) || !fs::is_regular_file(b) || fs::file_size(a) != fs::file_size(b))
			{
				return false;
			}
			std::ifstream first(a, std::ios::binary);
			std::ifstream second(b, std::ios::binary);
			if (!first || !second)
			{
				throw std::runtime_error("Cannot compare " + PathUtf8(a) + " with " + PathUtf8(b));
			}
			std::vector<char> left(kBlockSize);
			std::vector<char> right(kBlockSize);
			while (first && second)
			{
				first.read(left.data(), static_cast<std::streamsize>(left.size()));
				second.read(right.data(), static_cast<std::streamsize>(right.size()));
				if (first.gcount() != second.gcount() || !std::equal(left.begin(), left.begin() + first.gcount(), right.begin()))
				{
					return false;
				}
			}
			return first.eof() && second.eof();
		}

		struct PatchCounts
		{
			std::size_t changed = 0;
			std::size_t removed = 0;
		};

		// Written even when nothing changed: it has to replace the patch of an earlier update.
		PatchCounts WritePatch(const fs::path& releasedPak, const fs::path& newPak, const fs::path& patchPath)
		{
			const PakIndex released = ReadIndex(releasedPak);
			const PakIndex current = ReadIndex(newPak);

			std::unordered_map<std::string, const PakEntry*> before;
			for (const PakEntry& entry: released.entries)
			{
				before.emplace(Folded(released.Path(entry)), &entry);
			}

			PakIndex patch;
			PatchCounts counts;
			struct Range
			{
				std::uint64_t offset;
				std::uint64_t size;
			};
			std::vector<Range> data;
			std::unordered_map<std::uint64_t, std::uint64_t> placed; // files with the same contents share their data
			const auto add = [&patch](std::string_view path, PakEntry entry)
			{
				if (patch.paths.size() > UINT32_MAX)
				{
					throw std::runtime_error("Too many changed files for one patch");
				}
				entry.pathOffset = static_cast<std::uint32_t>(patch.paths.size());
				entry.pathLen = static_cast<std::uint32_t>(path.size());
				patch.paths.insert(patch.paths.end(), path.begin(), path.end());
				patch.paths.push_back('\0');
				patch.entries.push_back(entry);
			};

			std::unordered_set<std::string> kept;
			for (const PakEntry& entry: current.entries)
			{
				const std::string_view path = current.Path(entry);
				const std::string folded = Folded(path);
				kept.insert(folded);
				if (const auto old = before.find(folded); old != before.end() && old->second->contentHash == entry.contentHash && released.Path(*old->second) == path)
				{
					continue;
				}
				PakEntry copy = entry;
				copy.dataOffset = patch.header.assetDataSize;
				if (entry.dataSize != 0) // an empty file has the same offset as the file after it
				{
					const auto [it, isNew] = placed.try_emplace(entry.dataOffset, patch.header.assetDataSize);
					copy.dataOffset = it->second;
					if (isNew)
					{
						data.push_back({entry.dataOffset, entry.dataSize});
						patch.header.assetDataSize += entry.dataSize;
					}
				}
				add(path, copy);
				counts.changed += path == PAK_MANIFEST_PATH ? 0 : 1;
			}
			for (const PakEntry& entry: released.entries)
			{
				if (!kept.contains(Folded(released.Path(entry))))
				{
					add(released.Path(entry), {.flags = PAK_FLAG_REMOVED});
					++counts.removed;
				}
			}

			patch.header.flags = PAK_HEADER_FLAG_PATCH;
			patch.header.patchedIndexHash = released.header.indexHash;
			patch.header.numEntries = static_cast<std::uint32_t>(patch.entries.size());
			patch.header.pathDataOffset = sizeof(PakHeader) + patch.entries.size() * sizeof(PakEntry);
			patch.header.pathDataSize = patch.paths.size();
			patch.header.assetDataOffset = patch.header.pathDataOffset + patch.header.pathDataSize;
			patch.header.indexHash = HashPakIndex(patch);

			std::ifstream in(newPak, std::ios::binary);
			std::ofstream out(patchPath, std::ios::binary);
			out.write(reinterpret_cast<const char*>(&patch.header), sizeof(patch.header));
			out.write(reinterpret_cast<const char*>(patch.entries.data()), static_cast<std::streamsize>(patch.entries.size() * sizeof(PakEntry)));
			out.write(patch.paths.data(), static_cast<std::streamsize>(patch.paths.size()));
			std::vector<char> block(kBlockSize);
			for (const Range& range: data)
			{
				in.seekg(static_cast<std::streamoff>(current.header.assetDataOffset + range.offset));
				for (std::uint64_t left = range.size; left > 0 && in && out;)
				{
					const auto take = static_cast<std::streamsize>(std::min<std::uint64_t>(left, block.size()));
					in.read(block.data(), take);
					out.write(block.data(), take);
					left -= static_cast<std::uint64_t>(take);
				}
			}
			out.flush();
			if (!in || !out)
			{
				throw std::runtime_error("Could not write " + PathUtf8(patchPath));
			}
			return counts;
		}

		std::vector<fs::path> FilesIn(const fs::path& package)
		{
			std::vector<fs::path> files;
			for (const auto& entry: fs::recursive_directory_iterator(package))
			{
				if (entry.is_regular_file())
				{
					files.push_back(entry.path().lexically_relative(package));
				}
			}
			std::ranges::sort(files);
			return files;
		}

		// For whoever published the game; players do not need it, and it changes every time.
		bool IsPublishReport(const fs::path& file)
		{
			return file == "publish-report.txt";
		}
	} // namespace

	GameUpdateResult MakeGameUpdate(const fs::path& newPackage, const fs::path& outputDir, std::span<const fs::path> releases)
	{
		bool started = false;
		try
		{
			if (releases.empty())
			{
				return {.message = "No released copy to update from"};
			}
			std::vector<fs::path> packages{newPackage};
			packages.insert(packages.end(), releases.begin(), releases.end());
			const std::string output = PathUtf8(fs::weakly_canonical(outputDir)) + "/";
			for (const fs::path& package: packages)
			{
				if (!fs::is_regular_file(package / "data" / "project.pak"))
				{
					return {.message = "Not a published game (it has no data/project.pak): " + PathUtf8(package)};
				}
				if (output.starts_with(PathUtf8(fs::canonical(package)) + "/"))
				{
					return {.message = "Put the update outside the game's own folder: " + PathUtf8(package)};
				}
			}
			if (fs::exists(outputDir) && (!fs::is_directory(outputDir) || !fs::is_empty(outputDir)))
			{
				return {.message = "The update needs a new or empty folder: " + PathUtf8(outputDir)};
			}

			started = true;
			std::ostringstream out;
			std::uint64_t updateBytes = 0;
			std::uint64_t gameBytes = 0;
			std::size_t looseFiles = 0;
			for (const fs::path& file: FilesIn(newPackage))
			{
				const fs::path source = newPackage / file;
				gameBytes += fs::file_size(source);
				if (IsPublishReport(file))
				{
					continue;
				}
				fs::path target = outputDir / file;
				if (LowerExtension(file) == ".pak" && fs::exists(releases.front() / file))
				{
					target.replace_extension(PAK_PATCH_EXTENSION);
					fs::create_directories(target.parent_path());
					const PatchCounts counts = WritePatch(releases.front() / file, source, target);
					out << "  " << PathUtf8(target.lexically_relative(outputDir)) << "  " << FormatSize(fs::file_size(target)) << "  (" << counts.changed << " changed or new, " << counts.removed << " removed)\n";
				}
				else if (!std::ranges::all_of(releases, [&](const fs::path& release) { return SameContents(source, release / file); }))
				{
					fs::create_directories(target.parent_path());
					fs::copy_file(source, target);
					++looseFiles;
				}
				else
				{
					continue;
				}
				updateBytes += fs::file_size(target);
			}
			if (looseFiles > 0)
			{
				out << "  " << looseFiles << " file(s) outside the paks\n";
			}
			for (const fs::path& file: FilesIn(releases.back()))
			{
				if (!fs::exists(newPackage / file) && !IsPublishReport(file))
				{
					out << "  No longer part of the game, and stays with players: " << PathUtf8(file) << "\n";
				}
			}
			return {.ok = true, .message = "Update: " + FormatSize(updateBytes) + ", against " + FormatSize(gameBytes) + " for the whole game\n" + out.str()};
		}
		catch (const std::exception& error)
		{
			if (std::error_code ec; started)
			{
				fs::remove_all(outputDir, ec); // it was new or empty
			}
			return {.message = error.what()};
		}
	}
} // namespace aether::assetpipeline
