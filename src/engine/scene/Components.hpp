#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <algorithm>
#include <string>
#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "animation/AnimationBlend.hpp"
#include "assets/AssetId.hpp"
#include "assets/SpriteAnimationAsset.hpp"
#include "assets/AssetTypes.hpp"
#include "assets/GltfAsset.hpp"
#include "material/EffectParams.hpp"
#include "material/MaterialAsset.hpp"
#include "material/MaterialHandle.hpp"
#include "scene/Entity.hpp"

namespace aether
{
	struct AnimationGraph;
	struct Timeline;
	class AnimationDatabase;
	class GraphicsPipeline;
	class Mesh;

	struct TransformComponent
	{
		glm::mat4 localToWorld{1.0f};
	};

	struct NameComponent
	{
		std::string name;
	};

	// through aether::ecs::SetParent (see scene/Hierarchy.hpp) - never mutate
	struct HierarchyComponent
	{
		Entity parent{};
		std::vector<Entity> children;
		// ecs::SetWorldTransform's drift guard (scene/TransformEdit.hpp): this entity's transform
		// relative to its parent, derived from exactly this parent world and own world. While both
		// are still bit-identical, a moved parent recomposes the child from cachedLocal instead of
		// multiplying one more delta into it, so a parent a script moves every tick for hours does
		// not drag its children off it. The zero matrices mark it unset.
		glm::mat4 cachedLocal{1.0f};
		glm::mat4 cachedParentWorld{0.0f};
		glm::mat4 cachedWorld{0.0f};
	};

	struct MeshComponent
	{
		const Mesh* mesh = nullptr;
		AssetId asset{};
		std::uint32_t resolvedGeneration = 0;
	};

	// The handle is authoritative for lifetime; gpuSlot is refreshed on assignment
	struct MaterialComponent
	{
		MaterialHandle handle{};
		std::uint32_t gpuSlot = 0xFFFFFFFFu;
	};

	struct MaterialInstanceComponent
	{
		MaterialAsset asset{};
	};

	// A material whose values LIVE IN AN ASSET rather than on this entity.
	//
	// MaterialInstanceComponent still holds the resolved values - this records where they came
	// from, so editing the asset can push a change into every entity that references it. The
	// same linked model the prefab system uses, for the same reason: without it, assigning a
	// material is a copy, and changing the look of fifty objects means editing fifty objects.
	//
	// `overrides` names the fields this entity has changed since (by their scene TOML key, so
	// the component and the file agree). Those are left alone when the asset changes, and are
	// the only fields the scene stores for a linked material.
	struct MaterialLinkComponent
	{
		std::string assetPath;
		std::vector<std::string> overrides;

		[[nodiscard]] bool IsOverridden(std::string_view key) const
		{
			return std::ranges::find(overrides, key) != overrides.end();
		}

		void MarkOverridden(std::string_view key)
		{
			if (!IsOverridden(key))
			{
				overrides.emplace_back(key);
			}
		}
	};

	struct EffectParamsComponent
	{
		std::uint32_t paramSlot = 0xFFFFFFFFu;
		EffectParams params{};
	};

	struct PipelineComponent
	{
		const GraphicsPipeline* pipeline = nullptr;
		// Whether this material blends. Recorded here rather than asked of the pipeline
		// because a GraphicsPipeline is only a handle - it does not remember the state it
		// was built with - and the draw submitter already has this component in hand.
		bool blended = false;
		// Skydome surface (MaterialAsset::sky): drawn before everything else, in primitive order.
		bool sky = false;
		// Draws the mesh a second time, once `pipeline` has drawn everything opaque with depth: the
		// soft fringe of scenery foliage, which blends, or an anime outline, which does not.
		const GraphicsPipeline* edgePipeline = nullptr;
		bool edgeBlended = false;
	};

	struct MeshSourceComponent
	{
		enum class Kind : std::uint8_t
		{
			Model,
			Primitive,
		};

		Kind kind = Kind::Primitive;
		std::string path;
		std::uint32_t primitiveIndex = 0;
		std::string primitiveKey;
	};

	struct MeshRendererComponent
	{
		bool visible = true;
		bool castShadows = true;
	};

	// One visual representation, including descendant meshes. Distances are world
	// metres from the transformed local anchor; zero maximum means no upper bound.
	struct LodLevelComponent
	{
		float minDistance = 0.0f;
		float maxDistance = 0.0f;
		glm::vec3 centerOffset{0.0f};
	};

	enum class SpriteBlendMode : std::uint8_t
	{
		Alpha = 0,
		Additive,
		Multiply,
		Opaque,
	};

	struct SpriteRendererComponent
	{
		std::string texturePath;
		std::string atlasPath;
		AssetObjectId spriteId{};
		glm::vec4 uvRect{0.0f, 0.0f, 1.0f, 1.0f};
		glm::vec4 tint{1.0f};
		glm::vec2 pixelSize{100.0f};
		glm::vec2 pivot{0.5f};
		float pixelsPerUnit = 100.0f;
		std::int32_t sortingLayer = 0;
		std::int32_t orderInLayer = 0;
		SpriteBlendMode blendMode = SpriteBlendMode::Alpha;
		bool visible = true;
		bool flipX = false;
		bool flipY = false;
		bool pixelSnap = false;
		// Crisp nearest-neighbour sampling for pixel art (the shader snaps UVs to
		// texel centres). Atlas sprites also get this from the atlas' filter
		// recommendation; this opts a plain full-texture sprite in too.
		bool pixelArt = false;
	};

	struct SpriteAnimatorComponent
	{
		std::string animationPath;
		float speed = 1.0f;
		std::uint32_t startFrame = 0;
		SpriteAnimationLoopMode loopMode = SpriteAnimationLoopMode::Loop;
		bool useAssetLoopMode = true;
		bool autoplay = true;

		float frameTime = 0.0f;
		float fixedAccumulator = 0.0f;
		std::uint32_t currentFrame = 0;
		std::int32_t direction = 1;
		bool playing = false;
		bool initialized = false;
	};

	// References a TileMapAsset (cell data lives in its own binary file, never
	// scene TOML). Sorting offsets add onto each layer's own values.
	struct TileMapComponent
	{
		std::string tilemapPath;
		glm::vec4 tint{1.0f};
		std::int32_t sortingLayer = 0;
		std::int32_t orderInLayer = 0;
		std::uint32_t visibleLayerMask = 0xFFFFFFFFu;
		bool visible = true;
	};

	struct EffectRefComponent
	{
		std::string name;
	};

	struct SceneTransientComponent
	{
	};

	// Marks the root of an entity (or prefab instance) brought in by a scene's [[includes]]:
	// `scene` is the included scene's name. Included roots are also SceneTransient, so the host
	// scene never saves them - it re-emits only its include list. Edit an area in its own scene.
	struct IncludedFromComponent
	{
		std::string scene;
	};

	// Marks an entity (and, via ancestry, its subtree) to SURVIVE a gameplay scene
	// switch (Scene.Load) - the DontDestroyOnLoad semantic. Deliberately distinct from
	// SceneTransientComponent, which only means "runtime-only, don't serialize":
	// prefab-instance roots are SceneTransient (re-expanded from the prefab on the next
	// load) but must NOT persist, or they accumulate on every scene switch.
	struct DontDestroyOnLoadComponent
	{
	};

	struct DisabledComponent
	{
	};

	// A prefab-instance root: this entity and its subtree were expanded from the
	// named prefab at scene load, and the scene re-serializes them as a single
	// reference (path + root transform + per-entity overrides) rather than as flat
	// entities. Editing the prefab propagates to every scene that instances it.
	// Overrides are re-derived at capture (live-vs-prefab diff), not stored here.
	struct PrefabInstanceComponent
	{
		std::string prefabPath;
	};

	// Marks an entity as part of a prefab instance's expanded subtree. `instanceRoot`
	// carries the PrefabInstanceComponent; `prefabGuid` is the source prefab entity's
	// stable id (its index in the prefab), used to route overrides / apply-revert.
	// Runtime-only, never a flat serialized entity - capture emits the reference.
	struct PrefabLinkComponent
	{
		Entity instanceRoot{};
		std::uint64_t prefabGuid = 0;
	};

	// Stable per-entity scene id, distinct from the prefab guid. Assigned on scene load (or on the
	// next capture for entities created in-editor) and serialized as `node`; a scene entity's `parent`
	// references its parent's node id (`parent_node`), so hand-deleting or reordering entity blocks in
	// a .scene.toml no longer corrupts parenting the way positional indices did. Not reflected - the
	// scene serializer persists it specially.
	struct SceneNodeComponent
	{
		std::uint64_t id = 0;
		std::uint64_t sourceId = 0;
	};

	struct ScriptPropertyValue
	{
		enum class Type : std::int32_t
		{
			None = 0,
			Float = 1,
			Int = 2,
			Bool = 3,
			Vector3 = 4,
			String = 5,
			Enum = 6,
			Entity = 7,
			// str holds the ComponentCatalog name of the required component, so the
			Component = 8,
		};

		Type type = Type::None;
		float f4[4] = {};
		std::int64_t i64 = 0;
		std::string str;
	};

	struct ScriptEntry
	{
		std::string path;
		bool attached = false;
		std::map<std::string, ScriptPropertyValue> properties;
	};

	struct ScriptComponent
	{
		std::vector<ScriptEntry> scripts;
	};

	// A script's local rotation for one animated node, post-multiplied onto the node's sampled
	// local transform on the GPU (node_flatten.slang), so the joint and its children turn on top
	// of whatever clip is playing. Set through Animation.SetJointOffset; identity removes it.
	struct JointRotationOffset
	{
		std::uint32_t node = 0;
		glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};

		[[nodiscard]] bool operator==(const JointRotationOffset&) const = default;
	};

	// Model-space global post-pose correction; descendants inherit through normal FK.
	struct JointPoseOverride
	{
		std::uint32_t node = 0;
		glm::mat4 transform{1.0f};

		[[nodiscard]] bool operator==(const JointPoseOverride&) const = default;
	};

	struct SkinnedMeshComponent
	{
		AnimationDatabase* animDb = nullptr;
		std::uint32_t skinIndex = 0;
		std::uint32_t jointCount = 0;
		std::uint32_t clipIndex = 0;
		float animTime = 0.f;
		float playbackSpeed = 1.f;
		std::uint32_t nodePoseOffset = 0;
		bool looping = true;
		// Clips mixed over the playing one: crossfades first (see CrossFadeTo), then script layers
		// from the lowest to the highest (see PlayAnimationLayer).
		std::vector<AnimationBlend> blends;
		RootTranslationOffset rootOffset; // AnimationSystem's, while root motion is on
		std::vector<assets::GltfAnimation> pendingExternalAnims;
		// Each turns a bone on top of the ones before it.
		std::vector<JointRotationOffset> jointOffsets;
		std::vector<JointRotationOffset> timelineOffsets; // set again by every timeline every frame
		std::shared_ptr<const std::vector<JointRotationOffset>> springOffsets; // SpringBoneSystem's, one list for all of a character's meshes
		std::vector<JointPoseOverride> jointPoseOverrides;
	};

	// Whether two meshes are posed alike, which the meshes of one character are. May say no to equal
	// poses, never yes to different ones. Leaves out ragdolls, which are not in the component.
	[[nodiscard]] inline bool SamePose(const SkinnedMeshComponent& a, const SkinnedMeshComponent& b)
	{
		return a.animDb == b.animDb && a.clipIndex == b.clipIndex && a.animTime == b.animTime && a.rootOffset == b.rootOffset && a.springOffsets == b.springOffsets
		        && SameBlendPose(a.blends, b.blends) && a.jointOffsets == b.jointOffsets && a.timelineOffsets == b.timelineOffsets && a.jointPoseOverrides == b.jointPoseOverrides;
	}

	// What turns bones in the pose that clips, timelines and scripts make, in the order it applies.
	[[nodiscard]] inline std::vector<JointRotationOffset> PosedJointOffsets(const SkinnedMeshComponent& smc)
	{
		std::vector<JointRotationOffset> offsets = smc.jointOffsets;
		offsets.insert(offsets.end(), smc.timelineOffsets.begin(), smc.timelineOffsets.end());
		return offsets;
	}

	struct MorphTargetComponent
	{
		AnimationDatabase* animDb = nullptr;
		std::uint32_t nodeIndex = 0;
		std::uint32_t deltaOffset = 0;
		std::uint32_t targetCount = 0;
		std::uint32_t vertexCount = 0;
		std::vector<std::string> targetNames;
		std::vector<float> weights;
		std::vector<assets::GltfMorphExpression> expressions;
	};

	// Sits on the animated entity or on the parent of its spawned meshes. While enabled, the ground
	// the clips cover leaves the pose and is reported in worldDelta for a script to apply.
	struct RootMotionComponent
	{
		bool enabled = true;
		glm::vec3 worldDelta{0.0f}; // over the last animation update
	};

	// A named moment of one clip, in seconds from its start.
	struct AnimationEvent
	{
		std::string clip;
		float time = 0.0f;
		std::string name;
	};

	struct AnimationEventRecord
	{
		std::string name;
		std::uint32_t clipIndex = 0;
		float time = 0.0f;
	};

	// Same placement as RootMotionComponent. AnimationSystem queues an event in `fired` whenever
	// the playing clip or a layer passes it; scripts pop them.
	struct AnimationEventsComponent
	{
		static constexpr std::size_t kMaxQueued = 256;
		std::vector<AnimationEvent> events;
		std::deque<AnimationEventRecord> fired;
	};

	// Same placement as RootMotionComponent. AnimationSystem runs the graph, which decides the clip
	// and speed; layers still play over it. Only graphPath is saved.
	struct AnimationGraphComponent
	{
		std::string graphPath;

		std::shared_ptr<const AnimationGraph> graph;
		std::string loadedPath;
		std::vector<float> parameters; // one per graph parameter
		std::int32_t state = -1; // before it starts
		float stateTime = 0.0f; // of the clip, without wrapping
		std::uint32_t clip = UINT32_MAX;
		bool clipsChecked = false;
	};

	// Plays keyframes onto this entity's fields and those of its children (animation/Timeline.hpp).
	// The first four are saved.
	struct TimelineComponent
	{
		std::string path;
		bool playOnStart = true;
		bool loop = false;
		float speed = 1.0f; // below 0 plays backwards

		std::shared_ptr<const Timeline> timeline;
		std::string loadedPath;
		float time = 0.0f;
		bool playing = false;
		bool started = false; // or stopped: playOnStart has had its chance
		bool fresh = false;   // events at the very start are still to come
		bool seeked = false;  // `time` was set and has to show, playing or not
		bool posed = false;   // has shown a moment, so characters hold its clips
	};

	struct HiddenTag
	{
		bool dummy = true;
	};

	struct NotPickableTag
	{
		bool dummy = true;
	};
} // namespace aether
