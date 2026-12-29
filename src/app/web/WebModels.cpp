#include "WebModels.hpp"
#include "BrowserMaterial.hpp"

#include "WebScene.hpp"
#include "assets/ModelPose.hpp"
#include "assets/AnimationStatePose.hpp"
#include "assets/ModelPoseCache.hpp"
#include "assets/ExternalAnimation.hpp"
#include "io/FileSystem.hpp"
#include "platform/web/WebFileSystem.hpp"
#include "material/MaterialSerializer.hpp"
#include "material/MaterialOverrides.hpp"
#include "mesh/PrimitiveMeshData.hpp"
#include "mesh/GrassMeshData.hpp"
#include <glm/gtc/matrix_transform.hpp>
#include "scene/SceneSerializerDetail.hpp"
#include "scene/WorldStreaming.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/CameraComponents.hpp"
#include "gpu/WebMaterialShader.hpp"
#include "rendering/SceneEffectExtraction.hpp"
#include "scene/GrassBenderExtraction.hpp"
#include "utils/Logger.hpp"
#include "webgpu/WebMeshRenderer.hpp"
#include <chrono>
#include <cstring>
#include <functional>
#include <set>
#include <cctype>

namespace aether::app::web
{
	WebModels::WebModels(webgpu::WebGpuDevice& graphics, TextureRegistry& textures, WebTextureSink& sink)
	      : m_graphics(graphics), m_textures(textures), m_sink(sink)
	{
	}

	Expected<std::uint32_t> WebModels::ResolveShader(std::string_view uri)
	{
		if (uri.empty() || uri == "shaders://gltf_mesh.spv" || uri == "shaders://plasma.spv" || uri == "shaders://molten.spv")
		{
			return UINT32_MAX;
		}
		const std::string key(uri);
		if (const auto found = m_shaders.find(key); found != m_shaders.end())
		{
			return found->second;
		}
		if (!uri.starts_with("shaders://") || !uri.ends_with(".spv") || m_shaders.size() >= 128)
		{
			AE_UNEXPECTED(AetherError::Asset("WEB_SHADER_URI: expected shaders://<relative>.spv and at most 128 custom materials: " + key));
		}
		const auto relative = uri.substr(10, uri.size() - 14);
		if (relative.empty() || relative.find('\\') != std::string_view::npos || relative.find(':') != std::string_view::npos || relative.find('\0') != std::string_view::npos)
		{
			AE_UNEXPECTED(AetherError::Asset("WEB_SHADER_URI: invalid relative shader path: " + key));
		}
		for (std::size_t start = 0; start <= relative.size();)
		{
			const auto end = relative.find('/', start);
			const auto segment = relative.substr(start, end == std::string_view::npos ? end : end - start);
			if (segment.empty() || segment == "." || segment == "..")
			{
				AE_UNEXPECTED(AetherError::Asset("WEB_SHADER_URI: shader path escapes its package: " + key));
			}
			if (end == std::string_view::npos)
			{
				break;
			}
			start = end + 1;
		}
		const std::string cooked = "project://assets/shaders/" + std::string(relative) + ".wshader";
		AE_TRY(bytes, io::FileSystem::ReadFile(cooked));
		const auto source = gpu::DecodeWebMaterialShader(*bytes);
		if (!source)
		{
			AE_UNEXPECTED(AetherError::Asset(source.error() + ": " + cooked));
		}
		const auto slot = static_cast<std::uint32_t>(m_shaders.size());
		if (!m_graphics.UploadShader(slot, *source))
		{
			AE_UNEXPECTED(AetherError::Asset("WEB_SHADER_PIPELINE: " + key + ": " + m_graphics.MeshUploadError()));
		}
		m_shaders.emplace(key, slot);
		return slot;
	}

	Expected<MaterialAsset> WebModels::ResolveTextures(MaterialAsset asset, const std::array<std::string, 5>& paths)
	{
		std::array<TextureHandle*, 5> handles{&asset.albedoTex, &asset.normalTex, &asset.metallicRoughnessTex, &asset.occlusionTex, &asset.emissiveTex};
		for (unsigned i = 0; i < paths.size(); ++i)
		{
			if (paths[i].empty())
			{
				*handles[i] = {};
				continue;
			}
			const auto colorSpace = i == 0 || i == 4 ? TextureColorSpace::Srgb : TextureColorSpace::Linear;
			const auto key = std::make_pair(paths[i], colorSpace);
			if (!m_texture_cache.contains(key))
			{
				// Sprite textures keep their existing encoded-color sampling contract.
				// A distinct registry preserves the 3D color/data format identity.
				m_sink.colorManaged = true;
				const auto handle = m_textures.Acquire(paths[i], colorSpace);
				m_sink.colorManaged = false;
				if (!handle.IsValid() || handle.index == TextureHandle::kBrokenIndex)
				{
					AE_UNEXPECTED(AetherError::Asset(m_sink.error.empty() ? "Browser model texture failed: " + paths[i] : m_sink.error));
				}
				m_texture_cache.emplace(key, handle);
			}
			*handles[i] = m_texture_cache.at(key);
		}
		return asset;
	}

	Expected<MaterialAsset> WebModels::ResolveMaterial(const scene::MaterialRecord& record)
	{
		auto asset = record.asset;
		std::array<std::string, 5> paths{record.albedoPath, record.normalPath, record.metallicRoughnessPath, record.occlusionPath, record.emissivePath};
		if (!record.assetPath.empty())
		{
			AE_TRY(loaded, MaterialSerializer::Load(record.assetPath));
			const auto& preset = *loaded;
			asset = preset.material;
			if (!preset.shaderVfsPath.empty() && preset.shaderVfsPath != "shaders://gltf_mesh.spv")
			{
				AE_TRY(slot, ResolveShader(preset.shaderVfsPath));
				asset.templateDesc.shaderVfsPath = preset.shaderVfsPath == "shaders://plasma.spv"   ? "shaders://plasma.spv"
				                                   : preset.shaderVfsPath == "shaders://molten.spv" ? "shaders://molten.spv"
				                                                                                    : std::string_view(m_shaders.find(preset.shaderVfsPath)->first);
			}
			ApplyMaterialOverrides(asset, record.asset, record.overrides);
			const std::array<std::string, 5> linked{preset.albedoPath, preset.normalPath, preset.metallicRoughnessPath, preset.occlusionPath, preset.emissivePath};
			for (unsigned i = 0; i < paths.size(); ++i)
			{
				constexpr std::array<std::string_view, 5> keys{"albedo", "normal", "metallic_roughness", "occlusion_tex", "emissive_tex"};
				if (!IsMaterialFieldOverridden(record.overrides, keys[i]))
				{
					paths[i] = linked[i];
				}
			}
		}
		return ResolveTextures(asset, paths);
	}

	Expected<void> WebModels::Apply(World& world, Entity entity, const scene::EntityRecord& record)
	{
		if (!record.mesh)
		{
			if (world.Has<GrassComponent>(entity))
			{
				if (record.skinned)
				{
					AE_UNEXPECTED(AetherError::Asset("Browser grass cannot have a skin: " + record.name));
				}
				MaterialAsset material;
				material.doubleSided = true;
				material.modulateVertexColor = true;
				material.foliage = false;
				// Matches native: upright blades shaded with the ground's up normal glint under the default sheen
				material.roughnessFactor = 1.0f;
				if (record.material)
				{
					AE_TRY(resolved, ResolveMaterial(*record.material));
					material = *resolved;
				}
				world.EmplaceOrReplace<MaterialInstanceComponent>(entity, MaterialInstanceComponent{material});
				world.EmplaceOrReplace<MeshRendererComponent>(entity, MeshRendererComponent{
				        record.meshRenderer ? record.meshRendererVisible : true,
				        record.meshRenderer ? record.meshRendererCastShadows : false});
				return {};
			}
			if (record.skinned || record.material)
			{
				AE_UNEXPECTED(AetherError::Asset("Browser material or skin has no mesh: " + record.name));
			}
			return {};
		}
		Binding binding{entity, 0};
		std::uint32_t resolvedPrimitiveIndex = record.mesh->primitiveIndex;
		MaterialAsset material;
		if (record.mesh->kind == MeshSourceComponent::Kind::Primitive)
		{
			const auto& name = record.mesh->path;
			if (!m_primitives.contains(name))
			{
				const auto primitive = scene::detail::PrimitiveFromName(name);
				if (!primitive)
				{
					AE_UNEXPECTED(AetherError::Asset("Unknown browser primitive: " + name));
				}
				const auto slot = TakeSlot();
				m_primitives.emplace(name, slot);
				m_pending_uploads.push_back({name, slot, 0, false, m_streaming_activation});
			}
			binding.slot = m_primitives.at(name);
			const auto primitive = *scene::detail::PrimitiveFromName(name);
			binding.localSphere = glm::vec4(0.0f, 0.0f, 0.0f, primitive == PrimitiveMesh::Cube ? 0.8660254f : primitive == PrimitiveMesh::Sphere ? 0.5f : 0.70710678f);
		}
		else
		{
			const auto& path = record.mesh->path;
			if (!m_models.contains(path))
			{
				const auto resolved = io::FileSystem::ResolveAssetPath(path);
				const auto meshPath = resolved.ends_with(".mesh") ? resolved : assets::GltfAsset::ResolveMeshPath(resolved);
				const auto prepared = aether::web::FindWebAsset(meshPath + ".prepared");
				if (prepared.empty() && !aether::web::FindWebAsset(meshPath).empty())
					AE_UNEXPECTED(AetherError::Asset("Browser streaming model was not prepared by the worker: " + meshPath));
				if (prepared.size() > UINT64_MAX / 8) AE_UNEXPECTED(AetherError::Asset("Browser streaming model size overflow"));
				struct Reservation
				{
					std::shared_ptr<streaming::BudgetLedger> ledger;
					std::uint64_t bytes;
					streaming::MemoryClass category = streaming::MemoryClass::CpuPending;
					~Reservation() { if (ledger && bytes) ledger->Release(category, bytes); }
				} reservation{m_budget, 0};
				auto reserveDecode = [&](std::size_t bytes)
				{
					if (!m_budget || bytes > UINT64_MAX - reservation.bytes || !m_budget->TryReserve(streaming::MemoryClass::CpuPending, bytes)) { return false; }
					reservation.bytes += bytes;
					return true;
				};
				AE_TRY(data, prepared.empty() ? assets::GltfAsset::LoadFromVfsPath(path, reserveDecode) : assets::GltfAsset::FromPrepared(prepared, meshPath, reserveDecode));
				{ AE_TRY(pose, assets::EvaluateModelPose(*data)); }
				Model model{std::move(*data), {}, {}, 0};
				if (model.data.primitives.size() > SIZE_MAX / sizeof(std::uint32_t) || model.data.animations.size() > SIZE_MAX / sizeof(float) ||
				    model.data.primitives.size() * sizeof(std::uint32_t) > SIZE_MAX - model.data.animations.size() * sizeof(float) ||
				    !reserveDecode(model.data.primitives.size() * sizeof(std::uint32_t) + model.data.animations.size() * sizeof(float)))
				{
					AE_UNEXPECTED(AetherError::Asset("Browser model metadata exceeds CPU budget: " + meshPath));
				}
				model.slots.reserve(model.data.primitives.size());
				model.clipDurations.reserve(model.data.animations.size());
				for (const auto& animation: model.data.animations)
				{
					float duration = 0.0f;
					for (const auto& channel: animation.channels)
					{
						if (!channel.times.empty())
						{
							duration = std::max(duration, channel.times.back());
						}
					}
					model.clipDurations.push_back(duration);
				}
				AE_TRY(retained, model.data.ResidentBytes());
				std::uint64_t charge = *retained;
				auto addRetained = [&](std::size_t count, std::size_t element)
				{
					if (element && count > (UINT64_MAX - charge) / element) { return false; }
					charge += count * element;
					return true;
				};
				if (!addRetained(1, sizeof(Model) - sizeof(assets::GltfAsset)) ||
				    !addRetained(model.slots.capacity(), sizeof(std::uint32_t)) ||
				    !addRetained(model.clipDurations.capacity(), sizeof(float)))
					AE_UNEXPECTED(AetherError::Asset("Browser model resident capacity overflow"));
				// All decode-local arrays have been destroyed by the loader. Transfer
				// only retained owned capacities, never the cumulative parse allowance.
				if (charge > reservation.bytes && ((charge - reservation.bytes) > SIZE_MAX || !reserveDecode(static_cast<std::size_t>(charge - reservation.bytes))))
					AE_UNEXPECTED(AetherError::Asset("Browser model exceeds CPU resident budget: " + meshPath));
				if (reservation.bytes > charge) { m_budget->Release(streaming::MemoryClass::CpuPending, reservation.bytes - charge); }
				reservation.bytes = charge;
				model.cpuCharge = charge;
				for (std::size_t i = 0; i < model.data.primitives.size(); ++i)
				{
					const auto slot = TakeSlot();
					model.slots.push_back(slot);
					m_pending_uploads.push_back({path, slot, i, true, m_streaming_activation});
				}
				if (charge && !m_budget->Transfer(streaming::MemoryClass::CpuPending, streaming::MemoryClass::CpuResident, charge))
					AE_UNEXPECTED(AetherError::Asset("Browser streaming model cannot become resident: " + meshPath));
				reservation.category = streaming::MemoryClass::CpuResident;
				m_models.emplace(path, std::move(model));
				reservation.bytes = 0;
			}
			auto& model = m_models.at(path);
			if (!record.mesh->primitiveKey.empty())
			{
				if (record.mesh->primitiveKey == "unidentified")
				{
					AE_UNEXPECTED(AetherError::Asset("Browser model primitive has no stable identity"));
				}
				std::size_t matches = 0;
				for (std::size_t i = 0; i < model.data.primitives.size(); ++i)
				{
					const auto& candidate = model.data.primitives[i];
					if (assets::GltfAsset::PrimitiveKey(candidate) == record.mesh->primitiveKey ||
					    (record.mesh->primitiveKey.starts_with("geometry:") &&
					        assets::GltfAsset::GeometryPrimitiveKey(candidate) == record.mesh->primitiveKey))
					{
						resolvedPrimitiveIndex = static_cast<std::uint32_t>(i);
						++matches;
					}
				}
				if (matches != 1)
					AE_UNEXPECTED(AetherError::Asset("Browser model primitive key is missing or ambiguous: " + record.mesh->primitiveKey));
			}
			if (resolvedPrimitiveIndex >= model.slots.size())
			{
				AE_UNEXPECTED(AetherError::Asset("Browser model primitive index outside cooked model"));
			}
			binding.model = &model;
			binding.slot = model.slots[resolvedPrimitiveIndex];
			const auto& primitive = model.data.primitives[resolvedPrimitiveIndex];
			binding.localSphere = glm::vec4(primitive.sphereCenter[0], primitive.sphereCenter[1], primitive.sphereCenter[2], primitive.sphereRadius);
			binding.skin = primitive.skinIndex;
			if (binding.skin < -1 || (binding.skin >= 0 && static_cast<std::size_t>(binding.skin) >= model.data.skins.size()))
			{
				AE_UNEXPECTED(AetherError::Asset("Browser model primitive skin index outside cooked model"));
			}
			if (primitive.materialIndex >= 0)
			{
				if (static_cast<std::size_t>(primitive.materialIndex) >= model.data.materials.size())
				{
					AE_UNEXPECTED(AetherError::Asset("Browser model material index outside cooked model"));
				}
				const auto& source = model.data.materials[primitive.materialIndex];
				material.baseColorFactor = source.baseColorFactor;
				material.metallicFactor = source.metallicFactor;
				material.roughnessFactor = source.roughnessFactor;
				material.emissiveFactor = source.emissiveFactor;
				material.alphaCutoff = source.alphaCutoff;
				material.doubleSided = source.doubleSided;
				material.alphaBlend = source.alphaBlend;
				material.alphaMask = source.alphaMask;
				material.additiveBlend = source.additiveBlend;
				material.modulateVertexColor = source.modulateVertexColor;
				material.uvScroll = source.uvScroll;
				material.foliage = source.foliage;
				material.bakedLighting = source.bakedLighting;
				material.sky = source.sky;
				material.lightShaft = source.lightShaft;
				material.objectLit = source.objectLit;
				material.gem = source.gem;
				material.sheen = source.sheen;
				material.water = source.water;
				material.character = source.character;
				if (!source.shaderVfsPath.empty() && source.shaderVfsPath != "shaders://gltf_mesh.spv")
				{
					AE_TRY(slot, ResolveShader(source.shaderVfsPath));
					material.templateDesc.shaderVfsPath = source.shaderVfsPath == "shaders://plasma.spv"   ? "shaders://plasma.spv"
					                                      : source.shaderVfsPath == "shaders://molten.spv" ? "shaders://molten.spv"
					                                                                                       : std::string_view(m_shaders.find(source.shaderVfsPath)->first);
				}
				AE_TRY(resolved, ResolveTextures(material, {source.albedoPath, source.normalPath, source.metallicRoughnessPath, source.occlusionPath, source.emissivePath}));
				material = *resolved;
			}
		}
		if (record.material)
		{
			AE_TRY(resolved, ResolveMaterial(*record.material));
			material = *resolved;
		}
		if (record.skinned)
		{
			if (!binding.model || binding.skin < 0)
			{
				AE_UNEXPECTED(AetherError::Asset("Browser skinned record has no cooked skin"));
			}
			auto& skin = world.Emplace<SkinnedMeshComponent>(entity);
			skin.skinIndex = binding.skin;
			const auto clipCount = binding.model->data.animations.size();
			skin.clipIndex = clipCount ? std::min<std::uint32_t>(record.skinned->clipIndex, static_cast<std::uint32_t>(clipCount - 1)) : 0;
			skin.animTime = record.skinned->animTime;
			skin.playbackSpeed = record.skinned->playbackSpeed;
			skin.looping = record.skinned->looping;
		}
		auto& meshSource = world.Emplace<MeshSourceComponent>(entity, *record.mesh);
		meshSource.primitiveIndex = resolvedPrimitiveIndex;
		world.Emplace<MaterialInstanceComponent>(entity, MaterialInstanceComponent{material});
		if (record.meshRenderer)
		{
			world.Emplace<MeshRendererComponent>(entity, MeshRendererComponent{record.meshRendererVisible, record.meshRendererCastShadows});
		}
		m_bindings.push_back(binding);
		m_models_by_entity.try_emplace(entity.id, binding.model);
		return {};
	}

	Expected<void> WebModels::Extract(World& world, RenderFramePacket& packet)
	{
		packet.grassBenders = ExtractGrassBenders(world, glm::vec3(packet.cameraWorldPos));
		std::erase_if(m_bindings, [this, &world](const auto& binding) {
			if (binding.grass) { return true; }
			if (!world.GetRegistry().valid(World::ToEntt(binding.entity)))
			{
				m_models_by_entity.erase(binding.entity.id);
				return true;
			}
			return false;
		});
		m_graphics.CollectRetiredMeshes(m_free_grass_slots);
		const auto virtualCount = static_cast<std::size_t>(std::count_if(m_pending_uploads.begin(), m_pending_uploads.end(), [](const auto& pending) { return pending.slot >= 1024; }));
		std::size_t pendingBytes = 0;
		for (const auto& pending: m_pending_uploads)
		{
			if (pending.model)
			{
				const auto& primitive = m_models.at(pending.source).data.primitives[pending.primitive];
				pendingBytes += primitive.vertices.size() * sizeof(MeshVertex) + primitive.indices.size() * sizeof(std::uint32_t);
			}
			else
			{
				const auto mesh = GeneratePrimitiveMesh(*scene::detail::PrimitiveFromName(pending.source));
				if (!mesh) { AE_UNEXPECTED(AetherError::Asset("Browser primitive generation failed: " + pending.source)); }
				pendingBytes += mesh->vertices.size() * sizeof(MeshVertex) + mesh->indices.size() * sizeof(std::uint32_t);
			}
		}
		const bool resourcesRetiring = m_graphics.MeshRetirementPending() ||
			(m_budget && m_budget->Bytes(streaming::MemoryClass::GpuRetiring) > 0);
		if (!resourcesRetiring)
		{
			if (virtualCount > m_free_grass_slots.size()) { AE_UNEXPECTED(AetherError::Asset("Browser model mesh slot capacity exceeded")); }
			if (pendingBytes > m_graphics.AvailableMeshUploadBytes()) { AE_UNEXPECTED(AetherError::Asset("Browser model meshes exceed the configured GPU resource budget")); }
		}
		AE_TRY_VOID(FlushUploads());
		if (m_pending_uploads.empty()) { m_initial_ready = true; }
		struct Root { Entity entity; GrassResident* resident; std::vector<MeshGen::GrassTileKey> tiles; };
		struct Candidate { float distance; GrassResident* resident; MeshGen::GrassTileKey key; };
		std::vector<Root> roots;
		std::vector<Candidate> candidates;
		for (auto& [key, resident]: m_grass)
		{
			resident.desired.clear();
			resident.selected.clear();
		}
		auto grassView = world.GetRegistry().view<const GrassComponent, const TransformComponent>();
		for (const auto raw: grassView)
		{
			const auto entity = World::FromEntt(raw);
			const auto& grass = grassView.get<const GrassComponent>(raw);
			if (!grass.enabled || world.Has<DisabledComponent>(entity) || ecs::HasDisabledAncestor(world, entity)) { continue; }
			if (const auto* renderer = world.TryGet<MeshRendererComponent>(entity); renderer && !renderer->visible) { continue; }
			if (!world.Has<MaterialInstanceComponent>(entity))
			{
				MaterialAsset material;
				material.doubleSided = true;
				material.modulateVertexColor = true;
				material.roughnessFactor = 1.0f;
				world.Emplace<MaterialInstanceComponent>(entity, MaterialInstanceComponent{material});
			}
			if (!world.Has<MeshRendererComponent>(entity))
			{
				world.Emplace<MeshRendererComponent>(entity, MeshRendererComponent{true, false});
			}
			const auto key = MeshGen::GrassMeshKey(grass);
			auto it = m_grass.find(key);
			if (it == m_grass.end())
			{
				AE_TRY(field, MeshGen::GrassField::Load(grass));
				it = m_grass.emplace(key, GrassResident{std::move(*field), {}, {}, {}, world.Has<scene::StreamingRegionOwner>(entity)}).first;
			}
			const auto& worldMatrix = grassView.get<const TransformComponent>(raw).localToWorld;
			const auto determinant = glm::determinant(glm::mat3(worldMatrix));
			if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12f)
			{
				AE_UNEXPECTED(AetherError::Asset("Browser grass root has a singular transform"));
			}
			const auto inverse = glm::inverse(worldMatrix);
			const auto local = inverse * packet.cameraWorldPos;
			const glm::mat3 linear(inverse);
			float normSquared = 0.0f;
			for (int i = 0; i < 3; ++i)
			{
				float row = 0.0f;
				for (int j = 0; j < 3; ++j) { row += std::abs(glm::dot(linear[i], linear[j])); }
				normSquared = std::max(normSquared, row);
			}
			const float localDistanceScale = std::sqrt(normSquared);
			AE_TRY_VOID(it->second.field.SelectTiles(glm::vec3(local), m_selected_grass, localDistanceScale));
			Root root{entity, &it->second, {}};
			for (const auto& request: m_selected_grass)
			{
				root.tiles.push_back(request.key);
				it->second.selected.push_back(request.key);
				candidates.push_back({request.distance / localDistanceScale, &it->second, request.key});
			}
			roots.push_back(std::move(root));
		}
		// Tiles leave the pool at once: queue writes into a freed slot land after the frames that drew it
		std::vector<std::uint32_t> retiring;
		const auto retireExcept = [&retiring](GrassResident& resident, std::vector<MeshGen::GrassTileKey>& keep)
		{
			std::ranges::sort(keep);
			std::erase_if(resident.tiles, [&](const auto& entry)
			{
				if (std::ranges::binary_search(keep, entry.first)) { return false; }
				if (entry.second.slot != UINT32_MAX) { retiring.push_back(entry.second.slot); }
				return true;
			});
		};
		for (auto it = m_grass.begin(); it != m_grass.end();)
		{
			retireExcept(it->second, it->second.selected);
			if (it->second.selected.empty()) { it = m_grass.erase(it); }
			else { ++it; }
		}
		m_graphics.RetireGrassTiles(retiring);
		// One pool serves every field like native: the nearest tiles win and the farthest drop first when it is full
		std::ranges::sort(candidates, [](const auto& a, const auto& b)
		{
			return a.resident != b.resident ? std::less<>{}(a.resident, b.resident) : a.key != b.key ? a.key < b.key : a.distance < b.distance;
		});
		candidates.erase(std::unique(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) { return a.resident == b.resident && a.key == b.key; }), candidates.end());
		std::ranges::stable_sort(candidates, [](const auto& a, const auto& b) { return a.distance < b.distance; });
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(4);
		bool generating = m_pending_uploads.empty();
		std::uint32_t used = 0, dropped = 0;
		m_streaming_pending = false;
		std::vector<std::byte> tileBytes;
		for (const auto& candidate: candidates)
		{
			auto& resident = *candidate.resident;
			auto tile = resident.tiles.find(candidate.key);
			if (tile == resident.tiles.end())
			{
				if (used >= webgpu::WebMeshRenderer::kGrassSlots)
				{
					++dropped;
					continue;
				}
				if (generating)
				{
					AE_TRY(generated, resident.field.GenerateTile(candidate.key));
					generating = std::chrono::steady_clock::now() < deadline;
					GrassTileSlot entry{UINT32_MAX, generated->origin, generated->bounds, generated->header.bladeCount};
					if (entry.blades > 0)
					{
						tileBytes.resize(sizeof(MeshGen::GrassTileHeader) + generated->records.size() * sizeof(MeshGen::GrassBladeRecord));
						std::memcpy(tileBytes.data(), &generated->header, sizeof(MeshGen::GrassTileHeader));
						std::memcpy(tileBytes.data() + sizeof(MeshGen::GrassTileHeader), generated->records.data(), generated->records.size() * sizeof(MeshGen::GrassBladeRecord));
						const auto slot = m_graphics.UploadGrassTile(tileBytes);
						if (slot) { entry.slot = *slot; }
						else if (m_graphics.MeshUploadError() == "Grass tile pool is full" || (resident.streamed && m_graphics.MeshUploadError() == "Streaming GPU budget exceeded"))
						{
							m_budget_blocked = m_budget_blocked || m_graphics.MeshUploadError() != "Grass tile pool is full";
							generating = false;
						}
						else { AE_UNEXPECTED(AetherError::Asset("Browser grass upload failed: " + m_graphics.MeshUploadError())); }
					}
					if (entry.blades == 0 || entry.slot != UINT32_MAX) { tile = resident.tiles.emplace(candidate.key, entry).first; }
				}
				if (tile == resident.tiles.end())
				{
					// Holds its place in the budget so a full pool drops farther resident tiles to make room
					m_streaming_pending = true;
					++used;
					continue;
				}
			}
			if (tile->second.blades > 0)
			{
				if (used >= webgpu::WebMeshRenderer::kGrassSlots)
				{
					++dropped;
					continue;
				}
				++used;
			}
			resident.desired.push_back(candidate.key);
		}
		if (dropped > 0 && !m_grass_pool_warned)
		{
			m_grass_pool_warned = true;
			AE_WARN(LogCategory::App, "Browser grass tile pool of {} tiles is full; dropping the {} farthest. Raise spacing or lower lod_distances.x.", webgpu::WebMeshRenderer::kGrassSlots, dropped);
		}
		retiring.clear();
		for (auto& [key, resident]: m_grass) { retireExcept(resident, resident.desired); }
		m_graphics.RetireGrassTiles(retiring);
		if (m_grass.empty()) { m_graphics.ReleaseGrassPool(); }
		for (const auto& root: roots)
		{
			for (const auto key: root.tiles)
			{
				const auto tile = root.resident->tiles.find(key);
				if (tile == root.resident->tiles.end() || tile->second.slot == UINT32_MAX) { continue; }
				Binding binding{root.entity, UINT32_MAX};
				binding.grass = true;
				binding.origin = tile->second.origin;
				binding.grassTile = tile->second.slot;
				binding.grassBlades = tile->second.blades;
				binding.grassBounds = tile->second.bounds;
				m_bindings.push_back(binding);
			}
		}
		std::vector<BlobShadowSource> blobs;
		assets::FrameModelPoseCache poseCache;
		const Entity renderRoot = ecs::CameraRenderRoot(world, ecs::GetMainCameraEntity(world));
		for (const auto& binding: m_bindings)
		{
			if (!binding.grass && std::any_of(m_pending_uploads.begin(), m_pending_uploads.end(), [&binding](const auto& pending) { return pending.slot == binding.slot; }))
			{
				continue;
			}
			const auto entity = binding.entity;
			const bool sky = renderRoot.IsValid() && !binding.grass && world.Get<MaterialInstanceComponent>(entity).asset.sky;
			const bool mainView = ecs::CameraIncludesEntity(world, renderRoot, entity, sky);
			// Camera render textures share this draw; a rooted one leaves the sky out as native does.
			const bool anyTextureView = std::any_of(packet.renderTextures.begin(), packet.renderTextures.end(), [&](const RenderTextureView& target)
			{
				return ecs::CameraIncludesEntity(world, target.root, entity);
			});
			if (!mainView && !anyTextureView) { continue; }
			if (!world.Get<MaterialInstanceComponent>(entity).asset.sky && !ecs::LodIncludesEntity(world, entity, glm::vec3(packet.cameraWorldPos))) { continue; }
			if (binding.grass && !world.Get<GrassComponent>(entity).enabled)
			{
				continue;
			}
			const auto* renderer = world.TryGet<MeshRendererComponent>(entity);
			if (!MeshRendererVisible(renderer) || world.Has<DisabledComponent>(entity) || ecs::HasDisabledAncestor(world, entity))
			{
				continue;
			}
			MeshRenderInstance draw;
			draw.world = world.Get<TransformComponent>(entity).localToWorld;
			if (binding.grass)
			{
				draw.world = glm::translate(draw.world, binding.origin);
			}
			draw.mesh = binding.slot;
			draw.castShadows = MeshRendererCastsShadows(renderer);
			AE_TRY(appliedTexture, ResolveBrowserMaterialTexture(world, entity, [this](const std::string& path) -> Expected<TextureHandle>
			{
				AE_TRY(material, ResolveTextures(MaterialAsset{}, {path, "", "", "", ""}));
				return material->albedoTex;
			}));
			draw.material = world.Get<MaterialInstanceComponent>(entity).asset;
			if (binding.grass)
			{
				// The native tile material (ScriptedSceneLayer): blades come from the pooled tile, not a mesh or custom shader
				const auto& grass = world.Get<GrassComponent>(entity);
				draw.grassTile = binding.grassTile;
				draw.grassBlades = binding.grassBlades;
				draw.grassBounds = binding.grassBounds;
				draw.material.templateDesc = MaterialAsset{}.templateDesc;
				draw.material.distanceFade = {};
				draw.material.grass = true;
				draw.material.grassWindStrength = grass.windStrength;
				draw.material.grassParams = MeshGen::GrassTileMaterialParams(grass);
				draw.material.modulateVertexColor = true;
				draw.material.doubleSided = true;
				draw.material.foliage = true;
				draw.material.alphaBlend = false;
				draw.material.alphaMask = false;
				draw.material.additiveBlend = false;
			}
			const auto uri = draw.material.templateDesc.shaderVfsPath;
			draw.proceduralKind = uri == "shaders://plasma.spv" ? 1 : uri == "shaders://molten.spv" ? 2 : 0;
			if (const auto* effect = binding.grass ? nullptr : world.TryGet<EffectRefComponent>(entity))
			{
				if (effect->name == "plasma")
				{
					draw.proceduralKind = 1;
				}
				else if (effect->name == "molten")
				{
					draw.proceduralKind = 2;
				}
				else
				{
					AE_UNEXPECTED(AetherError::Asset("WEB_EFFECT_UNSUPPORTED: " + effect->name));
				}
			}
			if (draw.proceduralKind == 2)
			{
				draw.effectTint = glm::vec4(1.0f, 0.35f, 0.05f, 1.0f);
			}
			if (const auto* effect = world.TryGet<EffectParamsComponent>(entity))
			{
				draw.effectTint = effect->params.tint;
				draw.effectParams = glm::vec4(effect->params.speed, effect->params.scale, effect->params.intensity, 0.0f);
			}
			AE_TRY(shader, ResolveShader(draw.material.templateDesc.shaderVfsPath));
			draw.customShaderSlot = *shader;
			if (mainView && !binding.grass && draw.material.objectLit && !draw.material.alphaBlend)
			{
				const auto* hierarchy = world.TryGet<HierarchyComponent>(entity);
				const auto actor = hierarchy && hierarchy->parent.IsValid() ? hierarchy->parent : entity;
				blobs.push_back({actor.id, TransformEffectBoundingSphere(binding.localSphere, draw.world), draw.material.character});
			}
			const std::array<TextureHandle, 5> handles{draw.material.albedoTex, draw.material.normalTex, draw.material.metallicRoughnessTex, draw.material.occlusionTex, draw.material.emissiveTex};
			for (unsigned i = 0; i < handles.size(); ++i)
			{
				if (handles[i].IsValid())
				{
					draw.textures[i] = m_textures.ResolveSlot(handles[i]);
				}
			}
			if (binding.model && binding.skin >= 0)
			{
				const auto* skin = world.TryGet<SkinnedMeshComponent>(entity);
				AE_TRY(poseIndex, poseCache.FindOrEvaluate(binding.model->data, skin));
				draw.skinMatrices = poseCache.GetPose(*poseIndex).skins[binding.skin];
			}
			for (auto& target: packet.renderTextures)
			{
				if (ecs::CameraIncludesEntity(world, target.root, entity)) { target.render3D.meshes.push_back(draw); }
			}
			if (mainView) { packet.render3D.meshes.push_back(std::move(draw)); }
		}
		packet.hasSceneDraws = packet.hasSceneDraws || !packet.render3D.meshes.empty();
		packet.blobCharacterCount = static_cast<std::uint32_t>(ExtractBlobShadows(blobs, glm::vec3(packet.cameraWorldPos), 64, packet.blobShadows));
		return {};
	}

	Expected<std::vector<glm::mat4>> WebModels::Catalog::SampleNodeWorld(Entity animator, const SkinnedMeshComponent& state) const
	{
		const auto* model = m_owner.FindModel(animator);
		if (!model)
		{
			AE_UNEXPECTED(AetherError::Asset("Animation model is not ready"));
		}
		AE_TRY(pose, assets::EvaluateAnimationStatePose(model->data, state));
		return std::move(pose->nodeWorld);
	}

	std::uint32_t WebModels::Catalog::NodeCount(Entity animator) const
	{
		const auto* model = m_owner.FindModel(animator);
		return model ? static_cast<std::uint32_t>(model->data.nodes.size()) : 0;
	}

	WebModels::Model* WebModels::FindModel(Entity entity) const
	{
		const auto found = m_models_by_entity.find(entity.id);
		return found == m_models_by_entity.end() ? nullptr : found->second;
	}

	std::uint32_t WebModels::Catalog::ClipCount(Entity animator) const
	{
		const auto* model = m_owner.FindModel(animator);
		return model ? static_cast<std::uint32_t>(model->data.animations.size()) : 0u;
	}

	std::string_view WebModels::Catalog::ClipName(Entity animator, std::uint32_t index) const
	{
		const auto* model = m_owner.FindModel(animator);
		return model && index < model->data.animations.size() ? std::string_view(model->data.animations[index].name) : std::string_view{};
	}

	float WebModels::Catalog::ClipDuration(Entity animator, std::uint32_t index) const
	{
		const auto* model = m_owner.FindModel(animator);
		return model && index < model->clipDurations.size() ? model->clipDurations[index] : 0.0f;
	}

	std::optional<std::uint32_t> WebModels::Catalog::FindNode(Entity animator, std::string_view target) const
	{
		const auto* model = m_owner.FindModel(animator);
		if (!model) { return {}; }
		const auto equals = [](std::string_view a, std::string_view b) {
			return std::ranges::equal(a, b, [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
		};
		std::optional<std::uint32_t> localMatch;
		for (std::size_t i = 0; i < model->data.nodes.size(); ++i)
		{
			const std::string_view name = model->data.nodes[i].name;
			if (equals(name, target)) { return static_cast<std::uint32_t>(i); }
			const auto separator = name.find_last_of("_:");
			if (!localMatch && equals(separator == name.npos ? name : name.substr(separator + 1), target))
			{
				localMatch = static_cast<std::uint32_t>(i);
			}
		}
		return localMatch;
	}

	void WebModels::Catalog::Remap(Entity animator, assets::GltfAnimation& animation) const
	{
		const auto* model = m_owner.FindModel(animator);
		if (!model || model->data.skins.empty()) return;
		std::vector<std::string> names;
		std::vector<std::int32_t> parents;
		std::vector<glm::mat4> locals;
		for (const auto& node: model->data.nodes)
		{
			names.push_back(node.name);
			parents.push_back(node.parentIndex);
			locals.push_back(node.hasMatrix ? node.matrix : glm::translate(glm::mat4{1}, node.translation) * glm::mat4_cast(node.rotation) * glm::scale(glm::mat4{1}, node.scale));
		}
		assets::RemapExternalAnimation(animation, model->data.skins[0].joints, [model](std::uint32_t node) -> std::string_view {
			return node < model->data.nodes.size() ? std::string_view(model->data.nodes[node].name) : std::string_view{};
		}, assets::HumanoidRig(names, parents, locals));
	}

	void WebModels::Catalog::Compile(World& world, Entity entity) const
	{
		const auto compile = [&](Entity target) {
			auto* skin = world.TryGet<SkinnedMeshComponent>(target);
			auto* model = m_owner.FindModel(target);
			if (!skin || skin->pendingExternalAnims.empty() || !model || model->data.nodes.empty()) return;
			for (auto& animation : skin->pendingExternalAnims)
			{
				std::erase_if(animation.channels, [&](const auto& channel) {
					return channel.nodeIndex >= model->data.nodes.size() || (animation.rootLocked && !channel.inPlace && channel.path == assets::GltfAnimationPath::Translation && model->data.nodes[channel.nodeIndex].parentIndex == 0);
				});
				float duration = 0.0f;
				for (const auto& channel: animation.channels)
				{
					if (!channel.times.empty())
					{
						duration = std::max(duration, channel.times.back());
					}
				}
				model->clipDurations.push_back(duration);
				model->data.animations.push_back(std::move(animation));
			}
			skin->pendingExternalAnims.clear();
		};
		compile(entity);
		if (const auto* hierarchy = world.TryGet<HierarchyComponent>(entity))
			for (const auto child : hierarchy->children) compile(child);
	}

	bool WebModels::ClipDurations(World& world, Entity entity, const SkinnedMeshComponent& skin, float& clip, float& fade) const
	{
		for (const auto& binding: m_bindings)
		{
			if (binding.entity.id != entity.id)
			{
				continue;
			}
			if (!binding.model || m_catalog.ClipCount(entity) == 0) return false;
			clip = m_catalog.ClipDuration(entity, skin.clipIndex);
			fade = m_catalog.ClipDuration(entity, skin.fadeClipIndex);
			return true;
		}
		(void) world;
		return false;
	}


	std::uint32_t WebModels::TakeSlot()
	{
		m_graphics.CollectRetiredMeshes(m_free_grass_slots);
		if (m_free_grass_slots.empty()) { return m_next_slot < 1024 ? m_next_slot++ : m_next_virtual_slot++; }
		const auto slot = m_free_grass_slots.back();
		m_free_grass_slots.pop_back();
		return slot;
	}

	Expected<void> WebModels::FlushUploads()
	{
		if (m_graphics.MeshRetirementPending()) { return {}; }
		m_graphics.CollectRetiredMeshes(m_free_grass_slots);
		const auto virtualCount = std::count_if(m_pending_uploads.begin(), m_pending_uploads.end(), [](const auto& pending) { return pending.slot >= 1024; });
		if (static_cast<std::size_t>(virtualCount) > m_free_grass_slots.size()) { return {}; }
		for (auto& pending: m_pending_uploads)
		{
			if (pending.slot < 1024) { continue; }
			const auto oldSlot = pending.slot;
			pending.slot = TakeSlot();
			for (auto& binding: m_bindings) { if (binding.slot == oldSlot) { binding.slot = pending.slot; } }
			for (auto& [name, slot]: m_primitives) { if (slot == oldSlot) { slot = pending.slot; } }
			for (auto& [name, model]: m_models)
			{
				for (auto& slot: model.slots) { if (slot == oldSlot) { slot = pending.slot; } }
			}
		}
		std::size_t completed = 0;
		for (; completed < m_pending_uploads.size(); ++completed)
		{
			const auto& pending = m_pending_uploads[completed];
			if (pending.model)
			{
				const auto& model = m_models.at(pending.source);
				const auto& primitive = model.data.primitives[pending.primitive];
				if (!m_graphics.UploadMesh(pending.slot, primitive.vertices, primitive.indices, m_budget, pending.streamed))
				{
					if (m_graphics.MeshUploadError() == "Streaming GPU budget exceeded" || m_graphics.MeshUploadError() == "Streaming CPU budget exceeded")
					{
						m_budget_blocked = true;
						m_pending_uploads.erase(m_pending_uploads.begin(), m_pending_uploads.begin() + completed);
						return {};
					}
					AE_UNEXPECTED(AetherError::Asset("Browser model upload failed: " + pending.source + ": " + m_graphics.MeshUploadError()));
				}
			}
			else
			{
				const auto mesh = GeneratePrimitiveMesh(*scene::detail::PrimitiveFromName(pending.source));
				if (!mesh || !m_graphics.UploadMesh(pending.slot, mesh->vertices, mesh->indices, m_budget, pending.streamed))
				{
					if (mesh && pending.streamed && (m_graphics.MeshUploadError() == "Streaming GPU budget exceeded" || m_graphics.MeshUploadError() == "Streaming CPU budget exceeded"))
					{
						m_budget_blocked = true;
						m_pending_uploads.erase(m_pending_uploads.begin(), m_pending_uploads.begin() + completed);
						return {};
					}
					AE_UNEXPECTED(AetherError::Asset("Browser primitive upload failed: " + pending.source + ": " + m_graphics.MeshUploadError()));
				}
			}
		}
		m_budget_blocked = false;
		m_pending_uploads.clear();
		return {};
	}
	void WebModels::RetireGrass(std::vector<std::uint32_t> slots)
	{
		if (slots.empty()) { return; }
		m_graphics.RetireMeshes(std::move(slots));
	}

	void WebModels::ReleaseUnused(World& world)
	{
		std::erase_if(m_bindings, [this, &world](const auto& binding) {
			if (world.GetRegistry().valid(World::ToEntt(binding.entity))) { return false; }
			m_models_by_entity.erase(binding.entity.id);
			return true;
		});
		std::vector<std::uint32_t> retired;
		auto releaseSlots = [&](const std::vector<std::uint32_t>& slots)
		{
			for (const auto slot: slots)
			{
				const auto pending = std::find_if(m_pending_uploads.begin(), m_pending_uploads.end(),
				        [slot](const auto& upload) { return upload.slot == slot; });
				if (pending != m_pending_uploads.end())
				{
					if (slot < 1024) m_free_grass_slots.push_back(slot);
					m_pending_uploads.erase(pending);
				}
				else
					retired.push_back(slot);
			}
		};
		for (auto it = m_models.begin(); it != m_models.end();)
		{
			const auto* model = &it->second;
			if (std::any_of(m_bindings.begin(), m_bindings.end(), [model](const auto& binding) { return binding.model == model; }))
			{
				++it;
				continue;
			}
			releaseSlots(it->second.slots);
			if (m_budget && it->second.cpuCharge) m_budget->Release(streaming::MemoryClass::CpuResident, it->second.cpuCharge);
			it = m_models.erase(it);
		}
		for (auto it = m_primitives.begin(); it != m_primitives.end();)
		{
			const auto slot = it->second;
			if (std::any_of(m_bindings.begin(), m_bindings.end(), [slot](const auto& binding) { return binding.slot == slot; }))
			{
				++it;
				continue;
			}
			releaseSlots({slot});
			it = m_primitives.erase(it);
		}
		for (auto it = m_texture_cache.begin(); it != m_texture_cache.end();)
		{
			const auto handle = it->second;
			bool used = false;
			const auto materials = world.GetRegistry().view<MaterialInstanceComponent>();
			for (const auto entity: materials)
			{
				const auto& asset = materials.get<MaterialInstanceComponent>(entity).asset;
				if (asset.albedoTex == handle || asset.normalTex == handle || asset.metallicRoughnessTex == handle ||
				        asset.occlusionTex == handle || asset.emissiveTex == handle)
				{
					used = true;
					break;
				}
			}
			if (used)
			{
				++it;
				continue;
			}
			m_textures.Release(handle);
			it = m_texture_cache.erase(it);
		}
		RetireGrass(std::move(retired));
	}

	void WebModels::ClearEntities()
	{
		m_bindings.clear();
		m_models_by_entity.clear();
		m_initial_ready = false;
		m_streaming_pending = false;
		std::vector<std::uint32_t> slots;
		std::set<std::uint32_t> pendingSlots;
		for (const auto& pending: m_pending_uploads)
		{
			pendingSlots.insert(pending.slot);
			if (pending.slot < 1024) { m_free_grass_slots.push_back(pending.slot); }
		}
		m_pending_uploads.clear();
		m_budget_blocked = false;
		for (const auto& [path, model]: m_models)
		{
			for (const auto slot: model.slots)
			{
				if (!pendingSlots.contains(slot)) { slots.push_back(slot); }
			}
		}
		for (const auto& [name, slot]: m_primitives)
		{
			if (!pendingSlots.contains(slot)) { slots.push_back(slot); }
		}
		if (m_budget)
			for (const auto& [path, model]: m_models)
				if (model.cpuCharge) m_budget->Release(streaming::MemoryClass::CpuResident, model.cpuCharge);
		m_models.clear();
		m_primitives.clear();
		std::vector<std::uint32_t> tiles;
		for (const auto& [key, resident]: m_grass)
		{
			for (const auto& [tile, data]: resident.tiles)
			{
				if (data.slot != UINT32_MAX) { tiles.push_back(data.slot); }
			}
		}
		m_grass.clear();
		m_graphics.RetireGrassTiles(tiles);
		m_graphics.ReleaseGrassPool();
		RetireGrass(std::move(slots));
	}
} // namespace aether::app::web
