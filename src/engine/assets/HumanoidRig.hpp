#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

// What lets a clip made for one humanoid play on another. Two rigs disagree on bone names, bone
// axes, rest pose, facing and size; all of that is removed by measuring motion against each rig's
// own rest pose in one shared frame (character's left = +X, up = +Y, forward = +Z).
// AssetPacker records the source side in the clip; ExternalAnimation.hpp applies the target side.
namespace aether::assets
{
	inline std::string StripExternalBonePrefix(std::string name)
	{
		for (const std::string_view prefix: {"mixamorig:", "mixamorig_", "Armature_"})
		{
			if (name.size() > prefix.size() && name.starts_with(prefix))
			{
				return name.substr(prefix.size());
			}
		}
		return name;
	}

	// VRM 0.x expression names to the ones VRM 1.0 uses, so a script need not know the version.
	inline std::string_view SharedExpressionName(std::string_view name)
	{
		constexpr std::pair<std::string_view, std::string_view> kRenamed[] = {{"joy", "happy"}, {"sorrow", "sad"}, {"fun", "relaxed"}, {"a", "aa"}, {"i", "ih"}, {"u", "ou"}, {"e", "ee"}, {"o", "oh"}, {"blink_l", "blinkLeft"}, {"blink_r", "blinkRight"}};
		for (const auto& [old, current]: kRenamed)
		{
			if (std::ranges::equal(name, old, [](unsigned char a, unsigned char b) { return std::tolower(a) == b; }))
			{
				return current;
			}
		}
		return name;
	}

	// Mixamo, VRoid and Unreal names to one shared name.
	inline const std::unordered_map<std::string, std::string>& HumanoidBoneAliases()
	{
		static const std::unordered_map<std::string, std::string> kAliases = []
		{
			std::unordered_map<std::string, std::string> aliases;
			const auto add = [&aliases](const std::string& canonical, const std::string& mixamo, const std::string& vroid, const std::string& unreal)
			{
				aliases[canonical] = aliases[mixamo] = aliases[vroid] = aliases[unreal] = canonical;
			};
			add("hips", "Hips", "J_Bip_C_Hips", "pelvis");
			add("spine", "Spine", "J_Bip_C_Spine", "spine_01");
			add("chest", "Spine1", "J_Bip_C_Chest", "spine_02");
			add("upperchest", "Spine2", "J_Bip_C_UpperChest", "spine_03");
			add("neck", "Neck", "J_Bip_C_Neck", "neck_01");
			add("head", "Head", "J_Bip_C_Head", "head");
			struct Part
			{
				const char* canonical;
				const char* mixamo;
				const char* vroid;
				const char* unreal;
			};
			for (const auto& [side, mixamoSide, vroidSide, unrealSide]: {Part{"left", "Left", "J_Bip_L_", "_l"}, Part{"right", "Right", "J_Bip_R_", "_r"}})
			{
				for (const auto& [canonical, mixamo, vroid, unreal]: {Part{"shoulder", "Shoulder", "Shoulder", "clavicle"},
				             Part{"upperarm", "Arm", "UpperArm", "upperarm"},
				             Part{"lowerarm", "ForeArm", "LowerArm", "lowerarm"},
				             Part{"hand", "Hand", "Hand", "hand"},
				             Part{"upperleg", "UpLeg", "UpperLeg", "thigh"},
				             Part{"lowerleg", "Leg", "LowerLeg", "calf"},
				             Part{"foot", "Foot", "Foot", "foot"},
				             Part{"toebase", "ToeBase", "ToeBase", "ball"}})
				{
					add(std::string(side) + canonical, std::string(mixamoSide) + mixamo, std::string(vroidSide) + vroid, std::string(unreal) + unrealSide);
				}
				for (const auto& [canonical, mixamo, vroid, unreal]: {Part{"thumb", "Thumb", "Thumb", "thumb_0"},
				             Part{"index", "Index", "Index", "index_0"},
				             Part{"middle", "Middle", "Middle", "middle_0"},
				             Part{"ring", "Ring", "Ring", "ring_0"},
				             Part{"little", "Pinky", "Little", "pinky_0"}})
				{
					for (const char* joint: {"1", "2", "3"})
					{
						add(std::string(side) + canonical + joint, std::string(mixamoSide) + "Hand" + mixamo + joint, std::string(vroidSide) + vroid + joint, std::string(unreal) + joint + unrealSide);
					}
				}
			}
			return aliases;
		}();
		return kAliases;
	}

	[[nodiscard]] inline bool IsHumanoidBone(std::string_view name)
	{
		return HumanoidBoneAliases().contains(StripExternalBonePrefix(std::string(name)));
	}

	// Anything that is not a humanoid bone comes back unchanged.
	inline std::string CanonicalExternalBoneName(std::string_view name)
	{
		const auto found = HumanoidBoneAliases().find(std::string(name));
		return found != HumanoidBoneAliases().end() ? found->second : std::string(name);
	}

	// How one clip channel moves from its own rig into the shared frame:
	// rotation -> before * key * after; hips translation -> linear * (key - origin), in hip heights.
	struct HumanoidBind
	{
		glm::quat before{1.0f, 0.0f, 0.0f, 0.0f};
		glm::quat after{1.0f, 0.0f, 0.0f, 0.0f};
		glm::vec3 origin{0.0f};
		glm::mat3 linear{1.0f};
	};

	class HumanoidRig
	{
	public:
		HumanoidRig() = default;

		// `parents` is -1 for a root; `locals` is the rest pose. Not valid when the skeleton has no
		// recognisable hips, head, arms and legs.
		HumanoidRig(std::span<const std::string> names, std::span<const std::int32_t> parents, std::span<const glm::mat4> locals)
		      : m_parents(parents.begin(), parents.end())
		{
			const std::size_t count = names.size();
			std::vector<std::string> roles(count);
			std::unordered_map<std::string, std::uint32_t> bones;
			for (std::size_t i = 0; i < count; ++i)
			{
				roles[i] = CanonicalExternalBoneName(StripExternalBonePrefix(names[i]));
				bones.try_emplace(roles[i], static_cast<std::uint32_t>(i));
			}
			for (const char* required: {"hips", "head", "leftupperarm", "leftlowerarm", "lefthand", "rightupperarm", "rightlowerarm", "righthand", "leftupperleg", "leftlowerleg", "leftfoot", "rightupperleg", "rightlowerleg", "rightfoot"})
			{
				if (!bones.contains(required))
				{
					return;
				}
			}

			// Parents may come after their children, so order by depth first.
			std::vector<std::uint32_t> order;
			std::vector<bool> placed(count, false);
			while (order.size() < count)
			{
				const std::size_t before = order.size();
				for (std::size_t i = 0; i < count; ++i)
				{
					if (!placed[i] && (parents[i] < 0 || placed[static_cast<std::size_t>(parents[i])]))
					{
						placed[i] = true;
						order.push_back(static_cast<std::uint32_t>(i));
					}
				}
				if (order.size() == before)
				{
					return;
				}
			}
			std::vector<glm::mat4> world(count);
			for (const std::uint32_t i: order)
			{
				world[i] = parents[i] < 0 ? locals[i] : world[static_cast<std::size_t>(parents[i])] * locals[i];
			}
			const auto position = [&](const std::string& role) { return glm::vec3(world[bones.at(role)][3]); };

			// Rest poses are modelled square to the axes; snapping keeps a slouch out of the frame.
			const auto snap = [](const glm::vec3& v)
			{
				const glm::vec3 a = glm::abs(v);
				const int axis = a.x >= a.y && a.x >= a.z ? 0 : (a.y >= a.z ? 1 : 2);
				glm::vec3 out(0.0f);
				out[axis] = v[axis] < 0.0f ? -1.0f : 1.0f;
				return out;
			};
			const glm::vec3 up = snap(position("head") - position("hips"));
			glm::vec3 left = position("leftupperarm") - position("rightupperarm");
			left = snap(left - up * glm::dot(left, up));
			const glm::mat3 toShared = glm::transpose(glm::mat3(left, up, glm::cross(left, up)));

			m_hips = bones.at("hips");
			const float height = glm::dot(position("hips") - (position("leftfoot") + position("rightfoot")) * 0.5f, up);
			if (height < 1e-6f)
			{
				return;
			}
			const std::int32_t hipsParent = parents[m_hips];
			m_hipsBind.origin = glm::vec3(locals[m_hips][3]);
			m_hipsBind.linear = toShared * (hipsParent < 0 ? glm::mat3(1.0f) : glm::mat3(world[static_cast<std::size_t>(hipsParent)])) / height;

			// A rig resting in an A-pose is straightened into a T-pose here, so arms mean the same thing
			// everywhere. Hands and fingers follow the forearm; feet and shoulders stay as modelled.
			const std::array<std::pair<std::string, std::pair<std::string, glm::vec3>>, 8> straighten{{
			        {"leftupperarm", {"leftlowerarm", {1, 0, 0}}},
			        {"leftlowerarm", {"lefthand", {1, 0, 0}}},
			        {"rightupperarm", {"rightlowerarm", {-1, 0, 0}}},
			        {"rightlowerarm", {"righthand", {-1, 0, 0}}},
			        {"leftupperleg", {"leftlowerleg", {0, -1, 0}}},
			        {"leftlowerleg", {"leftfoot", {0, -1, 0}}},
			        {"rightupperleg", {"rightlowerleg", {0, -1, 0}}},
			        {"rightlowerleg", {"rightfoot", {0, -1, 0}}},
			}};
			std::vector<glm::quat> correction(count, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
			m_shared = glm::quat_cast(toShared);
			m_rest.resize(count);
			for (const std::uint32_t i: order)
			{
				if (parents[i] >= 0 && roles[i] != "leftfoot" && roles[i] != "rightfoot")
				{
					correction[i] = correction[static_cast<std::size_t>(parents[i])];
				}
				for (const auto& [bone, aim]: straighten)
				{
					if (bones.at(bone) == i)
					{
						const glm::vec3 direction = toShared * (position(aim.first) - position(bone));
						if (glm::length(direction) > 1e-6f)
						{
							correction[i] = glm::quat(glm::normalize(direction), aim.second);
						}
					}
				}
				glm::mat3 axes(world[i]);
				for (int k = 0; k < 3; ++k)
				{
					axes[k] = glm::normalize(axes[k]);
				}
				m_rest[i] = glm::normalize(correction[i] * m_shared * glm::quat_cast(axes));
			}
			m_valid = true;
		}

		[[nodiscard]] bool IsValid() const
		{
			return m_valid;
		}

		[[nodiscard]] HumanoidBind Bind(std::uint32_t node) const
		{
			HumanoidBind bind = node == m_hips ? m_hipsBind : HumanoidBind{};
			const std::int32_t parent = m_parents[node];
			bind.before = parent < 0 ? m_shared : m_rest[static_cast<std::size_t>(parent)];
			bind.after = glm::inverse(m_rest[node]);
			return bind;
		}

	private:
		std::vector<std::int32_t> m_parents;
		std::vector<glm::quat> m_rest;
		glm::quat m_shared{1.0f, 0.0f, 0.0f, 0.0f};
		HumanoidBind m_hipsBind;
		std::uint32_t m_hips = 0;
		bool m_valid = false;
	};
} // namespace aether::assets
