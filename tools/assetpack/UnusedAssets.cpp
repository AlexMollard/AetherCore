#include "UnusedAssets.hpp"

#include "PipelineUtils.hpp"
#include "TomlStrings.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <map>
#include <optional>
#include <utility>

#include <BinaryFormats.hpp>

#include "assets/AssetCatalog.hpp"

namespace aether::assetpipeline
{
	namespace
	{
		bool HoldsNoNames(std::string_view path)
		{
			constexpr std::array<std::string_view, 21> kExtensions{".texture", ".png", ".jpg", ".jpeg", ".tga", ".bmp", ".webp", ".dds", ".ktx2", ".hdr", ".exr", ".wav", ".ogg", ".mp3", ".flac", ".ttf", ".otf", ".fontcurves", ".anim", ".skel", ".spv"};
			return std::ranges::any_of(kExtensions, [path](std::string_view extension) { return path.ends_with(extension); });
		}

		// Files the engine opens by itself, and notices that ship because a licence says so.
		bool IsExpected(std::string_view path)
		{
			if (path.starts_with("__aetherpak/") || path.starts_with(".project/") || path == "asset-catalog.toml" || path.ends_with(".spv") || path.ends_with(".wshader"))
			{
				return true;
			}
			constexpr std::array<std::string_view, 6> kNotices{"license", "licence", "ofl", "credits", "notice", "copyright"};
			return (path.ends_with(".txt") || path.ends_with(".md")) && std::ranges::any_of(kNotices, [path](std::string_view word) { return path.contains(word); });
		}

		// A folder with its slash, and a name up to its first dot: "a/hero.png" and "a/hero.linear.texture"
		// are one asset.
		// shortcut: "Material.001" and "Material.002" count as one too, fix if that hides real waste.
		std::pair<std::string_view, std::string_view> SplitName(std::string_view path)
		{
			const std::size_t slash = path.rfind('/');
			const std::size_t name = slash == std::string_view::npos ? 0 : slash + 1;
			return {path.substr(0, name), path.substr(name, path.find('.', name) - name)};
		}

		// Resolves "./" and "../". Not fs::path, which throws on the stray bytes a binary file can hold.
		std::string WithoutDots(std::string_view path)
		{
			if (!path.contains("./"))
			{
				return std::string(path);
			}
			std::string out;
			while (!path.empty())
			{
				const std::size_t length = std::min(path.find('/'), path.size() - 1) + 1;
				const std::string_view part = path.substr(0, length);
				path.remove_prefix(length);
				if (part == "../")
				{
					out.erase(SplitName(std::string_view(out).substr(0, out.empty() ? 0 : out.size() - 1)).first.size());
				}
				else if (part != "./")
				{
					out += part;
				}
			}
			return out;
		}

		class Walk
		{
		public:
			Walk(const fs::path& root, std::span<const PackedFile> files)
			      : m_root(root)
			{
				for (std::size_t i = 0; i < files.size(); ++i)
				{
					const std::string path = Folded(files[i].path);
					const auto [folder, name] = SplitName(path);
					const auto [it, added] = m_byPath.try_emplace(std::string(folder) + std::string(name), m_assets.size());
					if (added)
					{
						m_byName.emplace(name, m_assets.size());
						m_assets.emplace_back();
					}
					m_assets[it->second].files.push_back(i);
				}
			}

			void Text(std::string_view folder, std::string_view text)
			{
				constexpr std::string_view kListSeparators = ",;|=<>";
				std::size_t begin = 0;
				for (std::size_t i = 0; i <= text.size(); ++i)
				{
					if (i < text.size() && static_cast<unsigned char>(text[i]) >= ' ' && text[i] != '"' && text[i] != '`' && text[i] != 0x7f)
					{
						continue;
					}
					const std::string_view piece = text.substr(begin, i - begin);
					begin = i + 1;
					Name(folder, piece);
					if (i < text.size() && text[i] == '\0' && !piece.empty())
					{
						// In a binary file the last character can be the length of the string after this one.
						Name(folder, piece.substr(0, piece.size() - 1));
					}
					if (piece.find_first_of(kListSeparators) == std::string_view::npos)
					{
						continue;
					}
					for (std::size_t from = 0; from <= piece.size();)
					{
						const std::size_t to = std::min(piece.find_first_of(kListSeparators, from), piece.size());
						Name(folder, piece.substr(from, to - from));
						from = to + 1;
					}
				}
			}

			void Toml(std::string_view folder, std::string_view text)
			{
				try
				{
					VisitTomlStrings(text, [&](std::string_view, std::string_view value) { Text(folder, value); });
				}
				catch (const toml::parse_error&)
				{
					Text(folder, text);
				}
			}

			void Scripts()
			{
				std::error_code ec;
				for (fs::recursive_directory_iterator it(m_root / "scripts", ec), end; !ec && it != end; it.increment(ec))
				{
					const std::string name = PathUtf8(it->path().filename());
					if (std::error_code ignored; it->is_directory(ignored) && (name == "bin" || name == "obj" || name == "target" || name.starts_with('.')))
					{
						it.disable_recursion_pending();
						continue;
					}
					const std::string extension = LowerExtension(it->path());
					if (ByteBuffer bytes; (extension == ".cs" || extension == ".rs") && ReadWholeFile(it->path(), bytes))
					{
						Text({}, {reinterpret_cast<const char*>(bytes.data()), bytes.size()});
					}
				}
			}

			struct Asset
			{
				std::vector<std::size_t> files;
				bool used = false;
			};

			[[nodiscard]] const std::vector<Asset>& Assets() const
			{
				return m_assets;
			}

			[[nodiscard]] std::optional<std::size_t> Next()
			{
				if (m_pending.empty())
				{
					return std::nullopt;
				}
				const std::size_t asset = m_pending.back();
				m_pending.pop_back();
				return asset;
			}

		private:
			void Use(std::size_t asset)
			{
				if (!std::exchange(m_assets[asset].used, true))
				{
					m_pending.push_back(asset);
				}
			}

			bool UsePath(const std::string& path)
			{
				const auto it = m_byPath.find(WithoutDots(path));
				if (it == m_byPath.end())
				{
					return false;
				}
				Use(it->second);
				return true;
			}

			void Name(std::string_view folder, std::string_view raw)
			{
				while (!raw.empty() && raw.front() == ' ')
				{
					raw.remove_prefix(1);
				}
				while (!raw.empty() && raw.back() == ' ')
				{
					raw.remove_suffix(1);
				}
				constexpr std::size_t kLongestPath = 1024;
				if (raw.empty() || raw.size() > kLongestPath)
				{
					return;
				}
				std::string text;
				if (raw.starts_with("uid://"))
				{
					if (!m_catalog)
					{
						auto loaded = AssetCatalog::Load(m_root);
						m_catalog = loaded ? std::move(*loaded) : AssetCatalog{};
					}
					text = m_catalog->Resolve(raw);
				}
				text = Folded(text.empty() ? raw : std::string_view(text));
				std::ranges::replace(text, '\\', '/');
				if (const std::size_t mount = text.find("://"); mount != std::string::npos)
				{
					text.erase(0, mount + 3);
				}

				if (const std::size_t unknown = text.find_first_of("*{"); unknown != std::string::npos)
				{
					UseStartingWith(std::string_view(text).substr(0, unknown), true, text.find('/', unknown) != std::string::npos);
					return;
				}
				const auto [nameFolder, name] = SplitName(text);
				const std::string path = std::string(nameFolder) + std::string(name);
				if (!name.empty())
				{
					// Beside the file that names it, else from the project root: the order the engine tries.
					if (UsePath(std::string(folder) + path) || UsePath(path))
					{
						return;
					}
					// A scene, prefab, font or sprite goes by its bare name.
					if (const auto [first, last] = m_byName.equal_range(name); first != last)
					{
						std::for_each(first, last, [this](const auto& match) { Use(match.second); });
						return;
					}
				}
				UseStartingWith(path, false, false);
			}

			// "Level" + n, "tiles/" + name, a family of fonts: a script or the engine adds the rest.
			void UseStartingWith(std::string_view start, bool anyRest, bool inSubfolders)
			{
				const bool hasFolder = start.contains('/');
				constexpr std::size_t kShortestName = 3;
				if (!hasFolder && start.size() < kShortestName)
				{
					return;
				}
				const auto use = [&](const auto& names)
				{
					for (auto it = names.lower_bound(start); it != names.end() && it->first.starts_with(start); ++it)
					{
						const std::string_view rest = std::string_view(it->first).substr(start.size());
						const bool continues = !anyRest && start.back() != '/' && !rest.empty() && std::isalpha(static_cast<unsigned char>(rest.front())) != 0 && std::isalnum(static_cast<unsigned char>(start.back())) != 0;
						if (!continues && (inSubfolders || !rest.contains('/')))
						{
							Use(it->second);
						}
					}
				};
				hasFolder ? use(m_byPath) : use(m_byName);
			}

			fs::path m_root;
			std::optional<AssetCatalog> m_catalog;
			std::vector<Asset> m_assets;
			std::map<std::string, std::size_t, std::less<>> m_byPath;
			std::multimap<std::string, std::size_t, std::less<>> m_byName;
			std::vector<std::size_t> m_pending;
		};

		// A mesh is mostly vertices; the files it names come after them.
		std::span<const std::byte> AfterGeometry(std::span<const std::byte> bytes)
		{
			MeshHeaderDisk header;
			if (bytes.size() < sizeof(header))
			{
				return bytes;
			}
			std::memcpy(&header, bytes.data(), sizeof(header));
			const std::uint64_t geometry = sizeof(header) + std::uint64_t{header.vertexCount} * sizeof(DiskMeshVertex) + std::uint64_t{header.indexCount} * (header.indexType == 0 ? sizeof(std::uint16_t) : sizeof(std::uint32_t));
			return CheckMagic(header) && geometry <= bytes.size() ? bytes.subspan(static_cast<std::size_t>(geometry)) : bytes;
		}
	} // namespace

	std::vector<UnusedAsset> FindUnusedAssets(const fs::path& projectRoot, std::span<const PackedFile> files, const std::function<std::vector<std::byte>(std::size_t)>& read)
	{
		Walk walk(projectRoot, files);
		if (ByteBuffer settings; ReadWholeFile(projectRoot / "ProjectSettings.toml", settings))
		{
			walk.Toml({}, {reinterpret_cast<const char*>(settings.data()), settings.size()});
		}
		walk.Scripts();

		while (const auto asset = walk.Next())
		{
			for (const std::size_t file: walk.Assets()[*asset].files)
			{
				const std::string path = Folded(files[file].path);
				if (HoldsNoNames(path))
				{
					continue;
				}
				const std::vector<std::byte> bytes = read(file);
				const auto contents = path.ends_with(".mesh") ? AfterGeometry(bytes) : std::span<const std::byte>(bytes);
				const std::string_view text(reinterpret_cast<const char*>(contents.data()), contents.size());
				path.ends_with(".toml") ? walk.Toml(SplitName(path).first, text) : walk.Text(SplitName(path).first, text);
			}
		}

		std::vector<UnusedAsset> unused;
		for (const auto& asset: walk.Assets())
		{
			if (asset.used || std::ranges::any_of(asset.files, [&](std::size_t file) { return IsExpected(Folded(files[file].path)); }))
			{
				continue;
			}
			UnusedAsset& entry = unused.emplace_back();
			for (const std::size_t file: asset.files)
			{
				entry.bytes += files[file].bytes;
			}
			entry.path = files[*std::ranges::max_element(asset.files, {}, [&](std::size_t file) { return files[file].bytes; })].path;
		}
		std::ranges::stable_sort(unused, std::ranges::greater{}, &UnusedAsset::bytes);
		return unused;
	}

	std::string DescribeUnusedAssets(std::span<const UnusedAsset> unused, std::size_t most)
	{
		if (unused.empty())
		{
			return {};
		}
		std::uint64_t total = 0;
		for (const UnusedAsset& asset: unused)
		{
			total += asset.bytes;
		}
		std::ostringstream out;
		out << "Possibly unused: " << FormatSize(total) << " in " << unused.size() << " asset(s)\n";
		out << "No setting, script, scene or used asset leads to these. Check before you delete one: a\n";
		out << "script can build a name in a way this cannot see.\n";
		for (const UnusedAsset& asset: unused.first(std::min(most, unused.size())))
		{
			out << "  " << std::right << std::setw(10) << FormatSize(asset.bytes) << "  " << asset.path << "\n";
		}
		if (unused.size() > most)
		{
			out << "  ... and " << unused.size() - most << " more\n";
		}
		return out.str();
	}
} // namespace aether::assetpipeline
