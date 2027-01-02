#pragma once

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "assets/HumanoidRig.hpp"
#include "material/AnimeMaterial.hpp"
#include "mesh/MeshLod.hpp"
#include "mesh/MeshVertex.hpp"
#include "utils/Expected.hpp"

namespace aether::assets
{
	struct GltfImage
	{
		std::string name;
		std::string uri;
	};

	struct GltfTexture
	{
		std::string name;
		std::int32_t imageIndex = -1;
	};

	struct GltfMaterial
	{
		std::string name;
		glm::vec4 baseColorFactor{1.0f};
		float metallicFactor = 1.0f;
		float roughnessFactor = 1.0f;
		glm::vec3 emissiveFactor{0.0f};
		float alphaCutoff = 0.5f;
		bool doubleSided = false;
		bool alphaBlend = false;
		bool additiveBlend = false; // alphaBlend == 2 on disk: Cs*As + Cd
		bool alphaMask = false;
		bool modulateVertexColor = false;
		bool foliage = false;
		bool bakedLighting = false;
		bool sky = false;
		bool lightShaft = false;
		bool gem = false;
		bool sheen = false;
		bool water = false;
		bool character = false;
		bool objectLit = false;
		glm::vec2 uvScroll{0.0f, 0.0f};
		std::int32_t baseColorTexture = -1;
		std::int32_t metallicRoughnessTexture = -1;
		std::int32_t normalTexture = -1;
		std::int32_t occlusionTexture = -1;
		std::int32_t emissiveTexture = -1;

		std::string albedoPath;
		std::string normalPath;
		std::string metallicRoughnessPath;
		std::string occlusionPath;
		std::string emissivePath;

		std::string shaderVfsPath;
		std::optional<AnimeMaterialSettings> anime;
	};

	struct SpringCollider
	{
		std::uint32_t node = 0;
		std::uint32_t group = 0;
		glm::vec3 offset{0.0f};
		glm::vec3 tail{0.0f}; // the capsule's other end; equal to offset for a sphere
		float radius = 0.0f;
	};

	inline constexpr std::uint32_t kNoSpringCenter = UINT32_MAX;

	// One swinging bone (hair, skirt, sleeve), with the units VRM gives them.
	struct SpringBone
	{
		std::uint32_t node = 0;
		glm::vec3 tail{0.0f};
		float stiffness = 0.0f;
		float drag = 0.0f;
		float radius = 0.0f;
		glm::vec3 gravity{0.0f};
		std::uint64_t colliderGroups = 0;
		std::uint32_t center = kNoSpringCenter; // node whose motion causes no swing
	};

	enum class NodeConstraintKind : std::uint32_t
	{
		Roll,     // copies the source's twist about `axis`
		Aim,      // points `axis` at the source
		Rotation, // copies the source's rotation
	};

	// Turns one bone from another (forearm twist, sleeves), as VRMC_node_constraint defines it.
	struct NodeConstraint
	{
		std::uint32_t node = 0;
		std::uint32_t source = 0;
		NodeConstraintKind kind = NodeConstraintKind::Roll;
		glm::vec3 axis{0.0f};
		float weight = 1.0f;
	};

	struct SpringRig
	{
		std::vector<SpringCollider> colliders;
		std::vector<SpringBone> bones; // parents first
		std::vector<NodeConstraint> constraints; // in evaluation order, before the springs
	};

	struct GltfSkin
	{
		std::string name;
		SpringRig springs;
		std::int32_t skeletonRoot = -1;
		std::vector<std::uint32_t> joints;
		std::vector<glm::mat4> inverseBindMatrices;
	};

	struct GltfMorphDelta
	{
		glm::vec3 position{0.0f};
		glm::vec3 normal{0.0f};
		glm::vec4 tangent{0.0f};
	};

	struct GltfMorphTarget
	{
		std::string name;
		float defaultWeight = 0.0f;
		std::uint32_t sourceVertexOffset = 0;
		std::vector<GltfMorphDelta> vertices;
	};

	struct GltfMorphBinding
	{
		std::uint32_t targetIndex = 0;
		float weight = 1.0f;
	};

	struct GltfMorphExpression
	{
		std::string name;
		std::string presetName;
		std::vector<GltfMorphBinding> bindings;
	};

	struct GltfNode
	{
		std::string name;
		std::int32_t parentIndex = -1;
		std::vector<std::uint32_t> children;
		std::int32_t meshIndex = -1;
		std::int32_t skinIndex = -1;
		glm::vec3 translation{0.0f};
		glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
		glm::vec3 scale{1.0f};
		glm::mat4 matrix{1.0f};
		bool hasMatrix = false;
	};

	struct GltfPrimitive
	{
		std::uint32_t nodeIndex = 0;
		std::int32_t materialIndex = -1;
		std::int32_t skinIndex = -1;
		std::string primitiveKey;
		std::string legacyGeometryKey;
		std::vector<MeshVertex> vertices;
		std::vector<std::uint32_t> indices;
		// Render-only LODs and chunks. Kept out of indices, which collision and grass read; the GPU
		// index buffer is indices followed by lodIndices, and that is what each firstIndex counts in.
		std::vector<std::uint32_t> lodIndices;
		std::vector<MeshLod> lods;
		std::vector<MeshChunk> chunks;
		std::vector<GltfMorphTarget> morphTargets;
		std::vector<GltfMorphExpression> morphExpressions;

		float aabbMin[3] = {0, 0, 0};
		float aabbMax[3] = {0, 0, 0};
		float sphereCenter[3] = {0, 0, 0};
		float sphereRadius = 0.0f;
	};

	enum class GltfAnimationPath
	{
		Translation,
		Rotation,
		Scale,
		Weights,
	};

	enum class GltfInterpolation
	{
		Linear,
		Step,
		CubicSpline,
	};

	struct GltfAnimationChannel
	{
		std::uint32_t nodeIndex = 0;
		std::string boneName;
		GltfAnimationPath path = GltfAnimationPath::Translation;
		GltfInterpolation interpolation = GltfInterpolation::Linear;
		std::vector<float> times;
		std::vector<glm::vec4> values;
		std::uint32_t morphTargetCount = 0;
		std::optional<HumanoidBind> humanoid;
		bool inPlace = false; // travel already removed, so a root lock keeps the rest
	};

	struct GltfAnimation
	{
		std::string name;
		std::vector<GltfAnimationChannel> channels;
		bool rootLocked = false;
	};

	struct GltfAsset
	{
		std::vector<GltfImage> images;
		std::vector<GltfTexture> textures;
		std::vector<GltfMaterial> materials;
		std::vector<GltfNode> nodes;
		std::vector<GltfSkin> skins;
		std::vector<GltfPrimitive> primitives;
		std::vector<GltfAnimation> animations;

		// Retained owned capacities, excluding allocator overhead. String payloads
		// are conservative for implementations that store short strings inline.
		[[nodiscard]] Expected<std::uint64_t> ResidentBytes() const;

		[[nodiscard]] static Expected<GltfAsset> LoadFromVfsPath(std::string_view path);
		[[nodiscard]] static Expected<GltfAsset> LoadFromVfsPath(std::string_view path, const std::function<bool(std::size_t)>& reserve);

		[[nodiscard]] static Expected<GltfAsset> LoadFromMemory(const std::vector<std::byte>& meshData, std::string_view debugPath);
		[[nodiscard]] static Expected<GltfAsset> LoadFromMemory(const std::vector<std::byte>& meshData, std::string_view debugPath, const std::function<bool(std::size_t)>& reserve);
		[[nodiscard]] static Expected<GltfAsset> FromPrepared(std::span<const std::byte> data, std::string_view meshPath);
		[[nodiscard]] static Expected<GltfAsset> FromPrepared(std::span<const std::byte> data, std::string_view meshPath, const std::function<bool(std::size_t)>& reserve);

		[[nodiscard]] static std::string ResolveMeshPath(std::string_view vfsPath);

		// The material file each primitive was imported with, without loading the geometry.
		// Empty when the packed mesh is missing or malformed.
		[[nodiscard]] static std::vector<std::string> MaterialPathsByPrimitive(std::string_view path);

		// Logical identity when available; legacy meshes use a geometry fingerprint.
		[[nodiscard]] static std::string PrimitiveKey(const GltfPrimitive& primitive);
		[[nodiscard]] static std::string GeometryPrimitiveKey(const GltfPrimitive& primitive);

		// Preserve source identities before reducing duplicate CPU/GPU vertex storage.
		// The callback admits indexing workspace and replacement allocations before use.
		[[nodiscard]] Expected<void> OptimizeVertexStorage(const std::function<bool(std::size_t)>& reserve = {}, bool weldedByPacker = false);
	};
} // namespace aether::assets
