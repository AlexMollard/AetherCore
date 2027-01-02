#include "MeshProcessor.hpp"

#include "MeshLods.hpp"
#include "PipelineUtils.hpp"

#include <BinaryFormats.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <span>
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

#include "assets/HumanoidRig.hpp"
#include "material/AnimeMaterial.hpp"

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

			const cgltf_accessor* FindMorphAttr(const cgltf_morph_target& target, cgltf_attribute_type type)
			{
				for (cgltf_size i = 0; i < target.attributes_count; ++i)
				{
					const auto& attribute = target.attributes[i];
					if (attribute.type == type && attribute.data)
					{
						return attribute.data;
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
				out.x = (A * in.x + B * in.y + C * in.z) * invDet;
				out.y = (D * in.x + E * in.y + F * in.z) * invDet;
				out.z = (G * in.x + H * in.y + I * in.z) * invDet;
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

			bool IsNear(const glm::mat4& a, const glm::mat4& b)
			{
				for (int column = 0; column < 4; ++column)
				{
					if (!glm::all(glm::lessThanEqual(glm::abs(a[column] - b[column]), glm::vec4(1e-4f))))
					{
						return false;
					}
				}
				return true;
			}

			bool IsInvertible(const glm::mat4& matrix)
			{
				const float determinant = std::abs(glm::determinant(matrix));
				return std::isfinite(determinant) && determinant > 1e-20f;
			}

			// Exporters often turn or scale the armature node above the root joint (Z-up, centimetres) and
			// leave the mesh in the armature's own space. Such a mesh is baked where it stands in the scene.
			struct ArmatureInfo
			{
				glm::mat4 transform{1.0f};
				std::unordered_map<const cgltf_skin*, glm::mat4> meshToModel; // only skins under a moved armature
			};

			glm::mat4 InverseBind(const cgltf_skin& skin, cgltf_size joint)
			{
				glm::mat4 inverseBind(1.0f);
				if (skin.inverse_bind_matrices && joint < skin.inverse_bind_matrices->count)
				{
					cgltf_accessor_read_float(skin.inverse_bind_matrices, joint, glm::value_ptr(inverseBind), 16);
				}
				return inverseBind;
			}

			ArmatureInfo FindArmature(const cgltf_data& data)
			{
				ArmatureInfo out;
				std::unordered_map<const cgltf_node*, const cgltf_skin*> owners; // the first skin to list each joint
				for (cgltf_size si = 0; si < data.skins_count; ++si)
				{
					const cgltf_skin& skin = data.skins[si];
					const std::span joints(skin.joints, skin.joints_count);
					const auto shared = std::ranges::find_if(joints, [&](const cgltf_node* joint) { return owners.contains(joint); });
					// Skins that share joints share those joints' bind matrices, so they move together.
					const cgltf_skin* owner = shared != joints.end() ? owners.at(*shared) : nullptr;
					for (const cgltf_node* joint: joints)
					{
						owners.try_emplace(joint, owner != nullptr ? owner : &skin);
					}
					if (owner != nullptr)
					{
						if (const auto moved = out.meshToModel.find(owner); moved != out.meshToModel.end())
						{
							const glm::mat4 meshToModel = moved->second;
							out.meshToModel.emplace(&skin, meshToModel);
						}
						continue;
					}

					cgltf_size root = 0;
					for (const cgltf_node* node = joints.empty() ? nullptr : joints[0]; node != nullptr; node = node->parent)
					{
						if (const auto it = std::ranges::find(joints, node); it != joints.end())
						{
							root = static_cast<cgltf_size>(it - joints.begin());
						}
					}
					glm::mat4 armature(1.0f);
					if (!joints.empty() && joints[root]->parent != nullptr)
					{
						cgltf_node_transform_world(joints[root]->parent, glm::value_ptr(armature));
					}
					if (si > 0 && !IsNear(armature, out.transform))
					{
						std::cerr << "  MeshProcessor: WARNING - the model has armatures with different transforms; animated root joints use the first one's\n";
					}
					if (IsNear(armature, glm::mat4(1.0f)))
					{
						continue;
					}
					glm::mat4 rootWorld;
					cgltf_node_transform_world(joints[root], glm::value_ptr(rootWorld));
					const glm::mat4 meshToModel = rootWorld * InverseBind(skin, root);
					if (!IsInvertible(armature) || !IsInvertible(meshToModel))
					{
						std::cerr << "  MeshProcessor: WARNING - ignored an armature transform that flattens the model\n";
						continue;
					}
					if (si == 0)
					{
						out.transform = armature;
					}
					out.meshToModel.emplace(&skin, meshToModel);
				}
				return out;
			}

			std::vector<BoneInfo> CollectBones(const cgltf_data& data, const ArmatureInfo& armature)
			{
				std::vector<BoneInfo> bones;
				std::vector<bool> seen(data.nodes_count, false);

				for (cgltf_size si = 0; si < data.skins_count; ++si)
				{
					const cgltf_skin& skin = data.skins[si];
					const auto moved = armature.meshToModel.find(&skin);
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

						glm::mat4 inverseBind = InverseBind(skin, ji);
						if (moved != armature.meshToModel.end())
						{
							inverseBind = inverseBind * glm::inverse(moved->second);
						}
						std::memcpy(info.ibm.data(), glm::value_ptr(inverseBind), sizeof(float) * 16);

						bones.push_back(std::move(info));
					}
				}

				// Plain nodes between two joints, and animated ones below a joint, become bones too:
				// without them the joint below loses its parent and the animation has no target.
				std::unordered_map<const cgltf_node*, glm::mat4> bindWorlds;
				for (const BoneInfo& bone: bones)
				{
					bindWorlds.emplace(&data.nodes[bone.originalIndex], glm::inverse(glm::make_mat4(bone.ibm.data())));
				}
				const auto addChain = [&](const cgltf_node* node)
				{
					std::vector<const cgltf_node*> chain;
					for (; node != nullptr && !bindWorlds.contains(node); node = node->parent)
					{
						chain.push_back(node);
					}
					for (auto it = chain.rbegin(); node != nullptr && it != chain.rend(); ++it)
					{
						glm::mat4 local;
						cgltf_node_transform_local(*it, glm::value_ptr(local));
						const glm::mat4 world = bindWorlds.at((*it)->parent) * local;
						bindWorlds.emplace(*it, world);
						BoneInfo info{.name = StripBonePrefix(SafeStr((*it)->name)), .originalIndex = ToIndex(*it, data), .parentIndex = ToIndex((*it)->parent, data), .ibm = {}};
						const glm::mat4 inverse = glm::inverse(world);
						std::memcpy(info.ibm.data(), glm::value_ptr(inverse), sizeof(float) * 16);
						bones.push_back(std::move(info));
					}
				};
				const std::size_t jointCount = bones.size();
				for (std::size_t i = 0; i < jointCount; ++i)
				{
					addChain(data.nodes[bones[i].originalIndex].parent);
				}
				for (cgltf_size ai = 0; ai < data.animations_count; ++ai)
				{
					for (cgltf_size ci = 0; ci < data.animations[ai].channels_count; ++ci)
					{
						const cgltf_animation_channel& channel = data.animations[ai].channels[ci];
						if (channel.target_path != cgltf_animation_path_type_weights)
						{
							addChain(channel.target_node);
						}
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

			std::string DecodeUri(const char* uri)
			{
				std::string out = uri;
				out.resize(cgltf_decode_uri(out.data()));
				return out;
			}

			struct DenseAccessor
			{
				ByteBuffer bytes;
				cgltf_buffer_view view{};
			};

			// cgltf reads a sparse accessor as zeros, so each one is rewritten as an ordinary one.
			// `storage` owns the data and must outlive `data`.
			bool ExpandSparseAccessors(cgltf_data& data, std::deque<DenseAccessor>& storage)
			{
				for (cgltf_size i = 0; i < data.accessors_count; ++i)
				{
					cgltf_accessor& accessor = data.accessors[i];
					if (!accessor.is_sparse)
					{
						continue;
					}
					const cgltf_accessor_sparse& sparse = accessor.sparse;
					const cgltf_size elementSize = cgltf_calc_size(accessor.type, accessor.component_type);
					const uint8_t* const base = accessor.buffer_view ? cgltf_buffer_view_data(accessor.buffer_view) : nullptr;
					const uint8_t* const values = cgltf_buffer_view_data(sparse.values_buffer_view);
					if (accessor.count > kMaxMeshIndices || values == nullptr || (accessor.buffer_view && base == nullptr))
					{
						return false;
					}
					DenseAccessor& dense = storage.emplace_back();
					dense.bytes.resize(accessor.count * elementSize);
					for (cgltf_size e = 0; base != nullptr && e < accessor.count; ++e)
					{
						std::memcpy(dense.bytes.data() + e * elementSize, base + accessor.offset + e * accessor.stride, elementSize);
					}
					const cgltf_accessor indices{
					        .component_type = sparse.indices_component_type,
					        .type = cgltf_type_scalar,
					        .offset = sparse.indices_byte_offset,
					        .count = sparse.count,
					        .stride = cgltf_component_size(sparse.indices_component_type),
					        .buffer_view = sparse.indices_buffer_view,
					};
					for (cgltf_size s = 0; s < sparse.count; ++s)
					{
						const cgltf_size target = cgltf_accessor_read_index(&indices, s);
						if (target >= accessor.count)
						{
							return false;
						}
						std::memcpy(dense.bytes.data() + target * elementSize, values + sparse.values_byte_offset + s * elementSize, elementSize);
					}
					dense.view.data = dense.bytes.data();
					dense.view.size = dense.bytes.size();
					accessor.buffer_view = &dense.view;
					accessor.offset = 0;
					accessor.stride = elementSize;
					accessor.is_sparse = false;
				}
				return true;
			}

			// Empty when the file can be imported, otherwise what to change about it.
			std::string FindUnsupportedFeature(const cgltf_data& data)
			{
				static constexpr std::pair<std::string_view, const char*> kUnsupported[] = {
				        {"KHR_draco_mesh_compression", "export it without Draco compression"},
				        {"EXT_meshopt_compression", "export it without meshopt compression"},
				        {"KHR_meshopt_compression", "export it without meshopt compression"},
				        {"KHR_texture_basisu", "export its textures as PNG or JPEG"},
				        {"EXT_texture_webp", "export its textures as PNG or JPEG"},
				        {"EXT_texture_avif", "export its textures as PNG or JPEG"},
				        {"EXT_mesh_gpu_instancing", "export its instances as separate nodes"},
				};
				for (cgltf_size i = 0; i < data.extensions_required_count; ++i)
				{
					for (const auto& [name, advice]: kUnsupported)
					{
						if (name == data.extensions_required[i])
						{
							return "the model needs " + std::string(name) + ", which is not supported: " + advice;
						}
					}
				}
				return {};
			}

			// The model's base colour placement (KHR_texture_transform) is baked into its first UV set.
			// shortcut: every map follows base colour, give materials a transform per map if one needs its own.
			void ApplyTextureTransform(const cgltf_material* material, std::vector<DiskMeshVertex>& verts)
			{
				if (material == nullptr || !material->has_pbr_metallic_roughness)
				{
					return;
				}
				const cgltf_texture_view& view = material->pbr_metallic_roughness.base_color_texture;
				const cgltf_texture_transform& t = view.transform;
				const bool moves = t.offset[0] != 0.0f || t.offset[1] != 0.0f || t.rotation != 0.0f || t.scale[0] != 1.0f || t.scale[1] != 1.0f;
				if (!view.has_transform || !moves || (t.has_texcoord ? t.texcoord : view.texcoord) != 0)
				{
					return;
				}
				const float c = std::cos(t.rotation);
				const float s = std::sin(t.rotation);
				for (DiskMeshVertex& v: verts)
				{
					const float x = v.uv[0] * t.scale[0];
					const float y = v.uv[1] * t.scale[1];
					v.uv[0] = c * x + s * y + t.offset[0];
					v.uv[1] = -s * x + c * y + t.offset[1];
				}
			}

			// Strips and fans as a plain triangle list. Empty for lines and points.
			std::vector<uint32_t> ToTriangleList(cgltf_primitive_type type, std::vector<uint32_t> indices)
			{
				if (type == cgltf_primitive_type_triangles)
				{
					return indices;
				}
				std::vector<uint32_t> out;
				const bool strip = type == cgltf_primitive_type_triangle_strip;
				for (std::size_t i = 0; (strip || type == cgltf_primitive_type_triangle_fan) && i + 2 < indices.size(); ++i)
				{
					const std::size_t odd = i % 2;
					const std::array<uint32_t, 3> triangle = strip ? std::array{indices[i], indices[i + 1 + odd], indices[i + 2 - odd]} : std::array{indices[i + 1], indices[i + 2], indices[0]};
					if (triangle[0] != triangle[1] && triangle[1] != triangle[2] && triangle[0] != triangle[2])
					{
						out.insert(out.end(), triangle.begin(), triangle.end());
					}
				}
				return out;
			}

			struct SkeletonResult
			{
				std::vector<BoneInfo> bones;
				std::vector<uint32_t> remapTable;
				ArmatureInfo armature;
				std::vector<std::byte> skelData;
				std::string skelHashStr;
				uint64_t skelHash = 0;
				bool valid = false;
			};

			// What moves on a character besides its clip, as .skel v3 records.
			struct SecondaryMotion
			{
				std::vector<SpringColliderDisk> colliders;
				std::vector<SpringBoneDisk> springs; // parents first
				std::vector<NodeConstraintDisk> constraints; // in evaluation order

				[[nodiscard]] bool IsEmpty() const
				{
					return springs.empty() && constraints.empty();
				}
			};

			const nlohmann::json& JsonMember(const nlohmann::json& object, std::string_view key)
			{
				static const nlohmann::json kNull;
				const auto it = object.is_object() ? object.find(key) : object.end();
				return it != object.end() ? *it : kNull;
			}

			const nlohmann::json& JsonAt(const nlohmann::json& object, std::initializer_list<std::string_view> path)
			{
				const nlohmann::json* at = &object;
				for (const std::string_view key: path)
				{
					at = &JsonMember(*at, key);
				}
				return *at;
			}

			float JsonFloat(const nlohmann::json& object, std::string_view key, float fallback)
			{
				const auto& value = JsonMember(object, key);
				return value.is_number() ? value.get<float>() : fallback;
			}

			glm::vec3 JsonVec3(const nlohmann::json& object, std::string_view key, const glm::vec3& fallback)
			{
				const auto& value = JsonMember(object, key);
				return value.is_array() && value.size() >= 3 && value[0].is_number() && value[1].is_number() && value[2].is_number()
				        ? glm::vec3(value[0].get<float>(), value[1].get<float>(), value[2].get<float>())
				        : fallback;
			}

			// An index into an array of `count` things; `count` itself when missing or out of range.
			std::size_t JsonIndex(const nlohmann::json& value, std::size_t count)
			{
				return value.is_number_unsigned() ? static_cast<std::size_t>(std::min<uint64_t>(value.get<uint64_t>(), count)) : count;
			}

			glm::mat4 NodeWorld(const cgltf_node& node)
			{
				glm::mat4 world(1.0f);
				cgltf_node_transform_world(&node, glm::value_ptr(world));
				return world;
			}

			// VRM names a character's humanoid bones outright. Give those nodes the names retargeting
			// looks for when the author called them something else.
			void ApplyVrmBoneNames(const nlohmann::json& json, cgltf_data& data)
			{
				std::vector<std::string> roles(data.nodes_count);
				const auto declare = [&](std::string bone, std::size_t node, bool vrm1)
				{
					std::ranges::transform(bone, bone.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					const auto swapSuffix = [&bone](std::string_view from, std::string_view to)
					{
						if (bone.ends_with(from))
						{
							bone.replace(bone.size() - from.size(), from.size(), to);
						}
					};
					swapSuffix("toes", "toebase");
					// VRM 1.0 counts the thumb from the palm: metacarpal, proximal, distal.
					const bool palmThumb = vrm1 && bone.find("thumb") != std::string::npos;
					swapSuffix("metacarpal", "1");
					swapSuffix("proximal", palmThumb ? "2" : "1");
					swapSuffix("intermediate", "2");
					swapSuffix("distal", "3");
					if (node < roles.size() && assets::CanonicalExternalBoneName(bone) == bone && assets::IsHumanoidBone(bone))
					{
						roles[node] = bone;
					}
				};
				if (const auto& bones = JsonAt(json, {"extensions", "VRMC_vrm", "humanoid", "humanBones"}); bones.is_object())
				{
					for (auto it = bones.begin(); it != bones.end(); ++it)
					{
						declare(it.key(), JsonIndex(JsonMember(it.value(), "node"), roles.size()), true);
					}
				}
				else if (const auto& oldBones = JsonAt(json, {"extensions", "VRM", "humanoid", "humanBones"}); oldBones.is_array())
				{
					for (const auto& bone: oldBones)
					{
						const auto& name = JsonMember(bone, "bone");
						declare(name.is_string() ? name.get<std::string>() : std::string{}, JsonIndex(JsonMember(bone, "node"), roles.size()), false);
					}
				}

				const auto rename = [&data](cgltf_node& node, const std::string& name)
				{
					auto* text = static_cast<char*>(data.memory.alloc_func(data.memory.user_data, name.size() + 1));
					std::memcpy(text, name.c_str(), name.size() + 1);
					data.memory.free_func(data.memory.user_data, node.name);
					node.name = text;
				};
				for (std::size_t i = 0; i < roles.size(); ++i)
				{
					const std::string name = SafeStr(data.nodes[i].name);
					const std::string current = assets::CanonicalExternalBoneName(assets::StripExternalBonePrefix(name));
					if (!roles[i].empty() && current != roles[i])
					{
						rename(data.nodes[i], roles[i]);
					}
					else if (roles[i].empty() && std::ranges::find(roles, current) != roles.end() && !current.empty())
					{
						rename(data.nodes[i], name + "_"); // it only looks like the declared bone
					}
				}
			}

			// VRMC_springBone: every joint but a chain's last swings, toward the joint after it.
			void ReadVrm1Springs(SecondaryMotion& out, const nlohmann::json& json, const cgltf_data& data, const std::vector<uint32_t>& remapTable)
			{
				constexpr uint32_t kNoBone = static_cast<uint32_t>(-1);
				const auto& extension = JsonAt(json, {"extensions", "VRMC_springBone"});
				// The bone a node hangs from (itself, when it is one).
				const auto anchorOf = [&](std::size_t node) -> const cgltf_node*
				{
					const cgltf_node* at = node < data.nodes_count ? &data.nodes[node] : nullptr;
					while (at != nullptr && remapTable[static_cast<std::size_t>(at - data.nodes)] == kNoBone)
					{
						at = at->parent;
					}
					return at;
				};
				const auto boneOf = [&](const cgltf_node* node) { return node != nullptr ? remapTable[static_cast<std::size_t>(node - data.nodes)] : kNoBone; };

				const auto& colliders = JsonMember(extension, "colliders");
				const auto& groups = JsonMember(extension, "colliderGroups");
				if (groups.size() > 64)
				{
					std::cerr << "  WARNING: only the first 64 of " << groups.size() << " spring collider groups are used\n";
				}
				for (std::size_t g = 0; groups.is_array() && g < std::min<std::size_t>(groups.size(), 64); ++g)
				{
					for (const auto& index: JsonMember(groups[g], "colliders"))
					{
						const std::size_t c = JsonIndex(index, colliders.size());
						if (!colliders.is_array() || c >= colliders.size())
						{
							continue;
						}
						const std::size_t node = JsonIndex(JsonMember(colliders[c], "node"), data.nodes_count);
						const cgltf_node* anchor = anchorOf(node);
						const auto& capsule = JsonAt(colliders[c], {"shape", "capsule"});
						const auto& shape = capsule.is_object() ? capsule : JsonAt(colliders[c], {"shape", "sphere"});
						if (anchor == nullptr || !shape.is_object())
						{
							continue;
						}
						const glm::mat4 toBone = glm::inverse(NodeWorld(*anchor)) * NodeWorld(data.nodes[node]);
						const glm::vec3 offset = JsonVec3(shape, "offset", glm::vec3(0.0f));
						const glm::vec3 start(toBone * glm::vec4(offset, 1.0f));
						const glm::vec3 end(toBone * glm::vec4(capsule.is_object() ? JsonVec3(shape, "tail", glm::vec3(0.0f)) : offset, 1.0f));
						out.colliders.push_back({.bone = boneOf(anchor), .group = static_cast<uint32_t>(g), .offset = {start.x, start.y, start.z}, .tail = {end.x, end.y, end.z}, .radius = JsonFloat(shape, "radius", 0.0f)});
					}
				}

				std::vector<std::pair<int, SpringBoneDisk>> springs; // by depth in the hierarchy
				std::vector<bool> seen(data.nodes_count, false);
				for (const auto& spring: JsonMember(extension, "springs"))
				{
					SpringBoneDisk settings;
					for (const auto& index: JsonMember(spring, "colliderGroups"))
					{
						if (const std::size_t group = JsonIndex(index, 64); group < 64)
						{
							settings.colliderGroups |= 1ull << group;
						}
					}
					settings.center = boneOf(anchorOf(JsonIndex(JsonMember(spring, "center"), data.nodes_count)));
					const auto& joints = JsonMember(spring, "joints");
					for (std::size_t j = 0; joints.is_array() && j + 1 < joints.size(); ++j)
					{
						const std::size_t node = JsonIndex(JsonMember(joints[j], "node"), data.nodes_count);
						const std::size_t next = JsonIndex(JsonMember(joints[j + 1], "node"), data.nodes_count);
						if (node >= data.nodes_count || next >= data.nodes_count || seen[node] || remapTable[node] == kNoBone)
						{
							continue;
						}
						const glm::vec3 tail(glm::inverse(NodeWorld(data.nodes[node])) * NodeWorld(data.nodes[next])[3]);
						if (glm::length(tail) <= 1e-5f)
						{
							continue;
						}
						seen[node] = true;
						settings.bone = remapTable[node];
						std::memcpy(settings.tail, glm::value_ptr(tail), sizeof(settings.tail));
						settings.stiffness = JsonFloat(joints[j], "stiffness", 1.0f);
						settings.drag = std::clamp(JsonFloat(joints[j], "dragForce", 0.5f), 0.0f, 1.0f);
						settings.radius = JsonFloat(joints[j], "hitRadius", 0.0f);
						const glm::vec3 gravity = JsonVec3(joints[j], "gravityDir", {0.0f, -1.0f, 0.0f}) * JsonFloat(joints[j], "gravityPower", 0.0f);
						std::memcpy(settings.gravity, glm::value_ptr(gravity), sizeof(settings.gravity));
						int depth = 0;
						for (const cgltf_node* at = data.nodes[node].parent; at != nullptr; at = at->parent)
						{
							++depth;
						}
						springs.emplace_back(depth, settings);
					}
				}
				std::ranges::stable_sort(springs, {}, &std::pair<int, SpringBoneDisk>::first);
				for (const auto& entry: springs)
				{
					out.springs.push_back(entry.second);
				}
			}

			// VRMC_node_constraint, ordered so that nothing is read before it has been turned.
			void ReadNodeConstraints(SecondaryMotion& out, const nlohmann::json& json, const cgltf_data& data, const std::vector<uint32_t>& remapTable)
			{
				struct Pending
				{
					const cgltf_node* node;
					const cgltf_node* source;
					NodeConstraintDisk disk;
				};
				std::vector<Pending> pending;
				const auto& nodes = JsonMember(json, "nodes");
				for (std::size_t i = 0; nodes.is_array() && i < std::min<std::size_t>(nodes.size(), data.nodes_count); ++i)
				{
					const auto& constraint = JsonAt(nodes[i], {"extensions", "VRMC_node_constraint", "constraint"});
					constexpr const char* kKinds[] = {"roll", "aim", "rotation"};
					constexpr const char* kAxes[] = {"rollAxis", "aimAxis", ""};
					for (uint32_t kind = 0; kind < 3; ++kind)
					{
						const auto& settings = JsonMember(constraint, kKinds[kind]);
						const std::size_t source = JsonIndex(JsonMember(settings, "source"), data.nodes_count);
						if (!settings.is_object())
						{
							continue;
						}
						// "X", or "PositiveX" and "NegativeX" for aim.
						const auto& axis = JsonMember(settings, kAxes[kind]);
						const std::string axisName = axis.is_string() ? axis.get<std::string>() : std::string{};
						const std::size_t axisIndex = axisName.empty() ? std::string_view::npos : std::string_view("XYZ").find(axisName.back());
						const bool boned = source < data.nodes_count && source != i && remapTable[i] != static_cast<uint32_t>(-1) && remapTable[source] != static_cast<uint32_t>(-1);
						if (!boned || (kind != 2 && axisIndex == std::string_view::npos))
						{
							std::cerr << "  WARNING: skipped a node constraint on '" << SafeStr(data.nodes[i].name) << "': not between two skin joints, or without an axis\n";
							continue;
						}
						NodeConstraintDisk disk{.bone = remapTable[i], .source = remapTable[source], .kind = kind, .weight = std::clamp(JsonFloat(settings, "weight", 1.0f), 0.0f, 1.0f)};
						if (kind != 2)
						{
							disk.axis[axisIndex] = axisName.starts_with("Negative") ? -1.0f : 1.0f;
						}
						pending.push_back({&data.nodes[i], &data.nodes[source], disk});
					}
				}
				const auto isTurnedBy = [](const cgltf_node* node, const cgltf_node* turned)
				{
					while (node != nullptr && node != turned)
					{
						node = node->parent;
					}
					return node != nullptr;
				};
				while (!pending.empty())
				{
					const auto ready = std::ranges::find_if(pending, [&](const Pending& candidate)
					{
						return std::ranges::none_of(pending, [&](const Pending& other) { return other.node != candidate.node && (isTurnedBy(candidate.source, other.node) || isTurnedBy(candidate.node->parent, other.node)); });
					});
					if (ready == pending.end())
					{
						std::cerr << "  WARNING: skipped " << pending.size() << " node constraint(s) that depend on each other in a circle\n";
						return;
					}
					out.constraints.push_back(ready->disk);
					pending.erase(ready);
				}
			}

			// VRM 0.x: a spring group names its roots and swings everything below them.
			void ReadVrm0Springs(SecondaryMotion& out, const nlohmann::json& json, const cgltf_data& data, const std::vector<uint32_t>& remapTable)
			{
				const auto groups = json.value(nlohmann::json::json_pointer("/extensions/VRM/secondaryAnimation/boneGroups"), nlohmann::json::array());
				const auto colliderGroups = json.value(nlohmann::json::json_pointer("/extensions/VRM/secondaryAnimation/colliderGroups"), nlohmann::json::array());
				const auto boneOf = [&](cgltf_size node) { return node < remapTable.size() ? remapTable[node] : static_cast<uint32_t>(-1); };
				const auto number = [](const nlohmann::json& object, const char* key)
				{
					const auto it = object.is_object() ? object.find(key) : object.end();
					return it != object.end() && it->is_number() ? it->get<float>() : 0.0f;
				};
				const auto vector = [&](const nlohmann::json& object, const char* key)
				{
					const auto it = object.is_object() ? object.find(key) : object.end();
					return it != object.end() ? glm::vec3(number(*it, "x"), number(*it, "y"), number(*it, "z")) : glm::vec3(0.0f);
				};

				for (std::size_t g = 0; colliderGroups.is_array() && g < std::min<std::size_t>(colliderGroups.size(), 64); ++g)
				{
					const auto& group = colliderGroups[g];
					const uint32_t bone = boneOf(static_cast<cgltf_size>(number(group, "node")));
					const auto shapes = group.is_object() ? group.value("colliders", nlohmann::json::array()) : nlohmann::json::array();
					for (std::size_t c = 0; shapes.is_array() && bone != static_cast<uint32_t>(-1) && c < shapes.size(); ++c)
					{
						// VRM 0.x stores this one vector with Z mirrored against the glTF nodes.
						const glm::vec3 offset = vector(shapes[c], "offset");
						out.colliders.push_back({.bone = bone, .group = static_cast<uint32_t>(g), .offset = {offset.x, offset.y, -offset.z}, .tail = {offset.x, offset.y, -offset.z}, .radius = number(shapes[c], "radius")});
					}
				}

				std::vector<bool> seen(data.nodes_count, false);
				for (std::size_t g = 0; groups.is_array() && g < groups.size(); ++g)
				{
					const auto& group = groups[g];
					if (!group.is_object())
					{
						continue;
					}
					SpringBoneDisk settings;
					// "stiffiness" is the format's own spelling.
					settings.stiffness = number(group, "stiffiness");
					settings.drag = std::clamp(number(group, "dragForce"), 0.0f, 1.0f);
					settings.radius = number(group, "hitRadius");
					settings.center = boneOf(JsonIndex(JsonMember(group, "center"), data.nodes_count));
					const glm::vec3 gravity = vector(group, "gravityDir") * number(group, "gravityPower");
					std::memcpy(settings.gravity, glm::value_ptr(gravity), sizeof(settings.gravity));
					for (const auto& index: group.value("colliderGroups", nlohmann::json::array()))
					{
						if (index.is_number_unsigned() && index.get<uint64_t>() < 64)
						{
							settings.colliderGroups |= 1ull << index.get<uint64_t>();
						}
					}
					const std::function<void(const cgltf_node&)> addChain = [&](const cgltf_node& node)
					{
						const auto nodeIndex = static_cast<cgltf_size>(&node - data.nodes);
						const uint32_t bone = boneOf(nodeIndex);
						if (seen[nodeIndex] || bone == static_cast<uint32_t>(-1))
						{
							return;
						}
						seen[nodeIndex] = true;
						// A chain's last bone has nothing to point at; VRM gives it a 7 cm tail along its own offset.
						const glm::vec3 own = glm::make_vec3(node.translation);
						const glm::vec3 tail = node.children_count > 0 ? glm::make_vec3(node.children[0]->translation) : glm::length(own) > 1e-6f ? glm::normalize(own) * 0.07f : glm::vec3(0.0f);
						if (glm::length(tail) > 1e-5f)
						{
							settings.bone = bone;
							std::memcpy(settings.tail, glm::value_ptr(tail), sizeof(settings.tail));
							out.springs.push_back(settings);
						}
						for (cgltf_size c = 0; c < node.children_count; ++c)
						{
							addChain(*node.children[c]);
						}
					};
					for (const auto& root: group.value("bones", nlohmann::json::array()))
					{
						if (root.is_number_unsigned() && root.get<cgltf_size>() < data.nodes_count)
						{
							addChain(data.nodes[root.get<cgltf_size>()]);
						}
					}
				}
			}

			SecondaryMotion ReadSecondaryMotion(const nlohmann::json& json, const cgltf_data& data, const std::vector<uint32_t>& remapTable)
			{
				SecondaryMotion out;
				if (json.is_object())
				{
					JsonAt(json, {"extensions", "VRMC_springBone"}).is_object() ? ReadVrm1Springs(out, json, data, remapTable) : ReadVrm0Springs(out, json, data, remapTable);
					ReadNodeConstraints(out, json, data, remapTable);
				}
				return out;
			}

			SkeletonResult ProcessSkeleton(cgltf_data* data, const std::string& sourcePath, const nlohmann::json& json)
			{
				SkeletonResult out;
				out.armature = FindArmature(*data);
				std::vector<BoneInfo> bones = CollectBones(*data, out.armature);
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
				const SecondaryMotion motion = ReadSecondaryMotion(json, *data, out.remapTable);
				SkelHeaderDisk hdr;
				const bool isPlain = motion.IsEmpty() && out.armature.transform == glm::mat4(1.0f);
				hdr.version = isPlain ? 1 : SKEL_VERSION;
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
				if (!isPlain)
				{
					const auto append = [&out](const auto& records)
					{
						Append(out.skelData, static_cast<uint32_t>(records.size()));
						AppendBytes(out.skelData, records.data(), records.size() * sizeof(records[0]));
					};
					append(motion.colliders);
					append(motion.springs);
					append(motion.constraints);
					AppendBytes(out.skelData, glm::value_ptr(out.armature.transform), sizeof(float) * 16);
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

			GltfMatResult GenerateGlTFMaterialData(const cgltf_material& mat, const cgltf_data& data, const std::string& gltfVfsPath, const EmbeddedImagePaths& embeddedImagePaths, const std::optional<AnimeMaterialSettings>& anime)
			{
				const std::string matName = GetMaterialName(data, static_cast<int32_t>(&mat - data.materials));

				const fs::path gltfRel = fs::path(gltfVfsPath).parent_path();
				const std::string matVfsPath = (gltfRel / "materials" / (SanitizeFileNameComponent(matName) + ".material")).generic_string();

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
				if (anime && anime->role == AnimeMaterialRole::Hair)
				{
					// Blended hair cannot sort against itself; a cut-out can. Its emission map is the
					// highlight mask, not light, so it must not glow in the dark.
					hdr.alphaMask = hdr.alphaMask != 0 || hdr.alphaBlend != 0 ? 1 : 0;
					hdr.alphaCutoff = hdr.alphaMask != 0 ? 0.5f : hdr.alphaCutoff;
					hdr.alphaBlend = 0;
					std::fill(std::begin(hdr.emissiveFactor), std::end(hdr.emissiveFactor), 0.0f);
				}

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
					if (ExtrasTrue(extraValues, "light_shaft"))
					{
						hdr.bakedLighting |= kMaterialDiskLightShaft;
					}
					// {"gem":true} - Twinsanity gem crystal shading; {"sheen":true} - collectible sheen.
					if (ExtrasTrue(extraValues, "gem"))
					{
						hdr.bakedLighting |= kMaterialDiskGem;
					}
					if (ExtrasTrue(extraValues, "sheen"))
					{
						hdr.bakedLighting |= kMaterialDiskSheen;
					}
					// {"water":true} - the water look (sea, shore, pools, waterfalls).
					if (ExtrasTrue(extraValues, "water"))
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
					if (hdr.alphaBlend != 0 && ExtrasTrue(extraValues, "additive"))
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
					const fs::path imgPath = fs::path(gltfVfsPath).parent_path() / DecodeUri(img->uri);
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
				const uint16_t noShaderPath = 0;
				const uint8_t hasAnime = anime ? 1 : 0;
				append(&noShaderPath, sizeof(noShaderPath));
				append(&hasAnime, sizeof(hasAnime));
				if (anime)
				{
					append(&*anime, sizeof(*anime));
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
				uint32_t morphVertexOffset = 0;
				uint32_t morphVertexCount = 0;
				std::vector<std::string> morphTargetNames;
				std::vector<float> morphDefaultWeights;
				std::vector<std::vector<MorphDeltaDisk>> morphDeltas;
				std::vector<std::pair<std::string, std::string>> morphExpressionNames;
				std::vector<std::vector<MorphBindingDisk>> morphExpressionBindings;
			};

			struct MeshExtractResult
			{
				std::vector<DiskMeshVertex> verts;
				std::vector<uint32_t> indices;
				Bounds bounds;
				std::string skinRefPath;
				std::vector<SubMeshInfo> subMeshes;
			};

			struct VrmExpression
			{
				std::string name;
				std::string presetName;
				std::vector<MorphBindingDisk> bindings;
			};

			// cgltf drops extensions it does not know, so VRM data is read from the source JSON.
			// Null when the file has none.
			nlohmann::json ParseGltfJson(std::span<const std::byte> gltfData)
			{
				std::string_view jsonText;
				if (gltfData.size() >= 12 && std::memcmp(gltfData.data(), "glTF", 4) == 0)
				{
					std::size_t cursor = 12;
					while (cursor + 8 <= gltfData.size())
					{
						std::uint32_t chunkLength = 0;
						std::uint32_t chunkType = 0;
						std::memcpy(&chunkLength, gltfData.data() + cursor, sizeof(chunkLength));
						std::memcpy(&chunkType, gltfData.data() + cursor + 4, sizeof(chunkType));
						cursor += 8;
						if (chunkLength > gltfData.size() - cursor)
						{
							return nullptr;
						}
						if (chunkType == 0x4E4F534Au)
						{
							jsonText = {reinterpret_cast<const char*>(gltfData.data() + cursor), chunkLength};
							break;
						}
						cursor += chunkLength;
					}
				}
				else
				{
					jsonText = {reinterpret_cast<const char*>(gltfData.data()), gltfData.size()};
				}
				auto json = nlohmann::json::parse(jsonText, nullptr, false);
				return json.is_object() ? std::move(json) : nlohmann::json();
			}

			float SrgbToLinear(float value)
			{
				return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
			}

			// The parts of an MToon material the engine's own toon shading takes over, in linear colour.
			struct MToonLook
			{
				glm::vec3 base{1.0f};
				glm::vec3 shade{0.0f};
				float threshold = 0.0f; // N.L in the middle of MToon's lit/shade ramp
				float outlinePixels = 0.0f; // of a 1080-line image; 0 has no outline
				glm::vec3 outline{0.0f};
				bool transparent = false;
			};

			AnimeMaterialSettings ToAnimeMaterial(const std::string& name, const MToonLook& look)
			{
				AnimeMaterialSettings anime;
				// VRoid ends every material name with the kind of surface it is.
				const auto has = [&name](std::string_view part) { return name.find(part) != std::string::npos; };
				anime.role = has("_HAIR") ? AnimeMaterialRole::Hair
				           : has("_EYE")  ? AnimeMaterialRole::Eyes
				           : has("_FACE") || has("_Face_") ? AnimeMaterialRole::Face
				           : has("_SKIN") ? AnimeMaterialRole::Skin
				                          : AnimeMaterialRole::Cloth;

				// MToon replaces the lit colour with the shade colour; here it multiplies the base
				// colour, and the engine's own sky light already darkens the shade.
				anime.shadeColor = glm::mix(glm::clamp(look.shade / glm::max(look.base, glm::vec3(0.05f)), 0.0f, 1.0f), glm::vec3(1.0f), 0.3f);
				// Keep the middle of its ramp, but the engine's sharper edge.
				anime.shadeThreshold = std::clamp(look.threshold, 0.0f, 0.2f);
				if (anime.role == AnimeMaterialRole::Skin || anime.role == AnimeMaterialRole::Face)
				{
					anime.shadeSoftness = 0.09f;
					anime.terminatorColor = {0.28f, 0.06f, 0.03f};
				}
				// Lashes, brows and eyes are paint on flat cards; an inked card is a dark box.
				const bool paint = anime.role == AnimeMaterialRole::Eyes || (look.transparent && anime.role != AnimeMaterialRole::Hair);
				if (look.outlinePixels > 0.0f && !paint)
				{
					anime.outlineWidth = std::clamp(look.outlinePixels, 0.8f, 3.0f);
					anime.outlineColor = glm::clamp(look.outline * 4.0f, 0.0f, 1.0f);
				}
				else
				{
					anime.outlineWidth = 0.0f;
				}
				if (anime.role == AnimeMaterialRole::Hair)
				{
					// VRoid paints the hair's highlight into its emission map.
					anime.highlightColor = glm::vec3(0.9f);
				}
				return anime;
			}

			// VRMC_materials_mtoon. Its matcaps, rim, UV animation and extra textures have no counterpart here.
			std::optional<AnimeMaterialSettings> ReadVrm1MToon(const nlohmann::json& material, const cgltf_material& source)
			{
				const auto& mtoon = JsonAt(material, {"extensions", "VRMC_materials_mtoon"});
				if (!mtoon.is_object())
				{
					return std::nullopt;
				}
				MToonLook look;
				look.base = JsonVec3(JsonMember(material, "pbrMetallicRoughness"), "baseColorFactor", glm::vec3(1.0f));
				look.shade = JsonVec3(mtoon, "shadeColorFactor", glm::vec3(0.0f));
				// Its ramp is N.L + shift over -(1 - toony) to (1 - toony), so its middle is at -shift.
				look.threshold = -JsonFloat(mtoon, "shadingShiftFactor", 0.0f);
				look.transparent = source.alpha_mode == cgltf_alpha_mode_blend;
				const auto& mode = JsonMember(mtoon, "outlineWidthMode");
				const float width = JsonFloat(mtoon, "outlineWidthFactor", 0.0f);
				// Metres, on the same scale as the centimetres of 0.x; or a share of the picture's height.
				look.outlinePixels = mode == "worldCoordinates" ? width * 2000.0f : mode == "screenCoordinates" ? width * 1080.0f : 0.0f;
				look.outline = JsonVec3(mtoon, "outlineColorFactor", glm::vec3(0.0f));
				return ToAnimeMaterial(SafeStr(source.name), look);
			}

			// MToon materials of either VRM version, by glTF material index; empty for every other material.
			std::vector<std::optional<AnimeMaterialSettings>> ExtractAnimeMaterials(const nlohmann::json& json, const cgltf_data& data)
			{
				std::vector<std::optional<AnimeMaterialSettings>> result(data.materials_count);
				if (!json.is_object())
				{
					return result;
				}
				const auto& materials = JsonMember(json, "materials");
				for (std::size_t i = 0; materials.is_array() && i < std::min<std::size_t>(materials.size(), result.size()); ++i)
				{
					result[i] = ReadVrm1MToon(materials[i], data.materials[i]);
				}
				const auto properties = json.value(nlohmann::json::json_pointer("/extensions/VRM/materialProperties"), nlohmann::json::array());
				for (std::size_t i = 0; properties.is_array() && i < std::min<std::size_t>(properties.size(), result.size()); ++i)
				{
					const auto& source = properties[i];
					if (!source.is_object() || source.value("shader", std::string{}) != "VRM/MToon")
					{
						continue;
					}
					const auto floats = source.value("floatProperties", nlohmann::json::object());
					const auto vectors = source.value("vectorProperties", nlohmann::json::object());
					const auto number = [&](const char* key, float fallback)
					{
						const auto it = floats.find(key);
						return it != floats.end() && it->is_number() ? it->get<float>() : fallback;
					};
					// Unity stores these as display colours.
					const auto colour = [&](const char* key, const glm::vec3& fallback)
					{
						const auto it = vectors.find(key);
						if (it == vectors.end() || !it->is_array() || it->size() < 3 || !(*it)[0].is_number() || !(*it)[1].is_number() || !(*it)[2].is_number())
						{
							return fallback;
						}
						return glm::vec3(SrgbToLinear((*it)[0].get<float>()), SrgbToLinear((*it)[1].get<float>()), SrgbToLinear((*it)[2].get<float>()));
					};

					MToonLook look;
					look.base = colour("_Color", glm::vec3(1.0f));
					look.shade = colour("_ShadeColor", glm::vec3(0.6f));
					// 0.x ramps from shift to lerp(1, shift, toony).
					const float shift = number("_ShadeShift", 0.0f);
					look.threshold = (shift + glm::mix(1.0f, shift, number("_ShadeToony", 0.9f))) * 0.5f;
					look.transparent = number("_BlendMode", 0.0f) >= 2.0f;
					look.outlinePixels = number("_OutlineWidthMode", 0.0f) > 0.0f ? std::max(number("_OutlineWidth", 0.08f) * 20.0f, 0.8f) : 0.0f;
					look.outline = colour("_OutlineColor", AnimeMaterialSettings{}.outlineColor);
					result[i] = ToAnimeMaterial(SafeStr(data.materials[i].name), look);
				}
				return result;
			}

			std::vector<std::vector<VrmExpression>> ExtractVrmExpressions(const nlohmann::json& json, const cgltf_data& data)
			{
				std::vector<std::vector<VrmExpression>> result(data.meshes_count);
				if (!json.is_object())
				{
					return result;
				}

				const auto appendExpression = [&](cgltf_size meshIndex, std::string name, std::string presetName, const nlohmann::json& binds, bool vrm0)
				{
					if (meshIndex >= result.size() || !binds.is_array())
					{
						return;
					}
					VrmExpression expression{.name = std::move(name), .presetName = std::move(presetName)};
					for (const auto& bind: binds)
					{
						if (!bind.is_object() || !bind.contains("index") || !bind["index"].is_number_unsigned())
						{
							continue;
						}
						float weight = 1.0f;
						if (bind.contains("weight") && bind["weight"].is_number())
						{
							weight = bind["weight"].get<float>();
							if (vrm0)
							{
								weight /= 100.0f;
							}
						}
						expression.bindings.push_back({
						        .targetIndex = bind["index"].get<std::uint32_t>(),
						        .weight = weight,
						});
					}
					if (!expression.bindings.empty())
					{
						result[meshIndex].push_back(std::move(expression));
					}
				};

				const auto extensionsIt = json.find("extensions");
				if (extensionsIt != json.end() && extensionsIt->is_object())
				{
					const auto& extensions = *extensionsIt;
					const auto vrmIt = extensions.find("VRM");
					const nlohmann::json* groupsPtr = nullptr;
					if (vrmIt != extensions.end() && vrmIt->is_object())
					{
						const auto blendIt = vrmIt->find("blendShapeMaster");
						if (blendIt != vrmIt->end() && blendIt->is_object())
						{
							const auto groupsIt = blendIt->find("blendShapeGroups");
							if (groupsIt != blendIt->end())
							{
								groupsPtr = &*groupsIt;
							}
						}
					}
					const auto noGroups = nlohmann::json::array();
					const auto& groups = groupsPtr ? *groupsPtr : noGroups;
					if (groups.is_array())
					{
						for (const auto& group: groups)
						{
							if (!group.is_object() || !group.contains("binds") || !group["binds"].is_array())
							{
								continue;
							}
							std::unordered_map<cgltf_size, nlohmann::json> bindsByMesh;
							for (const auto& bind: group["binds"])
							{
								if (!bind.is_object() || !bind.contains("mesh") || !bind["mesh"].is_number_unsigned())
								{
									continue;
								}
								const cgltf_size meshIndex = bind["mesh"].get<std::uint32_t>();
								bindsByMesh[meshIndex].push_back(bind);
							}
							for (auto& [meshIndex, binds]: bindsByMesh)
							{
								appendExpression(meshIndex,
								        group.value("name", std::string{}),
								        group.value("presetName", std::string{}),
								        binds, true);
							}
						}
					}

					const auto vrm1It = extensions.find("VRMC_vrm");
					const nlohmann::json* expressionsPtr = nullptr;
					if (vrm1It != extensions.end() && vrm1It->is_object())
					{
						const auto expressionsIt = vrm1It->find("expressions");
						if (expressionsIt != vrm1It->end())
						{
							expressionsPtr = &*expressionsIt;
						}
					}
					const auto noExpressions = nlohmann::json::object();
					const auto& expressions = expressionsPtr ? *expressionsPtr : noExpressions;
					const auto appendVrm1Collection = [&](const nlohmann::json& collection)
					{
						if (!collection.is_object())
						{
							return;
						}
						for (auto it = collection.begin(); it != collection.end(); ++it)
						{
							const auto& expression = it.value();
							const auto bindsIt = expression.find("morphTargetBinds");
							if (bindsIt == expression.end() || !bindsIt->is_array())
							{
								continue;
							}
							std::map<cgltf_size, nlohmann::json> bindsByMesh;
							for (const auto& bind: *bindsIt)
							{
								if (!bind.is_object() || !bind.contains("node") || !bind["node"].is_number_unsigned())
								{
									continue;
								}
								const std::uint64_t nodeIndex = bind["node"].get<std::uint64_t>();
								if (nodeIndex >= data.nodes_count || !data.nodes[nodeIndex].mesh)
								{
									continue;
								}
								const cgltf_size meshIndex = static_cast<cgltf_size>(data.nodes[nodeIndex].mesh - data.meshes);
								bindsByMesh[meshIndex].push_back(bind);
							}
							for (const auto& [meshIndex, binds]: bindsByMesh)
							{
								appendExpression(meshIndex, it.key(), it.key(), binds, false);
							}
						}
					};
					appendVrm1Collection(expressions.contains("preset") ? expressions["preset"] : noExpressions);
					appendVrm1Collection(expressions.contains("custom") ? expressions["custom"] : noExpressions);
				}
				return result;
			}

			// Primitives often share one vertex pool per mesh, and exporters often repeat a vertex for
			// every triangle: keep what this one draws, once. Morphed vertices may move apart, so stay.
			void DropUnusedVertices(std::vector<DiskMeshVertex>& verts, std::vector<uint32_t>& indices, std::vector<std::vector<MorphDeltaDisk>>& morphDeltas)
			{
				constexpr uint32_t kUnused = std::numeric_limits<uint32_t>::max();
				std::vector<uint32_t> remap(verts.size(), kUnused);
				std::vector<uint32_t> kept;
				std::unordered_map<std::string_view, uint32_t> seen;
				for (uint32_t& index: indices)
				{
					if (remap[index] == kUnused)
					{
						remap[index] = static_cast<uint32_t>(kept.size());
						if (morphDeltas.empty())
						{
							remap[index] = seen.emplace(std::string_view(reinterpret_cast<const char*>(&verts[index]), sizeof(DiskMeshVertex)), remap[index]).first->second;
						}
						if (remap[index] == kept.size())
						{
							kept.push_back(index);
						}
					}
					index = remap[index];
				}
				const auto gather = [&kept](auto& values)
				{
					std::remove_reference_t<decltype(values)> out;
					out.reserve(kept.size());
					for (const uint32_t source: kept)
					{
						out.push_back(values[source]);
					}
					values = std::move(out);
				};
				gather(verts);
				for (auto& deltas: morphDeltas)
				{
					gather(deltas);
				}
			}

			// Toon shading wants two normals per vertex: a closed one to push the ink hull along
			// (stored octahedral in UV2 past any real coordinate, see DefaultVertex.slangh) and, on a
			// face, a rounded one so the shade line crosses it as one clean shape.
			void PrepareAnimeNormals(std::vector<DiskMeshVertex>& verts, AnimeMaterialRole role, std::vector<std::vector<MorphDeltaDisk>>& morphDeltas)
			{
				const auto position = [](const DiskMeshVertex& v) { return glm::make_vec3(v.position); };
				const auto normal = [](const DiskMeshVertex& v) { return glm::make_vec3(v.normal); };

				std::unordered_map<std::string_view, glm::vec3> merged;
				glm::vec3 lo(std::numeric_limits<float>::max());
				glm::vec3 hi(std::numeric_limits<float>::lowest());
				glm::vec3 facing(0.0f);
				const auto key = [](const DiskMeshVertex& v) { return std::string_view(reinterpret_cast<const char*>(v.position), sizeof(v.position)); };
				for (const auto& v: verts)
				{
					merged[key(v)] += normal(v);
					lo = glm::min(lo, position(v));
					hi = glm::max(hi, position(v));
					facing += normal(v);
				}
				for (auto& v: verts)
				{
					const glm::vec3 sum = merged[key(v)];
					glm::vec3 n = glm::dot(sum, sum) > 1e-4f ? glm::normalize(sum) : normal(v);
					n /= std::abs(n.x) + std::abs(n.y) + std::abs(n.z);
					glm::vec2 e(n);
					if (n.z < 0.0f)
					{
						e = (1.0f - glm::abs(glm::vec2(n.y, n.x))) * glm::vec2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
					}
					v.uv2[0] = 2.5f + e.x * 0.5f;
					v.uv2[1] = 2.5f + e.y * 0.5f;
				}

				facing /= static_cast<float>(verts.size());
				if (role != AnimeMaterialRole::Face || glm::length(facing) < 0.3f)
				{
					return;
				}
				// The face is a mask, open at the back: centre the ellipsoid on that opening. Only the
				// skin gets here with a chin; the underside keeps its own normals so it meets the neck.
				facing.y = 0.0f;
				facing = glm::normalize(facing);
				const glm::vec3 halfExtent = glm::max((hi - lo) * 0.5f, glm::vec3(1e-4f));
				const glm::vec3 centre = (lo + hi) * 0.5f - facing * glm::dot(glm::abs(facing), halfExtent);
				const glm::vec3 radius = halfExtent + glm::abs(facing) * halfExtent;
				for (auto& v: verts)
				{
					const glm::vec3 p = position(v);
					const glm::vec3 round = glm::normalize((p - centre) / (radius * radius));
					const float blend = glm::smoothstep(0.0f, 0.16f, (p.y - lo.y) / (hi.y - lo.y));
					const glm::vec3 n = glm::normalize(glm::mix(normal(v), round, blend));
					std::memcpy(v.normal, glm::value_ptr(n), sizeof(v.normal));
				}
				// An opening mouth must not drag the shade line with it.
				for (auto& deltas: morphDeltas)
				{
					for (auto& delta: deltas)
					{
						std::fill(std::begin(delta.normal), std::end(delta.normal), 0.0f);
					}
				}
			}

			MeshExtractResult ExtractMeshes(cgltf_data* data, const SkeletonResult& skeleton, const std::string& virtualPath, const std::string& sourcePath, const std::vector<std::vector<VrmExpression>>& vrmExpressions, const std::vector<std::optional<AnimeMaterialSettings>>& animeMaterials)
			{
				MeshExtractResult out;
				const std::vector<uint32_t>& remapTable = skeleton.remapTable;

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

					glm::mat4 nodeToModel;
					cgltf_node_transform_world(&node, glm::value_ptr(nodeToModel));

					// A mesh without joints of its own follows the nearest bone at or above its node.
					uint32_t carrier = UINT32_MAX;
					if (!remapTable.empty())
					{
						const cgltf_node* bone = &node;
						while (bone != nullptr && remapTable[static_cast<std::size_t>(ToIndex(bone, *data))] == UINT32_MAX)
						{
							bone = bone->parent;
						}
						if (bone != nullptr)
						{
							carrier = remapTable[static_cast<std::size_t>(ToIndex(bone, *data))];
						}
						if (bone != nullptr && data->skins_count > 0)
						{
							// Skinning applies the bone's bind matrix, which need not match where its node sits.
							glm::mat4 boneWorld;
							cgltf_node_transform_world(bone, glm::value_ptr(boneWorld));
							nodeToModel = glm::inverse(glm::make_mat4(skeleton.bones[carrier].ibm.data())) * glm::inverse(boneWorld) * nodeToModel;
						}
						else if (bone == nullptr && node.skin == nullptr)
						{
							std::cerr << "  MeshProcessor: WARNING - mesh '" << SafeStr(node.name) << "' is not attached to the model's skeleton and will follow its first bone; parent it to a joint\n";
						}
					}

					for (cgltf_size pi = 0; pi < node.mesh->primitives_count; ++pi)
					{
						const cgltf_primitive& prim = node.mesh->primitives[pi];
						const cgltf_accessor* posAcc = FindAttr(prim, cgltf_attribute_type_position, 0);
						if (!posAcc)
						{
							continue;
						}
						std::vector<uint32_t> indices(prim.indices ? prim.indices->count : posAcc->count);
						for (std::size_t k = 0; k < indices.size(); ++k)
						{
							indices[k] = static_cast<uint32_t>(prim.indices ? cgltf_accessor_read_index(prim.indices, k) : k);
						}
						indices = ToTriangleList(prim.type, std::move(indices));
						// cgltf_validate does not see inside sparse indices.
						const bool outOfRange = std::ranges::any_of(indices, [&](uint32_t index) { return index >= posAcc->count; });
						if (indices.empty() || outOfRange)
						{
							std::cerr << "  MeshProcessor: WARNING - skipped lines, points, or an empty or damaged primitive in '" << SafeStr(node.name) << "'\n";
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
						const auto movedSkin = skeleton.armature.meshToModel.find(resolvedSkin);
						const bool isMoved = !isSkinned || movedSkin != skeleton.armature.meshToModel.end();
						const glm::mat4 toModel = isSkinned && isMoved ? movedSkin->second : nodeToModel;
						const float* const worldMat = glm::value_ptr(toModel);
						const glm::mat3 linear(toModel);
						const bool mirrored = glm::determinant(linear) < 0.0f;

						std::vector<DiskMeshVertex> verts(vertCount);
						for (uint32_t v = 0; v < vertCount; ++v)
						{
							std::memset(&verts[v]._pad, 0, sizeof(verts[v]._pad));
						}
						std::array<cgltf_uint, 4> jointIdx{};

						for (uint32_t v = 0; v < vertCount; ++v)
						{
							DiskMeshVertex& dst = verts[v];

							if (!isMoved)
							{
								cgltf_accessor_read_float(posAcc, v, dst.position, 3);
							}
							else
							{
								Vec3 worldPos;
								Vec3 posIn{0.0f, 0.0f, 0.0f};
								cgltf_accessor_read_float(posAcc, v, &posIn.x, 3);
								Mat4MulVec3(worldMat, posIn, worldPos);
								dst.position[0] = worldPos.x;
								dst.position[1] = worldPos.y;
								dst.position[2] = worldPos.z;
							}

							if (normAcc)
							{
								cgltf_accessor_read_float(normAcc, v, dst.normal, 3);
								if (isMoved)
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
								if (isMoved)
								{
									const glm::vec3 tangent = linear * glm::make_vec3(dst.tangent);
									std::memcpy(dst.tangent, glm::value_ptr(tangent), sizeof(float) * 3);
									dst.tangent[3] = mirrored ? -dst.tangent[3] : dst.tangent[3];
								}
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
								float color[4] = {1, 1, 1, 1}; // a VEC3 COLOR_0 leaves alpha untouched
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
							else if (carrier != UINT32_MAX)
							{
								// gltf rigid binding: a mesh on a node WITHOUT joint attributes,
								// in a model that HAS bones (real or synthesized), is bound to
								// its carrier bone at full weight - the same GPU skinning
								// pipeline that moves a real skinned mesh then also moves a
								// plain rigid device part (Kenney's Lever "handle" and similar)
								// when its node is animated, with no separate render path needed.
								dst.jointIndices[0] = carrier;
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

						SubMeshInfo subMesh{
						        .firstIndex = static_cast<uint32_t>(out.indices.size()),
						        .indexCount = 0,
						        .materialIndex = ToIndex(prim.material, *data),
						        .skinned = isSkinned,
						        .primitiveKey = {},
						        .morphVertexOffset = vertexOffset,
						        .morphVertexCount = vertCount,
						};
						subMesh.morphTargetNames.reserve(prim.targets_count);
						subMesh.morphDefaultWeights.reserve(prim.targets_count);
						subMesh.morphDeltas.reserve(prim.targets_count);
						for (cgltf_size ti = 0; ti < prim.targets_count; ++ti)
						{
							const auto& target = prim.targets[ti];
							const cgltf_accessor* positionTarget = FindMorphAttr(target, cgltf_attribute_type_position);
							const cgltf_accessor* normalTarget = FindMorphAttr(target, cgltf_attribute_type_normal);
							const cgltf_accessor* tangentTarget = FindMorphAttr(target, cgltf_attribute_type_tangent);
							if (positionTarget && positionTarget->count != vertCount)
							{
								std::cerr << "  MeshProcessor: WARNING - morph target " << ti << " position count does not match the primitive vertex count; skipping position deltas.\n";
								positionTarget = nullptr;
							}
							if (normalTarget && normalTarget->count != vertCount)
							{
								std::cerr << "  MeshProcessor: WARNING - morph target " << ti << " normal count does not match the primitive vertex count; skipping normal deltas.\n";
								normalTarget = nullptr;
							}
							if (tangentTarget && tangentTarget->count != vertCount)
							{
								std::cerr << "  MeshProcessor: WARNING - morph target " << ti << " tangent count does not match the primitive vertex count; skipping tangent deltas.\n";
								tangentTarget = nullptr;
							}

							std::vector<MorphDeltaDisk> deltas(vertCount);
							for (uint32_t v = 0; v < vertCount; ++v)
							{
								float value[4]{};
								if (positionTarget)
								{
									cgltf_accessor_read_float(positionTarget, v, value, 3);
									Vec3 delta{value[0], value[1], value[2]};
									if (isMoved)
									{
										Vec3 world{
										        worldMat[0] * delta.x + worldMat[4] * delta.y + worldMat[8] * delta.z,
										        worldMat[1] * delta.x + worldMat[5] * delta.y + worldMat[9] * delta.z,
										        worldMat[2] * delta.x + worldMat[6] * delta.y + worldMat[10] * delta.z,
										};
										delta = world;
									}
									deltas[v].position[0] = delta.x;
									deltas[v].position[1] = delta.y;
									deltas[v].position[2] = delta.z;
								}
								std::memset(value, 0, sizeof(value));
								if (normalTarget)
								{
									cgltf_accessor_read_float(normalTarget, v, value, 3);
									Vec3 delta{value[0], value[1], value[2]};
									if (isMoved)
									{
										Vec3 world;
										Mat3InverseTransposeMulVec3(worldMat, delta, world);
										delta = world;
									}
									deltas[v].normal[0] = delta.x;
									deltas[v].normal[1] = delta.y;
									deltas[v].normal[2] = delta.z;
								}
								std::memset(value, 0, sizeof(value));
								if (tangentTarget)
								{
									cgltf_accessor_read_float(tangentTarget, v, value, 3);
									const Vec3 delta{value[0], value[1], value[2]};
									if (!isMoved)
									{
										deltas[v].tangent[0] = delta.x;
										deltas[v].tangent[1] = delta.y;
										deltas[v].tangent[2] = delta.z;
									}
									else
									{
										const Vec3 world{
										        worldMat[0] * delta.x + worldMat[4] * delta.y + worldMat[8] * delta.z,
										        worldMat[1] * delta.x + worldMat[5] * delta.y + worldMat[9] * delta.z,
										        worldMat[2] * delta.x + worldMat[6] * delta.y + worldMat[10] * delta.z,
										};
										deltas[v].tangent[0] = world.x;
										deltas[v].tangent[1] = world.y;
										deltas[v].tangent[2] = world.z;
									}
								}
							}

							const char* name = (ti < node.mesh->target_names_count) ? node.mesh->target_names[ti] : nullptr;
							subMesh.morphTargetNames.push_back(name && *name ? SafeStr(name) : "morph_" + std::to_string(ti));
							const cgltf_float* weights = node.weights_count > 0 ? node.weights : node.mesh->weights;
							const cgltf_size weightCount = node.weights_count > 0 ? node.weights_count : node.mesh->weights_count;
							subMesh.morphDefaultWeights.push_back(ti < weightCount ? weights[ti] : 0.0f);
							subMesh.morphDeltas.push_back(std::move(deltas));
						}

						if (mirrored && isMoved)
						{
							for (std::size_t k = 0; k + 2 < indices.size(); k += 3)
							{
								std::swap(indices[k + 1], indices[k + 2]);
							}
						}
						if (!normAcc)
						{
							GenerateNormals(verts, indices);
						}
						ApplyTextureTransform(prim.material, verts);
						DropUnusedVertices(verts, indices, subMesh.morphDeltas);
						subMesh.morphVertexCount = static_cast<uint32_t>(verts.size());
						if (subMesh.materialIndex >= 0 && animeMaterials[static_cast<std::size_t>(subMesh.materialIndex)])
						{
							PrepareAnimeNormals(verts, animeMaterials[static_cast<std::size_t>(subMesh.materialIndex)]->role, subMesh.morphDeltas);
						}
						for (uint32_t& index: indices)
						{
							index += vertexOffset;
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

						// VRoid splits a haircut into one primitive per lock, all sharing a material: draw them as one.
						if (!out.subMeshes.empty() && prim.targets_count == 0 && subMesh.materialIndex >= 0 && animeMaterials[static_cast<std::size_t>(subMesh.materialIndex)])
						{
							SubMeshInfo& last = out.subMeshes.back();
							if (last.materialIndex == subMesh.materialIndex && last.skinned == subMesh.skinned && last.morphDeltas.empty() && last.primitiveKey == primitiveKey)
							{
								last.indexCount += static_cast<uint32_t>(indices.size());
								last.morphVertexCount += static_cast<uint32_t>(verts.size());
								out.verts.insert(out.verts.end(), verts.begin(), verts.end());
								out.indices.insert(out.indices.end(), indices.begin(), indices.end());
								vertexOffset += static_cast<uint32_t>(verts.size());
								continue;
							}
						}
						subMesh.indexCount = static_cast<uint32_t>(indices.size());
						subMesh.primitiveKey = std::move(primitiveKey);
						const cgltf_size meshIndex = static_cast<cgltf_size>(node.mesh - data->meshes);
						if (meshIndex < vrmExpressions.size())
						{
							for (const auto& expression: vrmExpressions[meshIndex])
							{
								bool valid = true;
								for (const auto& binding: expression.bindings)
								{
									valid = valid && binding.targetIndex < prim.targets_count;
								}
								if (!valid)
								{
									continue;
								}
								subMesh.morphExpressionNames.emplace_back(expression.name, expression.presetName);
								subMesh.morphExpressionBindings.push_back(expression.bindings);
							}
						}
						out.subMeshes.push_back(std::move(subMesh));

						out.verts.insert(out.verts.end(), verts.begin(), verts.end());
						out.indices.insert(out.indices.end(), indices.begin(), indices.end());
						vertexOffset += static_cast<uint32_t>(verts.size());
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

			// The source's rest pose. A skin's bind matrices beat the node transforms, which some
			// exporters leave in whatever pose the file was saved in.
			assets::HumanoidRig BuildHumanoidRig(const cgltf_data& data)
			{
				std::vector<std::string> names(data.nodes_count);
				std::vector<int32_t> parents(data.nodes_count);
				std::vector<glm::mat4> locals(data.nodes_count);
				for (cgltf_size i = 0; i < data.nodes_count; ++i)
				{
					names[i] = SafeStr(data.nodes[i].name);
					parents[i] = ToIndex(data.nodes[i].parent, data);
					cgltf_node_transform_local(&data.nodes[i], glm::value_ptr(locals[i]));
				}
				for (cgltf_size s = 0; s < data.skins_count; ++s)
				{
					const cgltf_skin& skin = data.skins[s];
					std::unordered_map<const cgltf_node*, glm::mat4> inverseBinds;
					for (cgltf_size j = 0; skin.inverse_bind_matrices && j < skin.joints_count; ++j)
					{
						glm::mat4 inverseBind(1.0f);
						if (cgltf_accessor_read_float(skin.inverse_bind_matrices, j, glm::value_ptr(inverseBind), 16) && std::abs(glm::determinant(inverseBind)) > 1e-20f)
						{
							inverseBinds[skin.joints[j]] = inverseBind;
						}
					}
					for (const auto& [joint, inverseBind]: inverseBinds)
					{
						if (const auto parent = inverseBinds.find(joint->parent); parent != inverseBinds.end())
						{
							locals[static_cast<std::size_t>(joint - data.nodes)] = parent->second * glm::inverse(inverseBind);
						}
					}
				}
				return {names, parents, locals};
			}

			AnimResult ProcessAnimations(cgltf_data* data,const std::vector<uint32_t>& remapTable, const std::string& sourcePath, bool nameBased = false)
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
						if (ch.target_path != cgltf_animation_path_type_translation && ch.target_path != cgltf_animation_path_type_rotation && ch.target_path != cgltf_animation_path_type_scale)
						{
							if (ch.target_path != cgltf_animation_path_type_weights)
								return fail(ai, ci, "unsupported animation path");
						}
						if (ch.sampler->interpolation != cgltf_interpolation_type_linear && ch.sampler->interpolation != cgltf_interpolation_type_step && ch.sampler->interpolation != cgltf_interpolation_type_cubic_spline)
							return fail(ai, ci, "unsupported interpolation");
						const auto* input = ch.sampler->input;
						const auto* output = ch.sampler->output;
						const cgltf_size factor = ch.sampler->interpolation == cgltf_interpolation_type_cubic_spline ? 3 : 1;
						const cgltf_size morphTargetCount = ch.target_path == cgltf_animation_path_type_weights
						        ? (ch.target_node->weights_count != 0 ? ch.target_node->weights_count : ch.target_node->mesh && ch.target_node->mesh->weights_count != 0 ? ch.target_node->mesh->weights_count
						                                                                                                                            : ch.target_node->mesh && ch.target_node->mesh->primitives_count != 0
						                                                                                                                            ? ch.target_node->mesh->primitives[0].targets_count
						                                                                                                                            : 0)
						        : 0;
						if (ch.target_path == cgltf_animation_path_type_weights && (morphTargetCount == 0 || morphTargetCount > 1024))
							return fail(ai, ci, "invalid morph target count");
						const cgltf_size outputStride = morphTargetCount != 0 ? morphTargetCount : 1;
						if (input->count == 0 || input->count > (1u << 20) || output->count != input->count * factor * outputStride)
							return fail(ai, ci, "invalid key count or input/output count mismatch");
						const auto expected = morphTargetCount != 0 ? cgltf_type_scalar : ch.target_path == cgltf_animation_path_type_rotation ? cgltf_type_vec4 : cgltf_type_vec3;
						if (input->type != cgltf_type_scalar || input->component_type != cgltf_component_type_r_32f || output->type != expected || (output->component_type != cgltf_component_type_r_32f && !output->normalized))
							return fail(ai, ci, "unsupported accessor layout");
						float previous = -1.f;
						float value[4]{};
						for (cgltf_size k = 0; k < input->count; ++k)
						{
							if (!cgltf_accessor_read_float(input, k, value, 1) || !std::isfinite(value[0]) || value[0] < 0.f || value[0] <= previous)
								return fail(ai, ci, "unreadable or invalid key time");
							previous = value[0];
						}
						const cgltf_size components = expected == cgltf_type_vec4 ? 4 : expected == cgltf_type_scalar ? 1 : 3;
						for (cgltf_size k = 0; k < output->count; ++k)
						{
							if (!cgltf_accessor_read_float(output, k, value, components))
								return fail(ai, ci, "unreadable output value");
							for (cgltf_size component = 0; component < components; ++component)
								if (!std::isfinite(value[component]))
									return fail(ai, ci, "non-finite output value");
						}
						if (StripBonePrefix(SafeStr(ch.target_node->name)).size() > std::numeric_limits<uint16_t>::max())
							return fail(ai, ci, "bone name exceeds ANIM limits");
					}
				}

				std::vector<uint32_t> virtualRemap;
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
						}
					}
				}

				// A humanoid's clips can move to any other humanoid, so they always say which bones they
				// mean and how those bones rest.
				const assets::HumanoidRig humanoid = BuildHumanoidRig(*data);
				const bool hasBoneNames = (nameBased && !virtualRemap.empty()) || humanoid.IsValid();
				const auto& activeRemap = virtualRemap.empty() ? remapTable : virtualRemap;

				std::unordered_map<std::string, std::string> claimedFileNames; // fileName -> the first clip name that claimed it
				for (cgltf_size ai = 0; ai < data->animations_count; ++ai)
				{
					const cgltf_animation& anim = data->animations[ai];
					// The loader ignores a clip without a name.
					const std::string animName = anim.name && *anim.name ? anim.name : std::to_string(ai);
					std::string fileName = Stem(sourcePath) + "_" + SanitizeFileNameComponent(animName) + ".anim";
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
						fileName = Stem(sourcePath) + "_" + SanitizeFileNameComponent(animName) + "_" + std::to_string(ai) + ".anim";
					}
					claimedFileNames[fileName] = animName;

					std::vector<std::byte> animData;

					uint32_t validChannels = 0;
					const cgltf_node* morphNode = nullptr;
					for (cgltf_size ci = 0; ci < anim.channels_count; ++ci)
					{
						const auto& ch = anim.channels[ci];
						if (!ch.sampler || !ch.target_node || !ch.sampler->input || !ch.sampler->output)
						{
							continue;
						}
						if (ch.target_path == cgltf_animation_path_type_weights)
						{
							if (morphNode != nullptr && morphNode != ch.target_node)
							{
								std::cerr << "  WARNING: clip '" << animName << "' animates the morphs of more than one mesh, which is not supported - join those meshes\n";
							}
							morphNode = ch.target_node;
						}
						const int32_t targetNode = ToIndex(ch.target_node, *data);
						if (targetNode < 0 || static_cast<std::size_t>(targetNode) >= activeRemap.size())
						{
							return fail(ai, ci, "target node is outside the animation remap");
						}
						if (ch.target_path != cgltf_animation_path_type_weights && activeRemap[static_cast<std::size_t>(targetNode)] == static_cast<uint32_t>(-1))
						{
							return fail(ai, ci, "target node is not present in the skeleton");
						}
						++validChannels;
					}

					AnimHeaderDisk animHdr;
					animHdr.channelCount = validChannels;
					animHdr.nameLen = static_cast<uint16_t>(animName.size());
					animHdr.flags = static_cast<uint16_t>((hasBoneNames ? ANIM_FLAG_HAS_BONE_NAMES : 0) | (humanoid.IsValid() ? ANIM_FLAG_HUMANOID : 0));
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

						const uint32_t remappedNode = ch.target_path == cgltf_animation_path_type_weights
						        ? 0u
						        : activeRemap[static_cast<std::size_t>(targetNode)];
						if (ch.target_path != cgltf_animation_path_type_weights && remappedNode == static_cast<uint32_t>(-1))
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

						ChannelHeaderDiskV5 chHdr;
						chHdr.channel.nodeIndex = remappedNode;
						chHdr.channel.path = static_cast<uint8_t>(path);
						chHdr.channel.interp = static_cast<uint8_t>(interp);
						chHdr.channel.keyCount = keyCount;
						chHdr.morphTargetCount = path == AnimPathDisk::Weights
						        ? static_cast<uint32_t>(ch.target_node->weights_count != 0 ? ch.target_node->weights_count : ch.target_node->mesh && ch.target_node->mesh->weights_count != 0 ? ch.target_node->mesh->weights_count
						                                                                                                                            : ch.target_node->mesh ? ch.target_node->mesh->primitives[0].targets_count
						                                                                                                                                                    : 0)
						        : 0;
						Append(animData, chHdr);

						if (hasBoneNames)
						{
							const std::string boneName = StripBonePrefix(SafeStr(ch.target_node->name));
							if (boneName.empty())
							{
								std::cerr << "  WARNING: empty bone name for remappedNode=" << remappedNode << " in " << fileName << "\n";
							}
							const uint16_t nameLen = static_cast<uint16_t>(boneName.size());
							Append(animData, nameLen);
							AppendStringData(animData, boneName);
						}
						if (humanoid.IsValid())
						{
							const assets::HumanoidBind bind = humanoid.Bind(static_cast<uint32_t>(targetNode));
							HumanoidBindDisk bindDisk{
							        .before = {bind.before.x, bind.before.y, bind.before.z, bind.before.w},
							        .after = {bind.after.x, bind.after.y, bind.after.z, bind.after.w},
							        .origin = {bind.origin.x, bind.origin.y, bind.origin.z},
							};
							std::memcpy(bindDisk.linear, glm::value_ptr(bind.linear), sizeof(bindDisk.linear));
							Append(animData, bindDisk);
						}

						std::array<float, 4> val{};
						for (uint32_t k = 0; k < keyCount; ++k)
						{
							cgltf_accessor_read_float(inputAcc, k, val.data(), 1);
							Append(animData, val[0]);
						}

						const uint32_t compCount = path == AnimPathDisk::Rotation ? 4 : path == AnimPathDisk::Weights ? 1 : 3;
						const uint32_t outputCount = keyCount * valuesPerKey * (chHdr.morphTargetCount != 0 ? chHdr.morphTargetCount : 1u);
						for (uint32_t k = 0; k < outputCount; ++k)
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

			// Finds the closest of many triangles without measuring them all: a box tree, halved at the median.
			class TriangleTree
			{
			public:
				TriangleTree(std::span<const float> positions, std::span<const std::uint32_t> indices, std::vector<std::uint32_t> triangles)
				      : m_positions(positions), m_indices(indices), m_triangles(std::move(triangles))
				{
					if (!m_triangles.empty())
					{
						Build(0, static_cast<std::uint32_t>(m_triangles.size()));
					}
				}

				// Lowers best to the squared distance of the closest triangle and returns true if one is closer than it.
				bool Closer(const glm::vec3& p, float& best, std::uint32_t node = 0) const
				{
					if (node >= m_nodes.size() || BoxDistSq(p, m_nodes[node]) > best)
					{
						return false;
					}
					const Node& n = m_nodes[node];
					bool closer = false;
					if (n.right != 0)
					{
						const bool rightFirst = BoxDistSq(p, m_nodes[n.right]) < BoxDistSq(p, m_nodes[node + 1]);
						closer = Closer(p, best, rightFirst ? n.right : node + 1);
						return Closer(p, best, rightFirst ? node + 1 : n.right) || closer;
					}
					for (std::uint32_t i = n.begin; i < n.end; ++i)
					{
						const float distance = PointTriangleDistSq(p, Corner(m_triangles[i], 0), Corner(m_triangles[i], 1), Corner(m_triangles[i], 2));
						if (distance < best)
						{
							best = distance;
							closer = true;
						}
					}
					return closer;
				}

			private:
				struct Node
				{
					glm::vec3 lo{std::numeric_limits<float>::max()};
					glm::vec3 hi{std::numeric_limits<float>::lowest()};
					std::uint32_t begin = 0;
					std::uint32_t end = 0;
					std::uint32_t right = 0; // 0: a leaf. The left child is the next node.
				};

				[[nodiscard]] glm::vec3 Corner(std::uint32_t triangle, std::uint32_t corner) const
				{
					const float* const p = &m_positions[static_cast<std::size_t>(m_indices[static_cast<std::size_t>(triangle) * 3 + corner]) * 3];
					return {p[0], p[1], p[2]};
				}

				// Slightly low, so rounding never hides a triangle that measures closer than its box.
				static float BoxDistSq(const glm::vec3& p, const Node& n)
				{
					const glm::vec3 d = glm::max(glm::max(n.lo - p, p - n.hi), glm::vec3(0.0f));
					return glm::dot(d, d) * 0.999f;
				}

				std::uint32_t Build(std::uint32_t begin, std::uint32_t end)
				{
					constexpr std::uint32_t kLeafTriangles = 8;
					const auto index = static_cast<std::uint32_t>(m_nodes.size());
					Node node{.begin = begin, .end = end};
					for (std::uint32_t i = begin; i < end; ++i)
					{
						for (std::uint32_t corner = 0; corner < 3; ++corner)
						{
							node.lo = glm::min(node.lo, Corner(m_triangles[i], corner));
							node.hi = glm::max(node.hi, Corner(m_triangles[i], corner));
						}
					}
					m_nodes.push_back(node);
					if (end - begin > kLeafTriangles)
					{
						const glm::vec3 size = node.hi - node.lo;
						const int axis = size.x >= size.y && size.x >= size.z ? 0 : (size.y >= size.z ? 1 : 2);
						const std::uint32_t middle = begin + (end - begin) / 2;
						const auto centre = [&](std::uint32_t t) { return Corner(t, 0)[axis] + Corner(t, 1)[axis] + Corner(t, 2)[axis]; };
						std::ranges::nth_element(m_triangles.begin() + begin, m_triangles.begin() + middle, m_triangles.begin() + end, {}, centre);
						Build(begin, middle);
						m_nodes[index].right = Build(middle, end);
					}
					return index;
				}

				std::span<const float> m_positions;
				std::span<const std::uint32_t> m_indices;
				std::vector<std::uint32_t> m_triangles;
				std::vector<Node> m_nodes;
			};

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
			std::optional<TriangleTree> rigid; // built for the first detached leaf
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
						if (!rigid)
						{
							std::vector<std::uint32_t> triangles;
							for (std::uint32_t t = 0; t < triOwner.size(); ++t)
							{
								if (triOwner[t] >= vertexCount)
								{
									triangles.push_back(t);
								}
							}
							rigid.emplace(positions, indices, std::move(triangles));
						}
						for (const std::uint32_t v: verts)
						{
							if (rigid->Closer(P(v), nearest))
							{
								attachment = v;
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

			if (std::string unsupported = FindUnsupportedFeature(*data); !unsupported.empty())
			{
				cgltf_free(data);
				return {.error = std::move(unsupported)};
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
					const auto count = channel.sampler->input->count;
					const cgltf_size factor = channel.sampler->interpolation == cgltf_interpolation_type_cubic_spline ? 3 : 1;
					const cgltf_size morphTargets = channel.target_path == cgltf_animation_path_type_weights
					        ? (channel.target_node->weights_count != 0 ? channel.target_node->weights_count
					                                                   : channel.target_node->mesh && channel.target_node->mesh->weights_count != 0 ? channel.target_node->mesh->weights_count
					                                                                                                                                : channel.target_node->mesh && channel.target_node->mesh->primitives_count != 0
					                                                                                                                                ? channel.target_node->mesh->primitives[0].targets_count
					                                                                                                                                : 0)
					        : 0;
					const cgltf_size outputStride = channel.target_path == cgltf_animation_path_type_weights ? morphTargets : 1;
					if (count == 0 || count > (1u << 20) || outputStride == 0 || outputStride > 1024 || channel.sampler->output->count != count * factor * outputStride)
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
			std::deque<DenseAccessor> denseAccessors;
			if (!ExpandSparseAccessors(*data, denseAccessors))
			{
				cgltf_free(data);
				return {.error = "a sparse accessor is damaged"};
			}

			ProcessedResult result;

			EmbeddedImagePaths embeddedImagePaths;
			for (cgltf_size i = 0; i < data->images_count; ++i)
			{
				const cgltf_image& image = data->images[i];
				const std::string_view uri = image.uri ? image.uri : "";
				std::string_view mime = image.mime_type ? std::string_view(image.mime_type) : std::string_view{};
				ByteBuffer imageBytes;
				if (uri.starts_with("data:"))
				{
					const std::size_t comma = uri.find(";base64,");
					const std::string_view encoded = comma == std::string_view::npos ? std::string_view{} : uri.substr(comma + 8);
					const std::size_t padding = encoded.size() - std::min(encoded.size(), encoded.find_last_not_of('=') + 1);
					const std::size_t size = (encoded.size() - padding) * 3 / 4;
					void* decoded = nullptr;
					if (size == 0 || cgltf_load_buffer_base64(&options, size, encoded.data(), &decoded) != cgltf_result_success)
					{
						cgltf_free(data);
						return {.error = "embedded image " + std::to_string(i) + " is not valid base64"};
					}
					imageBytes.assign(static_cast<const std::byte*>(decoded), static_cast<const std::byte*>(decoded) + size);
					std::free(decoded);
					mime = uri.substr(5, comma - 5);
				}
				else if (image.uri == nullptr && image.buffer_view != nullptr && image.buffer_view->buffer != nullptr && image.buffer_view->buffer->data != nullptr)
				{
					const cgltf_buffer_view& view = *image.buffer_view;
					if (view.offset > view.buffer->size || view.size > view.buffer->size - view.offset)
					{
						cgltf_free(data);
						return {.error = "embedded image " + std::to_string(i) + " has an invalid buffer range"};
					}
					const auto* const viewBytes = static_cast<const std::byte*>(view.buffer->data) + view.offset;
					imageBytes.assign(viewBytes, viewBytes + view.size);
				}
				else
				{
					continue;
				}

				std::string extension;
				const ByteBuffer& begin = imageBytes;
				if (mime == "image/png")
					extension = ".png";
				else if (mime == "image/jpeg")
					extension = ".jpg";
				else if (begin.size() >= 8 && std::to_integer<std::uint8_t>(begin[0]) == 0x89 && std::to_integer<std::uint8_t>(begin[1]) == 0x50 &&
				         std::to_integer<std::uint8_t>(begin[2]) == 0x4e && std::to_integer<std::uint8_t>(begin[3]) == 0x47)
					extension = ".png";
				else if (begin.size() >= 2 && std::to_integer<std::uint8_t>(begin[0]) == 0xff && std::to_integer<std::uint8_t>(begin[1]) == 0xd8)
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
				result.textureFiles.emplace_back(textureVfsPath, std::move(imageBytes));
				embeddedImagePaths.emplace(&image, textureVfsPath);
			}

			const auto json = ParseGltfJson(gltfData);
			ApplyVrmBoneNames(json, *data);
			auto skel =ProcessSkeleton(data, sourcePath.string(), json);
			if (skel.valid)
			{
				result.skelData = std::move(skel.skelData);
				result.skeletonHash = skel.skelHashStr;
			}

			auto materialPaths = CollectMaterialPaths(data, sourceDir);
			const auto animeMaterials = ExtractAnimeMaterials(json, *data);

			std::vector<uint32_t> matToPathIdx(data->materials_count, UINT32_MAX);
			{
				std::unordered_map<std::string, uint32_t> overrides;
				for (const auto& mp: materialPaths)
				{
					overrides.emplace(mp, static_cast<uint32_t>(overrides.size()));
				}
				for (cgltf_size mi = 0; mi < data->materials_count; ++mi)
				{
					const auto found = overrides.find("materials/" + GetMaterialName(*data, static_cast<int32_t>(mi)) + ".material");
					if (found != overrides.end())
					{
						matToPathIdx[mi] = found->second;
						continue;
					}
					auto gen = GenerateGlTFMaterialData(data->materials[mi], *data, virtualPath, embeddedImagePaths, animeMaterials[mi]);
					if (!gen.data.empty())
					{
						matToPathIdx[mi] = static_cast<uint32_t>(materialPaths.size());
						materialPaths.push_back(gen.vfsPath);
						result.materialFiles.emplace_back(gen.vfsPath, std::move(gen.data));
						std::cout << "  + auto-generated .material for '" << GetMaterialName(*data, static_cast<int32_t>(mi)) << "'\n";
					}
				}
			}

			const auto vrmExpressions = ExtractVrmExpressions(json, *data);
			auto mesh = ExtractMeshes(data, skel, virtualPath, sourcePath.string(), vrmExpressions, animeMaterials);
			const auto tooMany = [](std::size_t count, uint32_t limit, const char* what)
			{
				return count > limit ? "the model has " + std::to_string(count) + " " + what + "; the limit is " + std::to_string(limit) : std::string();
			};
			for (std::string& limitError: std::array{tooMany(mesh.verts.size(), kMaxMeshVertices, "vertices"), tooMany(mesh.indices.size(), kMaxMeshIndices, "indices"), tooMany(mesh.subMeshes.size(), kMaxMeshSubMeshes, "mesh parts"),
			             tooMany(materialPaths.size(), kMaxMeshMaterials, "materials"), tooMany(skel.bones.size(), kMaxSkeletonBones, "bones")})
			{
				if (!limitError.empty())
				{
					cgltf_free(data);
					return {.error = std::move(limitError)};
				}
			}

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
				// LODs are measured on the face at rest, so keep every vertex an expression moves.
				std::vector<unsigned char> morphed(mesh.verts.size());
				std::vector<LodPart> parts;
				std::vector<std::size_t> chunkCounts;
				for (const auto& sm: mesh.subMeshes)
				{
					const bool rigid = mesh.skinRefPath.empty() && sm.morphTargetNames.empty();
					const auto chunks = rigid && mesh.indices.size() + sm.indexCount <= kMaxMeshIndices ? SplitIntoChunks(mesh.verts, std::span(mesh.indices).subspan(sm.firstIndex, sm.indexCount)) : std::vector<std::vector<uint32_t>>{};
					for (const auto& chunk: chunks)
					{
						parts.push_back({.firstIndex = static_cast<uint32_t>(mesh.indices.size()), .indexCount = static_cast<uint32_t>(chunk.size())});
						mesh.indices.insert(mesh.indices.end(), chunk.begin(), chunk.end());
					}
					chunkCounts.push_back(chunks.size());
					if (chunks.empty())
					{
						parts.push_back({.firstIndex = sm.firstIndex, .indexCount = sm.indexCount});
					}
					for (const auto& deltas: sm.morphDeltas)
					{
						for (std::size_t v = 0; v < deltas.size(); ++v)
						{
							morphed[sm.morphVertexOffset + v] |= std::ranges::any_of(deltas[v].position, [](float moved) { return moved != 0.0f; });
						}
					}
				}
				std::vector<std::vector<MeshLodDisk>> lodHeaders;
				for (const auto& lods: BuildMeshLods(mesh.verts, mesh.indices, parts, std::move(morphed)))
				{
					auto& headers = lodHeaders.emplace_back();
					for (const BakedLod& lod: lods)
					{
						if (mesh.indices.size() + lod.indices.size() > kMaxMeshIndices)
						{
							break;
						}
						headers.push_back({.firstIndex = static_cast<uint32_t>(mesh.indices.size()), .indexCount = static_cast<uint32_t>(lod.indices.size()), .error = lod.error});
						mesh.indices.insert(mesh.indices.end(), lod.indices.begin(), lod.indices.end());
					}
				}

				uint32_t maxIdx = 0;
				for (const auto& idx: mesh.indices)
				{
					if (idx > maxIdx)
					{
						maxIdx = idx;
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
					smHdr.materialIndex = sm.materialIndex >= 0 ? matToPathIdx[static_cast<std::size_t>(sm.materialIndex)] : UINT32_MAX;
					Append(result.meshData, smHdr);
				}
				// Pieces that share a node and a material (VRoid hair and faces) are told apart by
				// "#ordinal/count". The count makes every one of them unresolved, rather than
				// silently retargeted, once a later export adds or removes a duplicate.
				std::unordered_map<std::string, std::size_t> keyCounts;
				std::unordered_map<std::string, std::size_t> keyOrdinals;
				for (const auto& sm: mesh.subMeshes)
				{
					++keyCounts[sm.primitiveKey];
				}
				for (const auto& sm: mesh.subMeshes)
				{
					std::string key = sm.primitiveKey;
					if (const std::size_t count = keyCounts[key]; count > 1 && key != "unidentified")
					{
						const std::size_t ordinal = ++keyOrdinals[key];
						key += "#" + std::to_string(ordinal) + "/" + std::to_string(count);
						if (key.size() > UINT16_MAX)
						{
							key = "unidentified";
						}
					}
					AppendStr(result.meshData, key);
				}


				AppendStringData(result.meshData, mesh.skinRefPath);
				for (const auto& matPath: materialPaths)
				{
					AppendStr(result.meshData, matPath);
				}
				for (const auto& sm: mesh.subMeshes)
				{
					Append(result.meshData, static_cast<uint32_t>(sm.morphTargetNames.size()));
					for (std::size_t ti = 0; ti < sm.morphTargetNames.size(); ++ti)
					{
						const std::string& name = sm.morphTargetNames[ti];
						const std::vector<MorphDeltaDisk>& deltas = sm.morphDeltas[ti];
						if (name.size() > std::numeric_limits<uint16_t>::max() || deltas.size() != static_cast<std::size_t>(sm.morphVertexCount))
						{
							cgltf_free(data);
							return {.error = "morph target exceeds mesh format limits"};
						}
						MorphTargetHeaderDisk target{
						        .nameLen = static_cast<uint16_t>(name.size()),
						        .vertexCount = static_cast<uint32_t>(deltas.size()),
						        .vertexOffset = sm.morphVertexOffset,
						        .defaultWeight = sm.morphDefaultWeights[ti],
						};
						Append(result.meshData, target);
						AppendStringData(result.meshData, name);
						AppendBytes(result.meshData, deltas.data(), deltas.size() * sizeof(MorphDeltaDisk));
					}
					Append(result.meshData, static_cast<uint32_t>(sm.morphExpressionNames.size()));
					for (std::size_t ei = 0; ei < sm.morphExpressionNames.size(); ++ei)
					{
						const auto& names = sm.morphExpressionNames[ei];
						const auto& bindings = sm.morphExpressionBindings[ei];
						if (names.first.size() > std::numeric_limits<uint16_t>::max() || names.second.size() > std::numeric_limits<uint16_t>::max())
						{
							cgltf_free(data);
							return {.error = "VRM expression name exceeds mesh format limits"};
						}
						MorphExpressionHeaderDisk expression{
						        .nameLen = static_cast<uint16_t>(names.first.size()),
						        .presetNameLen = static_cast<uint16_t>(names.second.size()),
						        .bindCount = static_cast<uint32_t>(bindings.size()),
						};
						Append(result.meshData, expression);
						AppendStringData(result.meshData, names.first);
						AppendStringData(result.meshData, names.second);
						AppendBytes(result.meshData, bindings.data(), bindings.size() * sizeof(MorphBindingDisk));
					}
				}
				std::size_t part = 0;
				for (const std::size_t chunkCount: chunkCounts)
				{
					const std::vector<MeshLodDisk> lods = chunkCount == 0 ? lodHeaders[part++] : std::vector<MeshLodDisk>{};
					Append(result.meshData, static_cast<uint32_t>(lods.size()));
					AppendBytes(result.meshData, lods.data(), lods.size() * sizeof(MeshLodDisk));
					Append(result.meshData, static_cast<uint32_t>(chunkCount));
					for (std::size_t i = 0; i < chunkCount; ++i, ++part)
					{
						const LodPart& full = parts[part];
						const glm::vec4 sphere = BoundingSphere(mesh.verts, std::span(mesh.indices).subspan(full.firstIndex, full.indexCount));
						Append(result.meshData, MeshChunkDisk{.sphere = {sphere.x, sphere.y, sphere.z, sphere.w}, .levelCount = static_cast<uint32_t>(lodHeaders[part].size() + 1)});
						Append(result.meshData, MeshLodDisk{.firstIndex = full.firstIndex, .indexCount = full.indexCount});
						AppendBytes(result.meshData, lodHeaders[part].data(), lodHeaders[part].size() * sizeof(MeshLodDisk));
					}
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
			const auto addUri = [&](const char* uri)
			{
				if (uri == nullptr || uri[0] == '\0' || std::string_view(uri).rfind("data:", 0) == 0)
				{
					return; // embedded (GLB binary chunk) or inline base64 - no external file
				}
				out.push_back((dir / DecodeUri(uri)).lexically_normal());
			};
			for (cgltf_size i = 0; i < data->buffers_count; ++i)
			{
				addUri(data->buffers[i].uri);
			}
			for (cgltf_size i = 0; i < data->images_count; ++i)
			{
				addUri(data->images[i].uri);
			}

			cgltf_free(data);
			return out;
		}

	} // namespace MeshProcessor
} // namespace aether::assetpipeline
