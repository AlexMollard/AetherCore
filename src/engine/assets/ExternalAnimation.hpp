#pragma once

#include "assets/GltfAsset.hpp"
#include "BinaryFormats.hpp"
#include "utils/BinaryReader.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>

#include <glm/gtc/type_ptr.hpp>

namespace aether::assets
{
	inline std::optional<GltfAnimation> ParseExternalAnimation(const std::vector<std::byte>& data)
	{
		BinaryReader reader(data);
#pragma pack(push, 1)

		struct Header
		{
			char magic[4];
			std::uint32_t version, channels;
			std::uint16_t nameLength;
		};

#pragma pack(pop)
		Header header{};
		if (!reader.TryRead(header) || std::memcmp(header.magic, ANIM_MAGIC, 4) != 0 || header.version < 1 || header.version > ANIM_VERSION || header.channels > 65536)
		{
			return {};
		}
		std::uint16_t flags = 0;
		if (header.version >= 3 && !reader.TryRead(flags))
		{
			return {};
		}
		if ((flags & ~(ANIM_FLAG_HAS_BONE_NAMES | ANIM_FLAG_HUMANOID)) != 0 || flags == ANIM_FLAG_HUMANOID || !reader.CanRead(header.nameLength))
		{
			return {};
		}
		GltfAnimation animation;
		animation.name.assign(reinterpret_cast<const char*>(reader.Data()), header.nameLength);
		reader.Advance(header.nameLength);
		const std::size_t channelHeaderSize = header.version >= 5 ? sizeof(ChannelHeaderDiskV5) : sizeof(ChannelHeaderDisk);
		if (static_cast<std::uint64_t>(header.channels) * channelHeaderSize > reader.Remaining())
		{
			return {};
		}
		animation.channels.reserve(header.channels);
		for (std::uint32_t i = 0; i < header.channels; ++i)
		{
			ChannelHeaderDisk disk{};
			std::uint32_t morphTargetCount = 0;
			if (header.version >= 5)
			{
				ChannelHeaderDiskV5 diskV5{};
				if (!reader.TryRead(diskV5))
				{
					return {};
				}
				disk = diskV5.channel;
				morphTargetCount = diskV5.morphTargetCount;
			}
			else if (!reader.TryRead(disk))
			{
				return {};
			}
			if (disk.path > 3 || disk.interp > 2 || disk.keyCount == 0 || disk.keyCount > (1u << 20)
			        || (disk.path == 3 && (header.version < 5 || morphTargetCount == 0 || morphTargetCount > 1024))
			        || (disk.path != 3 && morphTargetCount != 0))
			{
				return {};
			}
			GltfAnimationChannel channel;
			channel.nodeIndex = disk.nodeIndex;
			channel.path = static_cast<GltfAnimationPath>(disk.path);
			channel.interpolation = static_cast<GltfInterpolation>(disk.interp);
			channel.morphTargetCount = morphTargetCount;
			if (flags & ANIM_FLAG_HAS_BONE_NAMES)
			{
				std::uint16_t length = 0;
				if (!reader.TryRead(length) || !reader.CanRead(length))
				{
					return {};
				}
				channel.boneName.assign(reinterpret_cast<const char*>(reader.Data()), length);
				reader.Advance(length);
			}
			if (flags & ANIM_FLAG_HUMANOID)
			{
				HumanoidBindDisk bind;
				if (!reader.TryRead(bind))
				{
					return {};
				}
				channel.humanoid = HumanoidBind{
				        .before = glm::quat(bind.before[3], bind.before[0], bind.before[1], bind.before[2]),
				        .after = glm::quat(bind.after[3], bind.after[0], bind.after[1], bind.after[2]),
				        .origin = glm::make_vec3(bind.origin),
				        .linear = glm::make_mat3(bind.linear),
				};
			}
			const std::size_t valuesPerKey = (channel.interpolation == GltfInterpolation::CubicSpline ? 3u : 1u) * (morphTargetCount != 0 ? morphTargetCount : 1u);
			const std::size_t valueCount = static_cast<std::size_t>(disk.keyCount) * valuesPerKey;
			if (static_cast<std::uint64_t>(disk.keyCount) * sizeof(float) + static_cast<std::uint64_t>(valueCount) * sizeof(glm::vec4) > reader.Remaining())
			{
				return {};
			}
			channel.times.resize(disk.keyCount);
			reader.ReadRaw(channel.times.data(), disk.keyCount * sizeof(float));
			channel.values.resize(valueCount);
			float previous = -1.0f;
			for (float time: channel.times)
			{
				if (!std::isfinite(time) || time < 0 || time <= previous)
				{
					return {};
				}
				previous = time;
			}
			for (auto& value: channel.values)
			{
				float components[4];
				reader.ReadRaw(components, sizeof(components));
				for (float component: components)
				{
					if (!std::isfinite(component))
					{
						return {};
					}
				}
				value = glm::vec4(components[0], components[1], components[2], components[3]);
			}
			animation.channels.push_back(std::move(channel));
		}
		if (reader.Remaining() != 0)
		{
			return {};
		}
		return animation;
	}

	// Rewrites one humanoid channel from its own rig's rest pose onto the target's. Returns false
	// for channels that only describe the source's proportions, which must not be copied.
	inline bool RetargetHumanoidChannel(GltfAnimationChannel& channel, const HumanoidRig& target)
	{
		if (channel.path == GltfAnimationPath::Weights)
		{
			return true;
		}
		const HumanoidBind to = target.Bind(channel.nodeIndex);
		const HumanoidBind& from = *channel.humanoid;
		if (channel.path == GltfAnimationPath::Rotation)
		{
			const glm::quat before = glm::inverse(to.before) * from.before;
			const glm::quat after = from.after * glm::inverse(to.after);
			for (glm::vec4& value: channel.values)
			{
				// Linear in the key, so cubic tangents go through the same product.
				const glm::quat q = before * glm::quat(value.w, value.x, value.y, value.z) * after;
				value = {q.x, q.y, q.z, q.w};
			}
			return true;
		}
		if (channel.path != GltfAnimationPath::Translation || CanonicalExternalBoneName(StripExternalBonePrefix(channel.boneName)) != "hips")
		{
			return false;
		}
		const glm::mat3 linear = glm::inverse(to.linear) * from.linear;
		const std::size_t stride = channel.interpolation == GltfInterpolation::CubicSpline ? 3 : 1;
		for (std::size_t i = 0; i < channel.values.size(); ++i)
		{
			const bool tangent = stride == 3 && i % 3 != 1;
			const glm::vec3 value(channel.values[i]);
			channel.values[i] = glm::vec4(tangent ? linear * value : to.origin + linear * (value - from.origin), 0.0f);
		}
		return true;
	}

	// Takes out the ground a clip covers from its first key to its last, so it walks on the spot
	// but keeps the bob and sway of the hips.
	inline void RemoveTravel(GltfAnimationChannel& channel)
	{
		const float duration = channel.times.empty() ? 0.0f : channel.times.back() - channel.times.front();
		channel.inPlace = true;
		if (duration <= 0.0f)
		{
			return;
		}
		const std::size_t stride = channel.interpolation == GltfInterpolation::CubicSpline ? 3 : 1;
		const std::size_t point = stride / 2;
		const glm::vec4 velocity = (channel.values[(channel.times.size() - 1) * stride + point] - channel.values[point]) / duration;
		for (std::size_t key = 0; key < channel.times.size(); ++key)
		{
			channel.values[key * stride + point] -= velocity * (channel.times[key] - channel.times.front());
			if (stride == 3)
			{
				channel.values[key * stride] -= velocity;
				channel.values[key * stride + 2] -= velocity;
			}
		}
	}

	// `target` is the rest pose of the skeleton `joints` index into. Without one (or when either
	// side is not a humanoid) channels are matched by name and their keys are left alone.
	inline void RemapExternalAnimation(GltfAnimation& animation, std::span<const std::uint32_t> joints, const auto& nodeName, const HumanoidRig& target = {})
	{
		std::unordered_map<std::string, std::uint32_t> names;
		for (auto node: joints)
		{
			std::string name(nodeName(node));
			if (name.empty())
			{
				continue;
			}
			names[name] = node;
			const auto bare = StripExternalBonePrefix(name);
			if (bare != name)
			{
				names.try_emplace(bare, node);
			}
			names.try_emplace(CanonicalExternalBoneName(bare), node);
			for (const char* prefix: {"mixamorig:", "mixamorig_", "Armature_"})
			{
				names.try_emplace(prefix + bare, node);
			}
		}
		for (auto& channel: animation.channels)
		{
			if (!channel.boneName.empty())
			{
				auto found = names.find(channel.boneName);
				if (found == names.end())
					found = names.find(StripExternalBonePrefix(channel.boneName));
				if (found == names.end())
					found = names.find(CanonicalExternalBoneName(StripExternalBonePrefix(channel.boneName)));
				channel.nodeIndex = found != names.end() ? found->second : UINT32_MAX;
			}
			else
			{
				channel.nodeIndex = channel.nodeIndex < joints.size() ? joints[channel.nodeIndex] : UINT32_MAX;
			}
		}
		if (target.IsValid())
		{
			std::erase_if(animation.channels,
			        [&target](GltfAnimationChannel& channel) { return channel.humanoid && channel.nodeIndex != UINT32_MAX && IsHumanoidBone(channel.boneName) && !RetargetHumanoidChannel(channel, target); });
			for (auto& channel: animation.channels)
			{
				// Once retargeted, the only humanoid translation left is the hips'.
				if (animation.rootLocked && channel.humanoid && channel.path == GltfAnimationPath::Translation && IsHumanoidBone(channel.boneName))
				{
					RemoveTravel(channel);
				}
			}
		}
	}
} // namespace aether::assets
