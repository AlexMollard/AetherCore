#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <glm/glm.hpp>

namespace aether
{
	enum class AnimeMaterialRole : std::uint32_t
	{
		Generic,
		Skin,
		Face,
		Hair,
		Clothing,
		Eyes,
		Accessories,
	};

	[[nodiscard]] inline const char* ToString(const AnimeMaterialRole role) noexcept
	{
		switch (role)
		{
			case AnimeMaterialRole::Skin:
				return "skin";
			case AnimeMaterialRole::Face:
				return "face";
			case AnimeMaterialRole::Hair:
				return "hair";
			case AnimeMaterialRole::Clothing:
				return "clothing";
			case AnimeMaterialRole::Eyes:
				return "eyes";
			case AnimeMaterialRole::Accessories:
				return "accessories";
			case AnimeMaterialRole::Generic:
			default:
				return "generic";
		}
	}

	[[nodiscard]] inline AnimeMaterialRole AnimeMaterialRoleFromString(const std::string_view value) noexcept
	{
		if (value == "skin") return AnimeMaterialRole::Skin;
		if (value == "face") return AnimeMaterialRole::Face;
		if (value == "hair") return AnimeMaterialRole::Hair;
		if (value == "clothing") return AnimeMaterialRole::Clothing;
		if (value == "eyes") return AnimeMaterialRole::Eyes;
		if (value == "accessories") return AnimeMaterialRole::Accessories;
		return AnimeMaterialRole::Generic;
	}

	struct AnimeMaterialSettings
	{
		AnimeMaterialRole role = AnimeMaterialRole::Generic;
		float shadowThreshold = 0.42f;
		float shadowThreshold2 = 0.18f;
		float shadowSoftness = 0.04f;
		glm::vec3 shadowColor{0.28f, 0.34f, 0.52f};
		glm::vec3 outlineColor{0.035f, 0.045f, 0.07f};
		float outlineWidthPixels = 1.25f;
		glm::vec3 rimColor{0.55f, 0.72f, 1.0f};
		float rimIntensity = 0.35f;
		float rimPower = 3.0f;
		float normalStrength = 0.6f;
		bool faceShadow = false;
		float faceShadowStrength = 0.5f;

		bool operator==(const AnimeMaterialSettings&) const = default;
	};

	struct GpuAnimeMaterial
	{
		static constexpr std::uint32_t kFaceShadow = 1u << 0u;

		glm::vec4 shadowParams{0.42f, 0.18f, 0.04f, 0.5f};
		glm::vec4 shadowColor{0.28f, 0.34f, 0.52f, 1.0f};
		glm::vec4 outlineColor{0.035f, 0.045f, 0.07f, 1.0f};
		glm::vec4 rimColor{0.55f, 0.72f, 1.0f, 1.0f};
		glm::vec4 styleParams{1.25f, 0.35f, 3.0f, 0.6f};
		std::uint32_t role = 0;
		std::uint32_t flags = 0;
		std::uint32_t padding0 = 0;
		std::uint32_t padding1 = 0;

		bool operator==(const GpuAnimeMaterial&) const = default;
	};

	static_assert(sizeof(GpuAnimeMaterial) == 96, "GpuAnimeMaterial size changed - update AnimeMaterial.slangh.");
	static_assert(offsetof(GpuAnimeMaterial, role) == 80);

	[[nodiscard]] inline GpuAnimeMaterial PackAnimeMaterial(const AnimeMaterialSettings& settings)
	{
		return {
		        .shadowParams = {settings.shadowThreshold, settings.shadowThreshold2, settings.shadowSoftness, settings.faceShadowStrength},
		        .shadowColor = glm::vec4(settings.shadowColor, 1.0f),
		        .outlineColor = glm::vec4(settings.outlineColor, 1.0f),
		        .rimColor = glm::vec4(settings.rimColor, 1.0f),
		        .styleParams = {settings.outlineWidthPixels, settings.rimIntensity, settings.rimPower, settings.normalStrength},
		        .role = static_cast<std::uint32_t>(settings.role),
		        .flags = settings.faceShadow ? GpuAnimeMaterial::kFaceShadow : 0u,
		};
	}
} // namespace aether
