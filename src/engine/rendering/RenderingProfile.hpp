#pragma once

#include <optional>
#include <string_view>

namespace aether
{
	enum class RenderingProfile
	{
		Pbr,
		AnimeNpr,
		Sprite2D,
		Hd2D,
		Custom,
	};

	[[nodiscard]] constexpr std::string_view ToString(RenderingProfile profile) noexcept
	{
		switch (profile)
		{
			case RenderingProfile::AnimeNpr:
				return "anime_npr";
			case RenderingProfile::Sprite2D:
				return "sprite_2d";
			case RenderingProfile::Hd2D:
				return "hd2d";
			case RenderingProfile::Custom:
				return "custom";
			case RenderingProfile::Pbr:
			default:
				return "pbr";
		}
	}

	[[nodiscard]] constexpr std::optional<RenderingProfile> RenderingProfileFromString(std::string_view value) noexcept
	{
		if (value == "pbr")
		{
			return RenderingProfile::Pbr;
		}
		if (value == "anime_npr")
		{
			return RenderingProfile::AnimeNpr;
		}
		if (value == "sprite_2d")
		{
			return RenderingProfile::Sprite2D;
		}
		if (value == "hd2d")
		{
			return RenderingProfile::Hd2D;
		}
		if (value == "custom")
		{
			return RenderingProfile::Custom;
		}
		return std::nullopt;
	}
} // namespace aether
