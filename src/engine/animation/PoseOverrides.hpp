#pragma once

#include <cmath>
#include <span>

#include "scene/Components.hpp"

namespace aether
{
	// Call only after affine validation. Canonical rows keep inverse roundoff out of skin palettes.
	[[nodiscard]] inline glm::mat4 CanonicalAffinePoseMatrix(glm::mat4 matrix)
	{
		matrix[0].w = matrix[1].w = matrix[2].w = 0.0f;
		matrix[3].w = 1.0f;
		return matrix;
	}

	// Shared by script batches and the portable evaluator before publishing a pose.
	[[nodiscard]] inline bool ValidateJointPoseOverrides(std::span<const JointPoseOverride> corrections, std::size_t nodeCount)
	{
		if (corrections.size() > 128) { return false; }
		for (std::size_t index = 0; index < corrections.size(); ++index)
		{
			const auto& correction = corrections[index];
			if (correction.node >= nodeCount) { return false; }
			const auto& matrix = correction.transform;
			for (int column = 0; column < 4; ++column)
			{
				for (int row = 0; row < 4; ++row)
				{
					if (!std::isfinite(matrix[column][row])) { return false; }
				}
			}
			if (std::abs(matrix[0][3]) > 1e-5f || std::abs(matrix[1][3]) > 1e-5f || std::abs(matrix[2][3]) > 1e-5f || std::abs(matrix[3][3] - 1.0f) > 1e-5f) { return false; }
			for (std::size_t previous = 0; previous < index; ++previous)
			{
				if (corrections[previous].node == correction.node) { return false; }
			}
		}
		return true;
	}
}
