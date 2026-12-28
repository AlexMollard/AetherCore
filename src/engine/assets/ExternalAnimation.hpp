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
		if ((flags & ~ANIM_FLAG_HAS_BONE_NAMES) != 0 || !reader.CanRead(header.nameLength))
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

	inline std::string StripExternalBonePrefix(std::string name)
	{
		for (const char* prefix: {"mixamorig:", "mixamorig_", "Armature_"})
		{
			const auto length = std::strlen(prefix);
			if (name.size() > length && name.compare(0, length, prefix) == 0)
			{
				return name.substr(length);
			}
		}
		return name;
	}

	inline std::string CanonicalExternalBoneName(std::string_view name)
	{
		struct Alias
		{
			std::string_view first;
			std::string_view second;
			std::string_view canonical;
		};
		static constexpr Alias aliases[] = {
		    {"Hips", "J_Bip_C_Hips", "hips"},
		    {"Spine", "J_Bip_C_Spine", "spine"},
		    {"Spine1", "J_Bip_C_Chest", "chest"},
		    {"Spine2", "J_Bip_C_UpperChest", "upperchest"},
		    {"Neck", "J_Bip_C_Neck", "neck"},
		    {"Head", "J_Bip_C_Head", "head"},
		    {"LeftShoulder", "J_Bip_L_Shoulder", "leftshoulder"},
		    {"LeftArm", "J_Bip_L_UpperArm", "leftupperarm"},
		    {"LeftForeArm", "J_Bip_L_LowerArm", "leftlowerarm"},
		    {"LeftHand", "J_Bip_L_Hand", "lefthand"},
		    {"LeftUpLeg", "J_Bip_L_UpperLeg", "leftupperleg"},
		    {"LeftLeg", "J_Bip_L_LowerLeg", "leftlowerleg"},
		    {"LeftFoot", "J_Bip_L_Foot", "leftfoot"},
		    {"LeftToeBase", "J_Bip_L_ToeBase", "lefttoebase"},
		    {"RightShoulder", "J_Bip_R_Shoulder", "rightshoulder"},
		    {"RightArm", "J_Bip_R_UpperArm", "rightupperarm"},
		    {"RightForeArm", "J_Bip_R_LowerArm", "rightlowerarm"},
		    {"RightHand", "J_Bip_R_Hand", "righthand"},
		    {"RightUpLeg", "J_Bip_R_UpperLeg", "rightupperleg"},
		    {"RightLeg", "J_Bip_R_LowerLeg", "rightlowerleg"},
		    {"RightFoot", "J_Bip_R_Foot", "rightfoot"},
		    {"RightToeBase", "J_Bip_R_ToeBase", "righttoebase"},
		    {"LeftHandThumb1", "J_Bip_L_Thumb1", "leftthumb1"},
		    {"LeftHandThumb2", "J_Bip_L_Thumb2", "leftthumb2"},
		    {"LeftHandThumb3", "J_Bip_L_Thumb3", "leftthumb3"},
		    {"LeftHandIndex1", "J_Bip_L_Index1", "leftindex1"},
		    {"LeftHandIndex2", "J_Bip_L_Index2", "leftindex2"},
		    {"LeftHandIndex3", "J_Bip_L_Index3", "leftindex3"},
		    {"LeftHandMiddle1", "J_Bip_L_Middle1", "leftmiddle1"},
		    {"LeftHandMiddle2", "J_Bip_L_Middle2", "leftmiddle2"},
		    {"LeftHandMiddle3", "J_Bip_L_Middle3", "leftmiddle3"},
		    {"LeftHandRing1", "J_Bip_L_Ring1", "leftring1"},
		    {"LeftHandRing2", "J_Bip_L_Ring2", "leftring2"},
		    {"LeftHandRing3", "J_Bip_L_Ring3", "leftring3"},
		    {"LeftHandPinky1", "J_Bip_L_Little1", "leftlittle1"},
		    {"LeftHandPinky2", "J_Bip_L_Little2", "leftlittle2"},
		    {"LeftHandPinky3", "J_Bip_L_Little3", "leftlittle3"},
		    {"RightHandThumb1", "J_Bip_R_Thumb1", "rightthumb1"},
		    {"RightHandThumb2", "J_Bip_R_Thumb2", "rightthumb2"},
		    {"RightHandThumb3", "J_Bip_R_Thumb3", "rightthumb3"},
		    {"RightHandIndex1", "J_Bip_R_Index1", "rightindex1"},
		    {"RightHandIndex2", "J_Bip_R_Index2", "rightindex2"},
		    {"RightHandIndex3", "J_Bip_R_Index3", "rightindex3"},
		    {"RightHandMiddle1", "J_Bip_R_Middle1", "rightmiddle1"},
		    {"RightHandMiddle2", "J_Bip_R_Middle2", "rightmiddle2"},
		    {"RightHandMiddle3", "J_Bip_R_Middle3", "rightmiddle3"},
		    {"RightHandRing1", "J_Bip_R_Ring1", "rightring1"},
		    {"RightHandRing2", "J_Bip_R_Ring2", "rightring2"},
		    {"RightHandRing3", "J_Bip_R_Ring3", "rightring3"},
		    {"RightHandPinky1", "J_Bip_R_Little1", "rightlittle1"},
		    {"RightHandPinky2", "J_Bip_R_Little2", "rightlittle2"},
		    {"RightHandPinky3", "J_Bip_R_Little3", "rightlittle3"},
		};
		for (const auto& [first, second, canonical]: aliases)
		{
			if (name == first || name == second)
			{
				return std::string(canonical);
			}
		}
		return std::string(name);
	}

	inline void RemapExternalAnimation(GltfAnimation& animation, std::span<const std::uint32_t> joints, const auto& nodeName)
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
	}
} // namespace aether::assets
