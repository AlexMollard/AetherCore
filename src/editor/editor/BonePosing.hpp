#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "scene/Entity.hpp"

namespace aether::editor
{
	// The bones of the selected character while the Timeline window records. The viewport draws
	// them, picks one and turns or moves it; the Timeline window makes a key of that.
	struct BonePosing
	{
		struct Bone
		{
			std::string name;
			std::int32_t parent = -1; // among the bones
			glm::mat4 world{1.0f};
		};

		struct Turn
		{
			std::string bone;
			glm::quat turn{1.0f, 0.0f, 0.0f, 0.0f}; // in the bone's own axes
		};

		Entity character{};
		std::vector<Bone> bones; // empty while there is nothing to pose
		std::string picked;
		std::vector<Turn> turned; // this frame: the picked bone, or the limb it is part of

		[[nodiscard]] const Bone* Picked() const
		{
			const auto found = std::ranges::find(bones, picked, &Bone::name);
			return picked.empty() || found == bones.end() ? nullptr : &*found;
		}
	};
} // namespace aether::editor
