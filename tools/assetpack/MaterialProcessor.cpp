#include "MaterialProcessor.hpp"

#include <BinaryFormats.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include <toml++/toml.hpp>
#include "assets/AssetCatalog.hpp"
#include "material/MaterialAsset.hpp"

namespace aether::assetpipeline
{
	namespace MaterialProcessor
	{
		namespace
		{
			// The engine reads material keys in any case (MaterialSerializer::Parse) and the editor saves them in lower case.
			toml::table WithLowerKeys(const toml::table& source)
			{
				toml::table out;
				for (const auto& [key, node]: source)
				{
					std::string lower(key.str());
					std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					if (const auto* table = node.as_table())
					{
						out.insert_or_assign(lower, WithLowerKeys(*table));
					}
					else
					{
						out.insert_or_assign(lower, node);
					}
				}
				return out;
			}
		} // namespace

		ByteBuffer Process(std::span<const std::byte> tomlData, const std::filesystem::path& sourcePath, const std::filesystem::path& sourceDir, std::string* error)
		{
			const auto report = [&](std::string message)
			{
				if (error != nullptr)
				{
					*error = std::move(message);
				}
				else
				{
					std::cerr << "  MaterialProcessor: " << sourcePath << ": " << message << "\n";
				}
			};
			const std::string_view text(reinterpret_cast<const char*>(tomlData.data()), tomlData.size());

			toml::table tbl;
			try
			{
				tbl = WithLowerKeys(toml::parse(text));
			}
			catch (const toml::parse_error& e)
			{
				report("TOML error on line " + std::to_string(e.source().begin.line) + ": " + std::string(e.description()));
				return {};
			}

			// Like the engine, accept a key outside its section too.
			const auto find = [&tbl](const char* section, const char* key)
			{
				const auto node = tbl[section][key];
				return node ? node : tbl[key];
			};

			if (const auto* version = find("material", "schema_version").node())
			{
				const auto* integer = version->as_integer();
				if (integer == nullptr || integer->get() != 1)
				{
					report("unsupported material schema version");
					return {};
				}
			}

			// TOML integers are idiomatic for whole values (e.g. roughnessFactor = 0); accept both node kinds.
			auto readNumber = [](const toml::node* node, float& out) -> bool
			{
				if (node == nullptr)
				{
					return false;
				}
				if (auto* const f = node->as_floating_point())
				{
					out = static_cast<float>(f->get());
					return true;
				}
				if (auto* const i = node->as_integer())
				{
					out = static_cast<float>(i->get());
					return true;
				}
				return false;
			};

			auto readFloats = [&](const char* section, const char* key, float* out, int count)
			{
				auto* const arr = find(section, key).as_array();
				if (!arr)
				{
					return;
				}
				for (int i = 0; i < count && i < static_cast<int>(arr->size()); ++i)
				{
					float value = 0.f;
					if (readNumber(arr->get(i), value))
					{
						out[i] = value;
					}
				}
			};

			// A key the file leaves out means what it means in the editor.
			const MaterialAsset defaults;
			MaterialHeaderDisk hdr;
			hdr.metallicFactor = defaults.metallicFactor;
			hdr.roughnessFactor = defaults.roughnessFactor;
			hdr.alphaCutoff = defaults.alphaCutoff;
			readFloats("material", "basecolorfactor", hdr.baseColorFactor, 4);
			readFloats("material", "emissivefactor", hdr.emissiveFactor, 3);
			readFloats("material", "uvscroll", hdr.uvScroll, 2);
			readNumber(find("material", "metallicfactor").node(), hdr.metallicFactor);
			readNumber(find("material", "roughnessfactor").node(), hdr.roughnessFactor);
			readNumber(find("material", "alphacutoff").node(), hdr.alphaCutoff);

			const auto flag = [&](const char* key) { return find("material", key).value_or(false); };
			hdr.doubleSided = flag("doublesided") ? 1 : 0;
			hdr.alphaBlend = !flag("alphablend") ? 0 : flag("additiveblend") ? 2 : 1;
			hdr.alphaMask = flag("alphamask") ? 1 : 0;
			hdr.modulateVertexColor = flag("modulatevertexcolor") ? 1 : 0;
			hdr.foliage = flag("foliage") ? 1 : 0;
			hdr.objectLit = flag("objectlit") ? 1 : 0;
			for (const auto& [key, bit]: {std::pair{"bakedlighting", kMaterialDiskBaked}, std::pair{"sky", kMaterialDiskSky}, std::pair{"lightshaft", kMaterialDiskLightShaft}, std::pair{"gem", kMaterialDiskGem},
			             std::pair{"sheen", kMaterialDiskSheen}, std::pair{"water", kMaterialDiskWater}, std::pair{"character", kMaterialDiskCharacter}})
			{
				if (flag(key))
				{
					hdr.bakedLighting |= bit;
				}
			}
			std::optional<AssetCatalog> catalog;
			bool missingReference = false;
			auto resolveReference = [&](std::string_view value) -> std::string
			{
				if (!value.starts_with("uid://")) return std::string(value);
				if (!catalog)
				{
					auto loaded = AssetCatalog::Load(sourceDir);
					if (!loaded)
					{
						report("cannot load the asset catalog: " + loaded.error().ToString());
						missingReference = true;
						return {};
					}
					catalog = std::move(*loaded);
				}
				auto path = catalog->Resolve(value);
				if (path.empty())
				{
					report("unresolved asset " + std::string(value));
					missingReference = true;
				}
				return path;
			};


			std::string shaderVfsPath;
			{
				auto* const v = find("material", "shader").as_string();
				if (v)
				{
					shaderVfsPath = resolveReference(v->get());
				}
			}

			std::optional<AnimeMaterialSettings> anime;
			if (const auto* table = tbl["anime"].as_table())
			{
				anime.emplace();
				anime->role = AnimeMaterialRoleFromString((*table)["role"].value_or(std::string_view{}));
				ForEachAnimeField(*anime,
				        [&](const char* key, const char*, auto& value, float, const char*)
				        {
					        if constexpr (std::is_same_v<std::remove_reference_t<decltype(value)>, float>)
					        {
						        readNumber((*table)[key].node(), value);
					        }
					        else
					        {
						        readFloats("anime", key, &value.x, 3);
					        }
				        });
			}

			struct TexEntry
			{
				uint8_t type;
				std::string path;
			};

			std::vector<TexEntry> textures;

			auto addTex = [&](const char* key, TextureTypeDisk type, const char* alias = nullptr)
			{
				auto* v = find("textures", key).as_string();
				if (!v && alias != nullptr)
				{
					v = tbl["textures"][alias].as_string();
				}
				if (v)
				{
					textures.push_back({static_cast<uint8_t>(type), resolveReference(v->get())});
				}
			};

			addTex("albedo", TextureTypeDisk::BaseColor, "basecolor");
			addTex("normal", TextureTypeDisk::Normal);
			addTex("metallicroughness", TextureTypeDisk::MetallicRoughness);
			addTex("occlusion", TextureTypeDisk::Occlusion, "ao");
			addTex("emissive", TextureTypeDisk::Emissive);
			if (missingReference)
				return {};


			hdr.texturePathCount = static_cast<uint8_t>(textures.size());

			std::vector<std::byte> out;
			auto append = [&](const void* data, std::size_t n)
			{
				const auto* const p = reinterpret_cast<const std::byte*>(data);
				out.insert(out.end(), p, p + n);
			};

			append(&hdr, sizeof(hdr));

			for (const auto& tex: textures)
			{
				const uint16_t pathLen = static_cast<uint16_t>(tex.path.size());
				append(&tex.type, sizeof(tex.type));
				append(&pathLen, sizeof(pathLen));
				append(tex.path.data(), tex.path.size());
			}

			{
				const uint16_t shaderPathLen = static_cast<uint16_t>(shaderVfsPath.size());
				append(&shaderPathLen, sizeof(shaderPathLen));
				if (shaderPathLen > 0)
				{
					append(shaderVfsPath.data(), shaderVfsPath.size());
				}
			}
			const uint8_t hasAnime = anime.has_value() ? 1 : 0;
			append(&hasAnime, sizeof(hasAnime));
			if (anime.has_value())
			{
				append(&*anime, sizeof(*anime));
			}

			return out;
		}
	} // namespace MaterialProcessor
} // namespace aether::assetpipeline
