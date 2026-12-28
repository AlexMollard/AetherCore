#include "material/MaterialPacking.hpp"

#include "material/MaterialAsset.hpp"
#include "material/TextureRegistry.hpp"

namespace aether
{
	GpuMaterial PackMaterial(const MaterialAsset& a, const TextureRegistry& textures)
	{
		GpuMaterial g{};
		g.baseColorFactor = a.baseColorFactor;
		g.metallicFactor = a.metallicFactor;
		g.roughnessFactor = a.roughnessFactor;
		g.occlusionStrength = a.occlusionStrength;
		g.alphaCutoff = a.alphaCutoff;
		g.emissiveFactor = glm::vec4(a.emissiveFactor, 0.0f);

		std::uint32_t flags = 0u;
		if (a.doubleSided)
		{
			flags |= GpuMaterial::kDoubleSided;
		}
		if (a.alphaBlend)
		{
			flags |= GpuMaterial::kAlphaBlend;
		}
		if (a.additiveBlend)
		{
			flags |= GpuMaterial::kAdditiveBlend;
		}
		if (a.alphaMask)
		{
			flags |= GpuMaterial::kAlphaMask;
		}
		if (a.modulateVertexColor)
		{
			flags |= GpuMaterial::kModulateVertexColor;
		}
		if (!a.receiveShadows)
		{
			flags |= GpuMaterial::kNoReceiveShadows;
		}
		if (a.foliage)
		{
			flags |= GpuMaterial::kFoliage;
		}
		if (a.sky)
		{
			flags |= GpuMaterial::kSky;
		}
		if (a.lightShaft)
		{
			flags |= GpuMaterial::kLightShaft;
		}
		if (a.bakedLighting)
		{
			flags |= GpuMaterial::kBakedLighting;
		}
		if (a.objectLit)
		{
			flags |= GpuMaterial::kObjectLit;
		}
		if (a.gem)
		{
			flags |= GpuMaterial::kGem;
		}
		if (a.sheen)
		{
			flags |= GpuMaterial::kSheen;
		}
		if (a.water)
		{
			flags |= GpuMaterial::kWater;
		}
		if (a.character)
		{
			flags |= GpuMaterial::kCharacter;
		}
		if (a.grass)
		{
			flags |= GpuMaterial::kGrass;
		}
		if (a.anime.has_value())
		{
			flags |= GpuMaterial::kAnime;
		}
		g.flags = flags;
		g.uvScroll = a.uvScroll;
		g.distanceFade = glm::vec4(a.distanceFade, a.grassWindStrength, 0.0f);
		g.grassParams = a.grassParams;

		auto slotFor = [&textures](const TextureHandle h) -> std::uint32_t
		{
			return h.IsValid() ? textures.ResolveSlot(h) : GpuMaterial::kNoTexture;
		};

		g.albedoSlot = slotFor(a.albedoTex);
		g.normalSlot = slotFor(a.normalTex);
		g.metallicRoughnessSlot = slotFor(a.metallicRoughnessTex);
		g.occlusionSlot = slotFor(a.occlusionTex);
		g.emissiveSlot = slotFor(a.emissiveTex);
		return g;
	}
} // namespace aether
