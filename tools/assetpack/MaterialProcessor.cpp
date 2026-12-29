#include "MaterialProcessor.hpp"

#include <BinaryFormats.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

#include <toml++/toml.hpp>
#include "assets/AssetCatalog.hpp"
#include "material/AnimeMaterial.hpp"

namespace aether::assetpipeline
{
	namespace MaterialProcessor
	{
		ByteBuffer Process(std::span<const std::byte> tomlData, const std::filesystem::path& sourcePath, const std::filesystem::path& sourceDir)
		{
			const std::string_view text(reinterpret_cast<const char*>(tomlData.data()), tomlData.size());

			toml::table tbl;
			try
			{
				tbl = toml::parse(text);
			}
			catch (const toml::parse_error& e)
			{
				std::cerr << "  MaterialProcessor: TOML parse error in " << sourcePath << ": " << e.description() << "\n";
				return {};
			}

			if (const auto* version = tbl["material"]["schema_version"].node())
			{
				const auto* integer = version->as_integer();
				if (integer == nullptr || integer->get() != 1)
				{
					std::cerr << "  MaterialProcessor: unsupported material schema version in " << sourcePath << "\n";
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

			auto readFloats = [&](const char* section, const char* key, float* out, int count, const std::vector<double>& fallback)
			{
				auto* const arr = tbl[section][key].as_array();
				if (!arr)
				{
					for (int i = 0; i < count && i < static_cast<int>(fallback.size()); ++i)
					{
						out[i] = static_cast<float>(fallback[i]);
					}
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

			float baseColor[4] = {1, 1, 1, 1};
			float metallic = 1;
			float roughness = 1;
			float emissive[3] = {0, 0, 0};
			float alphaCutoff = 0;

			readFloats("material", "baseColorFactor", baseColor, 4, {1.0, 1.0, 1.0, 1.0});
			readFloats("material", "emissiveFactor", emissive, 3, {0.0, 0.0, 0.0});
			float uvScroll[2] = {0, 0};
			readFloats("material", "uvScroll", uvScroll, 2, {0.0, 0.0});

			{
				float value = 0.f;
				if (readNumber(tbl["material"]["metallicFactor"].node(), value))
				{
					metallic = value;
				}
			}
			{
				float value = 0.f;
				if (readNumber(tbl["material"]["roughnessFactor"].node(), value))
				{
					roughness = value;
				}
			}
			{
				float value = 0.f;
				if (readNumber(tbl["material"]["alphaCutoff"].node(), value))
				{
					alphaCutoff = value;
				}
			}

			const bool doubleSided = [&]() -> bool
			{
				auto* const v = tbl["material"]["doubleSided"].as_boolean();
				return v && v->get();
			}();
			const bool alphaBlend = [&]() -> bool
			{
				auto* const v = tbl["material"]["alphaBlend"].as_boolean();
				return v && v->get();
			}();
			const bool alphaMask = [&]() -> bool
			{
				auto* const v = tbl["material"]["alphaMask"].as_boolean();
				return v && v->get();
			}();
			const bool modulateVertexColor = [&]() -> bool
			{
				auto* const v = tbl["material"]["modulateVertexColor"].as_boolean();
				return v && v->get();
			}();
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
						std::cerr << "  MaterialProcessor: cannot load asset catalog for " << sourcePath << ": " << loaded.error().ToString() << "\n";
						missingReference = true;
						return {};
					}
					catalog = std::move(*loaded);
				}
				auto path = catalog->Resolve(value);
				if (path.empty())
				{
					std::cerr << "  MaterialProcessor: unresolved asset " << value << " in " << sourcePath << "\n";
					missingReference = true;
				}
				return path;
			};


			std::string shaderVfsPath;
			{
				auto* const v = tbl["material"]["shader"].as_string();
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
						        readFloats("anime", key, &value.x, 3, {});
					        }
				        });
			}

			struct TexEntry
			{
				uint8_t type;
				std::string path;
			};

			std::vector<TexEntry> textures;

			auto addTex = [&](const char* key, TextureTypeDisk type)
			{
				auto* const v = tbl["textures"][key].as_string();
				if (v)
				{
					textures.push_back({static_cast<uint8_t>(type), resolveReference(v->get())});
				}
			};

			addTex("albedo", TextureTypeDisk::BaseColor);
			addTex("normal", TextureTypeDisk::Normal);
			addTex("metallicRoughness", TextureTypeDisk::MetallicRoughness);
			addTex("occlusion", TextureTypeDisk::Occlusion);
			addTex("emissive", TextureTypeDisk::Emissive);
			if (missingReference)
				return {};


			MaterialHeaderDisk hdr;
			std::memcpy(hdr.baseColorFactor, baseColor, sizeof(baseColor));
			hdr.metallicFactor = metallic;
			hdr.roughnessFactor = roughness;
			std::memcpy(hdr.emissiveFactor, emissive, sizeof(emissive));
			hdr.alphaCutoff = alphaCutoff;
			hdr.doubleSided = doubleSided ? 1 : 0;
			hdr.alphaBlend = alphaBlend ? 1 : 0;
			hdr.alphaMask = alphaMask ? 1 : 0;
			hdr.modulateVertexColor = modulateVertexColor ? 1 : 0;
			std::memcpy(hdr.uvScroll, uvScroll, sizeof(uvScroll));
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
