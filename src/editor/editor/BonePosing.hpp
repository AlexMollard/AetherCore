#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "scene/Entity.hpp"

namespace aether::editor
{
	// The bones of the selected character while the Timeline window records. The viewport draws
	// them, picks one and turns it; the Timeline window makes a key of that.
	struct BonePosing
	{
		struct Bone
		{
			std::string name;
			std::int32_t parent = -1; // among the bones
			glm::mat4 world{1.0f};
		};

		Entity character{};
		std::vector<Bone> bones; // empty while there is nothing to pose
		std::string picked;
		std::optional<glm::quat> turned; // this frame, in the picked bone's own axes

		[[nodiscard]] const Bone* Picked() const
		{
			const auto found = std::ranges::find(bones, picked, &Bone::name);
			return picked.empty() || found == bones.end() ? nullptr : &*found;
		}
	};
} // namespace aether::editor
