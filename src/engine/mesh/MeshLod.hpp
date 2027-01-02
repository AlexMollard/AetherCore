#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

#include <glm/glm.hpp>

namespace aether
{
	// A reduced triangle list over the same vertices, stored after the full one in the index buffer.
	struct MeshLod
	{
		std::uint32_t firstIndex = 0;
		std::uint32_t indexCount = 0;
		float error = 0.0f; // furthest it strays from the full mesh, in mesh units
	};

	// One region of a large mesh, culled and simplified on its own. All of them together are the mesh.
	struct MeshChunk
	{
		glm::vec4 sphere{0.0f};
		std::vector<MeshLod> levels; // never empty; the first is the full detail
	};

	// How far geometry may stray per metre from the eye and still stay within pixelError pixels.
	// 0 (an orthographic view, or LODs turned off) always draws the full mesh.
	inline float MeshLodErrorPerMetre(const glm::mat4& projection, std::uint32_t viewHeight, float pixelError)
	{
		const float pixelsPerMetre = std::abs(projection[1][1]) * 0.5f * static_cast<float>(viewHeight);
		return projection[2][3] != 0.0f && pixelsPerMetre > 0.0f ? std::max(pixelError, 0.0f) / pixelsPerMetre : 0.0f;
	}

	// The coarsest level whose error is allowed at the nearest point of the bounds; null for the full mesh.
	inline const MeshLod* SelectMeshLod(std::span<const MeshLod> lods, const glm::vec4& worldSphere, const glm::mat4& localToWorld, glm::vec3 eye, float errorPerMetre)
	{
		const float distance = glm::length(glm::vec3(worldSphere) - eye) - worldSphere.w;
		if (lods.empty() || !(errorPerMetre > 0.0f) || !(distance > 0.0f))
		{
			return nullptr;
		}
		const float scale = std::max({glm::length(glm::vec3(localToWorld[0])), glm::length(glm::vec3(localToWorld[1])), glm::length(glm::vec3(localToWorld[2]))});
		const MeshLod* selected = nullptr;
		for (const MeshLod& lod: lods)
		{
			if (!(lod.error * scale <= distance * errorPerMetre))
			{
				break;
			}
			selected = &lod;
		}
		return selected;
	}
} // namespace aether
