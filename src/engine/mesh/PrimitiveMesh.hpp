#pragma once

#include <algorithm>
#include <array>
#include <string_view>

#include <glm/glm.hpp>

namespace aether
{
	enum class PrimitiveMesh
	{
		Triangle,
		Quad,
		Cube,
		Plane,
		Sphere,
		Cylinder,
	};

	struct PrimitiveMeshInfo
	{
		PrimitiveMesh mesh;
		const char* name; // stable id stored in scenes and passed by scripts
		const char* display;
		glm::vec3 halfExtents;
		float boundingRadius;
	};

	// Every built-in shape, in menu order. Menus, scenes, scripts, bounds and uploads all read this.
	inline constexpr std::array<PrimitiveMeshInfo, 6> kPrimitiveMeshes{{
	        {PrimitiveMesh::Cube, "cube", "Cube", {0.5f, 0.5f, 0.5f}, 0.8660254f},
	        {PrimitiveMesh::Sphere, "sphere", "Sphere", {0.5f, 0.5f, 0.5f}, 0.5f},
	        {PrimitiveMesh::Cylinder, "cylinder", "Cylinder", {0.5f, 0.5f, 0.5f}, 0.70710678f},
	        {PrimitiveMesh::Plane, "plane", "Plane", {0.5f, 0.5f, 0.0f}, 0.70710678f},
	        {PrimitiveMesh::Quad, "quad", "Quad", {0.5f, 0.5f, 0.0f}, 0.70710678f},
	        {PrimitiveMesh::Triangle, "triangle", "Triangle", {0.5f, 0.5f, 0.0f}, 0.70710678f},
	}};

	[[nodiscard]] constexpr const PrimitiveMeshInfo* FindPrimitiveMesh(std::string_view name)
	{
		const auto it = std::ranges::find_if(kPrimitiveMeshes, [name](const PrimitiveMeshInfo& info) { return name == info.name; });
		return it != kPrimitiveMeshes.end() ? &*it : nullptr;
	}
} // namespace aether
