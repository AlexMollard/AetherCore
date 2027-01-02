#include "KenneyImport.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <span>
#include <utility>
#include <unordered_set>

#include <cgltf.h>
#include <toml++/toml.hpp>

#include "BakeOutputs.hpp"
#include "FontProcessor.hpp"
#include "MeshProcessor.hpp"
#include "io/Process.hpp"

namespace aether::assetpipeline::kenney
{
	namespace fs = std::filesystem;

	// UTF-8 byte sequences for punctuation this file must either MATCH byte-for-byte against
	// already-committed prose (the em dash in CREDITS.md's "## Kenney — <Pack>" headings) or
	// wants to emit consistently with it (the box-drawing dash in PropSpawner.cs's section
	// comments). Written as raw `\x` escapes rather than the literal character: a narrow
	// string literal's encoding otherwise depends on the compiler's source/execution charset
	// (MSVC without `/utf-8` can silently re-encode a literal UTF-8 character through the
	// local ANSI code page), while a `\x` byte escape is charset-independent by definition.
	namespace
	{
		constexpr const char* kEmDash = "\xE2\x80\x94";     // U+2014 EM DASH
		constexpr const char* kBoxDash = "\xE2\x94\x80"; // U+2500 BOX DRAWINGS LIGHT HORIZONTAL

		std::string Repeat(const char* unit, int count)
		{
			std::string out;
			out.reserve(std::strlen(unit) * static_cast<std::size_t>(count));
			for (int i = 0; i < count; ++i)
			{
				out += unit;
			}
			return out;
		}

		// Git for Windows puts a GNU tar on PATH, and GNU tar cannot read zips.
		fs::path SystemTool(const std::string& name)
		{
#ifdef _WIN32
			const char* const root = std::getenv("SystemRoot");
			return fs::path(root != nullptr ? root : "C:\\Windows") / "System32" / (name + ".exe");
#else
			return name == "tar" ? "bsdtar" : name;
#endif
		}

		// A folder only one import uses, so the editor and the command line can import at once.
		struct WorkDir
		{
			fs::path path;

			explicit WorkDir(const fs::path& cacheDir)
			{
				static std::atomic<std::uint64_t> sequence{0};
				path = cacheDir / ("_work-" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) + "-" + std::to_string(sequence.fetch_add(1)));
				std::error_code ec;
				fs::create_directories(path, ec);
			}
			~WorkDir()
			{
				std::error_code ec;
				fs::remove_all(path, ec);
			}
			WorkDir(const WorkDir&) = delete;
			WorkDir& operator=(const WorkDir&) = delete;
		};

		// These names become file names and appear in C# and Markdown, so only plain ones are allowed.
		bool IsPlainName(std::string_view name)
		{
			constexpr std::string_view kPunctuation = " _-.&+()";
			const auto isEdge = [](char c) { return c == '.' || c == ' '; };
			return !name.empty() && !isEdge(name.front()) && !isEdge(name.back()) && std::ranges::all_of(name, [&](char c)
			               { return static_cast<unsigned char>(c) >= 0x80 || std::isalnum(static_cast<unsigned char>(c)) != 0 || kPunctuation.find(c) != std::string_view::npos; });
		}

		bool IsPlainFolder(std::string_view folder)
		{
			for (std::size_t slash = folder.find('/'); slash != std::string_view::npos; slash = folder.find('/'))
			{
				if (!IsPlainName(folder.substr(0, slash)))
				{
					return false;
				}
				folder.remove_prefix(slash + 1);
			}
			return IsPlainName(folder);
		}

		// True for a normalised '/' path that cannot leave the folder it is joined to.
		bool StaysInside(const std::string& path)
		{
			return !path.empty() && path.front() != '/' && path.front() != '-' && path != ".." && !path.starts_with("../") && path.find_first_of("\\:") == std::string::npos;
		}

		bool IsProject(const fs::path& root, std::string& error)
		{
			std::error_code ec;
			if (fs::is_regular_file(root / "ProjectSettings.toml", ec))
			{
				return true;
			}
			error = "'" + PathUtf8(root) + "' is not an AetherCore project (it has no ProjectSettings.toml)";
			return false;
		}

		std::string ReadFileText(const fs::path& path)
		{
			std::ifstream in(path, std::ios::binary);
			if (!in)
			{
				return {};
			}
			std::ostringstream ss;
			ss << in.rdbuf();
			return ss.str();
		}

		// Puts `from` at `to`, or accepts the file already there when it is the same one. Two packs can
		// share a name, so a different file is an error: other props may depend on it.
		bool PlaceFile(const fs::path& from, const fs::path& to, const fs::path& projectRoot, bool& alreadyPresent, std::string& error)
		{
			ByteBuffer bytes;
			if (!ReadWholeFile(from, bytes))
			{
				error = "cannot read '" + PathUtf8(from) + "'";
				return false;
			}
			std::error_code ec;
			alreadyPresent = fs::exists(to, ec);
			if (!alreadyPresent)
			{
				return WriteProjectFile(to, bytes, projectRoot, error);
			}
			ByteBuffer existing;
			if (!ReadWholeFile(to, existing) || existing != bytes)
			{
				error = "'" + PathUtf8(to) + "' already exists and is a different file - import under another name or category, or move it first";
				return false;
			}
			return true;
		}

		bool ReadProjectText(const fs::path& path, std::string& text, std::string& error)
		{
			ByteBuffer bytes;
			if (!ReadWholeFile(path, bytes))
			{
				error = "cannot read '" + PathUtf8(path) + "'";
				return false;
			}
			text.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
			return true;
		}

		bool WriteProjectText(const fs::path& path, const std::string& text, const fs::path& projectRoot, std::string& error)
		{
			const auto* const bytes = reinterpret_cast<const std::byte*>(text.data());
			return WriteProjectFile(path, ByteBuffer(bytes, bytes + text.size()), projectRoot, error);
		}

		// Gives added lines the line endings the file already uses.
		std::string MatchLineEndings(const std::string& added, const std::string& text)
		{
			if (text.find("\r\n") == std::string::npos)
			{
				return added;
			}
			std::string out;
			for (const char c: added)
			{
				if (c == '\n')
				{
					out += '\r';
				}
				out += c;
			}
			return out;
		}

		std::string ToLower(std::string s)
		{
			std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return s;
		}
	} // namespace

	// ── Manifest ────────────────────────────────────────────────────────────────────────

	std::vector<PackInfo> LoadManifest(const fs::path& manifestPath, std::string& error)
	{
		std::vector<PackInfo> packs;
		const std::string text = ReadFileText(manifestPath);
		if (text.empty())
		{
			error = "cannot read manifest '" + manifestPath.generic_string() + "'";
			return packs;
		}

		toml::table tbl;
		try
		{
			tbl = toml::parse(text);
		}
		catch (const toml::parse_error& e)
		{
			error = "TOML parse error in " + manifestPath.generic_string() + ": " + std::string(e.description());
			return packs;
		}

		const auto* const arr = tbl["pack"].as_array();
		if (arr == nullptr)
		{
			return packs; // a manifest with zero packs is valid, not an error
		}

		auto str = [](const toml::table& t, const char* key) -> std::string
		{
			const auto* const s = t[key].as_string();
			return s != nullptr ? s->get() : std::string{};
		};

		for (const auto& node: *arr)
		{
			const auto* const t = node.as_table();
			if (t == nullptr)
			{
				continue;
			}
			PackInfo pack;
			pack.slug = str(*t, "slug");
			pack.name = str(*t, "name");
			pack.version = str(*t, "version");
			pack.pageUrl = str(*t, "pageUrl");
			pack.zipUrl = str(*t, "zipUrl");
			pack.previewImageUrl = str(*t, "previewImageUrl");
			pack.modelDir = str(*t, "modelDir");
			pack.license = str(*t, "license");
			pack.licenseUrl = str(*t, "licenseUrl");
			pack.author = str(*t, "author");
			if (!pack.slug.empty() && !pack.zipUrl.empty())
			{
				packs.push_back(std::move(pack));
			}
		}
		return packs;
	}

	std::optional<PackInfo> FindPack(const std::vector<PackInfo>& packs, const std::string& slug)
	{
		const auto it = std::find_if(packs.begin(), packs.end(), [&](const PackInfo& p) { return p.slug == slug; });
		return it != packs.end() ? std::optional<PackInfo>(*it) : std::nullopt;
	}

	// ── Pack cache ──────────────────────────────────────────────────────────────────────

	CacheResult EnsurePackCached(const PackInfo& pack, const fs::path& cacheDir)
	{
		CacheResult result;
		const std::string zipName = pack.slug + "-" + pack.version + ".zip";
		if (!IsPlainName(zipName))
		{
			result.error = "pack '" + pack.slug + "' version '" + pack.version + "' cannot be used as a file name";
			return result;
		}
		std::error_code ec;
		fs::create_directories(cacheDir, ec);

		const fs::path zipPath = cacheDir / Utf8Path(zipName);
		result.zipPath = zipPath;

		if (fs::exists(zipPath, ec) && fs::file_size(zipPath, ec) > 0)
		{
			result.ok = true;
			result.wasAlreadyCached = true;
			return result;
		}

		const WorkDir work(cacheDir);
		const fs::path tmpPath = work.path / "pack.zip";
		const std::array<std::string, 11> arguments{"-sL", "--fail", "--max-time", "170", "--proto", "=https", "-o", PathUtf8(tmpPath), "--url", pack.zipUrl, "--no-progress-meter"};
		const int rc = io::RunProcessArguments(SystemTool("curl"), arguments, {}, work.path / "curl.log");
		if (rc != 0)
		{
			result.error = "curl failed (exit " + std::to_string(rc) + ") downloading " + pack.zipUrl + " - is there a network connection?";
			return result;
		}

		std::error_code sizeEc;
		const auto size = fs::file_size(tmpPath, sizeEc);
		if (sizeEc || size == 0)
		{
			result.error = "downloaded file is empty: " + pack.zipUrl;
			return result;
		}

		// curl --fail only rejects non-2xx HTTP statuses; a captive portal or a stale
		// content-hashed URL can still return 200 with an HTML error page. A local zip
		// signature check catches that before it gets cached and silently corrupts every
		// later import from this pack.
		{
			std::ifstream check(tmpPath, std::ios::binary);
			char magic[2] = {};
			check.read(magic, 2);
			if (!(magic[0] == 'P' && magic[1] == 'K'))
			{
				result.error = "downloaded file is not a zip archive (unexpected content) for " + pack.zipUrl + " - the manifest entry for '" + pack.slug + "' likely needs refreshing (see kenney_packs.toml's header comment)";
				return result;
			}
		}

		std::error_code renameEc;
		fs::rename(tmpPath, zipPath, renameEc);
		if (renameEc && !fs::exists(zipPath, ec)) // another import may have placed the same pack first
		{
			result.error = "downloaded pack but could not place it at " + zipPath.generic_string() + ": " + renameEc.message();
			return result;
		}

		result.ok = true;
		result.wasAlreadyCached = false;
		return result;
	}

	// ── Pack listing ────────────────────────────────────────────────────────────────────

	std::vector<PackEntry> ListPackModels(const fs::path& zipPath, const std::string& subDir, std::string& error, const std::vector<std::string>& extensions)
	{
		std::vector<PackEntry> entries;
		const WorkDir work(zipPath.parent_path());
		const fs::path listing = work.path / "listing.txt";
		const std::array<std::string, 2> arguments{"-tf", PathUtf8(zipPath)};
		const int rc = io::RunProcessArguments(SystemTool("tar"), arguments, {}, listing);
		if (rc != 0)
		{
			error = "tar failed (exit " + std::to_string(rc) + ") listing " + PathUtf8(zipPath) + ": " + ReadFileText(listing);
			return entries;
		}

		const std::string prefix = subDir + "/";
		std::istringstream lines(ReadFileText(listing));
		std::string line;
		while (std::getline(lines, line))
		{
			while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
			{
				line.pop_back();
			}
			if (line.empty() || line.back() == '/' || line.rfind(prefix, 0) != 0)
			{
				continue;
			}
			const std::string rest = line.substr(prefix.size());
			if (rest.find('/') != std::string::npos)
			{
				continue; // a subfolder (e.g. this pack's shared Textures/) - not a model itself
			}
			const std::string ext = ToLower(fs::path(rest).extension().generic_string());
			if (std::find(extensions.begin(), extensions.end(), ext) == extensions.end())
			{
				continue;
			}
			entries.push_back(PackEntry{.zipMemberPath = line, .fileName = rest});
		}
		std::sort(entries.begin(), entries.end(), [](const PackEntry& a, const PackEntry& b) { return a.fileName < b.fileName; });
		return entries;
	}

	// ── Extraction ──────────────────────────────────────────────────────────────────────

	namespace
	{
		// Extracts one member into a scratch directory (tar preserves the member's own
		// internal path under it, e.g. extracting "Models/GLB format/x.glb" into `scratch`
		// produces `scratch/Models/GLB format/x.glb`) and returns that path, or empty on
		// failure.
		fs::path ExtractMember(const fs::path& zipPath, const std::string& memberPath, const fs::path& scratch, std::string& error)
		{
			if (!StaysInside(memberPath) || PathUtf8(Utf8Path(memberPath).lexically_normal()) != memberPath)
			{
				error = "'" + memberPath + "' is not a path inside a pack";
				return {};
			}
			const fs::path log = scratch / "tar.log";
			const std::array<std::string, 5> arguments{"-xf", PathUtf8(zipPath), "-C", PathUtf8(scratch), memberPath};
			if (io::RunProcessArguments(SystemTool("tar"), arguments, {}, log) != 0)
			{
				error = "tar failed extracting '" + memberPath + "' from " + PathUtf8(zipPath) + ": " + ReadFileText(log);
				return {};
			}
			fs::path extracted = scratch / Utf8Path(memberPath);
			std::error_code ec;
			if (!fs::is_regular_file(extracted, ec))
			{
				error = "tar reported success but '" + memberPath + "' is not present in the extracted output";
				return {};
			}
			return extracted;
		}

		struct ParsedGlb
		{
			cgltf_data* data = nullptr;
			~ParsedGlb()
			{
				if (data != nullptr)
				{
					cgltf_free(data);
				}
			}
			ParsedGlb() = default;
			ParsedGlb(const ParsedGlb&) = delete;
			ParsedGlb& operator=(const ParsedGlb&) = delete;
		};

		bool ParseGlbFile(const fs::path& path, ParsedGlb& out, std::string& error)
		{
			const cgltf_options options{};
			const std::string pathStr = path.string();
			if (cgltf_parse_file(&options, pathStr.c_str(), &out.data) != cgltf_result_success)
			{
				error = "cgltf_parse_file failed for " + path.generic_string();
				return false;
			}
			if (cgltf_load_buffers(&options, out.data, pathStr.c_str()) != cgltf_result_success)
			{
				error = "cgltf_load_buffers failed for " + path.generic_string();
				return false;
			}
			if (cgltf_validate(out.data) != cgltf_result_success)
			{
				error = "cgltf_validate failed for " + path.generic_string();
				return false;
			}
			return true;
		}

		// Every external (non-data-URI) image this glTF's materials reference, in first-seen
		// order and de-duplicated - Kenney packs typically point every material at the same
		// one shared "colormap.png".
		std::vector<std::string> CollectImageUris(const cgltf_data& data)
		{
			std::vector<std::string> uris;
			std::unordered_set<std::string> seen;
			for (std::size_t i = 0; i < data.images_count; ++i)
			{
				const cgltf_image& img = data.images[i];
				if (img.uri == nullptr)
				{
					continue;
				}
				std::string uri(img.uri);
				uri.resize(cgltf_decode_uri(uri.data()));
				if (uri.rfind("data:", 0) == 0)
				{
					continue; // embedded base64 image - nothing external to copy
				}
				if (seen.insert(uri).second)
				{
					uris.push_back(uri);
				}
			}
			return uris;
		}

		struct AccumTransform
		{
			Vec3 translation{0.0f, 0.0f, 0.0f};
			Vec3 scale{1.0f, 1.0f, 1.0f};
		};

		void WalkNodeBounds(const cgltf_node* node, const AccumTransform& parent, bool& any, Vec3& outMin, Vec3& outMax)
		{
			AccumTransform cur;
			Vec3 localT{0.0f, 0.0f, 0.0f};
			Vec3 localS{1.0f, 1.0f, 1.0f};
			if (node->has_translation != 0)
			{
				localT = Vec3(node->translation[0], node->translation[1], node->translation[2]);
			}
			if (node->has_scale != 0)
			{
				localS = Vec3(node->scale[0], node->scale[1], node->scale[2]);
			}
			// Translation and scale only - rotation is deliberately dropped. This matches the
			// manual derivation this tool automates (see PropCatalogExtension.md's TrashCan
			// note): correct for every axis-aligned Kenney single-object export, which is what
			// this importer targets; a model authored with a rotated mesh node would need a
			// human to re-derive its collider by eye, same as it always has.
			cur.translation = parent.translation + Vec3(parent.scale.x * localT.x, parent.scale.y * localT.y, parent.scale.z * localT.z);
			cur.scale = Vec3(parent.scale.x * localS.x, parent.scale.y * localS.y, parent.scale.z * localS.z);

			if (node->mesh != nullptr)
			{
				for (std::size_t p = 0; p < node->mesh->primitives_count; ++p)
				{
					const cgltf_primitive& prim = node->mesh->primitives[p];
					for (std::size_t a = 0; a < prim.attributes_count; ++a)
					{
						if (prim.attributes[a].type != cgltf_attribute_type_position)
						{
							continue;
						}
						const cgltf_accessor* acc = prim.attributes[a].data;
						Vec3 mn(0.0f);
						Vec3 mx(0.0f);
						if (acc->has_min != 0 && acc->has_max != 0)
						{
							mn = Vec3(acc->min[0], acc->min[1], acc->min[2]);
							mx = Vec3(acc->max[0], acc->max[1], acc->max[2]);
						}
						else
						{
							// Spec requires POSITION accessors to carry min/max, but a
							// malformed export might not - fall back to reading every vertex.
							bool first = true;
							for (std::size_t v = 0; v < acc->count; ++v)
							{
								cgltf_float out3[3] = {};
								if (cgltf_accessor_read_float(acc, v, out3, 3) == 0)
								{
									continue;
								}
								const Vec3 p3(out3[0], out3[1], out3[2]);
								if (first)
								{
									mn = mx = p3;
									first = false;
								}
								else
								{
									mn = glm::min(mn, p3);
									mx = glm::max(mx, p3);
								}
							}
							if (first)
							{
								continue; // no readable vertices at all
							}
						}
						Vec3 wmn = cur.translation + Vec3(cur.scale.x * mn.x, cur.scale.y * mn.y, cur.scale.z * mn.z);
						Vec3 wmx = cur.translation + Vec3(cur.scale.x * mx.x, cur.scale.y * mx.y, cur.scale.z * mx.z);
						if (wmn.x > wmx.x)
						{
							std::swap(wmn.x, wmx.x);
						}
						if (wmn.y > wmx.y)
						{
							std::swap(wmn.y, wmx.y);
						}
						if (wmn.z > wmx.z)
						{
							std::swap(wmn.z, wmx.z);
						}
						if (!any)
						{
							outMin = wmn;
							outMax = wmx;
							any = true;
						}
						else
						{
							outMin = glm::min(outMin, wmn);
							outMax = glm::max(outMax, wmx);
						}
					}
				}
			}

			for (std::size_t c = 0; c < node->children_count; ++c)
			{
				WalkNodeBounds(node->children[c], cur, any, outMin, outMax);
			}
		}

		// Every model prop now gets a convex-hull collider built from its own baked
		// vertices at spawn time (Physics.AddConvexHullBody) - there is no primitive shape
		// to choose or fit here anymore. This walk exists purely to report the model's
		// real size to whoever is deciding a display name/mass, not to compute a collider.
		Vec3 ComputeNativeSize(const cgltf_data& data)
		{
			Vec3 mn(0.0f);
			Vec3 mx(0.0f);
			bool any = false;
			const AccumTransform identity{};

			if (data.scene != nullptr)
			{
				for (std::size_t i = 0; i < data.scene->nodes_count; ++i)
				{
					WalkNodeBounds(data.scene->nodes[i], identity, any, mn, mx);
				}
			}
			else
			{
				for (std::size_t i = 0; i < data.nodes_count; ++i)
				{
					if (data.nodes[i].parent == nullptr)
					{
						WalkNodeBounds(&data.nodes[i], identity, any, mn, mx);
					}
				}
			}

			return any ? (mx - mn) : Vec3(0.0f);
		}
	} // namespace


	namespace
	{
		// Splits on any of '-', '_', ' ' and capitalizes each non-empty segment's first
		// letter, lowercasing the rest - "machine-fortified" -> "MachineFortified",
		// "factory-kit" -> "FactoryKit". Digits pass through untouched as their own
		// effective segment boundary is already handled by the delimiter split.
		std::string PascalCaseSegments(const std::string& s)
		{
			std::string out;
			std::string segment;
			const auto flush = [&]
			{
				if (segment.empty())
				{
					return;
				}
				out += static_cast<char>(std::toupper(static_cast<unsigned char>(segment[0])));
				for (std::size_t i = 1; i < segment.size(); ++i)
				{
					out += static_cast<char>(std::tolower(static_cast<unsigned char>(segment[i])));
				}
				segment.clear();
			};
			for (const char c: s)
			{
				if (c == '-' || c == '_' || c == ' ')
				{
					flush();
				}
				else
				{
					segment += c;
				}
			}
			flush();
			return out;
		}
	} // namespace

	std::string SuggestPropName(const std::string& fileName)
	{
		return PascalCaseSegments(fs::path(fileName).stem().generic_string());
	}

	std::string SuggestDisplayName(const std::string& propName)
	{
		std::string out;
		for (std::size_t i = 0; i < propName.size(); ++i)
		{
			const char c = propName[i];
			if (i > 0 && std::isupper(static_cast<unsigned char>(c)) != 0 && std::islower(static_cast<unsigned char>(propName[i - 1])) != 0)
			{
				out += ' ';
			}
			out += c;
		}
		return out;
	}

	std::string SuggestCategory(const std::string& packSlug)
	{
		return PascalCaseSegments(packSlug);
	}


	// ── CREDITS.md ──────────────────────────────────────────────────────────────────────

	namespace
	{
		// Appends `bulletLine` under the pack's existing "## Kenney <em-dash> <name>" section
		// in CREDITS.md if one exists (inserted after that section's last `  - ` bullet), or
		// creates a new section at the end of the file otherwise. Returns {appended,
		// alreadyPresent}; never duplicates a bullet that is already present verbatim. Neither
		// is set when the file could not be read or written, and `error` says why.
		std::pair<bool, bool> AppendCreditsLine(const fs::path& creditsPath, const fs::path& projectRoot, const PackInfo& pack, const std::string& bulletLine, std::string& error)
		{
			std::string text;
			std::error_code ec;
			if (fs::exists(creditsPath, ec) && !ReadProjectText(creditsPath, text, error))
			{
				return {false, false};
			}
			if (text.find(bulletLine) != std::string::npos)
			{
				return {false, true};
			}
			if (!text.empty() && text.back() != '\n')
			{
				text += MatchLineEndings("\n", text);
			}

			// Search on name only (no version): robust to a pack bumping its version later -
			// re-finds the SAME section instead of creating a duplicate one for the new
			// version. The version is still recorded, just in the heading text created
			// below, not in what this call searches for.
			const std::string heading = "## Kenney " + std::string(kEmDash) + " " + pack.name;
			std::size_t headingPos = text.find(heading);
			while (headingPos != std::string::npos)
			{
				// "Space Kit" must not match "Space Kit Extra".
				const std::string_view rest = std::string_view(text).substr(headingPos + heading.size());
				if ((headingPos == 0 || text[headingPos - 1] == '\n') && (rest.starts_with(" (") || rest.starts_with("\r") || rest.starts_with("\n")))
				{
					break;
				}
				headingPos = text.find(heading, headingPos + 1);
			}

			if (headingPos == std::string::npos)
			{
				std::string section = "\n" + heading + (pack.version.empty() ? "" : " (v" + pack.version + ")") + "\n";
				section += "- Source: " + pack.pageUrl + "\n";
				section += "- Author: " + pack.author + "\n";
				section += "- Licence: " + pack.license + " (" + pack.licenseUrl + ")\n";
				// modelDir names one shared folder every model in the pack was copied from -
				// meaningless for a non-model pack (e.g. Input Prompts' fonts each come from
				// their own per-family folder), so it is only mentioned when set.
				section += (pack.modelDir.empty() ? std::string("- Files used:") : "- Files used (copied from `" + pack.modelDir + "/`):") + "\n";
				section += "  " + bulletLine + "\n";
				text += MatchLineEndings(section, text);
			}
			else
			{
				// Find this section's end: the next "## " heading at column 0, or EOF.
				std::size_t sectionEnd = text.find("\n## ", headingPos);
				sectionEnd = sectionEnd == std::string::npos ? text.size() : sectionEnd + 1;
				// Within the section, insert after the LAST "  - `" bullet line so the new
				// entry lands with its siblings instead of before them.
				std::size_t insertAt = std::string::npos;
				std::size_t searchFrom = headingPos;
				while (true)
				{
					const std::size_t found = text.find("\n  - ", searchFrom);
					if (found == std::string::npos || found >= sectionEnd)
					{
						break;
					}
					insertAt = found;
					searchFrom = found + 1;
				}
				if (insertAt == std::string::npos)
				{
					insertAt = sectionEnd; // no existing bullet found; append right at section end
				}
				else
				{
					insertAt = text.find('\n', insertAt + 1) + 1; // the text always ends in a newline here
				}
				text.insert(insertAt, MatchLineEndings("  " + bulletLine + "\n", text));
			}
			return {WriteProjectText(creditsPath, text, projectRoot, error), false};
		}
	} // namespace

	// ── PropSpawner.cs catalogue ────────────────────────────────────────────────────────

	namespace
	{
		std::string FormatFloat(float v)
		{
			std::ostringstream ss;
			ss.setf(std::ios::fixed);
			ss.precision(4);
			ss << v << "f";
			return ss.str();
		}


		// Bare model reference, matching the current PropDef shape exactly (Name/
		// IsSphere/Size/Mass/Color/ModelPath - no collider fields at all): PropSpawner's
		// SpawnProp builds every model prop's collider as a convex hull from the same
		// baked mesh LoadModel just read, so there is nothing for an importer to compute
		// or write here.
		std::string BuildCatalogEntry(const ImportRequest& request, const std::string& modelPathVfs)
		{
			std::string name;
			for (const char c: request.displayName)
			{
				if (c == '"' || c == '\\')
				{
					name += '\\';
				}
				name += c;
			}
			std::ostringstream ss;
			ss << "        new(\"" << name << "\", IsSphere: false, Size: 1f, Mass: " << FormatFloat(request.mass) << ", Color: default,\n";
			ss << "            ModelPath: \"" << modelPathVfs << "\"\n";
			ss << "        ),\n";
			return ss.str();
		}

		struct Initializer
		{
			std::size_t open = std::string::npos;
			std::size_t close = std::string::npos;
			std::size_t lastItem = std::string::npos; // last character of code between them
		};

		// Finds the `{ ... }` or `[ ... ]` that follows `from`, ignoring brackets in strings and comments.
		// shortcut: raw and interpolated strings with quotes inside are not understood, parse with Roslyn if a catalogue needs them.
		std::optional<Initializer> FindInitializer(const std::string& text, std::size_t from)
		{
			Initializer found;
			int depth = 0;
			bool first = true;
			for (std::size_t i = from; i < text.size(); ++i)
			{
				const char c = text[i];
				if (std::isspace(static_cast<unsigned char>(c)) != 0)
				{
					continue;
				}
				const bool lineComment = text.compare(i, 2, "//") == 0;
				if (lineComment || text.compare(i, 2, "/*") == 0)
				{
					i = lineComment ? text.find('\n', i) : text.find("*/", i + 2);
					if (i == std::string::npos)
					{
						break;
					}
					i += lineComment ? 0 : 1;
					continue;
				}
				if (c == '"' || c == '\'')
				{
					const bool verbatim = i > 0 && text[i - 1] == '@';
					for (++i; i < text.size() && text[i] != c; ++i)
					{
						i += !verbatim && text[i] == '\\' ? 1 : 0;
					}
				}
				else if (c == ';' && depth == 0)
				{
					break;
				}
				else if (c == '{' || (c == '[' && (depth > 0 || first)))
				{
					if (depth++ == 0)
					{
						found.open = i;
						first = false;
						continue;
					}
				}
				else if ((c == '}' || c == ']') && depth > 0 && --depth == 0)
				{
					found.close = i;
					return found;
				}
				first = false;
				if (depth > 0)
				{
					found.lastItem = i;
				}
			}
			return std::nullopt;
		}

		// Inserts `entryText` just before the closing "};" of `Catalog`'s array initializer,
		// under a one-time section comment this tool owns. Returns {appended, alreadyPresent}
		// keyed on the entry's own ModelPath string, so a second import of the same model is
		// a no-op instead of a duplicate catalogue row.
		std::pair<bool, bool> AppendCatalogEntry(const fs::path& catalogPath, const fs::path& projectRoot, const std::string& modelPathVfs, const std::string& entryText, std::string& error)
		{
			std::string text;
			if (!ReadProjectText(catalogPath, text, error))
			{
				return {false, false};
			}
			error = "no 'PropDef[] Catalog' in '" + PathUtf8(catalogPath) + "'";
			const std::string modelPathNeedle = "\"" + modelPathVfs + "\"";
			if (text.find(modelPathNeedle) != std::string::npos)
			{
				return {false, true};
			}

			const std::string declNeedle = "PropDef[] Catalog =";
			const std::size_t declPos = text.find(declNeedle);
			if (declPos == std::string::npos)
			{
				return {false, false};
			}
			auto items = FindInitializer(text, declPos + declNeedle.size());
			if (!items)
			{
				return {false, false};
			}
			if (items->lastItem != std::string::npos && text[items->lastItem] != ',')
			{
				text.insert(items->lastItem + 1, ",");
				++items->close;
			}

			const std::string sectionComment = "// " + Repeat(kBoxDash, 2) + " Kenney import (native, via the AssetPacker `kenney` tool / MCP / Editor Kenney Browser) " + Repeat(kBoxDash, 2);
			std::string insertion;
			if (text.find(sectionComment) == std::string::npos)
			{
				insertion += "        " + sectionComment + "\n";
			}
			insertion += entryText; // entryText already ends in ",\n" - self-terminated, no leading/trailing blank lines

			// Insert at the START of the closing brace's own line (not right before the
			// brace) so that line's original indent stays attached to "};" instead of being
			// orphaned onto a blank line above it.
			const std::size_t lineStart = text.rfind('\n', items->close) + 1;
			const bool ownLine = lineStart > items->open && text.find_first_not_of(" \t", lineStart) == items->close;
			text.insert(ownLine ? lineStart : items->close, MatchLineEndings((ownLine ? "" : "\n") + insertion, text));
			error.clear();
			return {WriteProjectText(catalogPath, text, projectRoot, error), false};
		}
	} // namespace

	// ── ImportModel ─────────────────────────────────────────────────────────────────────

	ImportResult ImportModel(const ImportRequest& request)
	{
		ImportResult result;

		if (request.category.empty() || request.propName.empty() || request.displayName.empty())
		{
			result.error = "category, propName and displayName are all required";
			return result;
		}
		if (!IsPlainFolder(request.category) || !IsPlainName(request.propName))
		{
			result.error = "category '" + request.category + "' and name '" + request.propName + "' may only use letters, digits, spaces and _-.&+()";
			return result;
		}
		if (std::ranges::any_of(request.displayName, [](char c) { return std::iscntrl(static_cast<unsigned char>(c)) != 0; }))
		{
			result.error = "the display name must be a single line";
			return result;
		}
		if (!std::isfinite(request.mass) || request.mass < 0.0f)
		{
			result.error = "mass must be zero or more";
			return result;
		}
		if (!IsModelSource(Utf8Path(request.zipMemberPath)))
		{
			result.error = "'" + request.zipMemberPath + "' is not a .glb or .gltf model";
			return result;
		}
		if (!IsProject(request.projectRoot, result.error))
		{
			return result;
		}

		const CacheResult cache = EnsurePackCached(request.pack, request.cacheDir);
		if (!cache.ok)
		{
			result.error = cache.error;
			return result;
		}

		const std::string modelRel = "assets/models/" + request.category + "/" + request.propName + ".glb";
		const fs::path modelDiskPath = request.projectRoot / Utf8Path(modelRel);
		result.modelPath = modelDiskPath;

		// Everything is extracted and checked before the project is touched.
		const WorkDir work(request.cacheDir);
		const fs::path extractedModel = ExtractMember(cache.zipPath, request.zipMemberPath, work.path, result.error);
		ParsedGlb glb;
		if (extractedModel.empty() || !ParseGlbFile(extractedModel, glb, result.error))
		{
			return result;
		}

		// Shared texture(s), extracted only if referenced and only what is referenced -
		// never the whole pack, and never overwriting a same-named texture that already
		// exists with DIFFERENT content (a silent overwrite would change the look of every
		// other already-imported model sharing that atlas).
		const fs::path zipModelParent = Utf8Path(request.zipMemberPath).parent_path();
		std::vector<std::pair<fs::path, fs::path>> textures;
		for (const std::string& uri: CollectImageUris(*glb.data))
		{
			const std::string textureRel = PathUtf8(Utf8Path("assets/models/" + request.category + "/" + uri).lexically_normal());
			if (!StaysInside(textureRel) || !textureRel.starts_with("assets/models/"))
			{
				result.error = "the model's texture path '" + uri + "' leads outside assets/models";
				return result;
			}
			const fs::path extracted = ExtractMember(cache.zipPath, PathUtf8((zipModelParent / Utf8Path(uri)).lexically_normal()), work.path, result.error);
			if (extracted.empty())
			{
				return result;
			}
			textures.emplace_back(extracted, request.projectRoot / Utf8Path(textureRel));
		}

		// Undoes this call's own files unless the import gets as far as a finished bake.
		struct Placed
		{
			std::vector<fs::path> files;
			~Placed()
			{
				for (const auto& file: files)
				{
					std::error_code ignored;
					fs::remove(file, ignored);
				}
			}
		} placed;
		const auto place = [&](const fs::path& from, const fs::path& to, bool& alreadyPresent)
		{
			if (!PlaceFile(from, to, request.projectRoot, alreadyPresent, result.error))
			{
				return false;
			}
			if (!alreadyPresent)
			{
				placed.files.push_back(to);
			}
			return true;
		};
		for (const auto& [from, to]: textures)
		{
			bool alreadyPresent = false;
			if (!place(from, to, alreadyPresent))
			{
				return result;
			}
			if (result.texturePath.empty())
			{
				result.texturePath = to;
				result.textureAlreadyPresent = alreadyPresent;
			}
		}
		if (!place(extractedModel, modelDiskPath, result.modelAlreadyPresent))
		{
			return result;
		}

		// Bake: same MeshProcessor the editor's drag-drop path (EnsureModelBaked) and the
		// standalone `AssetPacker bake` CLI subcommand both use, through the one shared
		// output writer (BakeOutputs.hpp) rather than a third copy of the tracked-write
		// discipline.
		if (!HasCurrentModelBake(modelDiskPath, request.projectRoot))
		{
			ByteBuffer raw;
			if (!ReadWholeFile(modelDiskPath, raw))
			{
				result.error = "cannot read '" + PathUtf8(modelDiskPath) + "' for baking";
				return result;
			}
			const auto baked = MeshProcessor::Process(std::span<const std::byte>(raw.data(), raw.size()), modelDiskPath, modelRel, request.projectRoot);
			if (!baked.error.empty())
			{
				result.error = baked.error;
				return result;
			}
			if (baked.meshData.empty())
			{
				result.error = "no mesh geometry produced from '" + modelDiskPath.generic_string() + "' (animation-only or unsupported glTF)";
				return result;
			}
			const BakeWriteResult write = WriteBakedOutputs(baked, modelDiskPath, request.projectRoot);
			if (!write.ok)
			{
				result.error = write.error;
				return result;
			}
			for (const std::string& w: write.warnings)
			{
				result.warnings.push_back(w);
			}
			result.bakedNow = true;
		}
		placed.files.clear();

		result.nativeSize = ComputeNativeSize(*glb.data);

		const std::string sourceFileName = fs::path(request.zipMemberPath).filename().generic_string();
		const std::string destRel = request.category + "/" + request.propName + ".glb";
		result.creditsLine = "- `" + sourceFileName + "` -> `" + destRel + "`";
		const fs::path creditsPath = request.projectRoot / fs::path(request.creditsRelPath);
		std::string creditsError;
		const auto [creditsAppended, creditsAlready] = AppendCreditsLine(creditsPath, request.projectRoot, request.pack, result.creditsLine, creditsError);
		result.creditsAppended = creditsAppended;
		result.creditsAlreadyPresent = creditsAlready;
		if (!creditsAppended && !creditsAlready)
		{
			result.error = "the model was imported but not credited: " + creditsError + " - import it again once that is fixed";
			return result;
		}

		if (!request.registerInCatalog)
		{
			result.catalogSkipped = true;
			result.warnings.push_back("registerInCatalog=false: not registered in PropSpawner.cs (viewmodel-style import) - wire it in by hand if it should be spawnable");
		}
		else
		{
			const std::string modelPathVfs = "project://" + modelRel;
			result.catalogEntry = BuildCatalogEntry(request, modelPathVfs);
			const fs::path catalogPath = request.projectRoot / fs::path(request.catalogRelPath);
			std::string catalogError;
			const auto [catalogAppended, catalogAlready] = AppendCatalogEntry(catalogPath, request.projectRoot, modelPathVfs, result.catalogEntry, catalogError);
			result.catalogAppended = catalogAppended;
			result.catalogAlreadyPresent = catalogAlready;
			if (!catalogAppended && !catalogAlready)
			{
				result.warnings.push_back(catalogError + " - catalogue entry NOT written, register it by hand:\n" + result.catalogEntry);
			}
		}

		result.ok = true;
		return result;
	}

	FontImportResult ImportFont(const FontImportRequest& request)
	{
		FontImportResult result;

		if (request.fontName.empty())
		{
			result.error = "fontName is required";
			return result;
		}
		if (!IsPlainName(request.fontName))
		{
			result.error = "font name '" + request.fontName + "' may only use letters, digits, spaces and _-.&+()";
			return result;
		}
		const std::string sourceExt = LowerExtension(Utf8Path(request.zipMemberPath));
		if (sourceExt != ".ttf" && sourceExt != ".otf")
		{
			result.error = "'" + request.zipMemberPath + "' is not a .ttf or .otf font";
			return result;
		}
		if (!IsProject(request.projectRoot, result.error))
		{
			return result;
		}

		const CacheResult cache = EnsurePackCached(request.pack, request.cacheDir);
		if (!cache.ok)
		{
			result.error = cache.error;
			return result;
		}

		const fs::path fontsDir = request.projectRoot / "assets" / "fonts";
		result.fontPath = fontsDir / Utf8Path(request.fontName + sourceExt);
		result.curvesPath = fontsDir / Utf8Path(request.fontName + ".fontcurves");

		// Baked next to the extracted font first, so a font that cannot be baked leaves the project
		// alone. Same baker `AssetPacker bake-font` calls (FontProcessor.hpp).
		const WorkDir work(request.cacheDir);
		const fs::path extractedFont = ExtractMember(cache.zipPath, request.zipMemberPath, work.path, result.error);
		if (extractedFont.empty())
		{
			return result;
		}
		const FontProcessor::BakeResult baked = FontProcessor::BakeFont(extractedFont, work.path, {.outputStem = request.fontName});
		ByteBuffer curves;
		if (!baked.success || !ReadWholeFile(work.path / result.curvesPath.filename(), curves))
		{
			result.error = "font bake failed for '" + request.zipMemberPath + "': " + baked.error;
			return result;
		}
		result.glyphCount = baked.glyphCount;
		if (!PlaceFile(extractedFont, result.fontPath, request.projectRoot, result.fontAlreadyPresent, result.error))
		{
			return result;
		}
		ByteBuffer existingCurves;
		if (!ReadWholeFile(result.curvesPath, existingCurves) || existingCurves != curves)
		{
			if (!WriteProjectFile(result.curvesPath, curves, request.projectRoot, result.error))
			{
				return result;
			}
			result.bakedNow = true;
		}

		// The glyph-name -> codepoint reference text is not consumed by the engine at all -
		// it exists so a script author knows which \uE0xx escape draws which key/button icon.
		// Best-effort: its absence never fails the import.
		if (!request.charMapZipMemberPath.empty())
		{
			result.charMapPath = fontsDir / Utf8Path(request.fontName + ".charmap.txt");
			bool alreadyPresent = false;
			std::string mapError;
			const fs::path extracted = ExtractMember(cache.zipPath, request.charMapZipMemberPath, work.path, mapError);
			if (extracted.empty() || !PlaceFile(extracted, result.charMapPath, request.projectRoot, alreadyPresent, mapError))
			{
				result.warnings.push_back("no glyph map was added: " + mapError);
				result.charMapPath.clear();
			}
		}

		const std::string sourceFileName = fs::path(request.zipMemberPath).filename().generic_string();
		result.creditsLine = "- `" + sourceFileName + "` -> `assets/fonts/" + request.fontName + sourceExt + "`" + (result.charMapPath.empty() ? std::string() : " (+ glyph map `" + request.fontName + ".charmap.txt`)");
		const fs::path creditsPath = request.projectRoot / fs::path(request.creditsRelPath);
		std::string creditsError;
		const auto [creditsAppended, creditsAlready] = AppendCreditsLine(creditsPath, request.projectRoot, request.pack, result.creditsLine, creditsError);
		result.creditsAppended = creditsAppended;
		result.creditsAlreadyPresent = creditsAlready;
		if (!creditsAppended && !creditsAlready)
		{
			result.error = "the font was imported but not credited: " + creditsError + " - import it again once that is fixed";
			return result;
		}

		result.ok = true;
		return result;
	}

	// ── Bulk import ─────────────────────────────────────────────────────────────────────

	void BulkProgress::Update(int done, int total, std::string currentFile)
	{
		const std::lock_guard<std::mutex> lock(m_mutex);
		m_state.done = done;
		m_state.total = total;
		m_state.currentFile = std::move(currentFile);
	}

	BulkProgress::State BulkProgress::Read() const
	{
		const std::lock_guard<std::mutex> lock(m_mutex);
		return m_state;
	}

	BulkImportResult ImportModels(const BulkImportRequest& request)
	{
		BulkImportResult result;

		const CacheResult cache = EnsurePackCached(request.pack, request.cacheDir);
		if (!cache.ok)
		{
			result.error = cache.error;
			return result;
		}

		std::string listError;
		const std::vector<PackEntry> entries = ListPackModels(cache.zipPath, request.pack.modelDir, listError);
		if (!listError.empty())
		{
			result.error = listError;
			return result;
		}

		const std::string lowerFilter = ToLower(request.filter);
		// Names are settled over the whole pack, so a model gets the same one whatever the filter is.
		// Compared without case because Windows file names are.
		std::vector<std::pair<PackEntry, std::string>> selected;
		std::unordered_set<std::string> usedPropNames;
		for (const PackEntry& e: entries)
		{
			const std::string base = SuggestPropName(e.fileName);
			std::string propName = base;
			for (int suffix = 2; !usedPropNames.insert(ToLower(propName)).second; ++suffix)
			{
				propName = base + std::to_string(suffix);
			}
			if (lowerFilter.empty() || ToLower(e.fileName).find(lowerFilter) != std::string::npos)
			{
				selected.emplace_back(e, std::move(propName));
			}
		}
		result.matched = static_cast<int>(selected.size());

		const std::string category = request.category.empty() ? SuggestCategory(request.pack.slug) : request.category;

		if (request.progress != nullptr)
		{
			request.progress->Update(0, result.matched, "");
		}

		std::unordered_set<std::string> seenWarnings;
		int processed = 0;
		for (const auto& [entry, propName]: selected)
		{
			if (request.cancel != nullptr && request.cancel->load())
			{
				result.cancelled = true;
				break;
			}
			if (request.progress != nullptr)
			{
				request.progress->Update(processed, result.matched, entry.fileName);
			}

			ImportRequest item;
			item.pack = request.pack;
			item.zipMemberPath = entry.zipMemberPath;
			item.projectRoot = request.projectRoot;
			item.cacheDir = request.cacheDir;
			item.category = category;
			item.propName = propName;
			item.displayName = SuggestDisplayName(propName);
			item.mass = request.mass;
			item.registerInCatalog = request.registerInCatalog;

			const ImportResult itemResult = ImportModel(item);
			++processed;
			if (!itemResult.ok)
			{
				++result.failed;
				result.failures.push_back(entry.fileName + ": " + itemResult.error);
				continue;
			}
			if (itemResult.modelAlreadyPresent)
			{
				++result.alreadyPresent;
			}
			else
			{
				++result.imported;
				result.modelPaths.push_back(itemResult.modelPath);
			}
			for (const std::string& w: itemResult.warnings)
			{
				if (seenWarnings.insert(w).second)
				{
					result.warnings.push_back(w);
				}
			}
		}

		if (request.progress != nullptr)
		{
			request.progress->Update(processed, result.matched, "");
		}

		result.ok = true;
		return result;
	}
} // namespace aether::assetpipeline::kenney
