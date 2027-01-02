#include "debug/InspectorPanel.hpp"
#include "debug/EditorChrome.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "Color.hpp"
#include "assets/AssetDatabase.hpp"
#include "debug/MaterialAssetEditor.hpp"
#include "io/FileSystem.hpp"
#include "assets/AssetManager.hpp"
#include "assets/AssetTypes.hpp"
#include "debug/ComponentDrawers.hpp"
#include "debug/EditorShortcuts.hpp"
#include "debug/NotificationCards.hpp"
#include "debug/ReflectedComponentDrawer.hpp"
#include "editor/UndoStack.hpp"
#include "EditorDragDrop.hpp"
#include "Icons.hpp"
#include "debug/InspectorWidgets.hpp"
#include "SceneSelection.hpp"
#include "editor/ComponentCatalog.hpp"
#include "editor/EditorProjectContext.hpp"
#include "editor/ModelBake.hpp"
#include "editor/SelectionEdits.hpp"
#include "scripting/GameplayHost.hpp"
#include "systems/ScriptComponentSystem.hpp"
#include "material/EffectManager.hpp"
#include "utils/Logger.hpp"
#include "layers/AppLayer.hpp"
#include "material/MaterialAsset.hpp"
#include "ui/UiComponents.hpp"
#include "material/MaterialSystem.hpp"
#include "material/TextureRegistry.hpp"
#include "mesh/PrimitiveMeshes.hpp"
#include "physics/PhysicsComponents.hpp"
#include "scene/BehaviorComponents.hpp"
#include "scene/CameraComponents.hpp"
#include "scene/Components.hpp"
#include "scene/LightComponents.hpp"
#include "scene/Entity.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/ModelSpawn.hpp"
#include "scene/SceneSerializer.hpp"
#include "scene/TransformUtils.hpp"
#include "scene/World.hpp"
#include "scripting/SceneContext.hpp"
#include "utils/Profiler.hpp"

namespace aether::editor
{
	namespace
	{
		bool PaletteEntry(const char* label, const char* filter, bool alreadyPresent)
		{
			if (alreadyPresent)
			{
				return false;
			}
			if (filter[0] != '\0')
			{
				const std::string_view l(label);
				std::string lower(l);
				std::string needle(filter);
				for (auto& c: lower)
				{
					c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				}
				for (auto& c: needle)
				{
					c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				}
				if (!lower.contains(needle))
				{
					return false;
				}
			}
			return ImGui::MenuItem(label);
		}

		void ReleaseMaterialAssetTextures(AssetManager& assets, const MaterialAsset& material)
		{
			auto& textures = assets.GetTextureRegistry();
			for (const TextureHandle h: {material.albedoTex, material.normalTex, material.metallicRoughnessTex, material.occlusionTex, material.emissiveTex})
			{
				if (h.IsValid())
				{
					textures.Release(h);
				}
			}
		}

		bool AssignMaterialPreset(app::LayerContext& context, World& world, Entity entity, std::string_view path)
		{
			auto* assets = context.TryGet<AssetManager>();
			if (assets == nullptr)
			{
				return false;
			}
			auto loaded = assets->LoadMaterialPreset(path);
			if (!loaded)
			{
				return false;
			}
			const MaterialAsset material = loaded.value();
			MaterialSystem::AssignMaterial(world, entity, assets->GetMaterialRegistry(), assets->GetPipelineCache(), material);
			ReleaseMaterialAssetTextures(*assets, material);
			// Linked, not copied: MaterialLinkComponent is what lets a later edit to the asset
			// reach this entity. A fresh assignment clears any overrides the previous material
			// had accumulated, because they described fields of a different material.
			world.EmplaceOrReplace<MaterialLinkComponent>(entity, MaterialLinkComponent{.assetPath = std::string(path)});
			if (auto* db = context.TryGet<AssetDatabase>())
			{
				db->Register(MakeMaterialPresetSource(std::string(path)));
			}
			return true;
		}

		bool AssignTextureToEntity(app::LayerContext& context, World& world, Entity entity, std::string_view path)
		{
			auto* assets = context.TryGet<AssetManager>();
			if (assets == nullptr)
			{
				return false;
			}
			const TextureHandle texture = assets->GetTextureRegistry().Acquire(path);
			MaterialSystem::SetAlbedoTexture(world, entity, assets->GetMaterialRegistry(), assets->GetPipelineCache(), texture);
			if (texture.IsValid())
			{
				assets->GetTextureRegistry().Release(texture);
			}
			return true;
		}

		bool AssignModelAsset(app::LayerContext& context, World& world, Entity entity, const std::string& path)
		{
			auto* assets = context.TryGet<AssetManager>();
			auto* sceneCtx = context.TryGet<app::scripting::SceneContext>();
			if (assets == nullptr || sceneCtx == nullptr)
			{
				return false;
			}
			if (const auto* project = context.TryGet<app::EditorProjectContext>())
			{
				std::string bakeError;
				if (!editor::EnsureModelBaked(path, *project, bakeError))
				{
					AE_WARN(LogCategory::App, "Model import failed for '{}': {}", path, bakeError);
					return false;
				}
			}
			return app::scene::AssignModelToEntity(world, *assets, *sceneCtx, entity, path);
		}

		Entity InstantiatePrefabAsset(app::LayerContext& context, World& world, const std::string& name, Entity parent = {})
		{
			if (const auto prefab = app::scene::ReadPrefabFile(name))
			{
				// Linked instance (not a copy): edits to the prefab propagate.
				const Entity root = app::scene::InstantiatePrefabInstance(name, *prefab, world, app::scene::MakeApplySceneDeps(context.services), glm::mat4(1.0f));
				if (root.IsValid() && parent.IsValid())
				{
					ecs::SetParent(world, root, parent);
				}
				return root;
			}
			return {};
		}

		bool IsEntityAlive(const World& world, Entity entity)
		{
			return entity.IsValid() && world.GetRegistry().valid(World::ToEntt(entity));
		}

		// Drop a .slang onto a UI Effect entity to set its shader (by stem, e.g. "ui_ink").
		bool AssignShaderToEntity(World& world, Entity entity, const std::string& path)
		{
			auto* fx = world.TryGet<ui::UIEffect>(entity);
			if (fx == nullptr)
			{
				return false;
			}
			fx->shader = std::filesystem::path(path).stem().string();
			return true;
		}

		bool ApplyFilePayloadToEntity(app::LayerContext& context, World& world, SceneSelection& selection, Entity entity, const dragdrop::FilePayload& payload)
		{
			switch (payload.kind)
			{
				case dragdrop::FileKind::Shader:
					return AssignShaderToEntity(world, entity, payload.path);
				case dragdrop::FileKind::Model:
					if (AssignModelAsset(context, world, entity, payload.path))
					{
						selection.Select(entity);
						return true;
					}
					return false;
				case dragdrop::FileKind::Prefab:
				{
					const Entity root = InstantiatePrefabAsset(context, world, payload.path, entity);
					if (root.IsValid())
					{
						selection.Select(root);
						return true;
					}
					return false;
				}
				case dragdrop::FileKind::Material:
					return AssignMaterialPreset(context, world, entity, payload.path);
				case dragdrop::FileKind::Texture:
					return AssignTextureToEntity(context, world, entity, payload.path);
				case dragdrop::FileKind::Unknown:
				case dragdrop::FileKind::Script:
				case dragdrop::FileKind::Scene:
				case dragdrop::FileKind::MaterialGraph:
				default:
					return false;
			}
		}

		int FindScriptProperty(const app::scripting::GameplayHost& gameplay, const std::string& type, const std::string& property)
		{
			const auto properties = gameplay.GetScriptProperties(type);
			const auto it = std::ranges::find(properties, property, &app::scripting::ScriptPropertyInfo::name);
			return it != properties.end() ? static_cast<int>(it - properties.begin()) : -1;
		}

		ScriptEditHooks ScriptHooksFor(app::LayerContext& context)
		{
			auto* gameplay = context.TryGet<app::scripting::GameplayHost>();
			if (gameplay == nullptr || !gameplay->IsAvailable())
			{
				return {};
			}
			return {
			        .defaultValue = [gameplay](const std::string& type, const std::string& property) -> std::optional<ScriptPropertyValue>
			        {
				        ScriptPropertyValue value;
				        const int index = FindScriptProperty(*gameplay, type, property);
				        return index >= 0 && gameplay->GetDefaultPropertyValue(type, index, value) ? std::optional(value) : std::nullopt;
			        },
			        .onSet =
			                [gameplay, runner = context.TryGet<app::ScriptComponentSystem>(), &world = context.Get<World>()](const Entity target, const std::size_t scriptIndex, const std::string& property, const ScriptPropertyValue& value)
			        {
				        const std::uint64_t handle = runner != nullptr ? runner->GetInstanceHandle(target.id, static_cast<std::uint32_t>(scriptIndex)) : 0;
				        const int index = handle != 0 ? FindScriptProperty(*gameplay, world.TryGet<ScriptComponent>(target)->scripts[scriptIndex].path, property) : -1;
				        if (index >= 0)
				        {
					        gameplay->SetPropertyValue(handle, index, value);
				        }
			        },
			};
		}
	} // namespace

	bool InspectorPanel::IsAlive(const World& world, Entity entity)
	{
		return entity.IsValid() && world.GetRegistry().valid(World::ToEntt(entity));
	}

	void InspectorPanel::OnImGui(app::LayerContext& context)
	{
		AE_PROFILE_ZONE();

		BeginWindow();
		World& world = context.Get<World>();
		auto& selection = context.Get<SceneSelection>();

		// Selecting a file does NOT take the Inspector over. The Material and Texture windows
		// still follow the asset selection, so the asset is not unreachable - but clicking
		// around the content browser no longer throws away the entity you were working on,
		// which is the thing you are usually still editing.
		const Entity entity = selection.Primary();
		FlushSunEdit(context);

		if (!IsAlive(world, entity))
		{
			DrawScene(context);
			ImGui::End();
			return;
		}

		const bool multi = selection.All().size() > 1;
		bool deleteClicked = false;
		char idText[64]{};
		std::snprintf(idText, sizeof(idText), "#%u", entity.id);
		const KindBadge badge = EntityKindBadge(world, entity);
		{
			bool active = !world.Has<DisabledComponent>(entity);
			ImGui::AlignTextToFramePadding();
			if (ImGui::Checkbox("##active", &active))
			{
				const bool disable = !active;
				// Recorded, and as one entry across the selection: without it the toggle left
				// no history and the next Ctrl+Z reached past it - disabling an entity and
				// undoing could delete the entity instead of re-enabling it.
				auto* activeUndo = context.services.TryGet<UndoStack>();
				UndoStack::ScopedGroup activeGroup(activeUndo, disable ? "Disable" : "Enable");
				auto applyActive = [&](Entity target)
				{
					const bool wasDisabled = world.Has<DisabledComponent>(target);
					if (wasDisabled == disable)
					{
						return; // already in the requested state - not an edit
					}
					if (activeUndo != nullptr)
					{
						activeUndo->Record(std::make_unique<SetEnabledCommand>(target.id, wasDisabled));
					}
					if (disable)
					{
						world.EmplaceOrReplace<DisabledComponent>(target);
					}
					else if (world.Has<DisabledComponent>(target))
					{
						world.Remove<DisabledComponent>(target);
					}
				};
				if (selection.All().size() > 1 && selection.Contains(entity))
				{
					for (const Entity target: selection.All())
					{
						if (IsAlive(world, target))
						{
							applyActive(target);
						}
					}
				}
				else
				{
					applyActive(entity);
				}
			}
			ImGui::SetItemTooltip("Active - uncheck to disable this entity and its children");
			ImGui::SameLine();

			ImGui::PushFont(nullptr, 18.0f);
			const char* const note = multi ? "Edits apply to all" : idText;
			const float idW = ImGui::CalcTextSize(note).x;
			const float menuW = ImGui::GetFrameHeight();
			ImGui::AlignTextToFramePadding();
			ImGui::TextColored(badge.color, "%s", badge.icon);
			ImGui::SameLine();
			ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
			ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, iw::WithAlpha(colors::Orange, 0.08f));
			ImGui::PushStyleColor(ImGuiCol_FrameBgActive, iw::WithAlpha(colors::Orange, 0.12f));
			if (multi)
			{
				// The name field would rename only one of them.
				const bool allLights = std::ranges::all_of(selection.All(), [&](const Entity target) { return world.Has<PointLightComponent>(target) || world.Has<SpotLightComponent>(target); });
				ImGui::Text("%zu %s", selection.All().size(), allLights ? "lights" : "entities");
			}
			else if (auto* nc = world.TryGet<NameComponent>(entity))
			{
				// Edited through a std::string copy rather than a char[128]: a fixed buffer
				// silently truncated any name over 127 chars the moment the field committed,
				// and recorded that truncation as an undoable edit.
				std::string name = nc->name;
				ImGui::SetNextItemWidth(-(idW + menuW + ImGui::GetStyle().ItemSpacing.x * 2.0f));
				if (ImGui::InputText("##name", &name))
				{
					// Record through the same coalescing buffer the reflected drawer uses, so a
					// whole typing session collapses into one step. This header field is drawn by
					// hand rather than by the reflected pass, so it was outside that hook entirely
					// and renaming from the Inspector recorded nothing at all - undo silently
					// skipped past it to whatever came before.
					if (name != nc->name)
					{
						const std::string before = nc->name;
						nc->name = std::move(name);
						if (auto* undo = context.TryGet<UndoStack>(); undo != nullptr)
						{
							undo->RecordFieldEdit(entity.id, "Name", "name", nlohmann::json(before), nlohmann::json(nc->name), /*isReflected=*/true);
						}
					}
				}
			}
			else if (ImGui::SmallButton(ICON_FA_PEN "  Name this entity"))
			{
				world.Emplace<NameComponent>(entity, NameComponent{.name = "Entity"});
			}
			ImGui::SameLine(ImGui::GetContentRegionMax().x - idW - menuW - ImGui::GetStyle().ItemSpacing.x);
			ImGui::TextDisabled("%s", note);
			ImGui::SameLine(ImGui::GetContentRegionMax().x - menuW);
			if (chrome::GhostIconButton(ICON_FA_ELLIPSIS, "##entityMenu", ImVec2(menuW, menuW)))
			{
				ImGui::OpenPopup("EntityMenu");
			}
			// Right-aligned under the button: the Inspector usually sits at the window's edge.
			ImGui::SetNextWindowPos(ImGui::GetItemRectMax(), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
			ImGui::PopStyleColor(3);
			ImGui::PopFont();
			if (ImGui::BeginPopup("EntityMenu"))
			{
				deleteClicked = ImGui::MenuItem(ICON_FA_TRASH "  Delete", shortcuts::kDelete.display);
				ImGui::EndPopup();
			}
		}

		// A transient entity is deliberately left out of the saved scene. That is the whole
		// point of the marker, but from the Inspector it is invisible: the entity looks exactly
		// like any other right up until it is not in the file. Say so where the decision is
		// made, rather than letting a save quietly drop it.
		if (world.Has<SceneTransientComponent>(entity))
		{
			ImGui::PushStyleColor(ImGuiCol_Text, iw::WithAlpha(colors::Orange, 0.95f));
			ImGui::TextWrapped("%s  Not saved with the scene - this entity is marked Scene Transient.", ICON_FA_GHOST);
			ImGui::PopStyleColor();
			ImGui::Spacing();
		}

		if (deleteClicked)
		{
			// An entity whose ancestor is also selected goes with that ancestor.
			std::vector<Entity> doomed;
			for (const Entity target: selection.All())
			{
				if (IsAlive(world, target) && !HasSelectedAncestor(world, target, selection))
				{
					doomed.push_back(target);
				}
			}
			// Captured like the hierarchy's delete paths: without a SubtreeLifetimeCommand the
			// delete records nothing, Ctrl+Z reaches past it to an earlier command, and the
			// subtree is gone for good.
			std::unique_ptr<SubtreeLifetimeCommand> deleteCommand;
			auto* undoStack = context.services.TryGet<UndoStack>();
			if (undoStack != nullptr)
			{
				deleteCommand = SubtreeLifetimeCommand::Capture(world, context.services, doomed, /*createdByThisEdit=*/false, "Delete");
			}
			for (const Entity target: doomed)
			{
				ecs::DestroyHierarchy(world, target);
			}
			if (deleteCommand != nullptr)
			{
				const std::size_t count = deleteCommand->EntityCount();
				undoStack->Record(std::move(deleteCommand));
				NotifyDeleted(context, count);
			}
			selection.Clear();
			ImGui::End();
			return;
		}

		chrome::AccentHairline(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), ImGui::GetContentRegionAvail().x, 0.25f);
		ImGui::Dummy(ImVec2(0.0f, 5.0f));

		// Scrolls rather than growing past the editor window, where it hung off the screen.
		ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(FLT_MAX, ImGui::GetMainViewport()->Size.y * 0.5f));
		if (ImGui::BeginPopup("AddComponent"))
		{
			if (m_addFocusPending)
			{
				ImGui::SetKeyboardFocusHere();
				m_addFocusPending = false;
			}
			ImGui::SetNextItemWidth(200.0f);
			ImGui::InputTextWithHint("##addFilter", "Search...", m_addFilter, sizeof(m_addFilter));
			ImGui::Separator();

			auto* assets = context.TryGet<AssetManager>();
			auto* primitives = context.TryGet<PrimitiveMeshes>();
			auto* sceneCtx = context.TryGet<app::scripting::SceneContext>();

			glm::vec3 curPos{}, curEuler{}, curScale{1.0f};
			if (const auto* tc = world.TryGet<TransformComponent>(entity))
			{
				DecomposeTRS(tc->localToWorld, curPos, curEuler, curScale);
			}

			auto* paletteUndo = context.TryGet<UndoStack>();
			// The hand-authored entries below mutate the registry directly, so each records
			// the same AddComponentCommand the catalog-driven loop at the end of this popup
			// does - otherwise the add silently persisted into the next save and Ctrl+Z
			// reached past it to whatever command came before.
			// One undo step for everything a click adds, to every selected entity.
			UndoStack::ScopedGroup addGroup(paletteUndo, "Add Component");
			std::vector<std::string> added;
			const std::vector<Entity> targets = multi ? std::vector<Entity>(selection.All().begin(), selection.All().end()) : std::vector<Entity>{entity};
			const auto recordAdd = [paletteUndo, entity, &added](const char* componentName)
			{
				added.emplace_back(componentName);
				if (paletteUndo != nullptr)
				{
					paletteUndo->Record(std::make_unique<AddComponentCommand>(entity.id, componentName));
				}
			};
			// The implicit Transform is recorded separately so undoing the add does not
			// strand a component the user never asked for (same contract as the catalog loop).
			const auto ensureTransformRecorded = [&world, entity, &recordAdd]()
			{
				if (!world.Has<TransformComponent>(entity))
				{
					world.Emplace<TransformComponent>(entity);
					recordAdd("Transform");
				}
			};

			ImGui::SeparatorText("Core");
			if (PaletteEntry(ICON_FA_UP_DOWN_LEFT_RIGHT "  Transform", m_addFilter, world.Has<TransformComponent>(entity)))
			{
				world.Emplace<TransformComponent>(entity);
				recordAdd("Transform");
			}
			if (PaletteEntry(ICON_FA_PEN "  Name", m_addFilter, world.Has<NameComponent>(entity)))
			{
				world.Emplace<NameComponent>(entity, NameComponent{.name = "Entity"});
				recordAdd("Name");
			}
			if (PaletteEntry(ICON_FA_SITEMAP "  Hierarchy", m_addFilter, world.Has<HierarchyComponent>(entity)))
			{
				world.Emplace<HierarchyComponent>(entity);
				recordAdd("Hierarchy");
			}

			// Unity-style palette: one entry per component, everything available
			// in every scene. Variants (mesh shape, collider shape, effect name)
			// are switched in the component's own drawer after adding.
			ImGui::SeparatorText("Rendering");
			if (PaletteEntry(ICON_FA_CUBE "  Mesh Renderer", m_addFilter, world.Has<MeshComponent>(entity)) && primitives != nullptr && assets != nullptr)
			{
				ensureTransformRecorded();
				world.Emplace<MeshComponent>(entity, MeshComponent{.mesh = &primitives->Get(PrimitiveMesh::Cube)});
				world.EmplaceOrReplace<MeshSourceComponent>(entity, MeshSourceComponent{.kind = MeshSourceComponent::Kind::Primitive, .path = "cube", .primitiveIndex = 0});
				if (!world.Has<MaterialComponent>(entity))
				{
					MaterialAsset asset{};
					asset.baseColorFactor = glm::vec4(0.85f, 0.85f, 0.82f, 1.0f);
					asset.roughnessFactor = 0.6f;
					asset.doubleSided = true;
					MaterialSystem::AssignMaterial(world, entity, assets->GetMaterialRegistry(), assets->GetPipelineCache(), asset);
				}
				world.EmplaceOrReplace<MeshRendererComponent>(entity);
				// "Cube" is the catalog entry whose add/remove covers this whole mesh bundle.
				recordAdd("Cube");
			}
			if (PaletteEntry(ICON_FA_IMAGE "  Sprite Renderer", m_addFilter, world.Has<SpriteRendererComponent>(entity)))
			{
				ensureTransformRecorded();
				world.EmplaceOrReplace<SpriteRendererComponent>(entity);
				recordAdd("Sprite Renderer");
			}
			if (PaletteEntry(ICON_FA_FILM "  Sprite Animator", m_addFilter, world.Has<SpriteAnimatorComponent>(entity)))
			{
				ensureTransformRecorded();
				if (!world.Has<SpriteRendererComponent>(entity))
				{
					world.Emplace<SpriteRendererComponent>(entity);
				}
				world.EmplaceOrReplace<SpriteAnimatorComponent>(entity);
				recordAdd("Sprite Animator");
			}
			if (PaletteEntry(ICON_FA_PALETTE "  Material", m_addFilter, world.Has<MaterialComponent>(entity)) && assets != nullptr)
			{
				MaterialAsset asset{};
				asset.baseColorFactor = glm::vec4(0.85f, 0.85f, 0.82f, 1.0f);
				asset.roughnessFactor = 0.6f;
				MaterialSystem::AssignMaterial(world, entity, assets->GetMaterialRegistry(), assets->GetPipelineCache(), asset);
				recordAdd("Material");
			}
			if (sceneCtx != nullptr && sceneCtx->effects != nullptr && assets != nullptr)
			{
				std::vector<std::string> effectNames;
				sceneCtx->effects->ForEachEffect([&](const std::string& n, const auto&) { effectNames.push_back(n); });
				std::sort(effectNames.begin(), effectNames.end());
				if (!effectNames.empty() && PaletteEntry(ICON_FA_BOLT "  Effect", m_addFilter, world.Has<EffectRefComponent>(entity)))
				{
					// ponytail: this entry records nothing - no command type can express an
					// effect add yet (RemoveEffectCommand only tears one down), so Ctrl+Z still
					// reaches past it until an AddEffectCommand exists in EditorCommand.
					effects::ApplyEntityEffect(world, entity, effectNames.front(), *sceneCtx->effects, assets->GetPipelineCache(), assets->GetEffectParamBuffer());
				}
			}
			if (PaletteEntry(ICON_FA_LIGHTBULB "  Point Light", m_addFilter, world.Has<PointLightComponent>(entity)))
			{
				ensureTransformRecorded();
				world.Emplace<PointLightComponent>(entity);
				recordAdd("Point Light");
			}
			if (PaletteEntry(ICON_FA_LIGHTBULB "  Spot Light", m_addFilter, world.Has<SpotLightComponent>(entity)))
			{
				ensureTransformRecorded();
				world.Emplace<SpotLightComponent>(entity);
				recordAdd("Spot Light");
			}
			if (PaletteEntry(ICON_FA_VIDEO "  Camera", m_addFilter, world.Has<CameraComponent>(entity)))
			{
				ensureTransformRecorded();
				world.Emplace<CameraComponent>(entity);
				recordAdd("Camera");
			}
			if (m_addFilter[0] == '\0')
			{
				ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
				ImGui::TextWrapped(ICON_FA_CUBE "  glTF Model: drag a .gltf/.glb from the File Explorer onto the entity or its Mesh Renderer slot");
				ImGui::PopStyleColor();
			}

			{
				ImGui::SeparatorText("Scripts");
				if (PaletteEntry(ICON_FA_CODE "  Script", m_addFilter, false))
				{
					// Scripts are not components: recorded by diffing the slot list, the
					// same way the hierarchy's script drop is.
					for (const Entity target: targets)
					{
						if (!IsAlive(world, target))
						{
							continue;
						}
						const auto scriptsBefore = CaptureScripts(world, target);
						AddScriptToEntity(world, target);
						if (paletteUndo != nullptr)
						{
							RecordScriptEdits(*paletteUndo, world, target, scriptsBefore);
						}
					}
				}
			}

			// Domain conflicts (an entity never simulates 2D and 3D physics at
			// once) hide the opposing physics section through the shared rule.
			const auto physicsVisible = [&](const char* entryName)
			{
				const editor::ComponentCatalogEntry* entry = editor::FindComponent(entryName);
				return entry != nullptr && editor::ComponentVisibleInMenu(world, entity, *entry);
			};

			if (physicsVisible("Rigid Body"))
			{
				ImGui::SeparatorText("Physics");
				if (PaletteEntry(ICON_FA_WEIGHT_HANGING "  Rigid Body", m_addFilter, world.Has<RigidBodyComponent>(entity)))
				{
					world.Emplace<RigidBodyComponent>(entity, RigidBodyComponent{.motionType = PhysicsMotionType::Dynamic});
					recordAdd("Rigid Body");
				}
				if (PaletteEntry(ICON_FA_DRAW_POLYGON "  Collider", m_addFilter, world.Has<ColliderComponent>(entity)))
				{
					ColliderComponent c{};
					c.shape = PhysicsShapeType::Box;
					c.halfExtents = curScale * 0.5f;
					c.radius = curScale.x * 0.5f;
					c.halfHeight = curScale.y * 0.5f;
					world.Emplace<ColliderComponent>(entity, c);
					// The plain palette "Collider" IS the catalog's Box shape.
					recordAdd("Box Collider");
				}
				if (PaletteEntry(ICON_FA_LINK "  Joint", m_addFilter, world.Has<JointComponent>(entity)))
				{
					world.Emplace<JointComponent>(entity, JointComponent{.anchor = curPos});
					recordAdd("Joint");
				}
				if (PaletteEntry(ICON_FA_BOLT "  Collision Events", m_addFilter, world.Has<CollisionEventsComponent>(entity)))
				{
					world.GetRegistry().emplace<CollisionEventsComponent>(World::ToEntt(entity));
					recordAdd("Collision Events");
				}
			}

			if (physicsVisible("Rigid Body 2D"))
			{
				ImGui::SeparatorText("Physics 2D");
				const auto add2D = [&](const char* entryName, const char* label)
				{
					const editor::ComponentCatalogEntry* entry = editor::FindComponent(entryName);
					if (entry == nullptr || entry->has == nullptr || entry->add == nullptr)
					{
						return;
					}
					if (PaletteEntry(label, m_addFilter, entry->has(world, entity)))
					{
						ensureTransformRecorded();
						entry->add(world, entity, context.services);
						recordAdd(entryName);
					}
				};
				add2D("Rigid Body 2D", ICON_FA_WEIGHT_HANGING "  Rigid Body 2D");
				add2D("Collider 2D", ICON_FA_BOX_OPEN "  Collider 2D");
				add2D("Joint 2D", ICON_FA_LINK "  Joint 2D");
			}

			// A component copied from another entity. Without this the clipboard could only
			// be pasted over a component the target already had, which is the case that
			// needs it least.
			if (const std::string_view copied = editor::CopiedComponentName(); !copied.empty())
			{
				ImGui::SeparatorText("Clipboard");
				const std::string label = std::string(ICON_FA_PASTE "  Paste ") + std::string(copied);
				if (PaletteEntry(label.c_str(), m_addFilter, false))
				{
					for (const Entity target: targets)
					{
						if (IsAlive(world, target))
						{
							editor::PasteComponentInto(context.services, world, target);
						}
					}
				}
			}

			// Catalog components without a hand-authored entry above (reflected
			// registrations like Day Night or future 2D physics additions) list
			// here automatically, honoring the same feature/conflict visibility.
			{
				static constexpr std::string_view kHandAuthored[] = {"Bob",
				        "Box Collider",
				        "Camera",
				        "Capsule Collider",
				        "Collision Events",
				        "Cylinder Collider",
				        "Hierarchy",
				        "Joint",
				        "Look At",
				        "Material",
				        "Material Pulse",
				        "Name",
				        "Orbit",
				        "Point Light",
				        "Rigid Body",
				        "Scale Pulse",
				        "Scene Transient",
				        "Sphere Collider",
				        "Spin",
				        "Spot Light",
				        "Sprite Animator",
				        "Sprite Renderer",
				        "Trigger Volume",
				        "UI Text",
				        "Transform",
				        "Rigid Body 2D",
				        "Collider 2D",
				        "Joint 2D"};
				bool headerShown = false;
				for (const editor::ComponentCatalogEntry& entry: editor::ComponentCatalog())
				{
					if (std::find(std::begin(kHandAuthored), std::end(kHandAuthored), entry.name) != std::end(kHandAuthored))
					{
						continue;
					}
					if (entry.has == nullptr || entry.add == nullptr || !editor::ComponentVisibleInMenu(world, entity, entry))
					{
						continue;
					}
					if (!headerShown)
					{
						ImGui::SeparatorText("Components");
						headerShown = true;
					}
					if (PaletteEntry((entry.icon + "  " + entry.name).c_str(), m_addFilter, entry.has(world, entity)))
					{
						ensureTransformRecorded();
						entry.add(world, entity, context.services);
						recordAdd(entry.name.c_str());
					}
				}
			}

			ImGui::SeparatorText("Editor");
			if (PaletteEntry(ICON_FA_GHOST "  Scene Transient", m_addFilter, world.Has<SceneTransientComponent>(entity)))
			{
				world.GetRegistry().emplace<SceneTransientComponent>(World::ToEntt(entity));
				recordAdd("Scene Transient");
			}

			// The rest of the selection gets what the inspected entity just got.
			for (const std::string& name: added)
			{
				const editor::ComponentCatalogEntry* entry = editor::FindComponent(name);
				if (entry == nullptr || entry->has == nullptr || entry->add == nullptr)
				{
					continue;
				}
				for (const Entity target: targets)
				{
					if (target == entity || !IsAlive(world, target) || entry->has(world, target) || !editor::ComponentVisibleInMenu(world, target, *entry))
					{
						continue;
					}
					entry->add(world, target, context.services);
					if (paletteUndo != nullptr)
					{
						paletteUndo->Record(std::make_unique<AddComponentCommand>(target.id, name));
					}
				}
			}
			ImGui::EndPopup();
		}

		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 6.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 4.0f));

		// The bespoke drawers below mutate components directly, so their edits are
		// attributed by diffing the entity's reflected fields around the whole block
		// instead of hooking each widget. Only worth doing on frames where a widget is
		// actually being driven; on any frame this misses, the edit still falls back to
		// the scene-diff safety net rather than being lost.
		auto* fieldUndo = context.TryGet<UndoStack>();
		const ImGuiIO& inspectorIo = ImGui::GetIO();
		const bool watchFieldEdits = fieldUndo != nullptr && (ImGui::IsAnyItemActive() || inspectorIo.MouseDown[0] || inspectorIo.MouseReleased[0]);
		// Every selected entity, not just the inspected one: the transform drawer
		// applies its delta across the whole selection, and recording only the primary
		// would drop the baseline and lose the rest.
		if (fieldUndo != nullptr)
		{
			// Claims from the previous frame have served their purpose; anything a command
			// records while this frame's drawers run is what the diff below must skip.
			fieldUndo->ClearEditClaims();
		}
		std::vector<std::pair<Entity, std::vector<ReflectedComponentFields>>> fieldsBefore;
		std::vector<std::pair<Entity, std::optional<std::vector<ScriptEntry>>>> scriptsBefore;
		std::vector<std::uint32_t> tagsBefore;
		// Copied: a drawer can change the selection, and this has to match what was captured.
		std::vector<Entity> others;
		if (watchFieldEdits)
		{
			if (multi)
			{
				std::ranges::copy_if(selection.All(), std::back_inserter(others), [&](const Entity other) { return other != entity && IsAlive(world, other); });
				fieldUndo->BeginGroupKeepingDrag(std::format("Edit {} entities", others.size() + 1));
			}
			tagsBefore = CaptureTags(world, entity);
			scriptsBefore.emplace_back(entity, CaptureScripts(world, entity));
			fieldsBefore.emplace_back(entity, CaptureReflectedFields(world, entity, context.services));
			for (const Entity other: others)
			{
				scriptsBefore.emplace_back(other, CaptureScripts(world, other));
				fieldsBefore.emplace_back(other, CaptureReflectedFields(world, other, context.services));
			}
		}

		DrawTransform(context, world, entity);
		DrawSkinnedMesh(world, entity);
		DrawAnimationGraph(context, world, entity);
		DrawTimeline(context, world, entity);
		DrawMaterial(context, world, entity);
		DrawEffectParams(context, world, entity);
		DrawUiCanvas(context, world, entity);
		DrawUiRect(context, world, entity);
		DrawUiImage(context, world, entity);
		DrawUiText(context, world, entity);
		DrawCamera(context, world, entity);
		DrawScript(context, world, entity);
		// UI Canvas/Rect/Image/Text have richer bespoke drawers above; exclude them here so the
		// reflected pass does not draw them a second time. UI Slider/Toggle/Button/Progress Bar and
		// UI Selectable have no bespoke drawer, so they are intentionally drawn by the reflected pass.
		DrawReflectedComponents(world, entity, context.services, {"Transform", "Skinned Mesh", "Animation Graph", "Timeline", "Material", "Camera", "Rigid Body", "Collider", "Joint", "Name", "Sprite Renderer", "Sprite Animator", "UI Canvas", "UI Rect", "UI Image", "UI Text"});
		DrawCollider2DTools(context, world, entity);
		DrawPhysics(context, world, entity);
		DrawJoint(context, world, entity);
		DrawCollisionEvents(context, world, entity);
		DrawMeshRenderer(context, world, entity);
		DrawSpriteRenderer(context, world, entity);
		DrawSpriteAnimator(context, world, entity);
		DrawHierarchy(world, entity, selection);
		DrawTags(world, entity, m_addTagBuf, sizeof(m_addTagBuf));
		DrawSceneTransient(world, entity);
		if (watchFieldEdits && IsAlive(world, entity))
		{
			if (!others.empty())
			{
				CopyComponentRemovals(world, entity, others, context.services, fieldsBefore.front().second, *fieldUndo);
				CopyFieldEdits(world, entity, others, context.services, fieldsBefore.front().second);
				CopyScriptEdits(world, entity, others, scriptsBefore.front().second, ScriptHooksFor(context));
			}
			RecordTagEdits(*fieldUndo, world, entity, others, tagsBefore);
			for (const auto& [target, scripts]: scriptsBefore)
			{
				if (IsAlive(world, target))
				{
					RecordScriptEdits(*fieldUndo, world, target, scripts);
				}
			}
		}
		for (const auto& [snapshotEntity, snapshotFields]: fieldsBefore)
		{
			if (world.GetRegistry().valid(World::ToEntt(snapshotEntity)))
			{
				RecordReflectedFieldEdits(*fieldUndo, world, snapshotEntity, context.services, snapshotFields);
			}
		}
		if (watchFieldEdits && multi)
		{
			fieldUndo->EndGroup();
		}
		ImGui::PopStyleVar(2);

		// After the last component, where the new one will appear.
		{
			constexpr const char* kLabel = ICON_FA_PLUS "  Add Component";
			const float width = std::min(ImGui::CalcTextSize(kLabel).x + 36.0f, ImGui::GetContentRegionAvail().x);
			ImGui::Dummy(ImVec2(0.0f, 6.0f));
			ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (ImGui::GetContentRegionAvail().x - width) * 0.5f);
			if (chrome::OutlineButton(kLabel, ImVec2(width, 0.0f)))
			{
				m_addFilter[0] = '\0';
				m_addFocusPending = true;
				ImGui::OpenPopup("AddComponent");
			}
			ImGui::Dummy(ImVec2(0.0f, 6.0f));
		}

		if (const ImGuiPayload* activePayload = ImGui::GetDragDropPayload(); activePayload != nullptr && (activePayload->IsDataType(dragdrop::kScriptPayload) || activePayload->IsDataType(dragdrop::kFilePayload)))
		{
			const ImVec2 windowPos = ImGui::GetWindowPos();
			const ImVec2 windowSize = ImGui::GetWindowSize();
			const ImRect dropRect(windowPos, ImVec2(windowPos.x + windowSize.x, windowPos.y + windowSize.y));
			ImGui::GetWindowDrawList()->AddRect(ImVec2(dropRect.Min.x + 3.0f, dropRect.Min.y + 3.0f), ImVec2(dropRect.Max.x - 3.0f, dropRect.Max.y - 3.0f), chrome::U32(chrome::WithAlpha(chrome::kDropTarget, 0.72f)), 4.0f, 0, 2.0f);
			if (ImGui::BeginDragDropTargetCustom(dropRect, ImGui::GetID("##inspectorScriptDropTarget")))
			{
				if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(dragdrop::kScriptPayload, ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
				{
					if (payload->DataSize == sizeof(dragdrop::ScriptPayload))
					{
						const auto* script = static_cast<const dragdrop::ScriptPayload*>(payload->Data);
						const auto dropScripts = CaptureScripts(world, entity);
						AddScriptToEntity(world, entity, script->typeName);
						if (fieldUndo != nullptr)
						{
							RecordScriptEdits(*fieldUndo, world, entity, dropScripts);
						}
					}
				}
				if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(dragdrop::kFilePayload, ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
				{
					if (payload->DataSize == sizeof(dragdrop::FilePayload))
					{
						const auto* file = static_cast<const dragdrop::FilePayload*>(payload->Data);
						ApplyFilePayloadToEntity(context, world, selection, entity, *file);
					}
				}
				ImGui::EndDragDropTarget();
			}
		}

		ImGui::End();
	}
} // namespace aether::editor
