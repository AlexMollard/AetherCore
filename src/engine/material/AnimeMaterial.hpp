#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>

#include <glm/glm.hpp>

namespace aether
{
	enum class AnimeMaterialRole : std::uint32_t
	{
		Cloth,
		Skin,
		Face,
		Hair,
		Eyes,
	};

	inline constexpr std::array<std::string_view, 5> kAnimeRoleNames{"cloth", "skin", "face", "hair", "eyes"};

	[[nodiscard]] constexpr std::string_view ToString(AnimeMaterialRole role) noexcept
	{
		return kAnimeRoleNames[static_cast<std::size_t>(role)];
	}

	[[nodiscard]] constexpr AnimeMaterialRole AnimeMaterialRoleFromString(std::string_view name) noexcept
	{
		for (std::size_t i = 0; i < kAnimeRoleNames.size(); ++i)
		{
			if (kAnimeRoleNames[i] == name)
			{
				return static_cast<AnimeMaterialRole>(i);
			}
		}
		return AnimeMaterialRole::Cloth;
	}

	// Authored toon surface, colours linear. Also the .material trailer's on-disk layout: bump
	// MATL_VERSION when it changes.
	struct AnimeMaterialSettings
	{
		AnimeMaterialRole role = AnimeMaterialRole::Cloth;
		glm::vec3 shadeColor{0.62f, 0.60f, 0.78f};
		float shadeThreshold = 0.05f;
		float shadeSoftness = 0.06f;
		glm::vec3 terminatorColor{0.0f};
		glm::vec3 rimColor{0.6f};
		float rimWidth = 0.008f;
		glm::vec3 outlineColor{0.22f, 0.18f, 0.24f};
		float outlineWidth = 1.6f;
		glm::vec3 highlightColor{0.0f};
		float highlightSize = 0.3f;
		float normalStrength = 0.5f;

		bool operator==(const AnimeMaterialSettings&) const = default;
	};

	static_assert(std::is_trivially_copyable_v<AnimeMaterialSettings> && sizeof(AnimeMaterialSettings) == 88);

	// The one field list behind TOML, scene files, the baker, validation and the editor panels.
	// visit(key, label, value, maximum, tooltip), where value is a float or a glm::vec3.
	template <typename Settings, typename Visitor>
	constexpr void ForEachAnimeField(Settings& s, Visitor&& visit)
	{
		visit("shade_color", "Shade Colour", s.shadeColor, 1.0f, "Multiplies the base colour where the sun does not reach");
		visit("shade_threshold", "Shade Threshold", s.shadeThreshold, 1.0f, "N.L at which the surface falls into shade");
		visit("shade_softness", "Shade Softness", s.shadeSoftness, 1.0f, "Half-width of the lit/shade edge");
		visit("terminator_color", "Terminator Tint", s.terminatorColor, 1.0f, "Warm band along the lit/shade edge; black disables it");
		visit("rim_color", "Rim Colour", s.rimColor, 4.0f, "Silhouette light, scaled by the sun; black disables it");
		visit("rim_width", "Rim Width (m)", s.rimWidth, 0.05f, "Width of the silhouette light in metres");
		visit("outline_color", "Outline Colour", s.outlineColor, 1.0f, "Multiplies the base colour along the ink line");
		visit("outline_width", "Outline Width (px)", s.outlineWidth, 8.0f, "Ink width in pixels of a 1080-line image; 0 disables it");
		visit("highlight_color", "Highlight Colour", s.highlightColor, 4.0f, "Hair ring or cloth glint; black disables it");
		visit("highlight_size", "Highlight Size", s.highlightSize, 1.0f, "Breadth of the highlight");
		visit("normal_strength", "Normal Strength", s.normalStrength, 2.0f, "Normal-map influence on toon lighting");
	}

	// Mirrors GpuAnimeMaterial in AnimeMaterial.slangh; shares its slot index with GpuMaterial.
	struct GpuAnimeMaterial
	{
		glm::vec4 shade{1.0f};      // rgb, threshold
		glm::vec4 terminator{0.0f}; // rgb, softness
		glm::vec4 rim{0.0f};        // rgb, width in metres
		glm::vec4 outline{0.0f};    // rgb, width in 1080-line pixels
		glm::vec4 highlight{0.0f};  // rgb, size
		std::uint32_t role = 0;
		float normalStrength = 0.0f;
		std::uint32_t _pad[2]{};

		bool operator==(const GpuAnimeMaterial&) const = default;
	};

	static_assert(offsetof(GpuAnimeMaterial, role) == 80);
	static_assert(sizeof(GpuAnimeMaterial) == 96);

	[[nodiscard]] inline GpuAnimeMaterial PackAnimeMaterial(const AnimeMaterialSettings& s) noexcept
	{
		return {
		        .shade = glm::vec4(s.shadeColor, s.shadeThreshold),
		        .terminator = glm::vec4(s.terminatorColor, s.shadeSoftness),
		        .rim = glm::vec4(s.rimColor, s.rimWidth),
		        .outline = glm::vec4(s.outlineColor, s.outlineWidth),
		        .highlight = glm::vec4(s.highlightColor, s.highlightSize),
		        .role = static_cast<std::uint32_t>(s.role),
		        .normalStrength = s.normalStrength,
		};
	}
} // namespace aether
