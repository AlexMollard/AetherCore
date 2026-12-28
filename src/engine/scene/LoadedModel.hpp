#pragma once

#include <glm/glm.hpp>
#include <string>
#include <vector>

#include "animation/AnimationDatabase.hpp"
#include "material/MaterialAsset.hpp"
#include "mesh/Mesh.hpp"

namespace aether
{
	struct LoadedModelPrimitive
	{
		Mesh mesh;
		MaterialAsset material{};
		bool hasMaterial = false;
		glm::mat4 localTransform{1.0f};
		std::int32_t skinIndex = -1;
		std::uint32_t morphNodeIndex = 0;
		std::uint32_t morphDeltaOffset = 0;
		std::uint32_t morphTargetCount = 0;
		std::uint32_t morphVertexCount = 0;
		std::vector<std::string> morphTargetNames;
		std::vector<float> morphDefaultWeights;
		std::vector<assets::GltfMorphExpression> morphExpressions;
		std::string primitiveKey;
		std::string legacyGeometryKey;
	};

	struct LoadedModel
	{
		std::vector<LoadedModelPrimitive> primitives;
		AnimationDatabase animationDb;
	};
} // namespace aether
