#include "io/ImageIO.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <system_error>

#include <stb_image.h>
#include <stb_image_write.h>

#include "io/PlatformPaths.hpp"

namespace aether::io
{
	bool WritePngRgba(const std::filesystem::path& path, const std::uint8_t* rgba, int width, int height)
	{
		if (rgba == nullptr || width <= 0 || height <= 0)
		{
			return false;
		}
		std::error_code ec;
		if (path.has_parent_path())
		{
			std::filesystem::create_directories(path.parent_path(), ec);
		}
		return stbi_write_png(path.string().c_str(), width, height, 4, rgba, width * 4) != 0;
	}

	bool WriteJpegPreview(const std::filesystem::path& path, const std::uint8_t* rgba, const int width, const int height, const int maxSide)
	{
		if (rgba == nullptr || width <= 0 || height <= 0 || maxSide <= 0)
		{
			return false;
		}
		const double scale = std::max(1.0, static_cast<double>(std::max(width, height)) / maxSide);
		const int outWidth = std::max(1, static_cast<int>(width / scale));
		const int outHeight = std::max(1, static_cast<int>(height / scale));
		const auto edge = [](const int i, const int out, const int in) { return static_cast<int>(static_cast<std::int64_t>(i) * in / out); };

		// Each pixel averages all the ones it covers, so thin lines and small text survive.
		std::vector<std::uint8_t> rgb;
		rgb.reserve(static_cast<std::size_t>(outWidth) * outHeight * 3);
		for (int y = 0; y < outHeight; ++y)
		{
			const int top = edge(y, outHeight, height);
			const int bottom = edge(y + 1, outHeight, height);
			for (int x = 0; x < outWidth; ++x)
			{
				const int left = edge(x, outWidth, width);
				const int right = edge(x + 1, outWidth, width);
				std::array<std::uint32_t, 3> sum{};
				for (int row = top; row < bottom; ++row)
				{
					const std::uint8_t* pixel = rgba + (static_cast<std::size_t>(row) * width + left) * 4;
					for (int column = left; column < right; ++column, pixel += 4)
					{
						sum[0] += pixel[0];
						sum[1] += pixel[1];
						sum[2] += pixel[2];
					}
				}
				const auto count = static_cast<std::uint32_t>((bottom - top) * (right - left));
				for (const std::uint32_t channel: sum)
				{
					rgb.push_back(static_cast<std::uint8_t>((channel + count / 2) / count));
				}
			}
		}
		constexpr int kQuality = 88;
		return stbi_write_jpg(PlatformPaths::PathToUtf8(path).c_str(), outWidth, outHeight, 3, rgb.data(), kQuality) != 0;
	}

	bool LoadPngRgba(const std::filesystem::path& path, std::vector<std::uint8_t>& outRgba, int& width, int& height)
	{
		int w = 0;
		int h = 0;
		int channels = 0;
		stbi_uc* data = stbi_load(path.string().c_str(), &w, &h, &channels, 4);
		if (data == nullptr || w <= 0 || h <= 0)
		{
			if (data != nullptr)
			{
				stbi_image_free(data);
			}
			return false;
		}
		outRgba.resize(static_cast<std::size_t>(w) * h * 4);
		std::memcpy(outRgba.data(), data, outRgba.size());
		stbi_image_free(data);
		width = w;
		height = h;
		return true;
	}
} // namespace aether::io
