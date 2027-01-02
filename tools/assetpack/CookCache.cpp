#include "CookCache.hpp"

#include "BakeOutputs.hpp"

#include <cstdio>
#include <cstring>
#include <utility>

namespace aether::assetpipeline
{
	namespace
	{
		constexpr std::string_view kExtension = ".cook";

		template<typename T>
		void Append(ByteBuffer& out, const T* values, std::size_t count)
		{
			const auto* const bytes = reinterpret_cast<const std::byte*>(values);
			out.insert(out.end(), bytes, bytes + count * sizeof(T));
		}

		struct Reader
		{
			std::span<const std::byte> bytes;

			bool Take(void* out, std::uint64_t size)
			{
				if (size > bytes.size())
				{
					return false;
				}
				std::memcpy(out, bytes.data(), static_cast<std::size_t>(size));
				bytes = bytes.subspan(static_cast<std::size_t>(size));
				return true;
			}
		};

		struct EntryHeader
		{
			std::uint64_t pathSize = 0;
			std::uint64_t dataSize = 0;
			std::uint64_t rawSize = 0;
			std::uint64_t contentHash = 0;
			std::uint64_t flags = 0;
		};
	} // namespace

	CookCache::CookCache(fs::path projectRoot, std::string_view target, int compressionLevel)
	      : m_projectRoot(std::move(projectRoot)), m_directory(m_projectRoot / ".aether/cook-cache" / (std::string(target) + "-" + std::to_string(compressionLevel)))
	{
		// Keeps the cache out of version control whatever the project's own ignore file says.
		std::error_code ec;
		const fs::path ignore = m_projectRoot / ".aether/cook-cache/.gitignore";
		if (!fs::exists(ignore, ec))
		{
			std::string ignored;
			(void) WriteProjectFile(ignore, ByteBuffer{std::byte{'*'}, std::byte{'\n'}}, m_projectRoot, ignored);
		}
	}

	bool CookCache::Covers(const fs::path& diskPath)
	{
		const std::string ext = LowerExtension(diskPath);
		return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga" || ext == ".bmp";
	}

	std::string CookCache::Key(std::string_view virtualPath, std::span<const std::byte> source) const
	{
		const std::string identity = std::to_string(PAK_PIPELINE_VERSION) + "\n" + std::string(virtualPath) + "\n";
		XXH3_state_t* const state = XXH3_createState();
		XXH3_128bits_reset(state);
		XXH3_128bits_update(state, identity.data(), identity.size());
		XXH3_128bits_update(state, source.data(), source.size());
		const XXH128_hash_t hash = XXH3_128bits_digest(state);
		XXH3_freeState(state);
		char text[33];
		std::snprintf(text, sizeof(text), "%016llx%016llx", static_cast<unsigned long long>(hash.high64), static_cast<unsigned long long>(hash.low64));
		return text;
	}

	bool CookCache::Load(const std::string& key, PakFileResult& result)
	{
		ByteBuffer bytes;
		std::uint64_t hash = 0;
		if (!ReadWholeFile(m_directory / (key + std::string(kExtension)), bytes) || bytes.size() < sizeof(hash))
		{
			return false;
		}
		const std::size_t bodySize = bytes.size() - sizeof(hash);
		std::memcpy(&hash, bytes.data() + bodySize, sizeof(hash));
		if (XXH3_64bits(bytes.data(), bodySize) != hash)
		{
			return false;
		}

		std::vector<PakFileData> files;
		Reader reader{std::span(bytes).first(bodySize)};
		while (!reader.bytes.empty())
		{
			EntryHeader header;
			if (!reader.Take(&header, sizeof(header)) || header.pathSize > reader.bytes.size() || header.dataSize > reader.bytes.size() - header.pathSize)
			{
				return false;
			}
			PakFileData file{.flags = static_cast<std::uint32_t>(header.flags), .rawSize = header.rawSize, .contentHash = header.contentHash};
			file.virtualPath.resize(static_cast<std::size_t>(header.pathSize));
			file.data.resize(static_cast<std::size_t>(header.dataSize));
			reader.Take(file.virtualPath.data(), header.pathSize);
			reader.Take(file.data.data(), header.dataSize);
			files.push_back(std::move(file));
		}
		if (files.empty())
		{
			return false;
		}
		PakFileData& primary = files.front();
		result = {.virtualPath = std::move(primary.virtualPath), .data = std::move(primary.data), .flags = primary.flags, .rawSize = primary.rawSize, .contentHash = primary.contentHash, .ok = true};
		result.extraFiles.assign(std::make_move_iterator(files.begin() + 1), std::make_move_iterator(files.end()));
		const std::scoped_lock lock(m_mutex);
		m_used.insert(key + std::string(kExtension));
		return true;
	}

	void CookCache::Store(const std::string& key, const PakFileResult& result)
	{
		ByteBuffer bytes;
		const auto append = [&bytes](const auto& file)
		{
			const EntryHeader header{file.virtualPath.size(), file.data.size(), file.rawSize, file.contentHash, file.flags};
			Append(bytes, &header, 1);
			Append(bytes, file.virtualPath.data(), file.virtualPath.size());
			Append(bytes, file.data.data(), file.data.size());
		};
		append(result);
		for (const PakFileData& extra: result.extraFiles)
		{
			append(extra);
		}
		const std::uint64_t hash = XXH3_64bits(bytes.data(), bytes.size());
		Append(bytes, &hash, 1);

		// A cache that cannot be written only costs time on the next pack.
		const std::string name = key + std::string(kExtension);
		if (std::string ignored; WriteProjectFile(m_directory / name, bytes, m_projectRoot, ignored))
		{
			const std::scoped_lock lock(m_mutex);
			m_used.insert(name);
		}
	}

	void CookCache::RemoveUnused() const
	{
		std::error_code ec;
		std::vector<fs::path> unused;
		for (fs::directory_iterator it(m_directory, ec), end; !ec && it != end; it.increment(ec))
		{
			if (it->path().extension() == kExtension && !m_used.contains(PathUtf8(it->path().filename())))
			{
				unused.push_back(it->path());
			}
		}
		for (const fs::path& path: unused)
		{
			fs::remove(path, ec);
		}
	}
} // namespace aether::assetpipeline
