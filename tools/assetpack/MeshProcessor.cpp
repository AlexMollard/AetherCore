#include "MeshProcessor.hpp"

#include "PipelineUtils.hpp"

#include <BinaryFormats.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <limits>
#include <unordered_map>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <cgltf.h>
#include <nlohmann/json.hpp>

#define XXH_STATIC_LINKING_ONLY
#include <xxhash.h>

namespace aether::assetpipeline
{
	namespace MeshProcessor
	{
		namespace
		{

			int32_t ToIndex(const cgltf_node* value, const cgltf_data& data)
			{
				if (!value || !data.nodes)
				{
					return -1;
				}
				return static_cast<int32_t>(value - data.nodes);
			}

			int32_t ToIndex(const cgltf_material* value, const cgltf_data& data)
			{
				if (!value || !data.materials)
				{
					return -1;
				}
				return static_cast<int32_t>(value - data.materials);
			}

			std::string SafeStr(const char* s)
			{
				return s ? s : "";
			}

			nlohmann::json MaterialExtras(const cgltf_material& mat)
			{
				return mat.extras.data ? nlohmann::json::parse(mat.extras.data, nullptr, false) : nlohmann::json();
			}

			bool ExtrasTrue(const nlohmann::json& extras, const char* key)
			{
				if (!extras.is_object())
				{
					return false;
				}
				const auto it = extras.find(key);
				return it != extras.end() && it->is_boolean() && it->get<bool>();
			}

			// glTF/FBX animation clip names are free-form authoring strings - Blender's
			// "Armature|Action" convention (seen on the Quaternius CC0 rig) puts a literal
			// '|' in one, which Windows refuses in a filename ("cannot open ... for write").
			// Replaces every character CreateFile rejects (plus the other reserved ones,
			// so this holds for whatever the next asset's authoring tool does too) with
			// '_' rather than failing the whole bake over one clip's name.
			std::string SanitizeFileNameComponent(const std::string& name)
			{
				std::string out = name;
				for (char& c: out)
				{
					if (c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' || c == '*' || static_cast<unsigned char>(c) < 0x20)
					{
						c = '_';
					}
				}
				return out;
			}

			std::string StripBonePrefix(const std::string& name)
			{
				static constexpr const char* kPrefixes[] = {"mixamorig:", "mixamorig_", "Armature_"};
				for (const auto* const prefix: kPrefixes)
				{
					const std::size_t plen = std::strlen(prefix);
					if (name.size() > plen && name.compare(0, plen, prefix) == 0)
					{
						return name.substr(plen);
					}
				}
				return name;
			}

			const cgltf_accessor* FindAttr(const cgltf_primitive& prim, cgltf_attribute_type type, int idx = 0)
			{
				for (cgltf_size i = 0; i < prim.attributes_count; ++i)
				{
					const auto& a = prim.attributes[i];
					if (a.type == type && a.index == idx && a.data)
					{
						return a.data;
					}
				}
				return nullptr;
			}

			const cgltf_skin* FindSkinForPrimitive(const cgltf_node& node, const cgltf_primitive& prim, const cgltf_data& data)
			{
				if (node.skin)
				{
					return node.skin;
				}

				for (const cgltf_node* anc = node.parent; anc != nullptr; anc = anc->parent)
				{
					if (anc->skin)
					{
						return anc->skin;
					}
				}

				std::array<cgltf_uint, 4> jointIdx{};
				const cgltf_accessor* jointsAcc = FindAttr(prim, cgltf_attribute_type_joints, 0);
				if (!jointsAcc)
				{
					return nullptr;
				}
				cgltf_uint maxIdx = 0;
				for (cgltf_size v = 0; v < jointsAcc->count; ++v)
				{
					cgltf_accessor_read_uint(jointsAcc, v, jointIdx.data(), 4);
					for (uint32_t j = 0; j < 4; ++j)
					{
						if (jointIdx[j] > maxIdx)
						{
							maxIdx = jointIdx[j];
						}
					}
				}
				for (cgltf_size si = 0; si < data.skins_count; ++si)
				{
					const cgltf_skin& s = data.skins[si];
					if (static_cast<cgltf_size>(maxIdx) < s.joints_count)
					{
						return &s;
					}
				}
				return nullptr;
			}

			void GenerateNormals(std::vector<DiskMeshVertex>& verts, const std::vector<uint32_t>& idx)
			{
				for (auto& v: verts)
				{
					v.normal[0] = v.normal[1] = v.normal[2] = 0.f;
				}

				for (std::size_t i = 0; i + 2 < idx.size(); i += 3)
				{
					const uint32_t ia = idx[i], ib = idx[i + 1], ic = idx[i + 2];
					if (ia >= verts.size() || ib >= verts.size() || ic >= verts.size())
					{
						continue;
					}

					const Vec3 a{verts[ia].position[0], verts[ia].position[1], verts[ia].position[2]};
					const Vec3 b{verts[ib].position[0], verts[ib].position[1], verts[ib].position[2]};
					const Vec3 c{verts[ic].position[0], verts[ic].position[1], verts[ic].position[2]};

					Vec3 edge1 = b - a;
					Vec3 edge2 = c - a;
					const Vec3 n = glm::cross(edge1, edge2);

					const float eLen = glm::length(edge1);
					const float fLen = glm::length(edge2);
					const float angleA = (eLen > 1e-8f && fLen > 1e-8f) ? std::acos(glm::clamp(glm::dot(edge1, edge2) / (eLen * fLen), -1.f, 1.f)) : 1.f;

					edge1 = a - b;
					edge2 = c - b;
					const float gLen = glm::length(edge1);
					const float hLen = glm::length(edge2);
					const float angleB = (gLen > 1e-8f && hLen > 1e-8f) ? std::acos(glm::clamp(glm::dot(edge1, edge2) / (gLen * hLen), -1.f, 1.f)) : 1.f;

					edge1 = a - c;
					edge2 = b - c;
					const float iLen = glm::length(edge1);
					const float jLen = glm::length(edge2);
					const float angleC = (iLen > 1e-8f && jLen > 1e-8f) ? std::acos(glm::clamp(glm::dot(edge1, edge2) / (iLen * jLen), -1.f, 1.f)) : 1.f;

					verts[ia].normal[0] += n.x * angleA;
					verts[ia].normal[1] += n.y * angleA;
					verts[ia].normal[2] += n.z * angleA;
					verts[ib].normal[0] += n.x * angleB;
					verts[ib].normal[1] += n.y * angleB;
					verts[ib].normal[2] += n.z * angleB;
					verts[ic].normal[0] += n.x * angleC;
					verts[ic].normal[1] += n.y * angleC;
					verts[ic].normal[2] += n.z * angleC;
				}

				for (auto& v: verts)
				{
					Vec3 n{v.normal[0], v.normal[1], v.normal[2]};
					if (glm::length(n) > 1e-8f)
					{
						n = glm::normalize(n);
						v.normal[0] = n.x;
						v.normal[1] = n.y;
						v.normal[2] = n.z;
					}
					else
					{
						// Degenerate-only accumulation: normalizing would bake NaNs into the .mesh.
						v.normal[0] = v.normal[1] = v.normal[2] = 0.f;
					}
				}
			}

			// Color packing: float[4] -> RGBA8 uint32

			uint32_t PackColorRGBA8(const float rgba[4])
			{
				const uint32_t r = static_cast<uint32_t>(std::clamp(rgba[0], 0.f, 1.f) * 255.f);
				const uint32_t g = static_cast<uint32_t>(std::clamp(rgba[1], 0.f, 1.f) * 255.f);
				const uint32_t b = static_cast<uint32_t>(std::clamp(rgba[2], 0.f, 1.f) * 255.f);
				const uint32_t a = static_cast<uint32_t>(std::clamp(rgba[3], 0.f, 1.f) * 255.f);
				return (r << 0) | (g << 8) | (b << 16) | (a << 24);
			}

			void Mat4MulVec3(const float m[16], Vec3 in, Vec3& out)
			{
				out.x = m[0] * in.x + m[4] * in.y + m[8] * in.z + m[12];
				out.y = m[1] * in.x + m[5] * in.y + m[9] * in.z + m[13];
				out.z = m[2] * in.x + m[6] * in.y + m[10] * in.z + m[14];
			}

			void Mat3InverseTransposeMulVec3(const float m[16], Vec3 in, Vec3& out)
			{
				const float a = m[0], b = m[4], c = m[8];
				const float d = m[1], e = m[5], f = m[9];
				const float g = m[2], h = m[6], i = m[10];
				const float A = e * i - f * h;
				const float B = f * g - d * i;
				const float C = d * h - e * g;
				const float D = c * h - b * i;
				const float E = a * i - c * g;
				const float F = b * g - a * h;
				const float G = b * f - c * e;
				const float H = c * d - a * f;
				const float I = a * e - b * d;
				const float det = a * A + b * B + c * C;
				const float invDet = 1.f / det;
				out.x = (A * in.x + D * in.y + G * in.z) * invDet;
				out.y = (B * in.x + E * in.y + H * in.z) * invDet;
				out.z = (C * in.x + F * in.y + I * in.z) * invDet;
			}

			struct Bounds
			{
				float aabbMin[3] = {0, 0, 0};
				float aabbMax[3] = {0, 0, 0};
				float sphereCenter[3] = {0, 0, 0};
				float sphereRadius = 0.0f;
			};

			Bounds ComputeBounds(const std::vector<DiskMeshVertex>& verts)
			{
				Bounds bounds;
				if (verts.empty())
				{
					return bounds;
				}

				const Vec3 p0{verts[0].position[0], verts[0].position[1], verts[0].position[2]};
				bounds.aabbMin[0] = bounds.aabbMax[0] = p0.x;
				bounds.aabbMin[1] = bounds.aabbMax[1] = p0.y;
				bounds.aabbMin[2] = bounds.aabbMax[2] = p0.z;

				for (const auto& v: verts)
				{
					bounds.aabbMin[0] = std::min(bounds.aabbMin[0], v.position[0]);
					bounds.aabbMin[1] = std::min(bounds.aabbMin[1], v.position[1]);
					bounds.aabbMin[2] = std::min(bounds.aabbMin[2], v.position[2]);
					bounds.aabbMax[0] = std::max(bounds.aabbMax[0], v.position[0]);
					bounds.aabbMax[1] = std::max(bounds.aabbMax[1], v.position[1]);
					bounds.aabbMax[2] = std::max(bounds.aabbMax[2], v.position[2]);
				}

				bounds.sphereCenter[0] = (bounds.aabbMin[0] + bounds.aabbMax[0]) * 0.5f;
				bounds.sphereCenter[1] = (bounds.aabbMin[1] + bounds.aabbMax[1]) * 0.5f;
				bounds.sphereCenter[2] = (bounds.aabbMin[2] + bounds.aabbMax[2]) * 0.5f;

				for (const auto& v: verts)
				{
					const float dx = v.position[0] - bounds.sphereCenter[0];
					const float dy = v.position[1] - bounds.sphereCenter[1];
					const float dz = v.position[2] - bounds.sphereCenter[2];
					const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
					bounds.sphereRadius = std::max(bounds.sphereRadius, dist);
				}

				return bounds;
			}

			struct BoneInfo
			{
				std::string name;
				int32_t originalIndex;
				int32_t parentIndex;
				std::array<float, 16> ibm;
			};

			uint64_t ComputeSkeletonHash(const std::vector<BoneInfo>& sortedBones, const std::vector<uint32_t>& remapTable)
			{
				XXH3_state_t state;
				XXH3_64bits_reset(&state);

				for (const auto& bone: sortedBones)
				{
					XXH3_64bits_update(&state, bone.name.data(), bone.name.size());
					const int32_t remappedParent = (bone.parentIndex >= 0) ? static_cast<int32_t>(remapTable[static_cast<std::size_t>(bone.parentIndex)]) : -1;
					XXH3_64bits_update(&state, &remappedParent, sizeof(remappedParent));
					XXH3_64bits_update(&state, bone.ibm.data(), sizeof(float) * 16);
				}

				return XXH3_64bits_digest(&state);
			}

			std::vector<BoneInfo> CollectBones(const cgltf_data& data)
			{
				std::vector<BoneInfo> bones;
				std::vector<bool> seen(data.nodes_count, false);

				for (cgltf_size si = 0; si < data.skins_count; ++si)
				{
					const cgltf_skin& skin = data.skins[si];
					for (cgltf_size ji = 0; ji < skin.joints_count; ++ji)
					{
						const int32_t nodeIdx = ToIndex(skin.joints[ji], data);
						if (nodeIdx < 0 || seen[static_cast<std::size_t>(nodeIdx)])
						{
							continue;
						}
						seen[static_cast<std::size_t>(nodeIdx)] = true;

						BoneInfo info;
						info.name = StripBonePrefix(SafeStr(data.nodes[static_cast<std::size_t>(nodeIdx)].name));
						info.originalIndex = nodeIdx;
						info.parentIndex = (data.nodes[static_cast<std::size_t>(nodeIdx)].parent) ? ToIndex(data.nodes[static_cast<std::size_t>(nodeIdx)].parent, data) : -1;

						if (skin.inverse_bind_matrices && ji < skin.inverse_bind_matrices->count)
						{
							cgltf_accessor_read_float(skin.inverse_bind_matrices, ji, info.ibm.data(), 16);
						}
						else
						{
							info.ibm = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
						}

						bones.push_back(std::move(info));
					}
				}

				return bones;
			}

			// Synthesizes a skeleton for an ANIMATED SKINLESS model - a Kenney-style
			// lever/valve/door: node-TRS animation channels, no <skin> at all, so
			// there is nothing for CollectBones to collect. One synthetic bone per
			// node that is either animated or carries a mesh (a mesh needs SOMETHING
			// to rigidly bind its vertices to - see ExtractMeshes's rigid-binding
			// fallback below). IBMs are the inverse of each node's BIND-POSE (rest
			// pose) WORLD matrix - required, not optional: baked vertex data is
			// authored in world space, and the GPU skinning pass composes IBM with
			// the LIVE animated world matrix, the same as it does for a real skin.
			std::vector<BoneInfo> CollectSynthesizedBones(const cgltf_data& data)
			{
				std::vector<BoneInfo> bones;

				std::vector<bool> nodeNeeded(data.nodes_count, false);
				for (cgltf_size ai = 0; ai < data.animations_count; ++ai)
				{
					for (cgltf_size ci = 0; ci < data.animations[ai].channels_count; ++ci)
					{
						const cgltf_animation_channel& channel = data.animations[ai].channels[ci];
						if (channel.target_node == nullptr)
						{
							continue;
						}
						const int32_t nodeIdx = ToIndex(channel.target_node, data);
						if (nodeIdx >= 0)
						{
							nodeNeeded[static_cast<std::size_t>(nodeIdx)] = true;
						}
					}
				}
				for (cgltf_size ni = 0; ni < data.nodes_count; ++ni)
				{
					if (data.nodes[ni].mesh != nullptr)
					{
						nodeNeeded[ni] = true;
					}
				}
				// A bone's parent must be a bone too: the .skel stores a parent as a bone index and the loader
				// rebuilds each rest local from the parent bone's IBM, so a mesh under an un-animated,
				// mesh-less node (tw-extract's exit-point "attach" node between a joint and the shieldbearer's
				// shield) would otherwise become a root bone and stay in the bind pose instead of following
				// the animated joint above it.
				for (cgltf_size ni = 0; ni < data.nodes_count; ++ni)
				{
					if (!nodeNeeded[ni])
					{
						continue;
					}
					for (const cgltf_node* p = data.nodes[ni].parent; p != nullptr && !nodeNeeded[static_cast<std::size_t>(ToIndex(p, data))]; p = p->parent)
					{
						nodeNeeded[static_cast<std::size_t>(ToIndex(p, data))] = true;
					}
				}

				std::vector<bool> worldComputed(data.nodes_count, false);
				std::vector<glm::mat4> bindWorld(data.nodes_count, glm::mat4(1.0f));
				const std::function<glm::mat4(int32_t)> bindWorldOf = [&](int32_t nodeIdx) -> glm::mat4
				{
					if (nodeIdx < 0)
					{
						return glm::mat4(1.0f);
					}
					const auto idx = static_cast<std::size_t>(nodeIdx);
					if (worldComputed[idx])
					{
						return bindWorld[idx];
					}
					const cgltf_node& node = data.nodes[idx];
					glm::mat4 local(1.0f);
					if (node.has_matrix)
					{
						local = glm::make_mat4(node.matrix);
					}
					else
					{
						const glm::vec3 t = node.has_translation ? glm::vec3(node.translation[0], node.translation[1], node.translation[2]) : glm::vec3(0.0f);
						const glm::quat r = node.has_rotation ? glm::quat(node.rotation[3], node.rotation[0], node.rotation[1], node.rotation[2]) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
						const glm::vec3 s = node.has_scale ? glm::vec3(node.scale[0], node.scale[1], node.scale[2]) : glm::vec3(1.0f);
						local = glm::translate(glm::mat4(1.0f), t) * glm::mat4_cast(r) * glm::scale(glm::mat4(1.0f), s);
					}
					const int32_t parentIdx = node.parent ? ToIndex(node.parent, data) : -1;
					const glm::mat4 world = bindWorldOf(parentIdx) * local;
					bindWorld[idx] = world;
					worldComputed[idx] = true;
					return world;
				};

				for (cgltf_size ni = 0; ni < data.nodes_count; ++ni)
				{
					if (!nodeNeeded[ni])
					{
						continue;
					}
					BoneInfo info;
					info.name = StripBonePrefix(SafeStr(data.nodes[ni].name));
					info.originalIndex = static_cast<int32_t>(ni);
					info.parentIndex = data.nodes[ni].parent ? ToIndex(data.nodes[ni].parent, data) : -1;
					const glm::mat4 inv = glm::inverse(bindWorldOf(static_cast<int32_t>(ni)));
					std::memcpy(info.ibm.data(), glm::value_ptr(inv), sizeof(float) * 16);
					bones.push_back(std::move(info));
				}

				return bones;
			}

			std::string GetMaterialName(const cgltf_data& data, int32_t materialIndex)
			{
				if (materialIndex < 0 || static_cast<std::size_t>(materialIndex) >= data.materials_count)
				{
					return "default";
				}
				const std::string name = SafeStr(data.materials[static_cast<std::size_t>(materialIndex)].name);
				return name.empty() ? "material_" + std::to_string(materialIndex) : name;
			}

			struct SkeletonResult
			{
				std::vector<BoneInfo> bones;
				std::vector<uint32_t> remapTable;
				std::vector<std::byte> skelData;
				std::string skelHashStr;
				uint64_t skelHash = 0;
				bool valid = false;
			};

			SkeletonResult ProcessSkeleton(cgltf_data* data, const std::string& sourcePath)
			{
				SkeletonResult out;
				std::vector<BoneInfo> bones = CollectBones(*data);
				if (bones.empty() && data->animations_count > 0)
				{
					bones = CollectSynthesizedBones(*data);
				}
				if (bones.empty())
				{
					return out;
				}

				out.bones = std::move(bones);

				out.remapTable.assign(data->nodes_count, static_cast<uint32_t>(-1));

				std::stable_sort(out.bones.begin(), out.bones.end(), [](const BoneInfo& a, const BoneInfo& b) { return a.name < b.name; });

				for (std::size_t i = 0; i < out.bones.size(); ++i)
				{
					out.remapTable[static_cast<std::size_t>(out.bones[i].originalIndex)] = i;
				}

				out.skelHash = ComputeSkeletonHash(out.bones, out.remapTable);
				out.skelHashStr = std::to_string(out.skelHash);

				const std::string skelName = Stem(sourcePath);
				SkelHeaderDisk hdr;
				hdr.boneCount = static_cast<uint32_t>(out.bones.size());
				hdr.nameLen = static_cast<uint16_t>(skelName.size());
				hdr.skeletonHash = out.skelHash;

				Append(out.skelData, hdr);
				AppendStringData(out.skelData, skelName);

				for (const auto& bone: out.bones)
				{
					BoneEntryHeaderDisk boneHdr;
					boneHdr.nameLen = static_cast<uint16_t>(bone.name.size());
					Append(out.skelData, boneHdr);
					AppendStringData(out.skelData, bone.name);

					const int32_t remappedParent = (bone.parentIndex >= 0) ? static_cast<int32_t>(out.remapTable[static_cast<std::size_t>(bone.parentIndex)]) : -1;
					Append(out.skelData, remappedParent);
					AppendBytes(out.skelData, bone.ibm.data(), sizeof(float) * 16);
				}

				out.valid = true;
				return out;
			}

			std::vector<std::string> CollectMaterialPaths(cgltf_data* data, const std::filesystem::path& sourceDir)
			{
				std::vector<std::string> paths;
				std::vector<bool> seen(data->materials_count, false);
				for (cgltf_size ni = 0; ni < data->nodes_count; ++ni)
				{
					const cgltf_node& node = data->nodes[ni];
					if (!node.mesh)
					{
						continue;
					}
					for (cgltf_size pi = 0; pi < node.mesh->primitives_count; ++pi)
					{
						const int32_t matIdx = ToIndex(node.mesh->primitives[pi].material, *data);
						if (matIdx >= 0 && !seen[static_cast<std::size_t>(matIdx)])
						{
							seen[static_cast<std::size_t>(matIdx)] = true;
							const std::string matName = GetMaterialName(*data, matIdx);
							const std::string matDirPath = (sourceDir / "materials" / (matName + ".material") / "properties.toml").string();
							// Non-colliding override form: a <name>.material.override.toml FILE can
							// sit beside the baked <name>.material FILE (the properties.toml
							// DIRECTORY form cannot - same name, so NTFS allows only one).
							const std::string matOverridePath = (sourceDir / "materials" / (matName + ".material.override.toml")).string();
							if (std::filesystem::exists(matDirPath) || std::filesystem::exists(matOverridePath))
							{
								paths.push_back("materials/" + matName + ".material");
							}
						}
					}
				}
				return paths;
			}

			struct GltfMatResult
			{
				std::string vfsPath;
				std::vector<std::byte> data;
			};
			using EmbeddedImagePaths = std::unordered_map<const cgltf_image*, std::string>;

			// glTF multiplies base colour by COLOR_0 wherever a primitive has one. Material flags are
			// per material, so the flag goes on when any primitive drawing with it carries colours.
			bool MaterialUsesVertexColor(const cgltf_data& data, const cgltf_material& mat)
			{
				for (cgltf_size mi = 0; mi < data.meshes_count; ++mi)
				{
					for (cgltf_size pi = 0; pi < data.meshes[mi].primitives_count; ++pi)
					{
						const cgltf_primitive& prim = data.meshes[mi].primitives[pi];
						if (prim.material == &mat && FindAttr(prim, cgltf_attribute_type_color, 0) != nullptr)
						{
							return true;
						}
					}
				}
				return false;
			}

			GltfMatResult GenerateGlTFMaterialData(const cgltf_material& mat, const cgltf_data& data, const std::string& gltfVfsPath, const EmbeddedImagePaths& embeddedImagePaths)
			{
				const std::string matName = GetMaterialName(data, static_cast<int32_t>(&mat - data.materials));

				const fs::path gltfRel = fs::path(gltfVfsPath).parent_path();
				const std::string matVfsPath = (gltfRel / "materials" / (matName + ".material")).generic_string();

				MaterialHeaderDisk hdr;
				if (mat.has_pbr_metallic_roughness != 0)
				{
					std::memcpy(hdr.baseColorFactor, mat.pbr_metallic_roughness.base_color_factor, sizeof(hdr.baseColorFactor));
					hdr.metallicFactor = mat.pbr_metallic_roughness.metallic_factor;
					hdr.roughnessFactor = mat.pbr_metallic_roughness.roughness_factor;
				}
				std::memcpy(hdr.emissiveFactor, mat.emissive_factor, sizeof(hdr.emissiveFactor));
				hdr.alphaCutoff = mat.alpha_cutoff;
				hdr.doubleSided = (mat.double_sided != 0) ? 1 : 0;
				hdr.alphaBlend = (mat.alpha_mode == cgltf_alpha_mode_blend) ? 1 : 0;
				hdr.alphaMask = (mat.alpha_mode == cgltf_alpha_mode_mask) ? 1 : 0;
				hdr.modulateVertexColor = MaterialUsesVertexColor(data, mat) ? 1 : 0;

			// tw-extract writes the UV scroll velocity (UV units per second, from the
			// PS2 material's UV-scroll shader) into the glTF material's extras as
			// {"uv_scroll":[u,v]}. cgltf keeps extras as raw JSON, so this scans for
			// the key rather than building a DOM. Absent or malformed = no scroll.
			{
				const char* const extras = mat.extras.data;
				const auto extraValues = MaterialExtras(mat);
				if (extras != nullptr)
				{
					const char* const key = std::strstr(extras, "\"uv_scroll\"");
					if (key != nullptr)
					{
						const char* const arr = std::strchr(key + sizeof("\"uv_scroll\""), '[');
						if (arr != nullptr)
						{
							char* end = nullptr;
							hdr.uvScroll[0] = std::strtof(arr + 1, &end);
							if (end != nullptr && *end == ',')
							{
								hdr.uvScroll[1] = std::strtof(end + 1, nullptr);
							}
						}
					}
					// {"foliage":true} - tw-extract marks PS2 foliage/cutout cards, which
					// stay out of the shadow maps (they would mostly shadow themselves).
					if (ExtrasTrue(extraValues, "foliage"))
					{
						hdr.foliage = 1;
					}
					// {"baked_lighting":true} - PS2 prelit geometry: its vertex colour is
					// the lighting, so the renderer skips the PBR lights for it.
					if (ExtrasTrue(extraValues, "baked_lighting"))
					{
						hdr.bakedLighting |= kMaterialDiskBaked;
					}
					// {"sky":true} - a skydome surface, drawn behind everything at infinite
					// depth (tw-extract marks every material of a chunk's skydome).
					if (ExtrasTrue(extraValues, "sky"))
					{
						hdr.bakedLighting |= kMaterialDiskSky;
					}
					// {"light_shaft":true} - a volumetric god-ray card (tw-extract marks the
					// Twinsanity god beams): soft-faded and shimmering in place.
					if (std::strstr(extras, "\"light_shaft\"") != nullptr)
					{
						hdr.bakedLighting |= kMaterialDiskLightShaft;
					}
					// {"gem":true} - Twinsanity gem crystal shading; {"sheen":true} - collectible sheen.
					if (std::strstr(extras, "\"gem\"") != nullptr)
					{
						hdr.bakedLighting |= kMaterialDiskGem;
					}
					if (std::strstr(extras, "\"sheen\"") != nullptr)
					{
						hdr.bakedLighting |= kMaterialDiskSheen;
					}
					// {"water":true} - the water look (sea, shore, pools, waterfalls).
					if (std::strstr(extras, "\"water\"") != nullptr)
					{
						hdr.bakedLighting |= kMaterialDiskWater;
					}
					// {"character":true} - the character look (Crash, Aku Aku).
					if (ExtrasTrue(extraValues, "character"))
					{
						hdr.bakedLighting |= kMaterialDiskCharacter;
					}
					// {"object_lit":true} - PS2 object lighting: the level's light records
					// light it (ambient + two directional), like the GS lit objects.
					if (ExtrasTrue(extraValues, "object_lit"))
					{
						hdr.objectLit = 1;
					}
					// {"additive":true} - PS2 GS "blend add" ALPHA preset (Cs*As + Cd): a
					// blended material that adds onto what is behind it (the Twinsanity sea's
					// foam). Only meaningful on a BLEND material.
					if (hdr.alphaBlend != 0 && std::strstr(extras, "\"additive\"") != nullptr)
					{
						hdr.alphaBlend = 2;
					}
				}
			}

				struct TexSlot
				{
					TextureTypeDisk type;
					cgltf_texture_view view;
				};

				std::vector<TexSlot> slots;
				if (mat.has_pbr_metallic_roughness != 0)
				{
					if (mat.pbr_metallic_roughness.base_color_texture.texture)
					{
						slots.push_back({TextureTypeDisk::BaseColor, mat.pbr_metallic_roughness.base_color_texture});
					}
					if (mat.pbr_metallic_roughness.metallic_roughness_texture.texture)
					{
						slots.push_back({TextureTypeDisk::MetallicRoughness, mat.pbr_metallic_roughness.metallic_roughness_texture});
					}
				}
				if (mat.normal_texture.texture)
				{
					slots.push_back({TextureTypeDisk::Normal, mat.normal_texture});
				}
				if (mat.occlusion_texture.texture)
				{
					slots.push_back({TextureTypeDisk::Occlusion, mat.occlusion_texture});
				}
				if (mat.emissive_texture.texture)
				{
					slots.push_back({TextureTypeDisk::Emissive, mat.emissive_texture});
				}

				auto imageVfsPath = [&](const cgltf_image* img) -> std::string
				{
					if (!img)
					{
						return {};
					}
					if (const auto embedded = embeddedImagePaths.find(img); embedded != embeddedImagePaths.end())
					{
						return embedded->second;
					}
					if (!img->uri || std::string_view(img->uri).starts_with("data:"))
					{
						return {};
					}
					const fs::path imgPath = fs::path(gltfVfsPath).parent_path() / img->uri;
					return imgPath.lexically_normal().generic_string();
				};

				std::vector<std::byte> matData;
				auto append = [&](const void* p, std::size_t n)
				{
					const auto* const bytes = reinterpret_cast<const std::byte*>(p);
					matData.insert(matData.end(), bytes, bytes + n);
				};

				hdr.texturePathCount = 0;
				for (const auto& slot: slots)
				{
					if (slot.view.texture && slot.view.texture->image && !imageVfsPath(slot.view.texture->image).empty())
					{
						++hdr.texturePathCount;
					}
				}

				append(&hdr, sizeof(hdr));

				for (const auto& slot: slots)
				{
					if (!slot.view.texture || !slot.view.texture->image)
					{
						continue;
					}
					const std::string texPath = imageVfsPath(slot.view.texture->image);
					if (texPath.empty())
					{
						continue;
					}
					const uint8_t typeByte = static_cast<uint8_t>(slot.type);
					const uint16_t pathLen = static_cast<uint16_t>(texPath.size());
					append(&typeByte, sizeof(typeByte));
					append(&pathLen, sizeof(pathLen));
					append(texPath.data(), texPath.size());
				}

				return {matVfsPath, std::move(matData)};
			}

			struct SubMeshInfo
			{
				uint32_t firstIndex;
				uint32_t indexCount;
				int32_t materialIndex;
				bool skinned;
				std::string primitiveKey;
			};

			struct MeshExtractResult
			{
				std::vector<DiskMeshVertex> verts;
				std::vector<uint32_t> indices;
				Bounds bounds;
				std::string skinRefPath;
				std::vector<SubMeshInfo> subMeshes;
			};

			MeshExtractResult ExtractMeshes(cgltf_data* data, const std::vector<uint32_t>& remapTable, const std::string& virtualPath, const std::string& sourcePath)
			{
				MeshExtractResult out;

				auto WarnEightInfluences = [&](const cgltf_primitive& prim, const std::string& primDesc)
				{
					if (FindAttr(prim, cgltf_attribute_type_joints, 1))
					{
						std::cerr << "  MeshProcessor: WARNING - " << primDesc << " has JOINTS_1/WEIGHTS_1 (8+ influences). "
						          << "Only the first 4 influences are stored.\n";
					}
				};

				uint32_t vertexOffset = 0;

				for (cgltf_size ni = 0; ni < data->nodes_count; ++ni)
				{
					const cgltf_node& node = data->nodes[ni];
					if (!node.mesh)
					{
						continue;
					}

					float worldMat[16];
					cgltf_node_transform_world(&node, worldMat);

					for (cgltf_size pi = 0; pi < node.mesh->primitives_count; ++pi)
					{
						const cgltf_primitive& prim = node.mesh->primitives[pi];
						if (prim.type != cgltf_primitive_type_triangles)
						{
							continue;
						}
						const cgltf_accessor* posAcc = FindAttr(prim, cgltf_attribute_type_position, 0);
						if (!posAcc)
						{
							continue;
						}

						const uint32_t vertCount = static_cast<uint32_t>(posAcc->count);
						const cgltf_accessor* normAcc = FindAttr(prim, cgltf_attribute_type_normal, 0);
						const cgltf_accessor* tanAcc = FindAttr(prim, cgltf_attribute_type_tangent, 0);
						const cgltf_accessor* uvAcc = FindAttr(prim, cgltf_attribute_type_texcoord, 0);
						const cgltf_accessor* uv2Acc = FindAttr(prim, cgltf_attribute_type_texcoord, 1);
						const cgltf_accessor* colorAcc = FindAttr(prim, cgltf_attribute_type_color, 0);
						const cgltf_accessor* jointsAcc = FindAttr(prim, cgltf_attribute_type_joints, 0);
						const cgltf_accessor* weightsAcc = FindAttr(prim, cgltf_attribute_type_weights, 0);

						const bool isSkinned = (jointsAcc != nullptr);

						const cgltf_skin* resolvedSkin = isSkinned ? FindSkinForPrimitive(node, prim, *data) : nullptr;
						if (isSkinned && !resolvedSkin)
						{
							std::cerr << "  MeshProcessor: WARNING - skinned primitive on '" << SafeStr(node.name) << "' has no resolvable skin; joint indices will remain sentinel.\n";
						}

						std::vector<DiskMeshVertex> verts(vertCount);
						for (uint32_t v = 0; v < vertCount; ++v)
						{
							std::memset(&verts[v]._pad, 0, sizeof(verts[v]._pad));
						}
						std::array<cgltf_uint, 4> jointIdx{};

						for (uint32_t v = 0; v < vertCount; ++v)
						{
							DiskMeshVertex& dst = verts[v];

							if (isSkinned)
							{
								cgltf_accessor_read_float(posAcc, v, dst.position, 3);
							}
							else
							{
								Vec3 worldPos;
								Vec3 posIn;
								cgltf_accessor_read_float(posAcc, v, &posIn.x, 3);
								Mat4MulVec3(worldMat, posIn, worldPos);
								dst.position[0] = worldPos.x;
								dst.position[1] = worldPos.y;
								dst.position[2] = worldPos.z;
							}

							if (normAcc)
							{
								cgltf_accessor_read_float(normAcc, v, dst.normal, 3);
								if (!isSkinned)
								{
									const Vec3 normIn{dst.normal[0], dst.normal[1], dst.normal[2]};
									Vec3 normOut;
									Mat3InverseTransposeMulVec3(worldMat, normIn, normOut);
									dst.normal[0] = normOut.x;
									dst.normal[1] = normOut.y;
									dst.normal[2] = normOut.z;
								}
							}

							if (tanAcc)
							{
								cgltf_accessor_read_float(tanAcc, v, dst.tangent, 4);
							}
							else
							{
								dst.tangent[0] = 1.f;
								dst.tangent[1] = 0.f;
								dst.tangent[2] = 0.f;
								dst.tangent[3] = 1.f;
							}

							if (uvAcc)
							{
								cgltf_accessor_read_float(uvAcc, v, dst.uv, 2);
							}

							if (uv2Acc)
							{
								cgltf_accessor_read_float(uv2Acc, v, dst.uv2, 2);
							}

							if (colorAcc)
							{
								float color[4];
								cgltf_accessor_read_float(colorAcc, v, color, 4);
								dst.color = PackColorRGBA8(color);
							}
							else
							{
								dst.color = 0xFFFFFFFF;
							}

							dst.jointIndices[0] = 0xFFFFFFFF;
							dst.jointIndices[1] = 0xFFFFFFFF;
							dst.jointIndices[2] = 0xFFFFFFFF;
							dst.jointIndices[3] = 0xFFFFFFFF;
							dst.jointWeights[0] = 1.f;
							dst.jointWeights[1] = 0.f;
							dst.jointWeights[2] = 0.f;
							dst.jointWeights[3] = 0.f;

							if (jointsAcc)
							{
								cgltf_accessor_read_uint(jointsAcc, v, jointIdx.data(), 4);

								for (uint32_t j = 0; j < 4; ++j)
								{
									if (!resolvedSkin)
									{
										continue;
									}
									if (jointIdx[j] >= resolvedSkin->joints_count)
									{
										continue;
									}
									const int32_t nodeIdx = ToIndex(resolvedSkin->joints[jointIdx[j]], *data);
									if (nodeIdx < 0 || static_cast<std::size_t>(nodeIdx) >= remapTable.size())
									{
										continue;
									}
									const uint32_t boneIdx = remapTable[static_cast<std::size_t>(nodeIdx)];
									if (boneIdx == static_cast<uint32_t>(-1))
									{
										continue;
									}
									dst.jointIndices[j] = boneIdx;
								}
							}
							else if (!remapTable.empty() && static_cast<std::size_t>(ni) < remapTable.size() && remapTable[static_cast<std::size_t>(ni)] != static_cast<uint32_t>(-1))
							{
								// gltf rigid binding: a mesh on a node WITHOUT joint attributes,
								// in a model that HAS bones (real or synthesized), is bound to
								// that node's own bone at full weight - the same GPU skinning
								// pipeline that moves a real skinned mesh then also moves a
								// plain rigid device part (Kenney's Lever "handle" and similar)
								// when its node is animated, with no separate render path needed.
								dst.jointIndices[0] = remapTable[static_cast<std::size_t>(ni)];
								dst.jointWeights[0] = 1.f;
							}

							if (weightsAcc)
							{
								cgltf_accessor_read_float(weightsAcc, v, dst.jointWeights, 4);

								const float wsum = dst.jointWeights[0] + dst.jointWeights[1] + dst.jointWeights[2] + dst.jointWeights[3];
								if (wsum > 1e-6f)
								{
									const float inv = 1.f / wsum;
									dst.jointWeights[0] *= inv;
									dst.jointWeights[1] *= inv;
									dst.jointWeights[2] *= inv;
									dst.jointWeights[3] *= inv;
								}
							}
						}

						WarnEightInfluences(prim, SafeStr(node.name) + " primitive " + std::to_string(pi));

						std::vector<uint32_t> indices;
						if (prim.indices)
						{
							indices.resize(prim.indices->count);
							for (cgltf_size k = 0; k < prim.indices->count; ++k)
							{
								indices[k] = static_cast<uint32_t>(cgltf_accessor_read_index(prim.indices, k)) + vertexOffset;
							}
						}
						else
						{
							indices.resize(vertCount);
							for (uint32_t k = 0; k < vertCount; ++k)
							{
								indices[k] = k + vertexOffset;
							}
						}

						if (!normAcc)
						{
							GenerateNormals(verts, indices);
						}
						// A material name is the only per-primitive source name glTF
						// provides. An ordinal would silently retarget after a removal.
						std::string primitiveKey = "unidentified";
						if ((node.name && *node.name) || (node.mesh->name && *node.mesh->name))
						{
							std::string part;
							if (prim.material && prim.material->name && *prim.material->name)
								part = std::string("material:") + prim.material->name;
							else if (node.mesh->primitives_count == 1)
								part = "single";
							if (!part.empty())
							{
								const std::string nodeName = SafeStr(node.name);
								const std::string meshName = SafeStr(node.mesh->name);
								std::string candidate = "logical:" + std::to_string(nodeName.size()) + ":" + nodeName +
								                        std::to_string(meshName.size()) + ":" + meshName + part;
								if (candidate.size() <= UINT16_MAX)
									primitiveKey = std::move(candidate);
							}
						}

						out.subMeshes.push_back({
						        .firstIndex = static_cast<uint32_t>(out.indices.size()),
						        .indexCount = static_cast<uint32_t>(indices.size()),
						        .materialIndex = ToIndex(prim.material, *data),
						        .skinned = isSkinned,
						        .primitiveKey = std::move(primitiveKey),
						});

						out.verts.insert(out.verts.end(), verts.begin(), verts.end());
						out.indices.insert(out.indices.end(), indices.begin(), indices.end());
						vertexOffset += vertCount;
					}
				}

				if (!out.verts.empty())
				{
					const Vec3 p0{out.verts[0].position[0], out.verts[0].position[1], out.verts[0].position[2]};
					out.bounds.aabbMin[0] = out.bounds.aabbMax[0] = p0.x;
					out.bounds.aabbMin[1] = out.bounds.aabbMax[1] = p0.y;
					out.bounds.aabbMin[2] = out.bounds.aabbMax[2] = p0.z;

					for (const auto& v: out.verts)
					{
						out.bounds.aabbMin[0] = std::min(out.bounds.aabbMin[0], v.position[0]);
						out.bounds.aabbMin[1] = std::min(out.bounds.aabbMin[1], v.position[1]);
						out.bounds.aabbMin[2] = std::min(out.bounds.aabbMin[2], v.position[2]);
						out.bounds.aabbMax[0] = std::max(out.bounds.aabbMax[0], v.position[0]);
						out.bounds.aabbMax[1] = std::max(out.bounds.aabbMax[1], v.position[1]);
						out.bounds.aabbMax[2] = std::max(out.bounds.aabbMax[2], v.position[2]);
					}

					{
						const auto& verts = out.verts;
						const std::size_t n = verts.size();
						if (n > 0)
						{
							const Vec3 P{verts[0].position[0], verts[0].position[1], verts[0].position[2]};
							std::size_t Q = 0;
							float maxDistSq = 0.f;
							for (std::size_t r = 1; r < n; ++r)
							{
								const Vec3 vr{verts[r].position[0], verts[r].position[1], verts[r].position[2]};
								const float d = glm::dot(vr - P, vr - P);
								if (d > maxDistSq)
								{
									maxDistSq = d;
									Q = r;
								}
							}
							const Vec3 Qp{verts[Q].position[0], verts[Q].position[1], verts[Q].position[2]};
							std::size_t R = 0;
							maxDistSq = 0.f;
							for (std::size_t r = 0; r < n; ++r)
							{
								const Vec3 vr{verts[r].position[0], verts[r].position[1], verts[r].position[2]};
								const float d = glm::dot(vr - Qp, vr - Qp);
								if (d > maxDistSq)
								{
									maxDistSq = d;
									R = r;
								}
							}
							const Vec3 Rp{verts[R].position[0], verts[R].position[1], verts[R].position[2]};
							out.bounds.sphereCenter[0] = (Qp.x + Rp.x) * 0.5f;
							out.bounds.sphereCenter[1] = (Qp.y + Rp.y) * 0.5f;
							out.bounds.sphereCenter[2] = (Qp.z + Rp.z) * 0.5f;
							out.bounds.sphereRadius = glm::length(Rp - Vec3{out.bounds.sphereCenter[0], out.bounds.sphereCenter[1], out.bounds.sphereCenter[2]});
							for (std::size_t r = 0; r < n; ++r)
							{
								const Vec3 vr{verts[r].position[0], verts[r].position[1], verts[r].position[2]};
								const Vec3 currentCenter{out.bounds.sphereCenter[0], out.bounds.sphereCenter[1], out.bounds.sphereCenter[2]};
								const float d = glm::length(vr - currentCenter);
								if (d > out.bounds.sphereRadius)
								{
									const float half = (d - out.bounds.sphereRadius) * 0.5f;
									out.bounds.sphereRadius += half;
									const Vec3 dir = (vr - currentCenter) / d;
									out.bounds.sphereCenter[0] += half * dir.x;
									out.bounds.sphereCenter[1] += half * dir.y;
									out.bounds.sphereCenter[2] += half * dir.z;
								}
							}
						}
					}
				}

				const std::string skinRefDir = std::filesystem::path(virtualPath).parent_path().generic_string();
				const bool hasBones = !remapTable.empty();
				out.skinRefPath = hasBones ? (skinRefDir.empty() ? (Stem(sourcePath) + ".skel") : (skinRefDir + "/" + Stem(sourcePath) + ".skel")) : "";

				return out;
			}

			struct AnimResult
			{
				std::vector<std::pair<std::string, std::vector<std::byte>>> files;
				std::vector<std::string> paths;
				bool valid = true;
				std::string error;
			};

			AnimResult ProcessAnimations(cgltf_data* data, const std::vector<uint32_t>& remapTable, const std::string& sourcePath, bool nameBased = false)
			{
				AnimResult out;
				if (data->animations_count == 0)
				{
					return out;
				}

				const auto fail = [&](cgltf_size animation, cgltf_size channel, const char* reason)
				{
					std::cerr << "  MeshProcessor: " << sourcePath << " animation " << animation << " channel " << channel << ": " << reason << "\n";
					AnimResult invalid;
					invalid.valid = false;
					invalid.error = "animation " + std::to_string(animation) + " channel " + std::to_string(channel) + ": " + reason;
					return invalid;
				};
				if (data->nodes_count > static_cast<cgltf_size>(std::numeric_limits<int32_t>::max()))
					return fail(0, 0, "node count exceeds supported range");
				for (cgltf_size ai = 0; ai < data->animations_count; ++ai)
				{
					const auto& anim = data->animations[ai];
					if (anim.channels_count > 65536 || SafeStr(anim.name).size() > std::numeric_limits<uint16_t>::max())
						return fail(ai, 0, "channel count or clip name exceeds ANIM limits");
					for (cgltf_size ci = 0; ci < anim.channels_count; ++ci)
					{
						const auto& ch = anim.channels[ci];
						if (!ch.sampler || !ch.target_node || !ch.sampler->input || !ch.sampler->output)
							return fail(ai, ci, "missing sampler, target, or accessor");
						if (ch.target_path == cgltf_animation_path_type_weights)
							return fail(ai, ci, "morph-weight animation is unsupported");
						if (ch.target_path != cgltf_animation_path_type_translation && ch.target_path != cgltf_animation_path_type_rotation && ch.target_path != cgltf_animation_path_type_scale)
							return fail(ai, ci, "unsupported animation path");
						if (ch.sampler->interpolation != cgltf_interpolation_type_linear && ch.sampler->interpolation != cgltf_interpolation_type_step && ch.sampler->interpolation != cgltf_interpolation_type_cubic_spline)
							return fail(ai, ci, "unsupported interpolation");
						const auto* input = ch.sampler->input;
						const auto* output = ch.sampler->output;
						const cgltf_size factor = ch.sampler->interpolation == cgltf_interpolation_type_cubic_spline ? 3 : 1;
						if (input->count == 0 || input->count > (1u << 20) || output->count != input->count * factor)
							return fail(ai, ci, "invalid key count or input/output count mismatch");
						const auto expected = ch.target_path == cgltf_animation_path_type_rotation ? cgltf_type_vec4 : cgltf_type_vec3;
						if (input->type != cgltf_type_scalar || input->component_type != cgltf_component_type_r_32f || output->type != expected || output->component_type != cgltf_component_type_r_32f)
							return fail(ai, ci, "unsupported accessor layout");
						float previous = -1.f;
						float value[4]{};
						for (cgltf_size k = 0; k < input->count; ++k)
						{
							if (!cgltf_accessor_read_float(input, k, value, 1) || !std::isfinite(value[0]) || value[0] < 0.f || value[0] <= previous)
								return fail(ai, ci, "unreadable or invalid key time");
							previous = value[0];
						}
						const cgltf_size components = expected == cgltf_type_vec4 ? 4 : 3;
						for (cgltf_size k = 0; k < output->count; ++k)
						{
							if (!cgltf_accessor_read_float(output, k, value, components))
								return fail(ai, ci, "unreadable output value");
							for (cgltf_size component = 0; component < components; ++component)
								if (!std::isfinite(value[component]))
									return fail(ai, ci, "non-finite output value");
						}
						if (nameBased && StripBonePrefix(SafeStr(ch.target_node->name)).size() > std::numeric_limits<uint16_t>::max())
							return fail(ai, ci, "bone name exceeds ANIM limits");
					}
				}

				std::vector<uint32_t> virtualRemap;
				std::vector<std::string> virtualBoneNames;
				if (nameBased && remapTable.empty())
				{
					std::vector<int32_t> animatedNodes;
					for (cgltf_size ai = 0; ai < data->animations_count; ++ai)
					{
						for (cgltf_size ci = 0; ci < data->animations[ai].channels_count; ++ci)
						{
							const auto& ch = data->animations[ai].channels[ci];
							if (!ch.sampler || !ch.target_node || !ch.sampler->input || !ch.sampler->output)
							{
								continue;
							}
							const int32_t idx = ToIndex(ch.target_node, *data);
							if (idx >= 0 && std::find(animatedNodes.begin(), animatedNodes.end(), idx) == animatedNodes.end())
							{
								animatedNodes.push_back(idx);
							}
						}
					}

					if (!animatedNodes.empty())
					{
						std::sort(animatedNodes.begin(), animatedNodes.end());
						virtualRemap.assign(data->nodes_count, static_cast<uint32_t>(-1));
						for (std::size_t i = 0; i < animatedNodes.size(); ++i)
						{
							virtualRemap[animatedNodes[i]] = static_cast<uint32_t>(i);
							virtualBoneNames.push_back(StripBonePrefix(SafeStr(data->nodes[animatedNodes[i]].name)));
						}
					}
				}

				const bool hasBoneNames = nameBased && !virtualRemap.empty();
				const auto& activeRemap = virtualRemap.empty() ? remapTable : virtualRemap;

				std::unordered_map<std::string, std::string> claimedFileNames; // fileName -> the first clip name that claimed it
				for (cgltf_size ai = 0; ai < data->animations_count; ++ai)
				{
					const cgltf_animation& anim = data->animations[ai];
					const std::string animName = SafeStr(anim.name);
					std::string fileName = Stem(sourcePath) + "_" + (animName.empty() ? std::to_string(ai) : SanitizeFileNameComponent(animName)) + ".anim";
					if (const auto claim = claimedFileNames.find(fileName); claim != claimedFileNames.end())
					{
						// Two distinct clip names sanitized to the same filename (e.g. "A|B"
						// and "A_B" both becoming "A_B") - deterministic disambiguation by
						// clip index, not a hash, because the point is the warning: whoever
						// authored this rig has two clips that collide after sanitization and
						// should rename them at the source, not have the importer silently
						// paper over it. Without this, the second clip's bake would overwrite
						// the first's .anim file on disk - silent data loss, not a naming
						// inconvenience.
						std::cerr << "  WARNING: animation clip '" << animName << "' sanitizes to the same filename '" << fileName
						          << "' as clip '" << claim->second << "' - renaming this one to avoid overwriting it; rename the source clips to fix properly\n";
						fileName = Stem(sourcePath) + "_" + (animName.empty() ? std::to_string(ai) : SanitizeFileNameComponent(animName)) + "_" + std::to_string(ai) + ".anim";
					}
					claimedFileNames[fileName] = animName;

					std::vector<std::byte> animData;

					uint32_t validChannels = 0;
					for (cgltf_size ci = 0; ci < anim.channels_count; ++ci)
					{
						const auto& ch = anim.channels[ci];
						if (!ch.sampler || !ch.target_node || !ch.sampler->input || !ch.sampler->output)
						{
							continue;
						}
						const int32_t targetNode = ToIndex(ch.target_node, *data);
						if (targetNode < 0 || static_cast<std::size_t>(targetNode) >= activeRemap.size())
						{
							return fail(ai, ci, "target node is outside the animation remap");
						}
						if (activeRemap[static_cast<std::size_t>(targetNode)] == static_cast<uint32_t>(-1))
						{
							return fail(ai, ci, "target node is not present in the skeleton");
						}
						++validChannels;
					}

					AnimHeaderDisk animHdr;
					animHdr.channelCount = validChannels;
					animHdr.nameLen = static_cast<uint16_t>(animName.size());
					animHdr.flags = hasBoneNames ? ANIM_FLAG_HAS_BONE_NAMES : 0;
					Append(animData, animHdr);
					AppendStringData(animData, animName);

					for (cgltf_size ci = 0; ci < anim.channels_count; ++ci)
					{
						const cgltf_animation_channel& ch = anim.channels[ci];
						if (!ch.sampler || !ch.target_node || !ch.sampler->input || !ch.sampler->output)
						{
							continue;
						}

						const int32_t targetNode = ToIndex(ch.target_node, *data);
						if (targetNode < 0 || static_cast<std::size_t>(targetNode) >= activeRemap.size())
						{
							continue;
						}

						const uint32_t remappedNode = activeRemap[static_cast<std::size_t>(targetNode)];
						if (remappedNode == static_cast<uint32_t>(-1))
						{
							continue;
						}

						AnimPathDisk path{};
						switch (ch.target_path)
						{
							case cgltf_animation_path_type_rotation:
								path = AnimPathDisk::Rotation;
								break;
							case cgltf_animation_path_type_scale:
								path = AnimPathDisk::Scale;
								break;
							case cgltf_animation_path_type_weights:
								path = AnimPathDisk::Weights;
								break;
							default:
								path = AnimPathDisk::Translation;
								break;
						}

						AnimInterpDisk interp{};
						switch (ch.sampler->interpolation)
						{
							case cgltf_interpolation_type_step:
								interp = AnimInterpDisk::Step;
								break;
							case cgltf_interpolation_type_cubic_spline:
								interp = AnimInterpDisk::CubicSpline;
								break;
							default:
								interp = AnimInterpDisk::Linear;
								break;
						}

						const cgltf_accessor* inputAcc = ch.sampler->input;
						const cgltf_accessor* outputAcc = ch.sampler->output;
						const uint32_t valuesPerKey = interp == AnimInterpDisk::CubicSpline ? 3u : 1u;
						const uint32_t keyCount = static_cast<uint32_t>(inputAcc->count);

						ChannelHeaderDisk chHdr;
						chHdr.nodeIndex = remappedNode;
						chHdr.path = static_cast<uint8_t>(path);
						chHdr.interp = static_cast<uint8_t>(interp);
						chHdr.keyCount = keyCount;
						Append(animData, chHdr);

						if (hasBoneNames)
						{
							const std::string& boneName = virtualBoneNames[remappedNode];
							if (std::addressof(animData) != nullptr && boneName.empty())
							{
								std::cerr << "  WARNING: empty bone name for remappedNode=" << remappedNode << " in " << fileName << "\n";
							}
							const uint16_t nameLen = static_cast<uint16_t>(boneName.size());
							Append(animData, nameLen);
							AppendStringData(animData, boneName);
						}

						std::array<float, 4> val{};
						for (uint32_t k = 0; k < keyCount; ++k)
						{
							cgltf_accessor_read_float(inputAcc, k, val.data(), 1);
							Append(animData, val[0]);
						}

						const bool isRotation = (path == AnimPathDisk::Rotation);
						const uint32_t compCount = isRotation ? 4 : 3;
						for (uint32_t k = 0; k < keyCount * valuesPerKey; ++k)
						{
							val[3] = 0.f;
							cgltf_accessor_read_float(outputAcc, k, val.data(), compCount);
							AppendBytes(animData, val.data(), sizeof(float) * 4);
						}
					}

					out.files.emplace_back(fileName, std::move(animData));
					out.paths.push_back("animations/" + fileName);
				}

				return out;
			}

			void WriteAnimSet(std::vector<std::byte>& out, const AnimResult& anim, uint64_t skelHash)
			{
				AnimSetHeaderDisk setHdr;
				setHdr.animCount = static_cast<uint32_t>(anim.paths.size());
				setHdr.skeletonHash = skelHash;

				Append(out, setHdr);
				for (const auto& animPath: anim.paths)
				{
					AppendStr(out, animPath);
				}
			}

			// Match SharedFoliageWindOffset: lit vegetation sways, object-lit actors do not.
			bool IsSceneryFoliageMaterial(const cgltf_material& mat)
			{
				const auto extras = MaterialExtras(mat);
				return ExtrasTrue(extras, "foliage") && !ExtrasTrue(extras, "sky")
				       && (ExtrasTrue(extras, "baked_lighting") || (!ExtrasTrue(extras, "object_lit") && !ExtrasTrue(extras, "character")));
			}

			// Squared distance from p to triangle abc (Ericson, Real-Time Collision Detection 5.1.5).
			float PointTriangleDistSq(const glm::vec3& p, const glm::vec3& a, const glm::vec3& b, const glm::vec3& c)
			{
				const glm::vec3 ab = b - a;
				const glm::vec3 ac = c - a;
				const glm::vec3 ap = p - a;
				const float d1 = glm::dot(ab, ap);
				const float d2 = glm::dot(ac, ap);
				if (d1 <= 0.0f && d2 <= 0.0f)
				{
					return glm::dot(ap, ap);
				}
				const glm::vec3 bp = p - b;
				const float d3 = glm::dot(ab, bp);
				const float d4 = glm::dot(ac, bp);
				if (d3 >= 0.0f && d4 <= d3)
				{
					return glm::dot(bp, bp);
				}
				const float vc = d1 * d4 - d3 * d2;
				if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
				{
					const glm::vec3 q = a + ab * (d1 / (d1 - d3));
					return glm::dot(p - q, p - q);
				}
				const glm::vec3 cp = p - c;
				const float d5 = glm::dot(ab, cp);
				const float d6 = glm::dot(ac, cp);
				if (d6 >= 0.0f && d5 <= d6)
				{
					return glm::dot(cp, cp);
				}
				const float vb = d5 * d2 - d1 * d6;
				if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
				{
					const glm::vec3 q = a + ac * (d2 / (d2 - d6));
					return glm::dot(p - q, p - q);
				}
				const float va = d3 * d6 - d5 * d4;
				if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
				{
					const glm::vec3 q = b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
					return glm::dot(p - q, p - q);
				}
				const float denom = 1.0f / (va + vb + vc);
				const glm::vec3 q = a + ab * (vb * denom) + ac * (vc * denom);
				return glm::dot(p - q, p - q);
			}

			// A grid cell key: 21 bits per axis (±1 M cells), plenty for a level.
			std::uint64_t CellKey(const glm::ivec3& c)
			{
				constexpr std::int64_t kBias = 1 << 20;
				return (static_cast<std::uint64_t>(c.x + kBias) & 0x1FFFFF) | ((static_cast<std::uint64_t>(c.y + kBias) & 0x1FFFFF) << 21) | ((static_cast<std::uint64_t>(c.z + kBias) & 0x1FFFFF) << 42);
			}

		} // namespace

		std::vector<float> ComputeFoliageSway(std::span<const float> positions, std::span<const std::uint32_t> indices, std::span<const SwaySubMesh> subMeshes)
		{
			// ponytail: every k* is judged on the beach, not measured - the PS2 had no wind.
			constexpr float kContact = 0.05f;    // m: a vertex this close to other geometry is attached to it
			constexpr float kFalloff = 1.0f;     // m from the card's anchors to full sway
			constexpr float kAnchorBand = 0.1f;  // fraction of a free card's height that plants it
			constexpr float kTuftMaxSpan = 3.0f; // m: a free card wider than this is a canopy, planted at its top
			constexpr float kFlat = 0.05f;       // m: a free card shallower than this lies flat (a decal)
			constexpr float kCell = 2.0f;        // m: contact-grid cell
			constexpr float kWeld = 0.001f;      // m: split vertices closer than this are one point

			const std::size_t vertexCount = positions.size() / 3;
			std::vector<float> weight(vertexCount, 0.0f);
			const auto P = [&](std::uint32_t v) { return glm::vec3(positions[v * 3], positions[v * 3 + 1], positions[v * 3 + 2]); };
			const auto Cell = [&](const glm::vec3& p) { return glm::ivec3(glm::floor(p / kCell)); };

			// Islands: the connected cards of each foliage submesh, joining vertices split at a seam.
			std::vector<std::uint32_t> parent(vertexCount);
			for (std::uint32_t v = 0; v < vertexCount; ++v)
			{
				parent[v] = v;
			}
			const auto Find = [&](std::uint32_t v)
			{
				while (parent[v] != v)
				{
					parent[v] = parent[parent[v]];
					v = parent[v];
				}
				return v;
			};
			const auto Union = [&](std::uint32_t a, std::uint32_t b) { parent[Find(b)] = Find(a); };
			std::vector<bool> isFoliage(vertexCount, false);
			std::vector<bool> spatialFoliage(vertexCount, false);
			for (const SwaySubMesh& sm: subMeshes)
			{
				if (!sm.foliage)
				{
					continue;
				}
				std::unordered_map<std::uint64_t, std::uint32_t> weld;
				for (std::uint32_t k = sm.firstIndex; k + 2 < sm.firstIndex + sm.indexCount; k += 3)
				{
					Union(indices[k], indices[k + 1]);
					Union(indices[k], indices[k + 2]);
				}
				for (std::uint32_t k = sm.firstIndex; k < sm.firstIndex + sm.indexCount; ++k)
				{
					const std::uint32_t v = indices[k];
					isFoliage[v] = true;
					spatialFoliage[v] = sm.spatial;
					const auto [it, inserted] = weld.try_emplace(CellKey(glm::ivec3(glm::round(P(v) / kWeld))), v);
					if (!inserted)
					{
						Union(it->second, v);
					}
				}
			}

			// Contact grid: every triangle, filed only under the cells a foliage vertex sits in.
			// A triangle's owner is its card (foliage) or its whole submesh (everything else).
			std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> grid;
			for (std::uint32_t v = 0; v < vertexCount; ++v)
			{
				if (isFoliage[v])
				{
					grid.try_emplace(CellKey(Cell(P(v))));
				}
			}
			std::vector<std::uint64_t> triOwner(indices.size() / 3, 0);
			for (std::size_t s = 0; s < subMeshes.size(); ++s)
			{
				const SwaySubMesh& sm = subMeshes[s];
				for (std::uint32_t k = sm.firstIndex; k + 2 < sm.firstIndex + sm.indexCount; k += 3)
				{
					const std::uint32_t t = k / 3;
					triOwner[t] = sm.foliage ? Find(indices[k]) : vertexCount + s;
					const glm::vec3 a = P(indices[k]);
					const glm::vec3 b = P(indices[k + 1]);
					const glm::vec3 c = P(indices[k + 2]);
					const glm::ivec3 lo = Cell(glm::min(a, glm::min(b, c)) - kContact);
					const glm::ivec3 hi = Cell(glm::max(a, glm::max(b, c)) + kContact);
					for (int x = lo.x; x <= hi.x; ++x)
					{
						for (int y = lo.y; y <= hi.y; ++y)
						{
							for (int z = lo.z; z <= hi.z; ++z)
							{
								const auto it = grid.find(CellKey({x, y, z}));
								if (it != grid.end())
								{
									it->second.push_back(t);
								}
							}
						}
					}
				}
			}

			std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> islands;
			for (std::uint32_t v = 0; v < vertexCount; ++v)
			{
				if (isFoliage[v])
				{
					islands[Find(v)].push_back(v);
				}
			}
			for (const auto& [root, verts]: islands)
			{
				const bool spatial = spatialFoliage[verts[0]];
				glm::vec3 leafLo = P(verts[0]);
				glm::vec3 leafHi = leafLo;
				if (spatial)
				{
					for (const std::uint32_t v: verts)
					{
						leafLo = glm::min(leafLo, P(v));
						leafHi = glm::max(leafHi, P(v));
					}
				}
				// Lit leaves can be centimetres across and horizontal. A fixed 5 cm contact
				// shell pins whole crowns; other leaves also are not rigid attachments.
				const float contact = spatial ? std::min(kContact, glm::length(leafHi - leafLo) * 0.02f) : kContact;
				std::vector<glm::vec3> anchors;
				for (const std::uint32_t v: verts)
				{
					const glm::vec3 p = P(v);
					for (const std::uint32_t t: grid[CellKey(Cell(p))])
					{
						if (triOwner[t] != root && (!spatial || triOwner[t] >= vertexCount)
						    && PointTriangleDistSq(p, P(indices[t * 3]), P(indices[t * 3 + 1]), P(indices[t * 3 + 2])) < contact * contact)
						{
							anchors.push_back(p);
							break;
						}
					}
				}
				// Lying on other geometry (a fringe skirt down a ledge, a decal): the card stays still.
				if (anchors.size() * 2 > verts.size())
				{
					continue;
				}
				if (anchors.empty())
				{
					if (spatial)
					{
						// A detached authored leaf pivots at its nearest branch-facing vertex.
						// Without rigid geometry, use its long-axis base, including flat leaves.
						float nearest = std::numeric_limits<float>::max();
						std::uint32_t attachment = verts[0];
						for (const std::uint32_t v: verts)
						{
							for (std::size_t t = 0; t < triOwner.size(); ++t)
							{
								if (triOwner[t] < vertexCount)
								{
									continue;
								}
								const float distance = PointTriangleDistSq(P(v), P(indices[t * 3]), P(indices[t * 3 + 1]), P(indices[t * 3 + 2]));
								if (distance < nearest)
								{
									nearest = distance;
									attachment = v;
								}
							}
						}
						if (nearest < std::numeric_limits<float>::max())
						{
							anchors.push_back(P(attachment));
						}
						else
						{
							const glm::vec3 extent = leafHi - leafLo;
							const int axis = extent.x >= extent.y && extent.x >= extent.z ? 0 : (extent.y >= extent.z ? 1 : 2);
							for (const std::uint32_t v: verts)
							{
								if (P(v)[axis] <= leafLo[axis] + kAnchorBand * extent[axis])
								{
									anchors.push_back(P(v));
								}
							}
						}
					}
					else
					{
						// A free card: planted at its base (a tuft) or, when wide, at its top (a canopy
						// hanging from its tree). One too shallow to have either lies flat and stays still.
						glm::vec3 lo = P(verts[0]);
						glm::vec3 hi = lo;
						for (const std::uint32_t v: verts)
						{
							lo = glm::min(lo, P(v));
							hi = glm::max(hi, P(v));
						}
						const float height = hi.y - lo.y;
						if (height < kFlat)
						{
							continue;
						}
						const bool canopy = std::hypot(hi.x - lo.x, hi.z - lo.z) > kTuftMaxSpan;
						for (const std::uint32_t v: verts)
						{
							const float y = P(v).y;
							if (canopy ? y >= hi.y - kAnchorBand * height : y <= lo.y + kAnchorBand * height)
							{
								anchors.push_back(P(v));
							}
						}
					}
				}
				float maxDistance = 0.0f;
				for (const std::uint32_t v: verts)
				{
					const glm::vec3 p = P(v);
					float nearest = spatial ? std::numeric_limits<float>::max() : kFalloff * kFalloff;
					for (const glm::vec3& a: anchors)
					{
						nearest = std::min(nearest, glm::dot(p - a, p - a));
					}
					weight[v] = std::sqrt(nearest) / kFalloff;
					maxDistance = std::max(maxDistance, weight[v]);
				}
				if (spatial && maxDistance > 0.0f)
				{
					for (const std::uint32_t v: verts)
					{
						weight[v] /= maxDistance;
					}
				}
			}
			return weight;
		}

		ProcessedResult Process(std::span<const std::byte> gltfData, const std::filesystem::path& sourcePath, const std::string& virtualPath, const std::filesystem::path& sourceDir)
		{
			const cgltf_options options{};
			cgltf_data* data = nullptr;

			if (cgltf_parse(&options, gltfData.data(), gltfData.size(), &data) != cgltf_result_success)
			{
				std::cerr << "  MeshProcessor: cgltf_parse failed for " << sourcePath << "\n";
				return {.error = "cgltf_parse failed"};
			}

			const std::string srcPathStr = sourcePath.string();
			if (cgltf_load_buffers(&options, data, srcPathStr.c_str()) != cgltf_result_success)
			{
				std::cerr << "  MeshProcessor: failed to load buffers for " << sourcePath << "\n";
				cgltf_free(data);
				return {.error = "failed to load glTF buffers"};
			}

			// cgltf_validate dereferences animation samplers without checking these pointers.
			for (cgltf_size ai = 0; ai < data->animations_count; ++ai)
			{
				const auto& animation = data->animations[ai];
				for (cgltf_size ci = 0; ci < animation.channels_count; ++ci)
				{
					const auto& channel = animation.channels[ci];
					if (!channel.sampler || !channel.target_node || !channel.sampler->input || !channel.sampler->output)
					{
						cgltf_free(data);
						return {.error = "animation " + std::to_string(ai) + " channel " + std::to_string(ci) + ": missing sampler, target, or accessor"};
					}
					if (channel.target_path == cgltf_animation_path_type_weights)
					{
						cgltf_free(data);
						return {.error = "animation " + std::to_string(ai) + " channel " + std::to_string(ci) + ": morph-weight animation is unsupported"};
					}
					const auto count = channel.sampler->input->count;
					const cgltf_size factor = channel.sampler->interpolation == cgltf_interpolation_type_cubic_spline ? 3 : 1;
					if (count == 0 || count > (1u << 20) || channel.sampler->output->count != count * factor)
					{
						cgltf_free(data);
						return {.error = "animation " + std::to_string(ai) + " channel " + std::to_string(ci) + ": invalid key count or input/output count mismatch"};
					}
				}
			}

			if (cgltf_validate(data) != cgltf_result_success)
			{
				std::cerr << "  MeshProcessor: cgltf_validate failed for " << sourcePath << "\n";
				cgltf_free(data);
				return {.error = "cgltf_validate failed"};
			}

			ProcessedResult result;

			EmbeddedImagePaths embeddedImagePaths;
			for (cgltf_size i = 0; i < data->images_count; ++i)
			{
				const cgltf_image& image = data->images[i];
				const bool embeddedUri = image.uri != nullptr && std::string_view(image.uri).starts_with("data:");
				if ((!embeddedUri && image.uri != nullptr) || image.buffer_view == nullptr || image.buffer_view->buffer == nullptr || image.buffer_view->buffer->data == nullptr)
				{
					continue;
				}
				const cgltf_buffer_view& view = *image.buffer_view;
				if (view.offset > view.buffer->size || view.size > view.buffer->size - view.offset)
				{
					cgltf_free(data);
					return {.error = "embedded image " + std::to_string(i) + " has an invalid buffer range"};
				}

				std::string extension;
				const std::string_view mime = image.mime_type ? std::string_view(image.mime_type) : std::string_view{};
				const auto* begin = static_cast<const std::byte*>(view.buffer->data) + view.offset;
				if (mime == "image/png")
					extension = ".png";
				else if (mime == "image/jpeg")
					extension = ".jpg";
				else if (view.size >= 8 && std::to_integer<std::uint8_t>(begin[0]) == 0x89 && std::to_integer<std::uint8_t>(begin[1]) == 0x50 &&
				         std::to_integer<std::uint8_t>(begin[2]) == 0x4e && std::to_integer<std::uint8_t>(begin[3]) == 0x47)
					extension = ".png";
				else if (view.size >= 2 && std::to_integer<std::uint8_t>(begin[0]) == 0xff && std::to_integer<std::uint8_t>(begin[1]) == 0xd8)
					extension = ".jpg";
				else
				{
					cgltf_free(data);
					return {.error = "embedded image " + std::to_string(i) + " is not PNG or JPEG"};
				}

				const fs::path modelRel(virtualPath);
				const std::string stem = SanitizeFileNameComponent(modelRel.stem().string());
				const fs::path texturePath = modelRel.parent_path() / "textures" / (stem + "_embedded_" + std::to_string(i) + extension);
				const std::string textureVfsPath = texturePath.generic_string();
				result.textureFiles.emplace_back(textureVfsPath, ByteBuffer(begin, begin + view.size));
				embeddedImagePaths.emplace(&image, textureVfsPath);
			}

			auto skel = ProcessSkeleton(data, sourcePath.string());
			if (skel.valid)
			{
				result.skelData = std::move(skel.skelData);
				result.skeletonHash = skel.skelHashStr;
			}

			auto materialPaths = CollectMaterialPaths(data, sourceDir);

			{
				std::vector<bool> hasMat(data->materials_count, false);
				for (const auto& mp: materialPaths)
				{
					const std::string matName = fs::path(mp).stem().string();
					for (cgltf_size mi = 0; mi < data->materials_count; ++mi)
					{
						if (GetMaterialName(*data, static_cast<int32_t>(mi)) == matName)
						{
							hasMat[mi] = true;
							break;
						}
					}
				}
				for (cgltf_size mi = 0; mi < data->materials_count; ++mi)
				{
					if (hasMat[mi])
					{
						continue;
					}
					auto gen = GenerateGlTFMaterialData(data->materials[mi], *data, virtualPath, embeddedImagePaths);
					if (!gen.data.empty())
					{
						materialPaths.push_back(gen.vfsPath);
						result.materialFiles.emplace_back(gen.vfsPath, std::move(gen.data));
						std::cout << "  + auto-generated .material for '" << GetMaterialName(*data, static_cast<int32_t>(mi)) << "'\n";
					}
				}
			}

			auto mesh = ExtractMeshes(data, skel.remapTable, virtualPath, sourcePath.string());

			// Scenery foliage carries its wind sway weight in uv2.x (Foliage.slangh); its cards
			// have no second UV set (only BLEND light-shaft cards do, and those are not foliage).
			{
				std::vector<SwaySubMesh> swaySubs;
				bool anyFoliage = false;
				for (const auto& sm: mesh.subMeshes)
				{
					const bool foliage = !sm.skinned && sm.materialIndex >= 0 && IsSceneryFoliageMaterial(data->materials[sm.materialIndex]);
					anyFoliage = anyFoliage || foliage;
					const bool spatial = foliage && !ExtrasTrue(MaterialExtras(data->materials[sm.materialIndex]), "baked_lighting");
					swaySubs.push_back({.firstIndex = sm.firstIndex, .indexCount = sm.indexCount, .foliage = foliage, .spatial = spatial});
				}
				if (anyFoliage)
				{
					std::vector<float> positions;
					positions.reserve(mesh.verts.size() * 3);
					for (const auto& v: mesh.verts)
					{
						positions.insert(positions.end(), {v.position[0], v.position[1], v.position[2]});
					}
					const std::vector<float> sway = ComputeFoliageSway(positions, mesh.indices, swaySubs);
					for (const SwaySubMesh& sm: swaySubs)
					{
						for (std::uint32_t k = sm.firstIndex; sm.foliage && k < sm.firstIndex + sm.indexCount; ++k)
						{
							mesh.verts[mesh.indices[k]].uv2[0] = sway[mesh.indices[k]];
							mesh.verts[mesh.indices[k]].uv2[1] = 0.0f;
						}
					}
				}
			}

			if (!mesh.verts.empty())
			{
				uint32_t maxIdx = 0;
				for (const auto& idx: mesh.indices)
				{
					if (idx > maxIdx)
					{
						maxIdx = idx;
					}
				}

				std::vector<int> matToPathIdx(data->materials_count, -1);
				for (cgltf_size mi = 0; mi < data->materials_count; ++mi)
				{
					const std::string name = GetMaterialName(*data, static_cast<int32_t>(mi));
					for (std::size_t pi = 0; pi < materialPaths.size(); ++pi)
					{
						if (fs::path(materialPaths[pi]).stem().string() == name)
						{
							matToPathIdx[mi] = static_cast<int>(pi);
							break;
						}
					}
				}

				MeshHeaderDisk hdr;
				hdr.vertexCount = static_cast<uint32_t>(mesh.verts.size());
				hdr.indexCount = static_cast<uint32_t>(mesh.indices.size());
				hdr.skinRefPathLen = static_cast<uint32_t>(mesh.skinRefPath.size());
				hdr.materialCount = static_cast<uint32_t>(materialPaths.size());
				hdr.subMeshCount = static_cast<uint32_t>(mesh.subMeshes.size());
				hdr.indexType = (maxIdx > 0xFFFF) ? 1 : 0;
				std::memcpy(hdr.aabbMin, mesh.bounds.aabbMin, sizeof(mesh.bounds.aabbMin));
				std::memcpy(hdr.aabbMax, mesh.bounds.aabbMax, sizeof(mesh.bounds.aabbMax));
				std::memcpy(hdr.sphereCenter, mesh.bounds.sphereCenter, sizeof(mesh.bounds.sphereCenter));
				hdr.sphereRadius = mesh.bounds.sphereRadius;

				Append(result.meshData, hdr);
				AppendBytes(result.meshData, mesh.verts.data(), mesh.verts.size() * sizeof(DiskMeshVertex));

				if (maxIdx > 0xFFFF)
				{
					AppendBytes(result.meshData, mesh.indices.data(), mesh.indices.size() * sizeof(uint32_t));
				}
				else
				{
					std::vector<uint16_t> idx16(mesh.indices.size());
					for (std::size_t i = 0; i < mesh.indices.size(); ++i)
					{
						idx16[i] = static_cast<uint16_t>(mesh.indices[i]);
					}
					AppendBytes(result.meshData, idx16.data(), idx16.size() * sizeof(uint16_t));
				}

				for (const auto& sm: mesh.subMeshes)
				{
					SubMeshHeaderDisk smHdr;
					smHdr.firstIndex = sm.firstIndex;
					smHdr.indexCount = sm.indexCount;
					if (sm.materialIndex >= 0 && static_cast<std::size_t>(sm.materialIndex) < matToPathIdx.size() && matToPathIdx[sm.materialIndex] >= 0)
					{
						smHdr.materialIndex = static_cast<uint32_t>(matToPathIdx[sm.materialIndex]);
					}
					else
					{
						smHdr.materialIndex = 0;
					}
					Append(result.meshData, smHdr);
				}
				// Ambiguous source identities must remain unresolved even if a later
				// export removes one of the duplicates.
				std::unordered_map<std::string, std::size_t> keyCounts;
				for (const auto& sm: mesh.subMeshes)
					++keyCounts[sm.primitiveKey];
				for (const auto& sm: mesh.subMeshes)
				{
					AppendStr(result.meshData, keyCounts[sm.primitiveKey] == 1 ? sm.primitiveKey : std::string("unidentified"));
				}


				AppendStringData(result.meshData, mesh.skinRefPath);
				for (const auto& matPath: materialPaths)
				{
					AppendStr(result.meshData, matPath);
				}
			}

			// Animation-only sources are external clips: their skeleton ordering need not
			// match the destination rig, even when a synthetic skeleton was generated.
			const bool nameBased = data->meshes_count == 0 && data->animations_count > 0;
			const std::vector<uint32_t> noRemap;
			auto anims = ProcessAnimations(data, nameBased ? noRemap : skel.remapTable, sourcePath.string(), nameBased);
			if (!anims.valid)
			{
				cgltf_free(data);
				return {.error = std::move(anims.error)};
			}
			if (!anims.files.empty())
			{
				result.animFiles = std::move(anims.files);
				WriteAnimSet(result.animsetData, anims, skel.skelHash);
			}

			cgltf_free(data);
			return result;
		}

		std::vector<std::filesystem::path> CollectMaterialOverrideFiles(const std::filesystem::path& modelPath, const std::filesystem::path& projectRoot)
		{
			std::vector<fs::path> out;
			cgltf_options options{};
			cgltf_data* data = nullptr;
			const std::string pathStr = modelPath.string();
			if (cgltf_parse_file(&options, pathStr.c_str(), &data) != cgltf_result_success)
			{
				return out;
			}
			for (cgltf_size i = 0; i < data->materials_count; ++i)
			{
				const std::string name = GetMaterialName(*data, static_cast<int32_t>(i));
				out.push_back(projectRoot / "materials" / (name + ".material") / "properties.toml");
				out.push_back(projectRoot / "materials" / (name + ".material.override.toml"));
			}
			cgltf_free(data);
			return out;
		}

		std::vector<std::filesystem::path> CollectExternalSourceFiles(const std::filesystem::path& modelPath)
		{
			std::vector<fs::path> out;

			cgltf_options options{};
			cgltf_data* data = nullptr;
			const std::string pathStr = modelPath.string();
			if (cgltf_parse_file(&options, pathStr.c_str(), &data) != cgltf_result_success)
			{
				return out;
			}

			const fs::path dir = modelPath.parent_path();
			const auto addUri = [&](const char* uri, bool decode)
			{
				if (uri == nullptr || uri[0] == '\0' || std::string_view(uri).rfind("data:", 0) == 0)
				{
					return; // embedded (GLB binary chunk) or inline base64 - no external file
				}
				std::string diskUri = uri;
				if (decode)
				{
					diskUri.resize(cgltf_decode_uri(diskUri.data()));
				}
				out.push_back((dir / diskUri).lexically_normal());
			};
			for (cgltf_size i = 0; i < data->buffers_count; ++i)
			{
				addUri(data->buffers[i].uri, true); // cgltf_load_buffers decodes escaped paths.
			}
			for (cgltf_size i = 0; i < data->images_count; ++i)
			{
				addUri(data->images[i].uri, false); // Match GenerateGlTFMaterialData's image path handling.
			}

			cgltf_free(data);
			return out;
		}

	} // namespace MeshProcessor
} // namespace aether::assetpipeline
