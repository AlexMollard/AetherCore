#pragma once

#include <vector>

#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include "rendering/RenderQueue.hpp"
#include "scene/Entity.hpp"

namespace aether
{
	class World;
	class MaterialRegistry;

	// A world's meshes as every view of this frame draws them; each view then picks its own from
	// the list. Borrows from the world, so use it before the world changes again.
	struct SceneDraws
	{
		struct Item
		{
			DrawCommand draw; // without what depends on the eye: lod and viewDepthSq
			Entity entity;
			const GraphicsPipeline* edgePipeline = nullptr;
			bool edgeBlended = false;
			bool castsShadow = true;
			bool deformable = false;
		};

		const World* world = nullptr;
		std::vector<Item> items;
		// Set by an owner that keeps what the items point at alive until the frame is drawn.
		bool leased = false;
	};

	namespace WorldRenderer
	{
		// Once a frame per world. Skinned and morphed meshes get their jobs in `skinning` here.
		void Gather(const World& world, SkinningJobs& skinning, SceneDraws& out);

		// eyeWorldPos is the viewpoint this flush is building draws FOR, and it exists so
		// transparent geometry can be ordered back to front. The queue deliberately does not
		// know about cameras - it sorts on a key it is handed - so the caller, which is the
		// only thing that knows which view it is rendering, supplies it. A shadow pass may
		// pass anything: depth-only rendering does not blend, so the order cannot matter.
		// isolateSky drops the sky from a rooted view too, so only the root's subtree draws.
		// lodErrorPerMetre (MeshLodErrorPerMetre) picks each mesh's LOD; 0 draws full meshes. A shadow
		// pass takes the main view's, so a caster and its shadow agree.
		void Flush(const SceneDraws& scene, RenderQueue& queue, glm::vec3 eyeWorldPos, bool shadowPass = false, Entity renderRoot = {}, bool isolateSky = false, float lodErrorPerMetre = 0.0f);

		// Contact blob shadows: one per object-lit actor (its visible object-lit primitives
		// merged under their shared parent), nearest the eye first, capped at kMaxBlobShadows.
		// Each is xyz = (centre x, bounds bottom y, centre z), w = blob radius. Returns how many
		// of them (placed first) belong to character actors (a kCharacter material).
		std::size_t GatherBlobShadows(const World& world, const MaterialRegistry& materials, glm::vec3 eyeWorldPos, std::vector<glm::vec4>& out, Entity renderRoot = {});

		// DarknessVolumeComponents as FrameConstants::darknessVolumes packs them: two vec4 per
		// volume, (centre, fade depth) then (half extents, yaw radians), nearest the eye first
		// and capped at kMaxDarknessVolumes.
		void GatherDarknessVolumes(const World& world, glm::vec3 eyeWorldPos, std::vector<glm::vec4>& out);
	}
} // namespace aether
