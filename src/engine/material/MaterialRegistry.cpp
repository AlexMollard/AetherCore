#include "material/MaterialRegistry.hpp"

#include <cstring>

#include "material/IMaterialSlotSink.hpp"
#include "material/MaterialAsset.hpp"
#include "material/MaterialPacking.hpp"
#include "material/TextureRegistry.hpp"
#include "utils/Logger.hpp"

namespace aether
{
	MaterialRegistry::MaterialRegistry(IMaterialSlotSink& sink, TextureRegistry& textures)
	      : m_sink(sink), m_textures(textures)
	{
		m_slots.resize(sink.Capacity());
	}

	void MaterialRegistry::InitializeDefault(const MaterialAsset& defaultAsset)
	{
		const MaterialHandle h = Acquire(defaultAsset);
		if (h.IsValid())
		{
			const std::scoped_lock lock(m_mutex);
			m_defaultHandle = h;
			m_defaultSlot = h.index;
			return;
		}

		// Acquire failed - the sink could not allocate (uninitialised buffer, or
		// all 4096 slots live). kInvalidIndex is not a slot the renderer can
		// safely index MaterialBuffer with, so pin slot 0 and write the default
		// material's bytes there: every fallback stays in bounds, and only the
		// WHICH material shows is wrong - and only when the sink was full.
		const GpuMaterial packed = PackMaterial(defaultAsset, m_textures);
		AE_ERROR(LogCategory::Engine, "MaterialRegistry: default material allocation failed - pinning slot 0 as the fallback");
		const std::scoped_lock lock(m_mutex);
		m_sink.Write(0u, packed);
		m_defaultHandle = h;
		m_defaultSlot = 0u;
	}

	MaterialHandle MaterialRegistry::Acquire(const MaterialAsset& asset)
	{
		const GpuMaterial packed = PackMaterial(asset, m_textures);
		// The template is part of the cache identity: two materials with the same
		// GPU state but different shaders must not share a slot, because the slot
		// is also where TryDescribe reads the template back from.
		std::uint64_t hash = utils::Fnv1a(&packed, sizeof(packed)) ^ HashMaterialTemplate(asset.templateDesc);
		if (asset.anime.has_value())
		{
			const GpuAnimeMaterial anime = PackAnimeMaterial(*asset.anime);
			hash ^= utils::Fnv1a(&anime, sizeof(anime));
		}

		const std::scoped_lock lock(m_mutex);

		auto range = m_hashToSlot.equal_range(hash);
		for (auto it = range.first; it != range.second; ++it)
		{
			const std::uint32_t slot = it->second;
			SlotEntry& e = m_slots[slot];
			if (e.alive && e.packed == packed && e.templateDesc == asset.templateDesc && e.anime == asset.anime)
			{
				++e.refcount;
				return MaterialHandle{slot, e.generation};
			}
		}

		const std::uint32_t slot = m_sink.AllocateSlot();
		if (slot == IMaterialSlotSink::kInvalidSlot || slot >= m_slots.size())
		{
			// default slot for it, and Release() is a safe no-op - so this never
			return MaterialHandle{};
		}

		m_sink.Write(slot, packed);
		SlotEntry& e = m_slots[slot];
		e.packed = packed;
		e.hash = hash;
		e.refcount = 1;
		e.alive = true;
		e.templateDesc = asset.templateDesc;
		e.anime = asset.anime;
		if (asset.anime.has_value())
		{
			++m_animeGeneration;
		}
		const TextureHandle assetTextures[5] = {asset.albedoTex, asset.normalTex, asset.metallicRoughnessTex, asset.occlusionTex, asset.emissiveTex};
		for (int i = 0; i < 5; ++i)
		{
			e.textures[i] = assetTextures[i];
			if (assetTextures[i].IsValid())
			{
				m_textures.AddRef(assetTextures[i]);
			}
		}
		m_hashToSlot.emplace(hash, slot);
		return MaterialHandle{slot, e.generation};
	}

	bool MaterialRegistry::AddRef(MaterialHandle handle)
	{
		const std::scoped_lock lock(m_mutex);
		if (!handle.IsValid() || handle.index >= m_slots.size()) return false;
		auto& entry = m_slots[handle.index];
		if (!entry.alive || entry.generation != handle.generation) return false;
		++entry.refcount;
		return true;
	}

	MaterialHandle MaterialRegistry::FindAndAcquireSlot(std::uint32_t slot)
	{
		const std::scoped_lock lock(m_mutex);
		if (slot >= m_slots.size() || !m_slots[slot].alive) return {};
		auto& entry = m_slots[slot];
		++entry.refcount;
		return MaterialHandle{slot, entry.generation};
	}

	void MaterialRegistry::Release(MaterialHandle handle)
	{
		const std::scoped_lock lock(m_mutex);
		if (!handle.IsValid() || handle.index >= m_slots.size())
		{
			return;
		}
		SlotEntry& e = m_slots[handle.index];
		if (!e.alive || e.generation != handle.generation)
		{
			return;
		}
		if (--e.refcount > 0)
		{
			return;
		}

		auto range = m_hashToSlot.equal_range(e.hash);
		for (auto it = range.first; it != range.second; ++it)
		{
			if (it->second == handle.index)
			{
				m_hashToSlot.erase(it);
				break;
			}
		}
		for (auto& texture: e.textures)
		{
			if (texture.IsValid())
			{
				m_textures.Release(texture);
				texture = TextureHandle{};
			}
		}
		e.alive = false;
		if (e.anime.has_value())
		{
			++m_animeGeneration;
		}
		e.anime.reset();
		++e.generation;
		m_sink.FreeSlot(handle.index);
	}

	std::uint32_t MaterialRegistry::ResolveSlot(MaterialHandle handle) const
	{
		const std::scoped_lock lock(m_mutex);
		if (handle.IsValid() && handle.index < m_slots.size())
		{
			const SlotEntry& e = m_slots[handle.index];
			if (e.alive && e.generation == handle.generation)
			{
				return handle.index;
			}
		}
		return m_defaultSlot;
	}

	std::uint32_t MaterialRegistry::GetFlags(MaterialHandle handle) const
	{
		const std::scoped_lock lock(m_mutex);
		if (!handle.IsValid() || handle.index >= m_slots.size())
		{
			return 0u;
		}
		const SlotEntry& e = m_slots[handle.index];
		return (e.alive && e.generation == handle.generation) ? e.packed.flags : 0u;
	}

	bool MaterialRegistry::TryDescribe(MaterialHandle handle, MaterialAsset& out) const
	{
		const std::scoped_lock lock(m_mutex);
		if (!handle.IsValid() || handle.index >= m_slots.size())
		{
			return false;
		}
		const SlotEntry& e = m_slots[handle.index];
		if (!e.alive || e.generation != handle.generation)
		{
			return false;
		}

		const GpuMaterial& g = e.packed;
		out = MaterialAsset{};
		out.baseColorFactor = g.baseColorFactor;
		out.metallicFactor = g.metallicFactor;
		out.roughnessFactor = g.roughnessFactor;
		out.occlusionStrength = g.occlusionStrength;
		out.alphaCutoff = g.alphaCutoff;
		out.emissiveFactor = glm::vec3(g.emissiveFactor);
		out.doubleSided = (g.flags & GpuMaterial::kDoubleSided) != 0;
		out.alphaBlend = (g.flags & GpuMaterial::kAlphaBlend) != 0;
		out.additiveBlend = (g.flags & GpuMaterial::kAdditiveBlend) != 0;
		out.alphaMask = (g.flags & GpuMaterial::kAlphaMask) != 0;
		out.modulateVertexColor = (g.flags & GpuMaterial::kModulateVertexColor) != 0;
		out.receiveShadows = (g.flags & GpuMaterial::kNoReceiveShadows) == 0;
		out.foliage = (g.flags & GpuMaterial::kFoliage) != 0;
		out.grass = (g.flags & GpuMaterial::kGrass) != 0;
		out.grassWindStrength = g.distanceFade.z;
		out.grassParams = g.grassParams;
		out.bakedLighting = (g.flags & GpuMaterial::kBakedLighting) != 0;
		out.objectLit = (g.flags & GpuMaterial::kObjectLit) != 0;
		out.sky = (g.flags & GpuMaterial::kSky) != 0;
		out.lightShaft = (g.flags & GpuMaterial::kLightShaft) != 0;
		out.gem = (g.flags & GpuMaterial::kGem) != 0;
		out.sheen = (g.flags & GpuMaterial::kSheen) != 0;
		out.water = (g.flags & GpuMaterial::kWater) != 0;
		out.character = (g.flags & GpuMaterial::kCharacter) != 0;
		// Without this a captured material (scene save, prefab bake) lost its scroll
		// velocity and the sea/waterfalls/sky dome froze - the shader animates purely
		// from this value and the frame clock.
		out.uvScroll = g.uvScroll;
		out.distanceFade = glm::vec2(g.distanceFade);
		out.albedoTex = e.textures[0];
		out.normalTex = e.textures[1];
		out.metallicRoughnessTex = e.textures[2];
		out.occlusionTex = e.textures[3];
		out.emissiveTex = e.textures[4];
		out.templateDesc = e.templateDesc;
		out.anime = e.anime;
		return true;
	}

	bool MaterialRegistry::TryGetAnimeMaterial(const std::uint32_t slot, AnimeMaterialSettings& out) const
	{
		const std::scoped_lock lock(m_mutex);
		if (slot >= m_slots.size() || !m_slots[slot].alive || !m_slots[slot].anime.has_value())
		{
			return false;
		}
		out = *m_slots[slot].anime;
		return true;
	}

	std::uint64_t MaterialRegistry::GetAnimeGeneration() const
	{
		const std::scoped_lock lock(m_mutex);
		return m_animeGeneration;
	}
} // namespace aether
