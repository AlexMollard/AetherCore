#include <cmath>
#include "scene/SceneSerializer.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>

#include <entt/entt.hpp>

#include "assets/AssetDatabase.hpp"
#include "assets/AssetManager.hpp"
#include "assets/AssetTypes.hpp"
#include "material/EffectManager.hpp"
#include "material/EffectParamBuffer.hpp"
#include "material/MaterialRegistry.hpp"
#include "material/MaterialSystem.hpp"
#include "material/TextureRegistry.hpp"
#include "mesh/Mesh.hpp"
#include "mesh/PrimitiveMeshes.hpp"
#include "physics/PhysicsSystem.hpp"
#include "rendering/Renderer.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/TagSlots.hpp"
#include "scene/TransformEdit.hpp"
#include "scene/TransformUtils.hpp"
#include "scene/World.hpp"
#include "scene/reflection/Reflection.hpp"
#include "scripting/SceneContext.hpp"
#include "ui/UiComponents.hpp"
#include "io/FileSystem.hpp"
#include "io/FileUtil.hpp"
#include "utils/EngineSettings.hpp"
#include "utils/Logger.hpp"
#include "utils/ServiceContainer.hpp"

#include "scene/SceneComponentSerde.hpp"
#include "scene/SceneSerializerDetail.hpp"

namespace aether::app::scene
{
	using namespace detail;

	namespace
	{
		void AppendCaptureOrder(World& world, Entity entity, std::vector<Entity>& order, std::unordered_set<std::uint32_t>& seen)
		{
			if (!entity.IsValid() || seen.contains(entity.id) || !world.GetRegistry().valid(World::ToEntt(entity)) || ecs::HasSceneTransientAncestor(world, entity))
			{
				return;
			}

			seen.insert(entity.id);
			order.push_back(entity);
			if (const auto* h = world.TryGet<HierarchyComponent>(entity))
			{
				for (const Entity child: h->children)
				{
					AppendCaptureOrder(world, child, order, seen);
				}
			}
		}

		void AppendEntityRecords(SceneDescription& scene, World& world, const std::vector<Entity>& order, const std::unordered_map<std::uint32_t, int>& indexOf, const MaterialRegistry& materials, const TextureRegistry& textures)
		{
			scene.entities.reserve(scene.entities.size() + order.size());
			for (const Entity e: order)
			{
				EntityRecord rec;
				rec.entityId = e.id;
				// A prefab-linked entity keeps the guid of the prefab entity it came from, so
				// re-saving a prefab (Apply to Prefab) preserves entity identity. Without this
				// every apply re-keys the prefab's guids from scratch and every OTHER instance's
				// overrides - which route by guid - are silently orphaned.
				if (const auto* prefabLink = world.TryGet<PrefabLinkComponent>(e))
				{
					rec.guid = prefabLink->prefabGuid;
				}
				if (const auto* nc = world.TryGet<NameComponent>(e))
				{
					rec.name = nc->name;
				}
				ForEachTag(
				        [&](const std::string& tagName, std::uint32_t tagId)
				        {
					        if (TagHas(&world, e.id, tagId))
					        {
						        rec.tags.push_back(tagName);
					        }
				        });
				rec.disabled = world.Has<DisabledComponent>(e);
				// Sprite Renderer / Sprite Animator / Mesh Renderer capture through the
				// serde table (below).
				if (const auto* tc = world.TryGet<TransformComponent>(e))
				{
					rec.hasTransform = true;
					DecomposeTRS(tc->localToWorld, rec.position, rec.eulerDeg, rec.scale);
				}
				if (const auto* h = world.TryGet<HierarchyComponent>(e); h != nullptr && h->parent.IsValid())
				{
					const auto it = indexOf.find(h->parent.id);
					rec.parentIndex = it != indexOf.end() ? it->second : -1;
				}
				// Components with custom serialization (asset resolution, cross-entity refs,
				// merged records) capture through the serde table, each registered next to
				// its component instead of inlined here.
				SceneCaptureContext capCtx{world, e, materials, textures, indexOf, rec};
				RunCaptureSerdes(capCtx);
				// Pure data-only components, captured generically from the reflection
				// registry (every ComponentType flagged genericSerialize). Only reflected
				// (authored) fields are stored, so runtime state - baseCaptured/time/base
				// etc. - is naturally left out and resurrected as defaults on apply (what
				// the old per-type "clean" did).
				for (const reflect::ComponentType& ct: reflect::ComponentTypes())
				{
					if (!ct.genericSerialize)
					{
						continue;
					}
					const void* comp = ct.tryGetRawConst(world, e);
					if (comp == nullptr)
					{
						continue;
					}
					GenericComponent generic;
					generic.type = ct.name;
					generic.fields.reserve(ct.fields.size());
					for (const reflect::FieldDesc& field: ct.fields)
					{
						generic.fields.emplace_back(field.name, field.get(comp));
					}
					rec.reflected.push_back(std::move(generic));
				}
				// Point/Spot lights, Day Night, Tile Map, Orbit Camera and Particle Emitter
				// are pure reflected data - captured generically in the rec.reflected loop
				// above. Camera and Scripts capture through the serde table (below).
				CanonicalizeAnimatedSpriteFrame(rec);
				scene.entities.push_back(std::move(rec));
			}

			std::unordered_set<std::string> seenAssetIds;
			const auto addManifest = [&](const AssetSource& src)
			{
				const std::string idHex = ComputeAssetId(src).ToHex();
				if (!seenAssetIds.insert(idHex).second)
				{
					return;
				}
				scene.assetManifest.push_back(AssetManifestEntry{.id = idHex, .type = (src.type == AssetType::Mesh ? "mesh" : "texture"), .path = src.path, .subIndex = src.subIndex, .builtin = src.builtin});
			};
			for (const EntityRecord& rec: scene.entities)
			{
				if (rec.mesh)
				{
					addManifest(rec.mesh->kind == MeshSourceComponent::Kind::Primitive ? MakePrimitiveMeshSource(rec.mesh->path) : MakeModelMeshSource(rec.mesh->path, static_cast<int>(rec.mesh->primitiveIndex)));
				}
				if (rec.material)
				{
					for (const std::string& p: {rec.material->albedoPath, rec.material->normalPath, rec.material->metallicRoughnessPath, rec.material->occlusionPath, rec.material->emissivePath})
					{
						if (!p.empty())
						{
							addManifest(MakeTextureSource(p));
						}
					}
				}
				if (rec.uiImage && !rec.uiImage->texturePath.empty())
				{
					addManifest(MakeTextureSource(rec.uiImage->texturePath));
				}
			}
		}

		// BFS collect an entity and all its descendants.
		std::vector<Entity> CollectSubtree(World& world, Entity root)
		{
			std::vector<Entity> out;
			out.push_back(root);
			for (std::size_t i = 0; i < out.size(); ++i)
			{
				if (const auto* h = world.TryGet<HierarchyComponent>(out[i]))
				{
					out.insert(out.end(), h->children.begin(), h->children.end());
				}
			}
			return out;
		}

		// Serialize one entity record to a normalized string for content comparison:
		// id/parent are structural (differ between a live instance and the prefab), so
		// they are zeroed - only the component data participates in the diff.
		// Canonicalize a record's transform through a compose/decompose round-trip so a
		// parsed prefab value and a live decomposed value compare equal - no "-0.0 vs
		// 0.0" or float-precision noise creating a spurious per-field override.
		void CanonicalizeRecordTransform(EntityRecord& rec)
		{
			if (!rec.hasTransform)
			{
				return;
			}
			DecomposeTRS(ComposeTransform(rec.position, rec.eulerDeg, rec.scale), rec.position, rec.eulerDeg, rec.scale);
			const auto snap = [](glm::vec3& v)
			{
				for (int i = 0; i < 3; ++i)
				{
					if (std::abs(v[i]) < 1e-5f)
					{
						v[i] = 0.0f;
					}
				}
			};
			snap(rec.position);
			snap(rec.eulerDeg);
			snap(rec.scale);
		}

		// Two world transforms equal up to float noise: basis columns within 1e-4, translation
		// within 1 mm (float32 resolves ~0.03 mm at the few hundred metres a level spans, so a
		// millimetre is far above noise and far below any deliberate edit).
		bool TransformsMatch(const glm::mat4& a, const glm::mat4& b)
		{
			for (int c = 0; c < 3; ++c)
			{
				if (glm::any(glm::greaterThan(glm::abs(glm::vec3(a[c]) - glm::vec3(b[c])), glm::vec3(1e-4f))))
				{
					return false;
				}
			}
			const glm::vec3 ta(a[3]);
			const glm::vec3 tb(b[3]);
			return glm::length(ta - tb) <= 1e-3f;
		}

		// Diff a live prefab-instance subtree against its prefab, one entity at a time
		// (mapped by PrefabLink.prefabGuid = the prefab entity index). Any entity whose
		// captured content differs becomes a whole-entity override.
		// Diff a live prefab instance against its prefab, producing: field overrides
		// (changed prefab entities), removedGuids (prefab entities deleted here), and
		// addedEntities (entities added beyond the prefab - self-contained subtrees,
		// roots re-parented to the instance root on load).
		void ComputePrefabDelta(World& world, Entity root, const std::string& prefabPath, const MaterialRegistry& materials, const TextureRegistry& textures,
		        std::vector<PrefabEntityOverride>& overrides, std::vector<std::uint64_t>& removedGuids, std::vector<EntityRecord>& addedEntities)
		{
			const std::optional<SceneDescription> prefab = ReadPrefabFile(prefabPath);
			if (!prefab)
			{
				return;
			}
			// Map each prefab entity by its stable guid so live entities route to their
			// source by guid (PrefabLink.prefabGuid), never by index.
			std::unordered_map<std::uint64_t, const EntityRecord*> prefabByGuid;
			std::unordered_map<std::uint64_t, int> prefabIndexByGuid;
			for (std::size_t i = 0; i < prefab->entities.size(); ++i)
			{
				prefabByGuid[EffectiveGuid(prefab->entities[i], i)] = &prefab->entities[i];
				prefabIndexByGuid[EffectiveGuid(prefab->entities[i], i)] = static_cast<int>(i);
			}
			// Records are world-space (see the scene format invariant), so a child's
			// captured transform moves whenever the INSTANCE ROOT moves - it no longer
			// matches the prefab's own world pose, and diffing the two directly wrote a
			// position/euler/scale override for every child of every instance the user
			// ever dragged. Those overrides then pinned the children: a later edit to the
			// prefab's child transforms could never reach a placed instance again.
			//
			// Compare against where the prefab WOULD put the child given this instance's
			// current root instead: expected = liveRoot * inverse(prefabRoot) * prefChild.
			// Only a genuine local edit differs, and what gets persisted is still the
			// live world transform, so the on-disk format and the apply path are unchanged.
			const auto* rootLink = world.TryGet<PrefabLinkComponent>(root);
			const auto rootIt = rootLink != nullptr ? prefabByGuid.find(rootLink->prefabGuid) : prefabByGuid.end();
			const auto* rootTransform = world.TryGet<TransformComponent>(root);
			std::optional<glm::mat4> prefabToInstance;
			if (rootIt != prefabByGuid.end() && rootTransform != nullptr && rootIt->second->hasTransform)
			{
				const glm::mat4 prefabRoot = ComposeTransform(rootIt->second->position, rootIt->second->eulerDeg, rootIt->second->scale);
				prefabToInstance = rootTransform->localToWorld * glm::inverse(prefabRoot);
			}
			const std::vector<Entity> subtree = CollectSubtree(world, root);
			// Script Entity refs between entities of this instance are captured as the TARGET's
			// index in the prefab (by guid), which is exactly how the prefab file stores them - so
			// an untouched intra-prefab ref never reads as an override, and apply resolves an
			// overridden one against the instance's own prefab-ordered entities.
			std::unordered_map<std::uint32_t, int> prefabIndexOf;
			for (const Entity e: subtree)
			{
				if (const auto* link = world.TryGet<PrefabLinkComponent>(e))
				{
					if (const auto it = prefabIndexByGuid.find(link->prefabGuid); it != prefabIndexByGuid.end())
					{
						prefabIndexOf[e.id] = it->second;
					}
				}
			}
			std::unordered_set<std::uint64_t> presentGuids;
			for (const Entity e: subtree)
			{
				const auto* link = world.TryGet<PrefabLinkComponent>(e);
				const auto pit = link != nullptr ? prefabByGuid.find(link->prefabGuid) : prefabByGuid.end();
				if (link != nullptr && pit != prefabByGuid.end())
				{
					// A prefab entity is present (so it is never counted as "removed").
					// This includes the instance root, which links to the prefab's own
					// root entity.
					presentGuids.insert(link->prefabGuid);
					// Record only the changed top-level keys (field-level override), so
					// keys we do not touch - including ones the prefab changes later -
					// keep tracking the prefab.
					SceneDescription oneCap;
					AppendEntityRecords(oneCap, world, {e}, prefabIndexOf, materials, textures);
					if (!oneCap.entities.empty())
					{
						EntityRecord liveC = std::move(oneCap.entities[0]);
						EntityRecord prefC = *pit->second;
						if (e == root)
						{
							// The root's transform and name ARE the instance record's own
							// fields, so only its other keys (scripts, tags, components) can
							// be a per-entity override.
							liveC.hasTransform = prefC.hasTransform;
							liveC.position = prefC.position;
							liveC.eulerDeg = prefC.eulerDeg;
							liveC.scale = prefC.scale;
							liveC.name = prefC.name;
						}
						else if (prefabToInstance && prefC.hasTransform)
						{
							// Lift the prefab's child pose into this instance's frame, so
							// only a local edit reads as a difference.
							const glm::mat4 expected = *prefabToInstance * ComposeTransform(prefC.position, prefC.eulerDeg, prefC.scale);
							DecomposeTRS(expected, prefC.position, prefC.eulerDeg, prefC.scale);
							// Composing the instance pose with the prefab's child pose (and a
							// load's own compose/decompose) leaves float noise in the last digits
							// - e.g. scale 0.99999976 under a yawed root. Noise is not an edit, so
							// a child still within tolerance of where the prefab puts it is not
							// an override: compare the matrices, not the decomposed floats.
							if (liveC.hasTransform && TransformsMatch(ComposeTransform(liveC.position, liveC.eulerDeg, liveC.scale), expected))
							{
								liveC.position = prefC.position;
								liveC.eulerDeg = prefC.eulerDeg;
								liveC.scale = prefC.scale;
							}
						}
						// Loading fills in the key for a prefab saved before keys existed; that is not an edit.
						if (liveC.mesh && prefC.mesh && prefC.mesh->primitiveKey.empty() && liveC.mesh->path == prefC.mesh->path && liveC.mesh->primitiveIndex == prefC.mesh->primitiveIndex)
						{
							liveC.mesh->primitiveKey.clear();
						}
						CanonicalizeRecordTransform(liveC);
						CanonicalizeRecordTransform(prefC);
						std::string partial = ComputePrefabOverrideToml(liveC, prefC);
						if (!partial.empty())
						{
							overrides.push_back(PrefabEntityOverride{.guid = link->prefabGuid, .partialToml = std::move(partial)});
						}
					}
					continue;
				}
				// Added entity: capture it (and its subtree) only if it is an added ROOT
				// - its parent is a prefab entity or the instance root, not another added
				// entity (which would capture it as part of that subtree already).
				Entity parent{};
				if (const auto* h = world.TryGet<HierarchyComponent>(e))
				{
					parent = h->parent;
				}
				const bool parentIsPrefab = parent.IsValid() && world.Has<PrefabLinkComponent>(parent);
				if (parent == root || parentIsPrefab)
				{
					SceneDescription addCap = CaptureSubtrees(world, {e}, materials, textures);
					const int base = static_cast<int>(addedEntities.size());
					for (EntityRecord& r: addCap.entities)
					{
						if (r.parentIndex >= 0)
						{
							r.parentIndex += base; // rebase into the merged addedEntities vector
						}
						addedEntities.push_back(std::move(r));
					}
				}
			}
			for (const auto& [guid, rec]: prefabByGuid)
			{
				if (!presentGuids.contains(guid))
				{
					removedGuids.push_back(guid);
				}
			}
		}

		class SceneValuesOnly
		{
		public:
			explicit SceneValuesOnly(World& world)
			    : m_shown(world.GetRegistry().ctx().find<ShownOverScene>())
			{
				if (m_shown != nullptr && m_shown->captures++ == 0)
				{
					m_shown->swap(true);
				}
			}
			~SceneValuesOnly()
			{
				if (m_shown != nullptr && --m_shown->captures == 0)
				{
					m_shown->swap(false);
				}
			}
			SceneValuesOnly(const SceneValuesOnly&) = delete;
			SceneValuesOnly& operator=(const SceneValuesOnly&) = delete;

		private:
			ShownOverScene* m_shown;
		};
	} // namespace

	void CanonicalizeAnimatedSpriteFrame(EntityRecord& record)
	{
		if (record.spriteAnimator.has_value() && record.sprite.has_value())
		{
			// The animation system re-applies the real frame every update (before the
			// next render), so these placeholders are never actually shown.
			record.sprite->spriteId = {};
			record.sprite->uvRect = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
			record.sprite->pixelSize = glm::vec2(0.0f);
			record.sprite->pivot = glm::vec2(0.0f);
		}
	}

	SceneDescription CaptureScene(World& world, const MaterialRegistry& materials, const TextureRegistry& textures, const Renderer* renderer)
	{
		const SceneValuesOnly sceneValues(world);
		SceneDescription scene;
		scene.kind = world.GetSceneKind();
		scene.features = world.GetSceneFeatures();
		auto& reg = world.GetRegistry();

		// Punctual lights are entities now (LightComponents.hpp) and serialize
		// separately. The directional sun + sky environment is 3D-only: 2D scenes are
		// unlit (the camera owns the clear colour), so capturing it there just writes a
		// runtime-derived block whose normalized sun_direction drifts and produces
		// false-positive diffs on every save. Skip it for 2D scenes entirely.
		if (renderer != nullptr && scene.kind != SceneKind::Scene2D)
		{
			EnvironmentRecord env;
			env.ambient = renderer->GetAmbientLight();
			env.sunDirection = renderer->GetDirectionalLightDirection();
			env.sunIntensity = renderer->GetDirectionalLightIntensity();
			env.sunColor = renderer->GetSunColor();
			env.skyHorizon = renderer->GetSkyHorizonColor();
			env.skyZenith = renderer->GetSkyZenithColor();
			env.skyVoid = renderer->GetSkyVoidColor();
			env.cloudCoverage = renderer->GetCloudCoverage();
			env.cloudSpeed = renderer->GetCloudSpeed();
			env.objectAmbient = glm::vec3(renderer->GetObjectAmbientVector());
			env.objectLight0Direction = glm::vec3(renderer->GetObjectLight0DirectionVector());
			env.objectLight0Color = glm::vec3(renderer->GetObjectLight0ColorVector());
			env.objectLight1Direction = glm::vec3(renderer->GetObjectLight1DirectionVector());
			env.objectLight1Color = glm::vec3(renderer->GetObjectLight1ColorVector());
			// The renderer normalizes directions (and clamps colours), so a loaded-then-saved
			// scene would rewrite its authored values every save. Where the live value is still
			// what the scene file set, keep the file's own spelling.
			if (const auto* applied = reg.ctx().find<AppliedEnvironment>())
			{
				const auto keep = [](glm::vec3& live, glm::vec3 authored, bool direction)
				{
					const glm::vec3 expected = direction && glm::dot(authored, authored) > 0.0f ? glm::normalize(authored) : authored;
					if (glm::all(glm::lessThan(glm::abs(live - expected), glm::vec3(1e-5f))))
					{
						live = authored;
					}
				};
				const EnvironmentRecord& a = applied->environment;
				keep(env.ambient, a.ambient, false);
				keep(env.sunDirection, a.sunDirection, true);
				keep(env.sunColor, a.sunColor, false);
				keep(env.skyHorizon, a.skyHorizon, false);
				keep(env.skyZenith, a.skyZenith, false);
				keep(env.skyVoid, a.skyVoid, false);
				keep(env.objectAmbient, a.objectAmbient, false);
				keep(env.objectLight0Direction, a.objectLight0Direction, true);
				keep(env.objectLight0Color, a.objectLight0Color, false);
				keep(env.objectLight1Direction, a.objectLight1Direction, true);
				keep(env.objectLight1Color, a.objectLight1Color, false);
			}
			scene.environment = env;
		}

		// - excluded so boot auto-generation and Play snapshots never duplicate
		std::vector<Entity> order;
		std::unordered_set<std::uint32_t> seen;
		for (const Entity root: world.Roots())
		{
			AppendCaptureOrder(world, root, order, seen);
		}

		for (const auto handle: reg.storage<entt::entity>())
		{
			if (!reg.valid(handle))
			{
				continue;
			}
			const Entity e = World::FromEntt(handle);
			if (!e.IsValid() || ecs::HasSceneTransientAncestor(world, e))
			{
				continue;
			}
			const auto* h = world.TryGet<HierarchyComponent>(e);
			if (!seen.contains(e.id) && (!h || !h->parent.IsValid()))
			{
				AppendCaptureOrder(world, e, order, seen);
			}
		}

		std::unordered_map<std::uint32_t, int> indexOf;
		for (std::size_t i = 0; i < order.size(); ++i)
		{
			indexOf[order[i].id] = static_cast<int>(i);
		}

		AppendEntityRecords(scene, world, order, indexOf, materials, textures);

		// Stamp each top-level scene entity with a stable node id (reuse its existing one, or mint +
		// store one so it survives future saves). This lets the .toml reference parents by node id, so
		// hand-editing entity order/membership can't corrupt parenting. scene.entities is parallel to
		// `order` here (CaptureScene starts with an empty record list). Prefab/subtree captures go
		// through CaptureSubtrees and are intentionally left index-based.
		for (std::size_t i = 0; i < order.size() && i < scene.entities.size(); ++i)
		{
			const Entity e = order[i];
			if (const auto* node = world.TryGet<SceneNodeComponent>(e))
			{
				scene.entities[i].nodeId = node->id;
				scene.entities[i].sourceNodeId = node->sourceId;
			}
			else
			{
				const std::uint64_t id = GenerateSceneNodeId();
				scene.entities[i].nodeId = id;
				world.Emplace<SceneNodeComponent>(e, SceneNodeComponent{id});
			}
		}

		// Linked prefab instances: emit a reference (path + world transform +
		// overrides) for each instance root. Their expanded subtrees were tagged
		// SceneTransient, so they are already excluded from the flat records above.
		// Emitted in ascending (unsigned) root node-id order, not registry storage order,
		// so re-saving a scene never reshuffles its instances.
		std::vector<std::pair<std::uint64_t, Entity>> instanceRoots;
		for (const auto handle: reg.storage<entt::entity>())
		{
			if (!reg.valid(handle))
			{
				continue;
			}
			const Entity e = World::FromEntt(handle);
			const auto* inst = world.TryGet<PrefabInstanceComponent>(e);
			if (inst == nullptr || ecs::HasAncestorWith<IncludedFromComponent>(world, e))
			{
				continue; // included instances belong to their own scene (re-emitted as the include)
			}
			const auto* node = world.TryGet<SceneNodeComponent>(e);
			instanceRoots.emplace_back(node != nullptr ? node->id : 0, e);
		}
		std::stable_sort(instanceRoots.begin(), instanceRoots.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
		scene.prefabInstances.reserve(instanceRoots.size());
		for (const auto& [node, e]: instanceRoots)
		{
			scene.prefabInstances.push_back(CapturePrefabInstance(world, e, materials, textures));
		}
		if (const auto* includes = reg.ctx().find<ActiveSceneIncludes>())
		{
			scene.includes = includes->scenes;
		}
		if (const auto* regions = reg.ctx().find<ActiveStreamingRegions>())
		{
			scene.streamingRegions = regions->regions;
		}
		return scene;
	}

	SceneDescription CaptureSubtrees(World& world, const std::vector<Entity>& roots, const MaterialRegistry& materials, const TextureRegistry& textures)
	{
		const SceneValuesOnly sceneValues(world);
		SceneDescription desc;
		std::vector<Entity> order;
		for (const Entity root: roots)
		{
			const std::size_t start = order.size();
			order.push_back(root);
			for (std::size_t i = start; i < order.size(); ++i)
			{
				if (const auto* h = world.TryGet<HierarchyComponent>(order[i]))
				{
					order.insert(order.end(), h->children.begin(), h->children.end());
				}
			}
		}
		std::unordered_map<std::uint32_t, int> indexOf;
		for (std::size_t i = 0; i < order.size(); ++i)
		{
			indexOf[order[i].id] = static_cast<int>(i);
		}
		AppendEntityRecords(desc, world, order, indexOf, materials, textures);
		return desc;
	}

	PrefabInstanceRecord CapturePrefabInstance(World& world, Entity root, const MaterialRegistry& materials, const TextureRegistry& textures)
	{
		const SceneValuesOnly sceneValues(world);
		PrefabInstanceRecord rec;
		const auto* inst = world.TryGet<PrefabInstanceComponent>(root);
		if (inst == nullptr)
		{
			return rec;
		}
		rec.prefabPath = inst->prefabPath;
		ComputePrefabDelta(world, root, inst->prefabPath, materials, textures, rec.overrides, rec.removedGuids, rec.addedEntities);
		if (const auto* nc = world.TryGet<NameComponent>(root))
		{
			rec.name = nc->name;
		}
		if (const auto* node = world.TryGet<SceneNodeComponent>(root))
		{
			rec.node = node->id;
		}
		if (const auto* tc = world.TryGet<TransformComponent>(root))
		{
			DecomposeTRS(tc->localToWorld, rec.position, rec.eulerDeg, rec.scale);
		}
		return rec;
	}

	SceneDescription CapturePrefab(World& world, Entity root, const MaterialRegistry& materials, const TextureRegistry& textures)
	{
		SceneDescription prefab = CaptureSubtrees(world, {root}, materials, textures);
		if (const auto* nc = world.TryGet<NameComponent>(root))
		{
			prefab.name = nc->name;
		}
		// A prefab is placed into many scenes, so a reference to one scene's node (another
		// instance, a scene entity) cannot be part of it: those properties save as unset.
		for (EntityRecord& rec: prefab.entities)
		{
			for (ScriptRecord& script: rec.scripts)
			{
				script.nodeRefs.clear();
			}
		}
		return prefab;
	}
} // namespace aether::app::scene
