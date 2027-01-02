#include "TextureUsage.hpp"

#include "PipelineUtils.hpp"
#include "TomlStrings.hpp"

#include <cstring>
#include <utility>

#include <BinaryFormats.hpp>

namespace aether::assetpipeline
{
	namespace
	{
		std::string ImageKey(const fs::path& path)
		{
			return Folded(PathUtf8((path.parent_path() / path.stem()).lexically_normal()));
		}

		// Scenes and materials spell these keys with and without underscores.
		bool IsDataKey(std::string_view key)
		{
			std::string plain = Folded(key);
			std::erase(plain, '_');
			return plain == "normal" || plain == "metallicroughness" || plain == "occlusion" || plain == "occlusiontex" || plain == "ao";
		}
	} // namespace

	TextureUsage::TextureUsage(fs::path sourceDir)
	      : m_sourceDir(std::move(sourceDir))
	{
	}

	void TextureUsage::AddImage(std::string_view pathWithoutExtension)
	{
		m_images.try_emplace(Folded(pathWithoutExtension));
	}

	void TextureUsage::AddMaterial(std::string_view virtualPath, std::span<const std::byte> bytes)
	{
		MaterialHeaderDisk header;
		const auto take = [&bytes](void* out, std::size_t size)
		{
			if (bytes.size() < size)
			{
				return false;
			}
			std::memcpy(out, bytes.data(), size);
			bytes = bytes.subspan(size);
			return true;
		};
		if (!take(&header, sizeof(header)) || !CheckMagic(header))
		{
			m_uncertain = true;
			return;
		}
		for (std::uint8_t i = 0; i < header.texturePathCount; ++i)
		{
			std::uint8_t type = 0;
			std::uint16_t length = 0;
			std::string reference;
			if (!take(&type, sizeof(type)) || !take(&length, sizeof(length)) || bytes.size() < length)
			{
				m_uncertain = true;
				return;
			}
			reference.resize(length);
			take(reference.data(), length);
			const auto slot = static_cast<TextureTypeDisk>(type);
			Add(virtualPath, reference, slot == TextureTypeDisk::Normal || slot == TextureTypeDisk::MetallicRoughness || slot == TextureTypeDisk::Occlusion);
		}
	}

	void TextureUsage::AddToml(std::string_view virtualPath, std::string_view text)
	{
		try
		{
			VisitTomlStrings(text, [&](std::string_view key, std::string_view value) { Add(virtualPath, value, IsDataKey(key)); });
		}
		catch (const toml::parse_error&)
		{
			m_uncertain = true;
		}
	}

	std::optional<TextureUsage::Uses> TextureUsage::Of(std::string_view pathWithoutExtension) const
	{
		const auto it = m_images.find(Folded(pathWithoutExtension));
		if (m_uncertain || it == m_images.end() || (!it->second.color && !it->second.data))
		{
			return std::nullopt;
		}
		return it->second;
	}

	void TextureUsage::Add(std::string_view user, std::string_view reference, bool data)
	{
		std::string resolved(reference);
		if (reference.starts_with("uid://"))
		{
			if (!m_catalog)
			{
				auto loaded = AssetCatalog::Load(m_sourceDir);
				if (!loaded)
				{
					m_uncertain = true;
					return;
				}
				m_catalog = std::move(*loaded);
			}
			resolved = m_catalog->Resolve(reference);
			if (resolved.empty())
			{
				m_uncertain = true;
				return;
			}
		}

		auto it = m_images.end();
		if (const auto mount = resolved.find("://"); mount != std::string::npos)
		{
			it = m_images.find(ImageKey(Utf8Path(std::string_view(resolved).substr(mount + 3))));
		}
		else
		{
			// Beside the file that names it, else from the project root: the order the engine tries.
			it = m_images.find(ImageKey(Utf8Path(user).parent_path() / Utf8Path(resolved)));
			if (it == m_images.end())
			{
				it = m_images.find(ImageKey(Utf8Path(resolved)));
			}
		}
		if (it != m_images.end())
		{
			(data ? it->second.data : it->second.color) = true;
		}
	}
} // namespace aether::assetpipeline
