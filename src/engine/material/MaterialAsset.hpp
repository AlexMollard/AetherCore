#pragma once

#include <cstdint>
#include <optional>
#include <glm/glm.hpp>

#include "material/AnimeMaterial.hpp"
#include "material/MaterialTemplate.hpp"
#include "material/TextureHandle.hpp"

namespace aether
{
	struct MaterialAsset
	{
		glm::vec4 baseColorFactor{1.0f};
		float metallicFactor{0.0f};
		float roughnessFactor{0.5f};
		float occlusionStrength{1.0f};
		float alphaCutoff{0.5f};
		glm::vec3 emissiveFactor{0.0f};

		bool doubleSided = false;
		bool alphaBlend = false;
		// With alphaBlend: add the surface onto what is behind it (Cs*As + Cd, the PS2 GS
		// "blend add" preset) instead of mixing (Twinsanity sea foam).
		bool additiveBlend = false;
		bool alphaMask = false;
		bool modulateVertexColor = false;
		bool receiveShadows = true;
		// Foliage/cutout surface: wrapped sunlight and no contact shadows. Prelit scenery
		// also uses the legacy directional caster offset; lit leaves keep their actual depth.
		bool foliage = false;
		// PS2 prelit geometry: the vertex colour is the lighting; only the shadow maps
		// modulate it (down to the scene's ambient/shade colour). No PBR lights, no AO.
		bool bakedLighting = false;
		// Skydome surface: drawn before everything else in primitive order, at infinite depth
		// (clip z = w) with no depth write, so it only fills what no geometry covers.
		bool sky = false;
		// Volumetric light shaft card (tw-extract's "light_shaft", the god rays): soft-faded,
		// shimmering in place instead of scrolling. Only meaningful on a blended material.
		bool lightShaft = false;
		// PS2 object lighting: lit by the scene's object light records.
		bool objectLit = false;
		// Twinsanity gem (disk bit kMaterialDiskGem): faceted crystal shading instead of the
		// object lighting - flat facets, fresnel rim, fake-refraction interior, facet sparkle.
		// roughness = sparkle sharpness, emissive = self-glow.
		bool gem = false;
		// Collectible sheen (disk bit kMaterialDiskSheen, the wumpa fruit): object lighting
		// plus the shared PickupSheen rim and highlight.
		bool sheen = false;
		// Water look (disk bit kMaterialDiskWater: the sea, rivers, pools, waterfalls): depth tint,
		// screen-space reflections, ripple and sun glints on top of the PS2 texture (Water.slangh).
		bool water = false;
		// Character look (disk bit kMaterialDiskCharacter: Crash, Aku Aku): wrapped key light, rim,
		// eye catchlight and texture relief on top of the PS2 object lighting.
		bool character = false;
		// Runtime-only generated grass settings; authored material fields remain unchanged.
		bool grass = false;
		float grassWindStrength = 0.0f;
		// Blade width, widening start distance, far width multiplier, backlight (MeshGen::GrassTileMaterialParams).
		glm::vec4 grassParams{0.0f};

		// UV scroll velocity in UV units per second (Twinsanity sea, waterfalls, sky).
		glm::vec2 uvScroll{0.0f, 0.0f};
		// Camera-distance coverage transition; [0, 0] disables it.
		glm::vec2 distanceFade{0.0f};

		TextureHandle albedoTex{};
		TextureHandle normalTex{};
		TextureHandle metallicRoughnessTex{};
		TextureHandle occlusionTex{};
		TextureHandle emissiveTex{};

		MaterialTemplate templateDesc{.shaderVfsPath = "shaders://gltf_mesh.spv"};
		// Present only for materials that should enter the Anime/NPR module. Keeping this
		// separate from GpuMaterial preserves the 112-byte PBR/legacy GPU layout.
		std::optional<AnimeMaterialSettings> anime;
	};
} // namespace aether
