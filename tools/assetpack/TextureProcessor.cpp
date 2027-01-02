#include "TextureProcessor.hpp"

#include "DDSFormat.hpp"
#include "WebAssetFormat.hpp"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <stb_image.h>

#include <bc7enc.h>
#include <rgbcx.h>

namespace aether::assetpipeline
{
	namespace TextureProcessor
	{
		ByteBuffer ToRGBA8(std::span<const std::byte> imageData)
		{
			if (imageData.size() > static_cast<std::size_t>(INT_MAX))
			{
				return {};
			}
			int width = 0, height = 0, channels = 0;
			if (!stbi_info_from_memory(reinterpret_cast<const stbi_uc*>(imageData.data()), static_cast<int>(imageData.size()), &width, &height, &channels) || width <= 0 || height <= 0 || width > 4096 || height > 4096)
			{
				return {};
			}
			auto* pixels = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(imageData.data()), static_cast<int>(imageData.size()), &width, &height, &channels, 4);
			if (pixels == nullptr)
			{
				return {};
			}
			if (width <= 0 || height <= 0 || width > 4096 || height > 4096)
			{
				stbi_image_free(pixels);
				return {};
			}
			WebTextureHeader header;
			header.width = static_cast<std::uint32_t>(width);
			header.height = static_cast<std::uint32_t>(height);
			header.pixelBytes = std::uint64_t(width) * height * 4;
			ByteBuffer result(sizeof(header) + header.pixelBytes);
			std::memcpy(result.data(), &header, sizeof(header));
			std::memcpy(result.data() + sizeof(header), pixels, header.pixelBytes);
			stbi_image_free(pixels);
			return result;
		}

		namespace
		{
			std::vector<std::byte> CompressBlocks(const uint8_t* pixels, int width, int height, int channels, BCnFmt fmt, const bc7enc_compress_block_params& bc7Params, const std::atomic_bool* cancel)
			{
				const int blockW = (width + 3) / 4;
				const int blockH = (height + 3) / 4;

				const std::size_t bytesPerBlock = (fmt == BCnFmt::BC4) ? 8u : 16u;
				std::vector<std::byte> out(static_cast<std::size_t>(blockW) * static_cast<std::size_t>(blockH) * bytesPerBlock);
				std::byte* dst = out.data();

				Block4x4 block{};

				for (int by = 0; by < blockH; ++by)
				{
					if (cancel != nullptr && *cancel)
					{
						return {};
					}
					for (int bx = 0; bx < blockW; ++bx)
					{
						GatherBlock(pixels, width, height, channels, bx, by, block);

						switch (fmt)
						{
							case BCnFmt::BC7_LINEAR:
							case BCnFmt::BC7_SRGB:
								bc7enc_compress_block(dst, block.data(), &bc7Params);
								break;
							case BCnFmt::BC4:
								rgbcx::encode_bc4(dst, block.data(), 4);
								break;
						}
						dst += bytesPerBlock;
					}
				}
				return out;
			}

			struct MipData
			{
				int w, h;
				std::vector<std::byte> compressed;
			};

			std::vector<std::byte> BuildDDS(int baseWidth, int baseHeight, BCnFmt fmt, const std::vector<MipData>& mips)
			{
				uint32_t dxgiFmt = 0;
				switch (fmt)
				{
					case BCnFmt::BC4:
						dxgiFmt = DXGI_FORMAT_BC4_UNORM;
						break;
					case BCnFmt::BC7_LINEAR:
						dxgiFmt = DXGI_FORMAT_BC7_UNORM;
						break;
					case BCnFmt::BC7_SRGB:
						dxgiFmt = DXGI_FORMAT_BC7_UNORM_SRGB;
						break;
				}

				DDSHeader header;
				DDSHeaderDXT10 dx10{};

				header.dwHeight = static_cast<uint32_t>(baseHeight);
				header.dwWidth = static_cast<uint32_t>(baseWidth);
				header.dwPitchOrLinearSize = static_cast<uint32_t>(mips.empty() ? 0u : mips[0].compressed.size());
				header.dwMipMapCount = static_cast<uint32_t>(mips.size());
				if (mips.size() > 1u)
				{
					header.dwFlags |= DDSD_MIPMAPCOUNT;
				}
				header.dwCaps |= DDSCAPS_COMPLEX | DDSCAPS_MIPMAP;
				dx10.dxgiFormat = dxgiFmt;

				std::size_t totalPixelData = 0;
				for (const auto& m: mips)
				{
					totalPixelData += m.compressed.size();
				}

				const std::size_t totalSize = sizeof(uint32_t) + sizeof(DDSHeader) + sizeof(DDSHeaderDXT10) + totalPixelData;

				std::vector<std::byte> dds(totalSize);
				std::byte* p = dds.data();

				auto write = [&](const void* src, std::size_t n)
				{
					std::memcpy(p, src, n);
					p += n;
				};

				write(&DDS_MAGIC, sizeof(DDS_MAGIC));
				write(&header, sizeof(header));
				write(&dx10, sizeof(dx10));
				for (const auto& m: mips)
				{
					write(m.compressed.data(), m.compressed.size());
				}

				return dds;
			}

			struct StbiDeleter
			{
				void operator()(uint8_t* p)
				{
					stbi_image_free(p);
				}
			};

			using StbiImage = std::unique_ptr<uint8_t, StbiDeleter>;
		} // namespace

		static void InitEncoders()
		{
			static std::once_flag s_flag;
			std::call_once(s_flag,
			        []
			        {
				        bc7enc_compress_block_init();
				        rgbcx::init(rgbcx::bc1_approx_mode::cBC1Ideal);
			        });
		}

		ByteBuffer ToDDS(std::span<const std::byte> imageData, const std::filesystem::path& sourcePath, bool srgb, BC7Quality quality, const std::atomic_bool* cancel)
		{
			InitEncoders();

			int width = 0, height = 0, decodedChannels = 0;
			constexpr int srcChannels = 4;
			const StbiImage pixels(stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(imageData.data()), static_cast<int>(imageData.size()), &width, &height, &decodedChannels, srcChannels));

			if (!pixels)
			{
				std::cerr << "  TextureProcessor: stb_image failed for " << sourcePath << ": " << stbi_failure_reason() << "\n";
				return {};
			}

			const BCnFmt fmt = srgb ? BCnFmt::BC7_SRGB : BCnFmt::BC7_LINEAR;

			bc7enc_compress_block_params bc7Params;
			bc7enc_compress_block_params_init(&bc7Params);
			switch (quality)
			{
				case BC7Quality::Ultra:
					bc7Params.m_uber_level = BC7ENC_MAX_UBER_LEVEL;
					break;
				case BC7Quality::High:
					bc7Params.m_uber_level = 2;
					break;
				default:
					break;
			}

			std::vector<MipData> mips;
			int mipW = width, mipH = height;
			// Colour cut-outs dilate transparent RGB; linear data remains channel-independent.
			std::vector<uint8_t> level(pixels.get(), pixels.get() + static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * static_cast<std::size_t>(srcChannels));
			std::vector<uint8_t> next;

			while (true)
			{
				if (srgb)
				{
					DilateTransparentRgb(level.data(), mipW, mipH, srcChannels);
				}
				auto blocks = CompressBlocks(level.data(), mipW, mipH, srcChannels, fmt, bc7Params, cancel);
				if (cancel != nullptr && *cancel)
				{
					return {};
				}
				mips.push_back({mipW, mipH, std::move(blocks)});

				if (mipW == 1 && mipH == 1)
				{
					break;
				}

				const int newW = std::max(1, mipW / 2);
				const int newH = std::max(1, mipH / 2);
				next.resize(static_cast<std::size_t>(newW) * static_cast<std::size_t>(newH) * static_cast<std::size_t>(srcChannels));
				DownsampleBox2x2(level.data(), mipW, mipH, srcChannels, next.data(), fmt == BCnFmt::BC7_SRGB);
				level.swap(next);

				mipW = newW;
				mipH = newH;
			}

			return BuildDDS(width, height, fmt, mips);
		}
	} // namespace TextureProcessor
} // namespace aether::assetpipeline
