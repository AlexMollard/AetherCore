#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <glm/glm.hpp>
#include <numbers>

namespace aether
{
	inline constexpr std::uint32_t kShadowCascadeCount = 3u;

	// Contact blob shadows under object-lit actors, see blobShadows below.
	inline constexpr std::uint32_t kMaxBlobShadows = 64u;
	// Darkness volumes (DarknessVolumeComponent), two vec4 each, see darknessVolumes below.
	inline constexpr std::uint32_t kMaxDarknessVolumes = 16u;

	// What a scene view paints on its surfaces. Everything past Lit is an editor view of one part
	// of the picture. Values match kSceneViewMode* in shaders/include/SceneViewMode.slangh.
	enum class SceneViewMode : std::uint32_t
	{
		Lit = 0,
		Unlit = 1,
		Wireframe = 2,
		Depth = 3,
		Normals = 4,
		AmbientOcclusion = 5,
		Shadows = 6,
	};

	// Layout (2848 bytes):
	struct FrameConstants
	{
		glm::mat4 viewProj{1.0f};
		glm::mat4 view{1.0f};
		glm::mat4 proj{1.0f};
		std::uint64_t materialBufferAddr = 0;
		float elapsedTime = 0.0f;
		std::uint32_t viewMode = 0; // SceneViewMode
		glm::vec4 sunDirectionIntensity{std::numbers::egamma_v<float>, std::numbers::egamma_v<float>, std::numbers::egamma_v<float>, 3.0f};
		glm::vec4 ambientColor{0.03f, 0.04f, 0.06f, 1.0f};
		glm::vec4 cameraWorldPos{0.0f, 0.0f, 0.0f, 1.0f};
		glm::vec4 sunColor{1.0f, 0.96f, 0.90f, 1.0f};
		glm::vec4 skyHorizonColor{0.34f, 0.52f, 0.82f, 1.0f};
		glm::vec4 skyZenithColor{0.08f, 0.19f, 0.45f, 1.0f};
		glm::vec4 skyVoidColor{0.001f, 0.002f, 0.005f, 1.0f};
		glm::uvec4 tiledLightGridInfo{0u, 0u, 0u, 0u};
		glm::uvec4 tiledLightBufferOffsets{0u, 0u, 0u, 0u};
		std::array<glm::mat4, kShadowCascadeCount> shadowViewProjCascades{glm::mat4(1.0f), glm::mat4(1.0f), glm::mat4(1.0f)};
		glm::vec4 shadowCascadeSplits{24.0f, 80.0f, 220.0f, 0.0f};
		glm::vec4 shadowParams{1.0f, 1.5f, 1.0f, 0.0f}; // x=depthBiasTexels, y=normalOffsetTexels, z=strength
		std::uint32_t shadowLightCount = 0;
		std::uint32_t _padShadowAlign = 0; // offset 580, alignment before uint64
		std::uint64_t shadowLightDataAddr = 0;
		std::array<glm::vec4, 6> frustumPlanes{
		        glm::vec4(1.0f, 0.0f, 0.0f, 1.0f),
		        glm::vec4(-1.0f, 0.0f, 0.0f, 1.0f),
		        glm::vec4(0.0f, 1.0f, 0.0f, 1.0f),
		        glm::vec4(0.0f, -1.0f, 0.0f, 1.0f),
		        glm::vec4(0.0f, 0.0f, 1.0f, 1.0f),
		        glm::vec4(0.0f, 0.0f, -1.0f, 1.0f),
		};
		glm::mat4 invViewProj{1.0f};
		std::uint64_t resourceTableAddr = 0;
		std::uint64_t effectParamBufferAddr = 0;
		// Per-cascade shadow bias, derived on the CPU from each cascade's real texel
		// footprint and ortho depth range (ShadowService::BuildFrameShadowData). xyz =
		// cascade 0..2, w unused.
		glm::vec4 shadowCascadeDepthBias{0.0f};   // constant bias in NDC depth units
		glm::vec4 shadowCascadeNormalOffset{0.0f}; // normal-offset distance in world units
		// Penumbra UV width per unit of NDC depth separation between blocker and
		// receiver, i.e. the sun's angular size expressed in this cascade's own
		// shadow-map space. xyz = cascade 0..2, w unused.
		glm::vec4 shadowCascadePenumbraScale{0.0f};

		// Atmospheric height fog: x = density per world unit at y = 0, y = height
		// falloff, z = forward-scatter strength toward the sun, w = maximum opacity.
		glm::vec4 fogParams{0.0f, 0.08f, 0.6f, 0.9f};

		// x = 1 when the sky is the scattering model rather than the authored gradient,
		// y = turbidity, z = volumetric fog strength (0 leaves the analytic fog to do the
		// job), w = the Mie asymmetry the volumetric march scatters with.
		glm::vec4 skyParams{0.0f, 2.5f, 0.0f, 0.0f};

		// Last frame's viewProj, so a pass can reproject a pixel and learn how far it moved
		// on screen. That is the whole input camera motion blur needs - no velocity buffer,
		// because depth plus two matrices already describes every static surface's motion.
		//
		// Equal to viewProj on the first frame and whenever there is no continuity to
		// reproject through (a teleport, a scene load), which yields zero velocity rather
		// than a frame-long smear.
		glm::mat4 prevViewProj{1.0f};

		// x = specular filter strength: how much of the roughness widening that hides
		// specular aliasing is applied. 1 is the full filter, 0 disables it and restores the
		// unfiltered highlight. y = cloud coverage (0 = clear sky), z = cloud drift speed.
		// w = graphics.foliageSkyLook strength (Foliage.slangh; 1 = full, 0 = the PS2 look).
		glm::vec4 shadingParams{1.0f, 0.0f, 0.0f, 1.0f};

		// PS2 object lighting (kFlagObjectLit materials): the level's own light records
		// (SM2 SceneryData) as the GS applied them to everything that was not prelit
		// scenery - objects, pickups, characters. Ambient + two directional lights, each
		// direction pointing TOWARDS its light like sunDirectionIntensity. Colours already
		// carry the game's k scale, so the shader multiplies and clamps nothing.
		glm::vec4 objectAmbient{1.0f, 1.0f, 1.0f, 1.0f};
		glm::vec4 objectLight0Direction{0.0f, 1.0f, 0.0f, 0.0f};
		glm::vec4 objectLight0Color{0.0f, 0.0f, 0.0f, 0.0f};
		glm::vec4 objectLight1Direction{0.0f, 1.0f, 0.0f, 0.0f};
		glm::vec4 objectLight1Color{0.0f, 0.0f, 0.0f, 0.0f};

		// Contact blob shadows: the PS2 dropped a soft dark blob under every object it lit
		// with its light records (crates, characters, creatures); its scenery had no other
		// ambient occlusion. x = blob count. Each blob is xyz = the actor's bounds centre,
		// w = its bounds radius; the receiver shader projects it straight down.
		glm::uvec4 blobShadowInfo{0u};
		glm::vec4 blobShadows[kMaxBlobShadows]{};

		// Darkness volumes (pits whose floor must not show): x = count. Volume i is
		// darknessVolumes[2i] = (centre xyz, fade depth), [2i+1] = (half extents xyz, yaw radians).
		glm::uvec4 darknessVolumeInfo{0u};
		glm::vec4 darknessVolumes[kMaxDarknessVolumes * 2u]{};
		// Main view camera, retained by shadow passes whose cameraWorldPos is the light.
		glm::vec4 visibilityCameraWorldPos{0.0f, 0.0f, 0.0f, 1.0f};
		glm::vec4 grassBenders[8]{};
		glm::vec4 grassBenderParams[8]{};

		void RefreshDerived()
		{
			invViewProj = glm::inverse(viewProj);

			const glm::vec4 row0{viewProj[0][0], viewProj[1][0], viewProj[2][0], viewProj[3][0]};
			const glm::vec4 row1{viewProj[0][1], viewProj[1][1], viewProj[2][1], viewProj[3][1]};
			const glm::vec4 row2{viewProj[0][2], viewProj[1][2], viewProj[2][2], viewProj[3][2]};
			const glm::vec4 row3{viewProj[0][3], viewProj[1][3], viewProj[2][3], viewProj[3][3]};

			frustumPlanes[0] = NormalizePlane(row3 + row0);
			frustumPlanes[1] = NormalizePlane(row3 - row0);
			frustumPlanes[2] = NormalizePlane(row3 + row1);
			frustumPlanes[3] = NormalizePlane(row3 - row1);
			frustumPlanes[4] = NormalizePlane(row2);
			frustumPlanes[5] = NormalizePlane(row3 - row2);
		}

		[[nodiscard]] static glm::vec4 NormalizePlane(glm::vec4 plane)
		{
			const float len = glm::length(glm::vec3(plane));
			return (len > 1e-6f) ? (plane / len) : glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
		}
	};

	static_assert(sizeof(FrameConstants) == 2848, "FrameConstants layout changed - update shaders/include/FrameConstants.slangh.");
	static_assert(offsetof(FrameConstants, visibilityCameraWorldPos) == 2576);
	static_assert(offsetof(FrameConstants, grassBenders) == 2592);
	static_assert(offsetof(FrameConstants, grassBenderParams) == 2720);
	static_assert(offsetof(FrameConstants, viewProj) == 0);
	static_assert(offsetof(FrameConstants, view) == 64);
	static_assert(offsetof(FrameConstants, proj) == 128);
	static_assert(offsetof(FrameConstants, materialBufferAddr) == 192);
	static_assert(offsetof(FrameConstants, elapsedTime) == 200);
	static_assert(offsetof(FrameConstants, viewMode) == 204);
	static_assert(offsetof(FrameConstants, sunDirectionIntensity) == 208);
	static_assert(offsetof(FrameConstants, ambientColor) == 224);
	static_assert(offsetof(FrameConstants, cameraWorldPos) == 240);
	static_assert(offsetof(FrameConstants, sunColor) == 256);
	static_assert(offsetof(FrameConstants, skyHorizonColor) == 272);
	static_assert(offsetof(FrameConstants, skyZenithColor) == 288);
	static_assert(offsetof(FrameConstants, skyVoidColor) == 304);
	static_assert(offsetof(FrameConstants, tiledLightGridInfo) == 320);
	static_assert(offsetof(FrameConstants, tiledLightBufferOffsets) == 336);
	static_assert(offsetof(FrameConstants, shadowViewProjCascades) == 352);
	static_assert(offsetof(FrameConstants, shadowCascadeSplits) == 544);
	static_assert(offsetof(FrameConstants, shadowParams) == 560);
	static_assert(offsetof(FrameConstants, shadowLightCount) == 576);
	static_assert(offsetof(FrameConstants, _padShadowAlign) == 580);
	static_assert(offsetof(FrameConstants, shadowLightDataAddr) == 584);
	static_assert(offsetof(FrameConstants, frustumPlanes) == 592);
	static_assert(offsetof(FrameConstants, invViewProj) == 688);
	static_assert(offsetof(FrameConstants, resourceTableAddr) == 752);
	static_assert(offsetof(FrameConstants, effectParamBufferAddr) == 760);
	static_assert(offsetof(FrameConstants, shadowCascadeDepthBias) == 768);
	static_assert(offsetof(FrameConstants, shadowCascadeNormalOffset) == 784);
	static_assert(offsetof(FrameConstants, shadowCascadePenumbraScale) == 800);
	static_assert(offsetof(FrameConstants, fogParams) == 816);
	static_assert(offsetof(FrameConstants, skyParams) == 832);
	static_assert(offsetof(FrameConstants, prevViewProj) == 848);
	static_assert(offsetof(FrameConstants, shadingParams) == 912);
	static_assert(offsetof(FrameConstants, objectAmbient) == 928);
	static_assert(offsetof(FrameConstants, objectLight0Direction) == 944);
	static_assert(offsetof(FrameConstants, objectLight0Color) == 960);
	static_assert(offsetof(FrameConstants, objectLight1Direction) == 976);
	static_assert(offsetof(FrameConstants, objectLight1Color) == 992);
	static_assert(offsetof(FrameConstants, blobShadowInfo) == 1008);
	static_assert(offsetof(FrameConstants, blobShadows) == 1024);
	static_assert(offsetof(FrameConstants, darknessVolumeInfo) == 2048);
	static_assert(offsetof(FrameConstants, darknessVolumes) == 2064);
} // namespace aether
