#include "editor/publish/PublishIcon.hpp"

#include <algorithm>
#include <array>
#include <cstring>

#include "io/FileUtil.hpp"
#include "io/ImageIO.hpp"

#ifdef _WIN32
#	ifndef WIN32_LEAN_AND_MEAN
#		define WIN32_LEAN_AND_MEAN
#	endif
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	include <Windows.h>
#endif

namespace aether::editor
{
	std::vector<std::uint8_t> ResizeIcon(const std::span<const std::uint8_t> rgba, const int side, const int targetSide)
	{
		std::vector<std::uint8_t> out(static_cast<std::size_t>(targetSide) * targetSide * 4);
		for (int y = 0; y < targetSide; ++y)
		{
			const int top = y * side / targetSide;
			const int bottom = std::max(top + 1, (y + 1) * side / targetSide);
			for (int x = 0; x < targetSide; ++x)
			{
				const int left = x * side / targetSide;
				const int right = std::max(left + 1, (x + 1) * side / targetSide);
				// Colour weighs by opacity, or a transparent edge would bleed its hidden colour in.
				std::array<std::uint64_t, 4> sum{};
				for (int sy = top; sy < bottom; ++sy)
				{
					for (int sx = left; sx < right; ++sx)
					{
						const std::uint8_t* pixel = &rgba[(static_cast<std::size_t>(sy) * side + sx) * 4];
						for (int channel = 0; channel < 3; ++channel)
						{
							sum[channel] += static_cast<std::uint64_t>(pixel[channel]) * pixel[3];
						}
						sum[3] += pixel[3];
					}
				}
				std::uint8_t* target = &out[(static_cast<std::size_t>(y) * targetSide + x) * 4];
				for (int channel = 0; channel < 3 && sum[3] != 0; ++channel)
				{
					target[channel] = static_cast<std::uint8_t>(sum[channel] / sum[3]);
				}
				target[3] = static_cast<std::uint8_t>(sum[3] / (static_cast<std::uint64_t>(bottom - top) * (right - left)));
			}
		}
		return out;
	}

	bool ApplyExecutableIcon(const std::filesystem::path& executable, const std::filesystem::path& png, const std::filesystem::path& scratch, std::string& error)
	{
		std::vector<std::uint8_t> rgba;
		int width = 0;
		int height = 0;
		if (!io::LoadPngRgba(png, rgba, width, height))
		{
			error = "it is not a readable PNG";
			return false;
		}
		if (width != height)
		{
			error = "it must be square, and is " + std::to_string(width) + " x " + std::to_string(height);
			return false;
		}
#ifdef _WIN32
#	pragma pack(push, 2)
		struct GroupEntry
		{
			std::uint8_t width, height, colors, reserved;
			std::uint16_t planes, bits;
			std::uint32_t bytes;
			std::uint16_t id;
		};
#	pragma pack(pop)
		// The ids the runtime's own icon leaves free; the language is the one rc.exe gave it.
		constexpr WORD kFirstId = 200;
		const WORD language = MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
		constexpr std::array<int, 5> kSides{16, 24, 32, 48, 256};
		constexpr std::array<std::uint16_t, 3> kHeader{0, 1, kSides.size()};

		std::vector<std::vector<std::byte>> images;
		std::vector<std::byte> group(sizeof(kHeader) + sizeof(GroupEntry) * kSides.size());
		std::memcpy(group.data(), kHeader.data(), sizeof(kHeader));
		for (std::size_t i = 0; i < kSides.size(); ++i)
		{
			const int side = kSides[i];
			const auto file = scratch / ("icon-" + std::to_string(side) + ".png");
			const auto bytes = io::WritePngRgba(file, ResizeIcon(rgba, width, side).data(), side, side) ? io::file_util::ReadBinary(file) : Expected<std::vector<std::byte>>(std::vector<std::byte>{});
			if (!bytes || bytes->empty())
			{
				error = "its smaller sizes could not be written";
				return false;
			}
			const auto shown = static_cast<std::uint8_t>(side == 256 ? 0 : side); // 0 means 256
			const GroupEntry entry{shown, shown, 0, 0, 1, 32, static_cast<std::uint32_t>(bytes->size()), static_cast<std::uint16_t>(kFirstId + i)};
			std::memcpy(group.data() + sizeof(kHeader) + i * sizeof(GroupEntry), &entry, sizeof(entry));
			images.push_back(*bytes);
		}

		const HANDLE update = BeginUpdateResourceW(executable.c_str(), FALSE);
		bool ok = update != nullptr;
		for (std::size_t i = 0; ok && i < images.size(); ++i)
		{
			ok = UpdateResourceW(update, MAKEINTRESOURCEW(3), MAKEINTRESOURCEW(kFirstId + i), language, images[i].data(), static_cast<DWORD>(images[i].size())) != FALSE;
		}
		// 101 is what Explorer shows and GLFW_ICON is what the window uses (AetherCoreEditor.rc.in).
		ok = ok && UpdateResourceW(update, MAKEINTRESOURCEW(14), MAKEINTRESOURCEW(101), language, group.data(), static_cast<DWORD>(group.size())) != FALSE;
		ok = ok && UpdateResourceW(update, MAKEINTRESOURCEW(14), L"GLFW_ICON", language, group.data(), static_cast<DWORD>(group.size())) != FALSE;
		if (update != nullptr)
		{
			ok = EndUpdateResourceW(update, ok ? FALSE : TRUE) != FALSE && ok;
		}
		if (!ok)
		{
			error = "Windows could not change the game's executable (error " + std::to_string(GetLastError()) + ")";
		}
		return ok;
#else
		static_cast<void>(executable);
		static_cast<void>(scratch);
		return true;
#endif
	}
} // namespace aether::editor
