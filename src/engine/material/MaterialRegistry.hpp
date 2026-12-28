#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include "material/GpuMaterial.hpp"
#include "material/AnimeMaterial.hpp"
#include "material/MaterialHandle.hpp"
#include "material/MaterialTemplate.hpp"
#include "material/TextureHandle.hpp"

namespace aether
{
	class IMaterialSlotSink;
	class TextureRegistry;
	struct MaterialAsset;

	class MaterialRegistry
	{
	public:
		MaterialRegistry(IMaterialSlotSink& sink, TextureRegistry& textures);

		void InitializeDefault(const MaterialAsset& defaultAsset);

		[[nodiscard]] MaterialHandle Acquire(const MaterialAsset& asset);
		[[nodiscard]] bool AddRef(MaterialHandle handle);
		// Retain the material and its texture dependencies by GPU slot.
		[[nodiscard]] MaterialHandle FindAndAcquireSlot(std::uint32_t slot);
		void Release(MaterialHandle handle);
		[[nodiscard]] std::uint32_t ResolveSlot(MaterialHandle handle) const;

		bool TryDescribe(MaterialHandle handle, MaterialAsset& out) const;
		// Packed GpuMaterial flags, 0 for a dead or stale handle. Cheap enough to ask per
		// entity per frame, unlike TryDescribe, which copies the whole authored material.
		[[nodiscard]] std::uint32_t GetFlags(MaterialHandle handle) const;
		[[nodiscard]] bool TryGetAnimeMaterial(std::uint32_t slot, AnimeMaterialSettings& out) const;
		[[nodiscard]] std::uint64_t GetAnimeGeneration() const;

		[[nodiscard]] MaterialHandle DefaultHandle() const
		{
			return m_defaultHandle;
		}

	private:
		struct SlotEntry
		{
			GpuMaterial packed{};
			std::uint64_t hash = 0;
			std::uint32_t refcount = 0;
			std::uint32_t generation = 0;
			bool alive = false;
			TextureHandle textures[5]{};
			// The one authored field PackMaterial cannot round-trip: GpuMaterial
			// is pipeline-agnostic, so the template lives here for TryDescribe.
			MaterialTemplate templateDesc{};
			std::optional<AnimeMaterialSettings> anime;
		};

		IMaterialSlotSink& m_sink;
		TextureRegistry& m_textures;
		mutable std::mutex m_mutex;
		std::vector<SlotEntry> m_slots;
		std::unordered_multimap<std::uint64_t, std::uint32_t> m_hashToSlot;
		MaterialHandle m_defaultHandle{};
		std::uint32_t m_defaultSlot = 0xFFFFFFFFu;
		std::uint64_t m_animeGeneration = 0;
	};
} // namespace aether
