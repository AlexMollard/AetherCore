#pragma once

#include <cstdint>

// All structs below describe ON-DISK layout only. They use #pragma pack(1)

// The most a .mesh or .skel may hold. The loader refuses more, so the baker does too.
inline constexpr uint32_t kMaxMeshVertices = 1u << 23;
inline constexpr uint32_t kMaxMeshIndices = 1u << 25;
inline constexpr uint32_t kMaxMeshSubMeshes = 1u << 13;
inline constexpr uint32_t kMaxMeshMaterials = 1u << 11;
inline constexpr uint32_t kMaxSkeletonBones = 4096;
inline constexpr uint32_t kMaxMeshLods = 7; // per submesh or chunk, besides the full detail
inline constexpr uint32_t kMaxMeshChunks = 256; // per submesh

#pragma pack(push, 1)

inline constexpr char SKEL_MAGIC[4] = {'S', 'K', 'E', 'L'};
// v3 appends spring bones and node constraints, v4 then the transform of the armature above the root
// joints (a column-major float[16]); a skeleton that needs neither is still written as v1.
// (2 was an earlier spring layout that never shipped.)
inline constexpr uint32_t SKEL_VERSION = 4;

struct SkelHeaderDisk
{
	char magic[4] = {'S', 'K', 'E', 'L'};
	uint32_t version = SKEL_VERSION;
	uint32_t boneCount = 0;
	uint16_t nameLen = 0;
	uint64_t skeletonHash = 0;
};

struct BoneEntryHeaderDisk
{
	uint16_t nameLen = 0;
};

struct SpringColliderDisk
{
	uint32_t bone = 0;
	uint32_t group = 0; // 0-63
	float offset[3] = {0, 0, 0};
	float tail[3] = {0, 0, 0}; // the capsule's other end; equal to offset for a sphere
	float radius = 0;
};

// Parents come before their children.
struct SpringBoneDisk
{
	uint32_t bone = 0;
	float tail[3] = {0, 0, 0};
	float stiffness = 0;
	float drag = 0;
	float radius = 0;
	float gravity[3] = {0, 0, 0};
	uint64_t colliderGroups = 0; // bit per SpringColliderDisk::group
	uint32_t center = UINT32_MAX; // bone whose motion causes no swing
};

// In evaluation order.
struct NodeConstraintDisk
{
	uint32_t bone = 0;
	uint32_t source = 0;
	uint32_t kind = 0; // 0 roll, 1 aim, 2 rotation
	float axis[3] = {0, 0, 0};
	float weight = 1;
};

inline constexpr char MESH_MAGIC[4] = {'M', 'E', 'S', 'H'};
// v6 appends each submesh's LODs: a uint32 count, then that many MeshLodDisk.
// v7 follows each submesh's LODs with its chunks: a uint32 count, then each MeshChunkDisk and its levels.
inline constexpr uint32_t MESH_VERSION = 7;

struct MeshHeaderDisk
{
	char magic[4] = {'M', 'E', 'S', 'H'};
	uint32_t version = MESH_VERSION;
	uint32_t vertexCount = 0;
	uint32_t indexCount = 0;
	uint32_t skinRefPathLen = 0;
	uint32_t materialCount = 0;
	uint32_t subMeshCount = 0;
	float aabbMin[3] = {0, 0, 0};
	float aabbMax[3] = {0, 0, 0};
	float sphereCenter[3] = {0, 0, 0};
	float sphereRadius = 0;
	uint8_t indexType = 0;
	uint8_t _pad[3] = {0, 0, 0};
};

struct SubMeshHeaderDisk
{
	uint32_t firstIndex;
	uint32_t indexCount;
	uint32_t materialIndex; // UINT32_MAX: the source gave this primitive no material
};

// A coarser triangle list over its submesh's vertices, in the mesh's index data.
struct MeshLodDisk
{
	uint32_t firstIndex = 0;
	uint32_t indexCount = 0;
	float error = 0.0f; // in mesh units; never less than the level before
};

// One region of a large submesh. The first of its levels is the full detail, with no error.
struct MeshChunkDisk
{
	float sphere[4] = {0, 0, 0, 0}; // centre, radius
	uint32_t levelCount = 0;
};

struct MorphTargetHeaderDisk
{
	uint16_t nameLen = 0;
	uint16_t _pad = 0;
	uint32_t vertexCount = 0;
	uint32_t vertexOffset = 0;
	float defaultWeight = 0.0f;
};

struct MorphDeltaDisk
{
	float position[3] = {0.0f, 0.0f, 0.0f};
	float normal[3] = {0.0f, 0.0f, 0.0f};
	float tangent[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

struct MorphExpressionHeaderDisk
{
	uint16_t nameLen = 0;
	uint16_t presetNameLen = 0;
	uint32_t bindCount = 0;
};

struct MorphBindingDisk
{
	uint32_t targetIndex = 0;
	float weight = 0.0f;
};

struct DiskMeshVertex
{
	float position[3];
	float normal[3];
	float tangent[4];
	float uv[2];
	uint32_t color;
	float uv2[2];
	uint8_t _pad[4]; // 4 bytes - explicit alignment padding
	uint32_t jointIndices[4];
	float jointWeights[4];
};

static_assert(sizeof(DiskMeshVertex) == 96);

inline constexpr char ANIM_MAGIC[4] = {'A', 'N', 'I', 'M'};
inline constexpr uint32_t ANIM_VERSION = 5;

inline constexpr uint16_t ANIM_FLAG_HAS_BONE_NAMES = 1;
// Each channel carries a HumanoidBindDisk after its bone name (needs HAS_BONE_NAMES).
inline constexpr uint16_t ANIM_FLAG_HUMANOID = 2;

// assets::HumanoidBind; quaternions are xyzw.
struct HumanoidBindDisk
{
	float before[4] = {0, 0, 0, 1};
	float after[4] = {0, 0, 0, 1};
	float origin[3] = {0, 0, 0};
	float linear[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
};


enum class AnimPathDisk : uint8_t
{
	Translation = 0,
	Rotation = 1,
	Scale = 2,
	Weights = 3,
};

enum class AnimInterpDisk : uint8_t
{
	Linear = 0,
	Step = 1,
	CubicSpline = 2,
};

struct AnimHeaderDisk
{
	char magic[4] = {'A', 'N', 'I', 'M'};
	uint32_t version = ANIM_VERSION;
	uint32_t channelCount = 0;
	uint16_t nameLen = 0;
	uint16_t flags = 0;
	// v1 layout: 4+4+4+2 = 14 bytes (no flags field)
	// v4 cubic channels store in-tangent/value/out-tangent triples per key.
	// v5 appends morphTargetCount to each channel header.
};

struct ChannelHeaderDisk
{
	uint32_t nodeIndex = 0;
	uint8_t path = 0;
	uint8_t interp = 0;
	uint8_t _pad[2] = {0, 0};
	uint32_t keyCount = 0;
};

struct ChannelHeaderDiskV5
{
	ChannelHeaderDisk channel{};
	uint32_t morphTargetCount = 0;
};

inline constexpr char ASET_MAGIC[4] = {'A', 'S', 'E', 'T'};
inline constexpr uint32_t ASET_VERSION = 1;

struct AnimSetHeaderDisk
{
	char magic[4] = {'A', 'S', 'E', 'T'};
	uint32_t version = ASET_VERSION;
	uint32_t animCount = 0;
	uint64_t skeletonHash = 0;
	uint32_t _pad = 0;
};

inline constexpr char MATL_MAGIC[4] = {'M', 'A', 'T', 'L'};
// 2: alphaBlend == 2 means additive. The header has no pad bytes left, so the blend mode rides on
// the byte that already said "blends". Version 1 files only ever wrote 0/1 and stay valid.
// 4: a hasAnime byte follows the shader string, then AnimeMaterialSettings when it is 1. (3 was an
// earlier trailer layout that never shipped.)
inline constexpr uint32_t MATL_VERSION = 4;
// MaterialHeaderDisk::bakedLighting bits (see there).
inline constexpr uint8_t kMaterialDiskBaked = 1;
inline constexpr uint8_t kMaterialDiskSky = 2;
inline constexpr uint8_t kMaterialDiskLightShaft = 4;
// The byte has eight bits, so the lead's "disk flag bit 8/9" land as the byte's next free bits 3/4.
inline constexpr uint8_t kMaterialDiskGem = 8;    // Twinsanity gem crystal shading (GpuMaterial::kGem)
inline constexpr uint8_t kMaterialDiskSheen = 16; // collectible sheen (GpuMaterial::kSheen)
inline constexpr uint8_t kMaterialDiskWater = 32; // water look: depth tint, reflections, ripple (GpuMaterial::kWater)
inline constexpr uint8_t kMaterialDiskCharacter = 64; // character look: wrap, rim, eye catchlight (GpuMaterial::kCharacter)

enum class TextureTypeDisk : uint8_t
{
	BaseColor = 0,
	MetallicRoughness = 1,
	Normal = 2,
	Occlusion = 3,
	Emissive = 4,
};

struct MaterialHeaderDisk
{
	char magic[4] = {'M', 'A', 'T', 'L'};
	uint32_t version = MATL_VERSION;
	float baseColorFactor[4] = {1, 1, 1, 1};
	float metallicFactor = 1;
	float roughnessFactor = 1;
	float emissiveFactor[3] = {0, 0, 0};
	float alphaCutoff = 0;
	uint8_t doubleSided = 0;
	// 0 opaque, 1 alpha blend (Cs*As + Cd*(1-As)), 2 additive (Cs*As + Cd: the PS2 GS "blend add"
	// ALPHA preset). Any non-zero value is a blended, sorted, non-depth-writing, non-casting draw.
	uint8_t alphaBlend = 0;
	uint8_t alphaMask = 0;
	uint8_t texturePathCount = 0;
	// Multiply base colour by the mesh's COLOR_0 (glTF's rule). Carved from the old padding, so
	// files written before it read 0 - exactly how they rendered.
	uint8_t modulateVertexColor = 0;
	// Foliage/cutout surface: wrapped sunlight, optional baked wind weights, no contact shadows.
	// Only prelit scenery uses the legacy directional caster offset.
	// Carved from the same padding - files written before it read 0, i.e. ordinary geometry.
	uint8_t foliage = 0;
	// PS2 prelit scenery (tw-extract marks every vertex-coloured material): the vertex colour IS
	// the lighting, so the renderer shows it as is and only lets the shadow maps pull it down to
	// the scene's shade colour. Carved from the same padding - old files read 0, i.e. lit as PBR.
	// Bit 0 is that flag (kMaterialDiskBaked). Bit 1 (kMaterialDiskSky, tw-extract's "sky") is a
	// skydome surface: drawn first, behind everything, at infinite depth. Bit 2
	// (kMaterialDiskLightShaft, tw-extract's "light_shaft") is a soft volumetric god-ray card. Bit 3
	// (kMaterialDiskGem, "gem") is a Twinsanity gem's crystal shading and bit 4 (kMaterialDiskSheen,
	// "sheen") a collectible's rim-and-highlight sheen. Bit 5 (kMaterialDiskWater, "water") is the
	// water look and bit 6 (kMaterialDiskCharacter, "character") the character look. They share this
	// byte because the header has no padding left; files written
	// before them only ever held 0/1.
	uint8_t bakedLighting = 0;
	// PS2 object lighting (tw-extract marks object models "object_lit"): lit by the level's
	// light records instead of the sun. Carved from the same padding - old files read 0.
	uint8_t objectLit = 0;
	// UV scroll velocity in UV units per second. Carved from the old padding like
	// modulateVertexColor: files written before it read {0, 0} - a static texture, which
	// is exactly how they rendered. Old .material files therefore stay valid unchanged.
	float uvScroll[2] = {0, 0};
};

// which only governs the fixed header layout above):

#pragma pack(pop)

static_assert(sizeof(SkelHeaderDisk) == 22);
static_assert(sizeof(BoneEntryHeaderDisk) == 2);
static_assert(sizeof(MeshHeaderDisk) == 72);
static_assert(sizeof(SubMeshHeaderDisk) == 12);
static_assert(sizeof(MorphTargetHeaderDisk) == 16);
static_assert(sizeof(MorphDeltaDisk) == 40);
static_assert(sizeof(MorphExpressionHeaderDisk) == 8);
static_assert(sizeof(MorphBindingDisk) == 8);
static_assert(sizeof(AnimHeaderDisk) == 16);
static_assert(sizeof(ChannelHeaderDisk) == 12);
static_assert(sizeof(ChannelHeaderDiskV5) == 16);
static_assert(sizeof(AnimSetHeaderDisk) == 24);
static_assert(sizeof(MaterialHeaderDisk) == 64);

inline bool CheckMagic(const SkelHeaderDisk& h)
{
	return h.magic[0] == 'S' && h.magic[1] == 'K' && h.magic[2] == 'E' && h.magic[3] == 'L' && (h.version == 1 || h.version == 3 || h.version == SKEL_VERSION);
}

inline bool CheckMagic(const MeshHeaderDisk& h)
{
	return h.magic[0] == 'M' && h.magic[1] == 'E' && h.magic[2] == 'S' && h.magic[3] == 'H' && h.version == MESH_VERSION;
}

inline bool CheckMagic(const AnimHeaderDisk& h)
{
	return h.magic[0] == 'A' && h.magic[1] == 'N' && h.magic[2] == 'I' && h.magic[3] == 'M' && h.version >= 1 && h.version <= ANIM_VERSION;
}

inline bool CheckMagic(const AnimSetHeaderDisk& h)
{
	return h.magic[0] == 'A' && h.magic[1] == 'S' && h.magic[2] == 'E' && h.magic[3] == 'T' && h.version == ASET_VERSION;
}

inline bool CheckMagic(const MaterialHeaderDisk& h)
{
	return h.magic[0] == 'M' && h.magic[1] == 'A' && h.magic[2] == 'T' && h.magic[3] == 'L' && h.version >= 1 && h.version <= MATL_VERSION && h.version != 3;
}
