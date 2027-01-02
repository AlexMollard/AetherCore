#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

#include "assets/AssetCatalog.hpp"

namespace aether::assetpipeline
{
	// Which packed images a game's materials and scenes show as colour, and which they read as data
	// (normal, metallic-roughness and occlusion maps). Only those files can ask for an image as data.
	class TextureUsage
	{
	public:
		struct Uses
		{
			bool color = false;
			bool data = false;
		};

		explicit TextureUsage(std::filesystem::path sourceDir);

		// Every image has to be added before the files that mention it. Paths have no extension.
		void AddImage(std::string_view pathWithoutExtension);
		void AddMaterial(std::string_view virtualPath, std::span<const std::byte> bytes);
		void AddToml(std::string_view virtualPath, std::string_view text);

		// Empty when nothing names the image, or when a file could not be understood.
		[[nodiscard]] std::optional<Uses> Of(std::string_view pathWithoutExtension) const;

	private:
		void Add(std::string_view user, std::string_view reference, bool data);

		std::filesystem::path m_sourceDir;
		std::optional<AssetCatalog> m_catalog;
		std::unordered_map<std::string, Uses> m_images;
		bool m_uncertain = false;
	};
} // namespace aether::assetpipeline
