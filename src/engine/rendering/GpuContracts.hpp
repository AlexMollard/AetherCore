#pragma once

#include <cstddef>
#include <cstdint>
#include <glm/glm.hpp>

#include "gpu/GpuTypes.hpp"

namespace aether
{
	// Must match kShadowCascadeCount in FrameConstants.hpp.
	inline constexpr std::uint32_t kCullMultiFrustumCount = 3u;

	namespace DrawContracts
	{
		struct LightingAddresses
		{
			gpu::DeviceAddress lightDataAddr = 0;
			gpu::DeviceAddress tileHeadersAddr = 0;
			gpu::DeviceAddress tileLightIndicesAddr = 0;
		};

		struct InstanceData
		{
			glm::mat4 model{1.0f};
			std::uint32_t materialIndex = 0;
			std::uint32_t skinPaletteOffset = 0;
			std::uint32_t skinJointCount = 0;
			std::uint32_t effectParamIndex = 0xFFFFFFFFu;
			glm::vec4 worldBoundingSphere{};
			gpu::DeviceAddress vertexBufferAddr = 0;
			gpu::DeviceAddress morphDeltasAddr = 0;
			gpu::DeviceAddress morphWeightsAddr = 0;
			std::uint32_t morphDeltaOffset = 0;
			std::uint32_t morphTargetCount = 0;
			std::uint32_t morphVertexCount = 0;
			std::uint32_t _morphPad = 0;
		};

		static_assert(sizeof(InstanceData) == 136, "InstanceData layout changed - update shaders/include/RenderContracts.slangh.");
		static_assert(offsetof(InstanceData, model) == 0);
		static_assert(offsetof(InstanceData, materialIndex) == 64);
		static_assert(offsetof(InstanceData, skinPaletteOffset) == 68);
		static_assert(offsetof(InstanceData, skinJointCount) == 72);
		static_assert(offsetof(InstanceData, effectParamIndex) == 76);
		static_assert(offsetof(InstanceData, worldBoundingSphere) == 80);
		static_assert(offsetof(InstanceData, vertexBufferAddr) == 96);
		static_assert(offsetof(InstanceData, morphDeltasAddr) == 104);
		static_assert(offsetof(InstanceData, morphWeightsAddr) == 112);
		static_assert(offsetof(InstanceData, morphDeltaOffset) == 120);
		static_assert(offsetof(InstanceData, morphTargetCount) == 124);
		static_assert(offsetof(InstanceData, morphVertexCount) == 128);

		struct PushConstants
		{
			gpu::DeviceAddress frameAddr = 0;
			gpu::DeviceAddress instanceDataAddr = 0;
			gpu::DeviceAddress skinPaletteAddr = 0;
			gpu::DeviceAddress lightDataAddr = 0;
			gpu::DeviceAddress tileHeadersAddr = 0;
			gpu::DeviceAddress tileLightIndicesAddr = 0;
		};

		static_assert(sizeof(PushConstants) == 48, "PushConstants layout changed - update shaders/include/RenderContracts.slangh.");
		static_assert(offsetof(PushConstants, frameAddr) == 0);
		static_assert(offsetof(PushConstants, instanceDataAddr) == 8);
		static_assert(offsetof(PushConstants, skinPaletteAddr) == 16);
		static_assert(offsetof(PushConstants, lightDataAddr) == 24);
		static_assert(offsetof(PushConstants, tileHeadersAddr) == 32);
		static_assert(offsetof(PushConstants, tileLightIndicesAddr) == 40);	} // namespace DrawContracts

	// Push constants for tonemap.slang. Three call sites share one pipeline - the main
// post-process pass and the camera and model preview services - and each used to
// declare its own copy of this layout. Adding a field to the shader then silently
// shifted the others, handing the shader a garbage bindless index and faulting the
// GPU. One definition, so that cannot happen again.
namespace TonemapContracts
{
	struct PushConstants
	{
		std::uint32_t hdrSlot = 0;
		std::uint32_t mode = 0;
		float exposure = 1.0f;
		std::uint32_t debugCompare = 0;
		std::uint32_t debugModeCount = 0;
		std::int32_t inspectX = -1;
		std::int32_t inspectY = -1;
		std::uint32_t screenWidth = 0;
		std::uint32_t screenHeight = 0;
		std::uint32_t bloomSlot = 0xFFFFFFFFu; // 0xFFFFFFFF = no bloom
		float bloomStrength = 0.0f;
		// Was padding before the 8-byte address; the out-of-focus image fits here without
		// moving anything the offset asserts below pin down.
		std::uint32_t dofSlot = 0xFFFFFFFFu;
		std::uint64_t backgroundParamsAddr = 0;
		// Colour grade, applied in linear space before the tonemap curve. These defaults
		// are the identity transform, so the two preview services - which never set them -
		// keep rendering exactly as before. Appended after the address so every offset
		// asserted below is untouched.
		float gradeContrast = 1.0f;
		float gradeSaturation = 1.0f;
		float gradeTemperature = 0.0f;
		float gradeTint = 0.0f;
		// Lens vignette, also linear-space. 0 intensity is off.
		float vignetteIntensity = 0.0f;
		float vignetteRoundness = 1.0f;
		// Camera motion blur, gathered in linear HDR before the curve - the same reason the
		// grade is applied there. Needs depth and both view-projections to reproject a pixel
		// to where it was last frame; 0 strength is off, and so is a null address, which is
		// what the two preview services pass.
		std::uint32_t motionBlurDepthSlot = 0xFFFFFFFFu;
		float motionBlurStrength = 0.0f;
		float motionBlurMaxRadiusPixels = 0.0f;
		std::uint32_t _padMotionBlur = 0;
		std::uint64_t frameConstantsAddr = 0;
		// Lateral chromatic aberration, in pixels of channel separation at the corner of
		// frame. 0 is off and takes the shader back to its original unfiltered load, which
		// is what the two preview services rely on.
		float chromaticAberration = 0.0f;
		// Film grain, applied after the tonemap curve in display space. 0 is off.
		float filmGrain = 0.0f;
		// Where this pass's viewport starts inside its target. The shader derives everything
		// from SV_Position, which is FRAMEBUFFER-absolute, so a pass that renders into a
		// sub-rectangle would otherwise sample its source at the rectangle's screen position
		// instead of from the source's own origin - correct only for the rectangle at (0,0).
		// 0 for every full-target pass; the thumbnail baker, which renders one atlas slot at a
		// time, is the only thing that sets it. Appended, so no offset below moves.
		std::int32_t sampleOriginX = 0;
		std::int32_t sampleOriginY = 0;
		// The lens dof.slang gathers with, so a pixel the half-res blur has no answer for
		// can work out its own.
		float dofFocusDistance = 0.0f;
		float dofCocCoeff = 0.0f;
	};

	static_assert(offsetof(PushConstants, hdrSlot) == 0);
	static_assert(offsetof(PushConstants, screenHeight) == 32);
	static_assert(offsetof(PushConstants, bloomSlot) == 36);
	static_assert(offsetof(PushConstants, bloomStrength) == 40);
	static_assert(offsetof(PushConstants, backgroundParamsAddr) == 48);
	static_assert(offsetof(PushConstants, gradeContrast) == 56);
	static_assert(offsetof(PushConstants, vignetteIntensity) == 72);
	static_assert(offsetof(PushConstants, motionBlurDepthSlot) == 80);
	static_assert(offsetof(PushConstants, frameConstantsAddr) == 96);
	static_assert(offsetof(PushConstants, chromaticAberration) == 104);
	static_assert(offsetof(PushConstants, filmGrain) == 108);
	static_assert(offsetof(PushConstants, sampleOriginX) == 112);
	// Vulkan only guarantees 128 bytes of push constants.
	static_assert(sizeof(PushConstants) <= 128);
	static_assert(offsetof(PushConstants, dofFocusDistance) == 120);
	static_assert(sizeof(PushConstants) == 128, "Keep in lockstep with TonemapPush in shaders/tonemap.slang.");
} // namespace TonemapContracts

namespace CullContracts
	{
		struct DrawInput
		{
			std::uint32_t indexCount = 0;
			std::uint32_t instanceCount = 1;
			std::uint32_t firstIndex = 0;
			std::int32_t vertexOffset = 0;
			std::uint32_t firstInstance = 0;
			std::uint32_t batchIndex = 0;
			std::uint32_t _pad[2]{};
		};

		static_assert(sizeof(DrawInput) == 32, "DrawInput layout changed - update shaders/include/RenderContracts.slangh.");
		static_assert(offsetof(DrawInput, indexCount) == 0);
		static_assert(offsetof(DrawInput, instanceCount) == 4);
		static_assert(offsetof(DrawInput, firstIndex) == 8);
		static_assert(offsetof(DrawInput, vertexOffset) == 12);
		static_assert(offsetof(DrawInput, firstInstance) == 16);
		static_assert(offsetof(DrawInput, batchIndex) == 20);
		static_assert(offsetof(DrawInput, _pad) == 24);

		struct Batch
		{
			std::uint32_t inputStart = 0;
			std::uint32_t drawCount = 0;
			std::uint32_t outputStart = 0;
			std::uint32_t _pad = 0;
		};

		static_assert(sizeof(Batch) == 16, "Batch layout changed - update shaders/include/RenderContracts.slangh.");
		static_assert(offsetof(Batch, inputStart) == 0);
		static_assert(offsetof(Batch, drawCount) == 4);
		static_assert(offsetof(Batch, outputStart) == 8);
		static_assert(offsetof(Batch, _pad) == 12);

		struct PushConstants
		{
			gpu::DeviceAddress frameAddr = 0;
			gpu::DeviceAddress instanceDataAddr = 0;
			gpu::DeviceAddress inputCmdAddr = 0;
			gpu::DeviceAddress outputCmdAddr = 0;
			gpu::DeviceAddress batchDescAddr = 0;
			gpu::DeviceAddress skinPaletteAddr = 0;
			std::uint32_t totalDrawCount = 0;
			std::uint32_t debugFlags = 0;
			std::uint32_t _pad0 = 0;
			std::uint32_t _pad1 = 0;
		};

		static_assert(sizeof(PushConstants) == 64, "PushConstants layout changed - update shaders/include/RenderContracts.slangh.");
		static_assert(offsetof(PushConstants, frameAddr) == 0);
		static_assert(offsetof(PushConstants, instanceDataAddr) == 8);
		static_assert(offsetof(PushConstants, inputCmdAddr) == 16);
		static_assert(offsetof(PushConstants, outputCmdAddr) == 24);
		static_assert(offsetof(PushConstants, batchDescAddr) == 32);
		static_assert(offsetof(PushConstants, skinPaletteAddr) == 40);
		static_assert(offsetof(PushConstants, totalDrawCount) == 48);
		static_assert(offsetof(PushConstants, debugFlags) == 52);
		static_assert(offsetof(PushConstants, _pad0) == 56);
		static_assert(offsetof(PushConstants, _pad1) == 60);

		struct MultiPushConstants
		{
			gpu::DeviceAddress frameAddrs[kCullMultiFrustumCount] = {};
			gpu::DeviceAddress instanceDataAddr = 0;
			gpu::DeviceAddress inputCmdAddr = 0;
			gpu::DeviceAddress outputCmdAddr = 0;
			gpu::DeviceAddress batchDescAddr = 0;
			std::uint32_t totalDrawCount = 0;
			std::uint32_t outputCascadeStride = 0;
			std::uint32_t debugFlags = 0;
			std::uint32_t _pad0 = 0;
			gpu::DeviceAddress skinPaletteAddr = 0;
		};

		static_assert(sizeof(MultiPushConstants) <= 128, "MultiPushConstants exceeds 128-byte push constant limit.");
		static_assert(offsetof(MultiPushConstants, frameAddrs) == 0);
		static_assert(offsetof(MultiPushConstants, instanceDataAddr) == 24);
		static_assert(offsetof(MultiPushConstants, inputCmdAddr) == 32);
		static_assert(offsetof(MultiPushConstants, outputCmdAddr) == 40);
		static_assert(offsetof(MultiPushConstants, batchDescAddr) == 48);
		static_assert(offsetof(MultiPushConstants, totalDrawCount) == 56);
		static_assert(offsetof(MultiPushConstants, outputCascadeStride) == 60);
		static_assert(offsetof(MultiPushConstants, debugFlags) == 64);
		static_assert(offsetof(MultiPushConstants, _pad0) == 68);
		static_assert(offsetof(MultiPushConstants, skinPaletteAddr) == 72);

		inline constexpr std::uint32_t kDebugForceVisibleBit = 1u << 0;
	} // namespace CullContracts

	namespace AnimationContracts
	{
		struct SkinCopyJob
		{
			gpu::DeviceAddress sampledPosesAddr = 0;
			std::uint32_t dstPaletteOffset = 0;
			std::uint32_t jointCount = 0;
			std::uint32_t skinIndex = 0;
			std::uint32_t nodeCount = 0;
			std::uint32_t nodePoseOffset = 0;
			std::uint32_t _pad1 = 0;
		};

		static_assert(sizeof(SkinCopyJob) == 32, "SkinCopyJob layout changed - update shaders/include/AnimationContracts.slangh.");
		static_assert(offsetof(SkinCopyJob, sampledPosesAddr) == 0);
		static_assert(offsetof(SkinCopyJob, dstPaletteOffset) == 8);
		static_assert(offsetof(SkinCopyJob, jointCount) == 12);
		static_assert(offsetof(SkinCopyJob, skinIndex) == 16);
		static_assert(offsetof(SkinCopyJob, nodeCount) == 20);
		static_assert(offsetof(SkinCopyJob, nodePoseOffset) == 24);
		static_assert(offsetof(SkinCopyJob, _pad1) == 28);

		struct AnimatorSampleJob
		{
			std::uint32_t animClipIndex = 0;
			float animTime = 0.0f;
			std::uint32_t nodePoseOffset = 0;
			std::uint32_t nodeCount = 0;
			gpu::DeviceAddress clipsAddr = 0;
			gpu::DeviceAddress channelsAddr = 0;
			gpu::DeviceAddress timesAddr = 0;
			gpu::DeviceAddress valuesAddr = 0;
			std::uint32_t clipCount = 0;
			// Ragdoll skin-drive seam. 0 for every ordinary animated draw (the
			// overwhelming common case) - node_flatten.slang's inner loop takes one
			// branch on this already-loaded field and falls through to its normal
			// parent*local composition unchanged. Non-zero only for a mesh instance
			// RagdollSkinDriveComponent currently drives; see RagdollSkinDrive.hpp for
			// who fills overridesAddr and when.
			std::uint32_t overrideCount = 0;
			gpu::DeviceAddress overridesAddr = 0;
			// Crossfades and layers, blended over the playing clip in order. 0 when there are none.
			gpu::DeviceAddress blendsAddr = 0;
			std::uint32_t blendCount = 0;
			std::uint32_t _pad0 = 0;
			// What a fading clip shows on the nodes it does not animate.
			gpu::DeviceAddress bindTranslationsAddr = 0;
			gpu::DeviceAddress bindRotationsAddr = 0;
			gpu::DeviceAddress bindScalesAddr = 0;
			std::uint64_t _pad1 = 0;
		};

		static_assert(offsetof(AnimatorSampleJob, bindTranslationsAddr) == 80);
		static_assert(sizeof(AnimatorSampleJob) == 112, "AnimatorSampleJob layout changed - update shaders/include/AnimationContracts.slangh.");
		static_assert(offsetof(AnimatorSampleJob, animClipIndex) == 0);
		static_assert(offsetof(AnimatorSampleJob, animTime) == 4);
		static_assert(offsetof(AnimatorSampleJob, nodePoseOffset) == 8);
		static_assert(offsetof(AnimatorSampleJob, nodeCount) == 12);
		static_assert(offsetof(AnimatorSampleJob, clipsAddr) == 16);
		static_assert(offsetof(AnimatorSampleJob, channelsAddr) == 24);
		static_assert(offsetof(AnimatorSampleJob, timesAddr) == 32);
		static_assert(offsetof(AnimatorSampleJob, valuesAddr) == 40);
		static_assert(offsetof(AnimatorSampleJob, clipCount) == 48);
		static_assert(offsetof(AnimatorSampleJob, overrideCount) == 52);
		static_assert(offsetof(AnimatorSampleJob, overridesAddr) == 56);
		static_assert(offsetof(AnimatorSampleJob, blendsAddr) == 64);
		static_assert(offsetof(AnimatorSampleJob, blendCount) == 72);

		// One clip mixed over the pose (see AnimationBlend). Its node mask, one bit per node, follows
		// the entries in the same buffer; maskWords 0 covers every node.
		struct AnimationBlendEntry
		{
			std::uint32_t clipIndex = 0;
			float time = 0.0f;
			float weight = 0.0f;
			std::uint32_t maskWords = 0;
			gpu::DeviceAddress maskAddr = 0;
			std::uint32_t fade = 0; // 1 = a crossfade's outgoing clip, 0 = a layer
			std::uint32_t _pad0 = 0;
		};

		static_assert(sizeof(AnimationBlendEntry) == 32, "AnimationBlendEntry layout changed - update shaders/include/AnimationContracts.slangh.");
		static_assert(offsetof(AnimationBlendEntry, maskWords) == 12);
		static_assert(offsetof(AnimationBlendEntry, maskAddr) == 16);
		static_assert(offsetof(AnimationBlendEntry, fade) == 24);

		// One per-node override for a skinned mesh instance, uploaded once a frame. Three kinds:
		//  - kNodeOverrideGlobal: a ragdoll's driving bone (see RagdollSkinDrive.hpp). `transform`
		//    is already in the mesh's own model space (NOT world space): node_flatten.slang writes
		//    it into globalTransforms verbatim, and every non-driving descendant (fingers, toes,
		//    ...) still inherits it through the shader's ordinary recursive walk.
		//  - kNodeOverrideLocalRotation: a script's joint offset (Animation.SetJointOffset).
		//    `transform` is a pure rotation post-multiplied onto the node's sampled local
		//    transform, so it turns the joint and everything under it on top of the animation.
		//  - kNodeOverrideTranslation: root motion. `transform` is a pure translation added to the
		//    node's sampled one, in its parent's space.
		inline constexpr std::uint32_t kNodeOverrideGlobal = 0;
		inline constexpr std::uint32_t kNodeOverrideLocalRotation = 1;
		inline constexpr std::uint32_t kNodeOverrideTranslation = 2;

		struct RagdollOverrideEntry
		{
			std::uint32_t nodeIndex = 0;
			std::uint32_t kind = kNodeOverrideGlobal;
			std::uint32_t _pad1 = 0;
			std::uint32_t _pad2 = 0;
			glm::mat4 transform{1.0f};
		};

		static_assert(sizeof(RagdollOverrideEntry) == 80, "RagdollOverrideEntry layout changed - update shaders/include/AnimationContracts.slangh.");
		static_assert(offsetof(RagdollOverrideEntry, nodeIndex) == 0);
		static_assert(offsetof(RagdollOverrideEntry, kind) == 4);
		static_assert(offsetof(RagdollOverrideEntry, transform) == 16);

		struct SampledNodePose
		{
			glm::vec4 translation{0.0f, 0.0f, 0.0f, 0.0f};
			glm::vec4 rotation{0.0f, 0.0f, 0.0f, 1.0f};
			glm::vec4 scale{1.0f, 1.0f, 1.0f, 0.0f};
		};

		static_assert(sizeof(SampledNodePose) == 48, "SampledNodePose layout changed - update shaders/include/AnimationContracts.slangh.");
		static_assert(offsetof(SampledNodePose, translation) == 0);
		static_assert(offsetof(SampledNodePose, rotation) == 16);
		static_assert(offsetof(SampledNodePose, scale) == 32);

		struct SkinPalettePush
		{
			gpu::DeviceAddress jobsAddr = 0;
			gpu::DeviceAddress dstPaletteAddr = 0;
			gpu::DeviceAddress globalTransformsAddr = 0;
			gpu::DeviceAddress skinMetasAddr = 0;
			gpu::DeviceAddress skinJointsAddr = 0;
			gpu::DeviceAddress skinInverseBindsAddr = 0;
			std::uint32_t jobCount = 0;
			std::uint32_t _pad0 = 0;
			std::uint32_t _reserved0 = 0;
			std::uint32_t _reserved1 = 0;
		};

		static_assert(sizeof(SkinPalettePush) == 64, "SkinPalettePush layout changed - update shaders/include/AnimationContracts.slangh.");
		static_assert(offsetof(SkinPalettePush, jobsAddr) == 0);
		static_assert(offsetof(SkinPalettePush, dstPaletteAddr) == 8);
		static_assert(offsetof(SkinPalettePush, globalTransformsAddr) == 16);
		static_assert(offsetof(SkinPalettePush, skinMetasAddr) == 24);
		static_assert(offsetof(SkinPalettePush, skinJointsAddr) == 32);
		static_assert(offsetof(SkinPalettePush, skinInverseBindsAddr) == 40);
		static_assert(offsetof(SkinPalettePush, jobCount) == 48);
		static_assert(offsetof(SkinPalettePush, _reserved0) == 56);
		static_assert(offsetof(SkinPalettePush, _reserved1) == 60);

		struct NodeFlattenPush
		{
			gpu::DeviceAddress sampledPosesAddr = 0;
			gpu::DeviceAddress nodeParentsAddr = 0;
			gpu::DeviceAddress globalTransformsAddr = 0;
			gpu::DeviceAddress depthSortedNodesAddr = 0;
			gpu::DeviceAddress animatorJobsAddr = 0;
			std::uint32_t depthOffset = 0;
			std::uint32_t nodeCount = 0;
			std::uint32_t batchStartJob = 0;
			std::uint32_t batchJobCount = 0;
		};

		static_assert(sizeof(NodeFlattenPush) == 56, "NodeFlattenPush layout changed - update shaders/include/AnimationContracts.slangh.");
		static_assert(offsetof(NodeFlattenPush, sampledPosesAddr) == 0);
		static_assert(offsetof(NodeFlattenPush, nodeParentsAddr) == 8);
		static_assert(offsetof(NodeFlattenPush, globalTransformsAddr) == 16);
		static_assert(offsetof(NodeFlattenPush, depthSortedNodesAddr) == 24);
		static_assert(offsetof(NodeFlattenPush, animatorJobsAddr) == 32);
		static_assert(offsetof(NodeFlattenPush, depthOffset) == 40);
		static_assert(offsetof(NodeFlattenPush, nodeCount) == 44);
		static_assert(offsetof(NodeFlattenPush, batchStartJob) == 48);
		static_assert(offsetof(NodeFlattenPush, batchJobCount) == 52);

		struct AnimationSamplePush
		{
			gpu::DeviceAddress animDbClipsAddr = 0;
			gpu::DeviceAddress animDbChannelsAddr = 0;
			gpu::DeviceAddress animDbTimesAddr = 0;
			gpu::DeviceAddress animDbValuesAddr = 0;
			gpu::DeviceAddress bindTranslationsAddr = 0;
			gpu::DeviceAddress bindRotationsAddr = 0;
			gpu::DeviceAddress bindScalesAddr = 0;
			gpu::DeviceAddress animatorJobsAddr = 0;
			gpu::DeviceAddress sampledPosesAddr = 0;
			std::uint32_t jobCount = 0;
			std::uint32_t clipCount = 0;
		};

		static_assert(sizeof(AnimationSamplePush) == 80, "AnimationSamplePush layout changed - update shaders/include/AnimationContracts.slangh.");
		static_assert(offsetof(AnimationSamplePush, animDbClipsAddr) == 0);
		static_assert(offsetof(AnimationSamplePush, animDbChannelsAddr) == 8);
		static_assert(offsetof(AnimationSamplePush, animDbTimesAddr) == 16);
		static_assert(offsetof(AnimationSamplePush, animDbValuesAddr) == 24);
		static_assert(offsetof(AnimationSamplePush, bindTranslationsAddr) == 32);
		static_assert(offsetof(AnimationSamplePush, bindRotationsAddr) == 40);
		static_assert(offsetof(AnimationSamplePush, bindScalesAddr) == 48);
		static_assert(offsetof(AnimationSamplePush, animatorJobsAddr) == 56);
		static_assert(offsetof(AnimationSamplePush, sampledPosesAddr) == 64);
		static_assert(offsetof(AnimationSamplePush, jobCount) == 72);
		static_assert(offsetof(AnimationSamplePush, clipCount) == 76);

		struct PoseInitPush
		{
			gpu::DeviceAddress bindTranslationsAddr = 0;
			gpu::DeviceAddress bindRotationsAddr = 0;
			gpu::DeviceAddress bindScalesAddr = 0;
			gpu::DeviceAddress animatorJobsAddr = 0;
			gpu::DeviceAddress sampledPosesAddr = 0;
			std::uint32_t jobCount = 0;
			std::uint32_t nodeCountPerJob = 0;
		};

		static_assert(sizeof(PoseInitPush) == 48, "PoseInitPush layout changed - update shaders/include/AnimationContracts.slangh.");
		static_assert(offsetof(PoseInitPush, bindTranslationsAddr) == 0);
		static_assert(offsetof(PoseInitPush, bindRotationsAddr) == 8);
		static_assert(offsetof(PoseInitPush, bindScalesAddr) == 16);
		static_assert(offsetof(PoseInitPush, animatorJobsAddr) == 24);
		static_assert(offsetof(PoseInitPush, sampledPosesAddr) == 32);
		static_assert(offsetof(PoseInitPush, jobCount) == 40);
		static_assert(offsetof(PoseInitPush, nodeCountPerJob) == 44);

	} // namespace AnimationContracts

	inline constexpr std::uint32_t kFrameResourceCount = 16;

	enum class FrameResourceId : std::uint32_t
	{
		SceneDepth = 0,
		HdrColor = 1,
		Gtao = 2,
		DirectionalShadowC0 = 3,
		DirectionalShadowC1 = 4,
		DirectionalShadowC2 = 5,
		LocalShadowAtlas = 6,
		// Thin G-buffer from the depth prepass: octahedral normal, roughness, metallic.
		SceneGBuffer = 7,
		// Base colour from the same prepass. Separate from the G-buffer above because a
		// colour needs three channels and that one has none to spare.
		SceneBaseColor = 8,
		Count = 9,
	};

	inline constexpr std::uint32_t kResourceTypeInvalid = 0xFFFFFFFFu;
	inline constexpr std::uint32_t kResourceTypeBindlessTexture = 0u;
	inline constexpr std::uint32_t kResourceTypeDeviceAddress = 1u;

	struct ResourceEntry
	{
		std::uint64_t address = 0;
		std::uint32_t type = kResourceTypeInvalid;
		std::uint32_t width = 0;
		std::uint32_t height = 0;
		std::uint32_t format = 0;
		std::uint32_t _pad0 = 0;
		std::uint32_t _pad1 = 0; // explicit tail padding; shader pointer indexing must use 32-byte stride
	};

	static_assert(sizeof(ResourceEntry) == 32, "ResourceEntry must be 32 bytes - update shaders/include/ResourceTable.slangh.");
	static_assert(offsetof(ResourceEntry, address) == 0);
	static_assert(offsetof(ResourceEntry, type) == 8);
	static_assert(offsetof(ResourceEntry, width) == 12);
	static_assert(offsetof(ResourceEntry, height) == 16);
	static_assert(offsetof(ResourceEntry, format) == 20);
	static_assert(offsetof(ResourceEntry, _pad0) == 24);
	static_assert(offsetof(ResourceEntry, _pad1) == 28);
} // namespace aether
