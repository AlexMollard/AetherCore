#pragma once

#include <cstddef>
#include <optional>
#include <vector>
#include <glm/glm.hpp>

namespace aether::assets
{
	struct GltfAsset;
}

namespace aether
{
	// Bounds the points fed to a convex hull, whose build cost climbs steeply with them.
	// Jolt's own 256-point ceiling limits the finished hull, not its input. Triangle
	// meshes build a tree instead and take whole landscapes, so they have no cap beyond
	// the asset loader's.
	constexpr std::size_t kMaxHullSourceVertices = 4096;

	// Every vertex position across every primitive, concatenated, plus every triangle as
	// flat index triples into that concatenated list (already bounds-validated against
	// each primitive's own vertex count - an out-of-range index is skipped, never used).
	struct ColliderMeshGeometry
	{
		std::vector<glm::vec3> positions;
		std::vector<std::uint32_t> indices; // flat triples: indices[3*i + 0..2] is one triangle
	};

	// Gathers a ConvexHull/Mesh collider's source geometry from an already-loaded glTF/
	// mesh asset. Pure and synchronous - no file I/O here; the caller loads `asset`
	// (assets::GltfAsset::LoadFromVfsPath for a real collider, or a hand-built GltfAsset in
	// a test, exactly like RagdollBuilder::SpawnRagdoll takes its skeleton). Returns
	// nullopt if the asset has no vertices at all, or more than maxVertices of them - the
	// caller decides what to log; this function stays
	// silent so it is equally usable from a test.
	[[nodiscard]] std::optional<ColliderMeshGeometry> BuildColliderMeshGeometry(const assets::GltfAsset& asset, std::size_t maxVertices);
} // namespace aether
