#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "animation/AnimationBlend.hpp"
#include "scene/Entity.hpp"
#include "utils/Expected.hpp"

namespace aether
{
	class AnimationDatabase;
	class World;
	struct AnimationPoseSource;
	struct SkinnedMeshComponent;

	namespace assets
	{
		struct GltfAnimation;
		struct GltfAsset;
	} // namespace assets

	// Where an animator's clips come from when its SkinnedMeshComponent has no AnimationDatabase.
	// The native engine always has one (and ignores the catalog). The browser never does: its clips
	// are cooked glTF owned by the model loader, which implements this. `animator` is the entity
	// that carries the SkinnedMeshComponent. Clips owned by the component itself
	// (pendingExternalAnims) are counted after the catalog's.
	class ClipCatalog
	{
	public:
		virtual ~ClipCatalog() = default;
		[[nodiscard]] virtual std::uint32_t ClipCount(Entity animator) const = 0;
		[[nodiscard]] virtual std::string_view ClipName(Entity animator, std::uint32_t index) const = 0;
		// Longest channel key time of the clip, like AnimationDatabase::GetClipDuration.
		[[nodiscard]] virtual float ClipDuration(Entity animator, std::uint32_t index) const = 0;
		[[nodiscard]] virtual std::optional<std::uint32_t> FindNode(Entity, std::string_view) const = 0;
		[[nodiscard]] virtual std::uint32_t NodeCount(Entity) const { return 0; }
		// The skeleton and clip keys, for body masks and root motion. Null without one.
		[[nodiscard]] virtual const assets::GltfAsset* Model(Entity) const { return nullptr; }
		[[nodiscard]] virtual Expected<std::vector<glm::mat4>> SampleNodeWorld(Entity, const SkinnedMeshComponent&) const
		{
			AE_UNEXPECTED(AetherError::Asset("CPU pose sampling is unavailable for this clip catalog"));
		}
		virtual void Remap(Entity animator, assets::GltfAnimation& animation) const = 0;
		virtual void Compile(World& world, Entity entity) const = 0;
	};

	// The position keys one clip has for one node. A cubic key holds three values: in, value, out.
	struct TranslationTrack
	{
		std::uint32_t node = 0;
		bool step = false;
		bool cubic = false;
		std::span<const float> times;
		std::span<const glm::vec4> values;

		[[nodiscard]] glm::vec3 Key(std::size_t index) const
		{
			return glm::vec3(values[cubic ? index * 3 + 1 : index]);
		}

		[[nodiscard]] glm::vec3 Sample(float time) const;
	};

	[[nodiscard]] std::vector<TranslationTrack> TranslationTracks(const assets::GltfAsset& model, std::uint32_t clip);

	// One animator's clips and skeleton, from its AnimationDatabase or else from the catalog.
	class ClipSource
	{
	public:
		static constexpr std::uint32_t kNoClip = UINT32_MAX;

		ClipSource(const SkinnedMeshComponent& smc, Entity animator, const ClipCatalog* catalog);

		[[nodiscard]] bool HasClips() const { return m_db != nullptr || ClipCount() != 0; }
		[[nodiscard]] std::uint32_t ClipCount() const;
		[[nodiscard]] std::string_view ClipName(std::uint32_t clip) const;
		[[nodiscard]] std::uint32_t FindClip(std::string_view name) const; // kNoClip without one
		[[nodiscard]] float Duration(std::uint32_t clip) const; // 0 when out of range
		[[nodiscard]] std::uint32_t NodeCount() const;
		[[nodiscard]] std::int32_t NodeParent(std::uint32_t node) const; // -1 at the root
		[[nodiscard]] glm::mat4 BindLocal(std::uint32_t node) const;
		[[nodiscard]] std::optional<std::uint32_t> FindNode(std::string_view name) const;
		[[nodiscard]] std::vector<TranslationTrack> Translations(std::uint32_t clip) const;

	private:
		const AnimationDatabase* m_db = nullptr;
		const ClipCatalog* m_catalog = nullptr;
		const assets::GltfAsset* m_model = nullptr;
		Entity m_animator{};
	};

	// `root` and everything under it.
	[[nodiscard]] std::shared_ptr<const NodeMask> SubtreeMask(const ClipSource& source, std::uint32_t root);
} // namespace aether
