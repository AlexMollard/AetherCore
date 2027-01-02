#include "animation/ClipCatalog.hpp"

#include <algorithm>
#include <cstddef>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#if !defined(AETHERCORE_WEB_RUNTIME)
#	include "animation/AnimationDatabase.hpp"
#	include "rendering/RagdollSkinDrive.hpp"
#endif
#include "assets/GltfAsset.hpp"
#include "scene/Components.hpp"

namespace aether
{
	glm::vec3 TranslationTrack::Sample(float time) const
	{
		if (time <= times.front())
		{
			return Key(0);
		}
		if (time >= times.back())
		{
			return Key(times.size() - 1);
		}
		const auto hi = static_cast<std::size_t>(std::ranges::upper_bound(times, time) - times.begin());
		const auto lo = hi - 1;
		const glm::vec3 start = Key(lo);
		if (step)
		{
			return start;
		}
		const float duration = times[hi] - times[lo];
		const float alpha = (time - times[lo]) / duration;
		if (!cubic)
		{
			return glm::mix(start, Key(hi), alpha);
		}
		const float squared = alpha * alpha;
		const float cubed = squared * alpha;
		return (2.0f * cubed - 3.0f * squared + 1.0f) * start + (cubed - 2.0f * squared + alpha) * duration * glm::vec3(values[lo * 3 + 2]) + (-2.0f * cubed + 3.0f * squared) * Key(hi)
		       + (cubed - squared) * duration * glm::vec3(values[hi * 3]);
	}

	std::vector<TranslationTrack> TranslationTracks(const assets::GltfAsset& model, std::uint32_t clip)
	{
		std::vector<TranslationTrack> tracks;
		if (clip >= model.animations.size())
		{
			return tracks;
		}
		const auto& animation = model.animations[clip];
		for (const auto& channel: animation.channels)
		{
			const bool cubic = channel.interpolation == assets::GltfInterpolation::CubicSpline;
			if (channel.path != assets::GltfAnimationPath::Translation || channel.nodeIndex >= model.nodes.size() || channel.times.empty() || channel.values.size() < channel.times.size() * (cubic ? 3u : 1u)
			        || (animation.rootLocked && model.nodes[channel.nodeIndex].parentIndex == 0)) // not sampled either, see EvaluateModelPose
			{
				continue;
			}
			tracks.push_back({.node = channel.nodeIndex, .step = channel.interpolation == assets::GltfInterpolation::Step, .cubic = cubic, .times = channel.times, .values = channel.values});
		}
		return tracks;
	}

	ClipSource::ClipSource(const SkinnedMeshComponent& smc, Entity animator, const ClipCatalog* catalog)
	      : m_catalog(catalog), m_animator(animator)
	{
#if !defined(AETHERCORE_WEB_RUNTIME)
		if (smc.animDb != nullptr && smc.animDb->IsAlive() && smc.animDb->IsValid())
		{
			m_db = smc.animDb;
			return;
		}
#else
		(void) smc;
#endif
		m_model = catalog != nullptr ? catalog->Model(animator) : nullptr;
	}

	std::uint32_t ClipSource::ClipCount() const
	{
#if !defined(AETHERCORE_WEB_RUNTIME)
		if (m_db != nullptr)
		{
			return m_db->GetClipCount();
		}
#endif
		return m_catalog != nullptr ? m_catalog->ClipCount(m_animator) : 0;
	}

	std::string_view ClipSource::ClipName(std::uint32_t clip) const
	{
#if !defined(AETHERCORE_WEB_RUNTIME)
		if (m_db != nullptr)
		{
			return m_db->GetClipName(clip);
		}
#endif
		return m_catalog != nullptr ? m_catalog->ClipName(m_animator, clip) : std::string_view{};
	}

	std::uint32_t ClipSource::FindClip(std::string_view name) const
	{
		for (std::uint32_t clip = 0; clip < ClipCount(); ++clip)
		{
			if (ClipName(clip) == name)
			{
				return clip;
			}
		}
		return kNoClip;
	}

	float ClipSource::Duration(std::uint32_t clip) const
	{
#if !defined(AETHERCORE_WEB_RUNTIME)
		if (m_db != nullptr)
		{
			return m_db->GetClipDuration(clip);
		}
#endif
		return m_catalog != nullptr ? m_catalog->ClipDuration(m_animator, clip) : 0.0f;
	}

	std::uint32_t ClipSource::NodeCount() const
	{
#if !defined(AETHERCORE_WEB_RUNTIME)
		if (m_db != nullptr)
		{
			return static_cast<std::uint32_t>(m_db->GetNodeParents().size());
		}
#endif
		return m_model != nullptr ? static_cast<std::uint32_t>(m_model->nodes.size()) : 0;
	}

	std::int32_t ClipSource::NodeParent(std::uint32_t node) const
	{
#if !defined(AETHERCORE_WEB_RUNTIME)
		if (m_db != nullptr)
		{
			return m_db->GetNodeParents()[node];
		}
#endif
		return m_model->nodes[node].parentIndex;
	}

	glm::mat4 ClipSource::BindLocal(std::uint32_t node) const
	{
		const auto compose = [](const glm::vec3& translation, const glm::quat& rotation, const glm::vec3& scale)
		{
			return glm::translate(glm::mat4{1.0f}, translation) * glm::mat4_cast(rotation) * glm::scale(glm::mat4{1.0f}, scale);
		};
#if !defined(AETHERCORE_WEB_RUNTIME)
		if (m_db != nullptr)
		{
			const auto& q = m_db->GetBindRotations()[node];
			return compose(glm::vec3(m_db->GetBindTranslations()[node]), glm::quat{q.w, q.x, q.y, q.z}, glm::vec3(m_db->GetBindScales()[node]));
		}
#endif
		const auto& source = m_model->nodes[node];
		return source.hasMatrix ? source.matrix : compose(source.translation, source.rotation, source.scale);
	}

	std::optional<std::uint32_t> ClipSource::FindNode(std::string_view name) const
	{
#if !defined(AETHERCORE_WEB_RUNTIME)
		if (m_db != nullptr)
		{
			return FindNodeIndexByName(m_db->GetNodeNames(), name);
		}
#endif
		return m_catalog != nullptr ? m_catalog->FindNode(m_animator, name) : std::nullopt;
	}

	std::vector<TranslationTrack> ClipSource::Translations(std::uint32_t clip) const
	{
#if !defined(AETHERCORE_WEB_RUNTIME)
		if (m_db != nullptr)
		{
			return TranslationTracks(m_db->GetPoseSource(), clip);
		}
#endif
		return m_model != nullptr ? TranslationTracks(*m_model, clip) : std::vector<TranslationTrack>{};
	}

	std::shared_ptr<const NodeMask> SubtreeMask(const ClipSource& source, std::uint32_t root)
	{
		const std::uint32_t count = source.NodeCount();
		auto mask = std::make_shared<NodeMask>((count + 31u) / 32u, 0u);
		for (std::uint32_t node = 0; node < count; ++node)
		{
			auto current = static_cast<std::int64_t>(node);
			// The step limit ends the walk on a malformed, cyclic hierarchy.
			for (std::uint32_t steps = 0; current >= 0 && current < count && current != root && steps < count; ++steps)
			{
				current = source.NodeParent(static_cast<std::uint32_t>(current));
			}
			if (current == root)
			{
				(*mask)[node >> 5u] |= 1u << (node & 31u);
			}
		}
		return mask;
	}
} // namespace aether
