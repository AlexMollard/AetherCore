#include "debug/HierarchyPanel.hpp"
#include "debug/EditorChrome.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <entt/entt.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include "assets/AssetDatabase.hpp"
#include "assets/AssetManager.hpp"
#include "assets/SpriteAssetStore.hpp"
#include "assets/AssetTypes.hpp"
#include "debug/AddToScene.hpp"
#include "debug/SelectionBounds.hpp"
#include "debug/ViewportPanel.hpp"
#include "debug/ViewportWidgets.hpp"
#include <glm/gtc/matrix_transform.hpp>
#include "debug/ComponentDrawers.hpp"
#include "debug/InspectorWidgets.hpp"
#include "debug/NotificationCards.hpp"
#include "debug/NumberedStem.hpp"
#include "editor/Notifications.hpp"
#include "EditorDragDrop.hpp"
#include "Icons.hpp"
#include "debug/EditorShortcuts.hpp"
#include "SceneSelection.hpp"
#include "layers/AppLayer.hpp"
#include "material/MaterialAsset.hpp"
#include "material/MaterialSystem.hpp"
#include "material/TextureRegistry.hpp"
#include "mesh/PrimitiveMeshes.hpp"
#include "particles/ParticleComponents.hpp"
#include "physics/PhysicsComponents.hpp"
#include "physics2d/Physics2DComponents.hpp"
#include "physics/PhysicsSystem.hpp"
#include "rendering/Renderer.hpp"
#include "debug/ReflectedComponentDrawer.hpp"
#include "editor/ComponentCatalog.hpp"
#include "editor/UndoStack.hpp"
#include "editor/EditorProjectContext.hpp"
#include "debug/StartupScene.hpp"
#include "editor/ModelBake.hpp"
#include "scene/CameraComponents.hpp"
#include "scene/Components.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/LightComponents.hpp"
#include "scene/ModelSpawn.hpp"
#include "scene/SceneSerializer.hpp"
#include "scene/TransformEdit.hpp"
#include "scene/World.hpp"
#include "scene/SceneSubsystem.hpp"
#include "scripting/SceneContext.hpp"
#include "utils/EngineSettings.hpp"
#include "utils/Logger.hpp"
#include "utils/TomlConfig.hpp"
#include "utils/SettingsService.hpp"
#include "utils/Profiler.hpp"
#include "ui/UiComponents.hpp"
#include "ui/UiEntities.hpp"

namespace aether::editor
{
	namespace
	{
		// True while a game UI element owns the keyboard - an in-game text box being edited
		// during Play. Its Ctrl+C/X/V and Delete are TEXT operations, so the editor's scene
		// shortcuts must stand down, exactly as they already do for ImGui's own text fields
		// via WantTextInput. Same UIKeyboardCapture marker UiNavigationSystem yields to, so a
		// future capture-owning widget gets this for free.
		//
		// The marker alone is not enough: the sweep that guarantees "no capture without an
		// editing box" lives in UiTextBoxSystem, which only ticks while PLAYING. Stop while a
		// field is mid-edit and the marker survives with nothing left to clear it, which would
		// wedge every shortcut below for the rest of the editor session. So the gate is tied to
		// LIVE state the editor can see for itself - a marker owner that really is editing.
		bool GameKeyboardCaptured(World& world)
		{
			for (const auto captured: world.View<ui::UIKeyboardCapture>())
			{
				const auto* box = world.TryGet<ui::UITextBox>(World::FromEntt(captured));
				if (box != nullptr && box->editing)
				{
					return true;
				}
			}
			return false;
		}

		std::string ToLower(std::string_view s)
		{
			std::string out(s);
			std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return out;
		}

		bool ContainsCaseInsensitive(std::string_view text, std::string_view lowerNeedle)
		{
			if (lowerNeedle.empty())
			{
				return true;
			}

			return std::search(text.begin(), text.end(), lowerNeedle.begin(), lowerNeedle.end(), [](char a, char b) { return static_cast<char>(std::tolower(static_cast<unsigned char>(a))) == b; }) != text.end();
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

		Entity InstantiatePrefabAsset(app::LayerContext& context, World& world, const std::string& name, Entity parent = {})
		{
			if (const auto prefab = app::scene::ReadPrefabFile(name))
			{
				// Linked instance (not a copy): edits to the prefab propagate, and the
				// scene stores a reference rather than the expanded entities.
				const Entity root = app::scene::InstantiatePrefabInstance(name, *prefab, world, app::scene::MakeApplySceneDeps(context.services), glm::mat4(1.0f));
				if (root.IsValid() && parent.IsValid())
				{
					ecs::SetParent(world, root, parent);
				}
				return root;
			}
			return {};
		}

		bool AssignModelToEntity(app::LayerContext& context, World& world, Entity entity, std::string_view path)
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
				if (!editor::EnsureModelBaked(std::string(path), *project, bakeError))
				{
					AE_WARN(LogCategory::App, "Model import failed for '{}': {}", path, bakeError);
					return false;
				}
			}
			const bool ok = app::scene::AssignModelToEntity(world, *assets, *sceneCtx, entity, std::string(path));
			if (ok)
			{
				if (auto* db = context.TryGet<AssetDatabase>())
				{
					app::scene::RegisterModelAssets(*db, *assets, *sceneCtx, std::string(path));
				}
			}
			return ok;
		}

		bool ApplyFilePayloadToEntity(app::LayerContext& context, World& world, SceneSelection& selection, Entity entity, const dragdrop::FilePayload& payload)
		{
			switch (payload.kind)
			{
				case dragdrop::FileKind::Model:
					if (AssignModelToEntity(context, world, entity, payload.path))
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
				// Nothing here can be dropped ONTO an entity.
				case dragdrop::FileKind::Unknown:
				case dragdrop::FileKind::Script:
				case dragdrop::FileKind::Scene:
				case dragdrop::FileKind::Shader:
				case dragdrop::FileKind::MaterialGraph:
				default:
					return false;
			}
		}

		bool CanApplyFilePayloadInHierarchy(const dragdrop::FilePayload& payload)
		{
			return payload.kind == dragdrop::FileKind::Prefab || payload.kind == dragdrop::FileKind::Material || payload.kind == dragdrop::FileKind::Texture || payload.kind == dragdrop::FileKind::Model;
		}

		// One kind of thing the scene list can be narrowed to, with how many there are.
		struct KindFilter
		{
			const char* icon;
			const char* label;
			ImVec4 accent;
			bool* state;
			bool (*matches)(const World&, Entity);
			int count = 0;
		};

		// Several per line, wrapping when the panel is too narrow for the next one.
		void FilterChip(const KindFilter& filter, bool& firstOnLine)
		{
			const std::string text = std::format("{} {}", filter.icon, filter.count);
			const float width = ImGui::CalcTextSize(text.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.0f;
			if (!firstOnLine)
			{
				ImGui::SameLine();
				if (ImGui::GetContentRegionAvail().x < width)
				{
					ImGui::NewLine();
				}
			}
			firstOnLine = false;

			const bool on = *filter.state;
			ImGui::PushStyleColor(ImGuiCol_Text, on ? chrome::kText : chrome::kMuted);
			ImGui::PushStyleColor(ImGuiCol_Button, on ? chrome::kSelectionBg : chrome::kPanel);
			ImGui::PushStyleColor(ImGuiCol_ButtonHovered, chrome::WithAlpha(chrome::kAccent, 0.16f));
			ImGui::PushStyleColor(ImGuiCol_Border, on ? chrome::kAccent : chrome::kStroke);
			ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
			ImGui::PushID(filter.label);
			if (ImGui::Button(text.c_str(), ImVec2(width, ImGui::GetFrameHeight() - 2.0f)))
			{
				*filter.state = !on;
			}
			ImGui::PopID();
			ImGui::PopStyleVar();
			ImGui::PopStyleColor(4);
			// The icon again in its own colour: a button's label has only one.
			const ImVec2 chipMin = ImGui::GetItemRectMin();
			ImGui::GetWindowDrawList()->AddText(ImVec2(chipMin.x + ImGui::GetStyle().FramePadding.x, chipMin.y + (ImGui::GetItemRectSize().y - ImGui::GetTextLineHeight()) * 0.5f), chrome::U32(filter.accent), filter.icon);
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
			{
				ImGui::SetTooltip(on ? "Showing %s" : "Show only %s", filter.label);
			}
		}

		// How many things a row stands for, as a small filled pill after its name (the last item).
		void DrawCountPill(const std::string& text, const float rowTop, const float rowBottom)
		{
			const float fontSize = ImGui::GetFontSize() * 0.86f;
			const ImVec2 size = chrome::MeasureSized(fontSize, text.c_str());
			const ImVec2 min(ImGui::GetItemRectMax().x + 9.0f, (rowTop + rowBottom - size.y) * 0.5f - 1.0f);
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			drawList->AddRectFilled(min, ImVec2(min.x + size.x + 12.0f, min.y + size.y + 2.0f), chrome::U32(chrome::kPanelHi), 3.0f);
			chrome::TextSized(drawList, fontSize, ImVec2(min.x + 6.0f, min.y + 1.0f), chrome::kMuted, text.c_str());
		}

		// The same edit from a row's button, its menu and a whole group: one undo step, and
		// nothing recorded for the ones already in the wanted state.
		void SetEntitiesEnabled(World& world, const std::span<const Entity> targets, UndoStack* undo, const bool enabled)
		{
			const UndoStack::ScopedGroup group(undo, enabled ? "Enable" : "Disable");
			for (const Entity target: targets)
			{
				if (world.Has<DisabledComponent>(target) != enabled)
				{
					continue;
				}
				if (undo != nullptr)
				{
					undo->Record(std::make_unique<SetEnabledCommand>(target.id, enabled));
				}
				if (enabled)
				{
					world.Remove<DisabledComponent>(target);
				}
				else
				{
					world.EmplaceOrReplace<DisabledComponent>(target);
				}
			}
		}

		template<typename Tag>
		void SetTag(World& world, const std::span<const Entity> targets, const bool on)
		{
			for (const Entity target: targets)
			{
				if (on)
				{
					world.EmplaceOrReplace<Tag>(target);
				}
				else if (world.Has<Tag>(target))
				{
					world.Remove<Tag>(target);
				}
			}
		}

		void DrawTreeArrow(const ImVec2& min, const ImVec2& max, const bool open, const bool hovered)
		{
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const ImU32 color = hovered ? ImGui::GetColorU32(ImGuiCol_Text) : chrome::U32(chrome::WithAlpha(chrome::kText, 0.82f));
			const float size = std::min(max.x - min.x, max.y - min.y) * 0.5f;
			const float left = min.x + (max.x - min.x - size) * 0.5f;
			const float top = (min.y + max.y - size) * 0.5f;
			if (open)
			{
				drawList->AddTriangleFilled(ImVec2(left, top + size * 0.28f), ImVec2(left + size, top + size * 0.28f), ImVec2(left + size * 0.5f, top + size * 0.82f), color);
			}
			else
			{
				drawList->AddTriangleFilled(ImVec2(left + size * 0.30f, top), ImVec2(left + size * 0.30f, top + size), ImVec2(left + size * 0.82f, top + size * 0.5f), color);
			}
		}

		// What a drag actually moves: the whole selection when the dragged row is part of it,
		// otherwise just that row. An entity whose ancestor is also selected travels with that
		// ancestor, so moving it separately would tear it out of the subtree the user can see
		// they picked. The drag preview counts these and the drop applies them, so both agree.
		std::vector<Entity> EntitiesMovedByDrag(const World& world, const SceneSelection& selection, Entity dragged)
		{
			std::vector<Entity> moved;
			if (!selection.Contains(dragged) || selection.All().size() <= 1)
			{
				moved.push_back(dragged);
				return moved;
			}
			for (const Entity candidate: selection.All())
			{
				if (candidate.IsValid() && world.GetRegistry().valid(World::ToEntt(candidate)) && !HasSelectedAncestor(world, candidate, selection))
				{
					moved.push_back(candidate);
				}
			}
			return moved;
		}

		void DrawEntityDragPreview(const World& world, Entity e, std::size_t movedCount)
		{
			const KindBadge badge = EntityKindBadge(world, e);
			const std::string name = EntityDisplayName(world, e);
			// Dragging a multi-selection moved everything but only ever named one entity, so a
			// three-entity drag was indistinguishable from a one-entity drag until you dropped it.
			const std::string idText = movedCount > 1 ? "  +" + std::to_string(movedCount - 1) + " more" : "  #" + std::to_string(e.id);

			const ImVec2 padding(10.0f, 7.0f);
			const ImVec2 gap(7.0f, 0.0f);
			const ImVec2 mouse = ImGui::GetMousePos();
			const ImVec2 iconSize = ImGui::CalcTextSize(badge.icon);
			const ImVec2 nameSize = ImGui::CalcTextSize(name.c_str());
			const ImVec2 idSize = ImGui::CalcTextSize(idText.c_str());
			const float height = std::max(ImGui::GetFrameHeight(), nameSize.y) + padding.y * 2.0f;
			const float width = padding.x * 2.0f + iconSize.x + gap.x + nameSize.x + idSize.x;
			const ImVec2 min(mouse.x + 16.0f, mouse.y + 18.0f);
			const ImVec2 max(min.x + width, min.y + height);
			const ImVec2 textPos(min.x + padding.x, min.y + (height - nameSize.y) * 0.5f);

			ImDrawList* drawList = ImGui::GetForegroundDrawList();
			drawList->AddRectFilled(ImVec2(min.x + 2.0f, min.y + 3.0f), ImVec2(max.x + 2.0f, max.y + 3.0f), IM_COL32(0, 0, 0, 95), 5.0f);
			drawList->AddRectFilled(min, max, chrome::U32(chrome::kDragGhostBg), 5.0f);
			drawList->AddRect(min, max, chrome::U32(chrome::kDragGhostBorder), 5.0f, 0, 1.0f);
			drawList->AddText(textPos, ImGui::ColorConvertFloat4ToU32(badge.color), badge.icon);
			drawList->AddText(ImVec2(textPos.x + iconSize.x + gap.x, textPos.y), ImGui::GetColorU32(ImGuiCol_Text), name.c_str());
			drawList->AddText(ImVec2(textPos.x + iconSize.x + gap.x + nameSize.x, textPos.y), ImGui::GetColorU32(ImGuiCol_TextDisabled), idText.c_str());
		}

		// Where an entity currently sits in the hierarchy: its parent (id 0 means a
		// scene root) and its index among that parent's children. A hierarchy drag
		// can change either, so undo needs both to put the entity back exactly.
		struct HierarchySlot
		{
			std::uint32_t parent = 0;
			int index = -1;
		};

		HierarchySlot HierarchySlotOf(World& world, Entity entity)
		{
			const auto* hierarchy = world.TryGet<HierarchyComponent>(entity);
			const Entity parent = hierarchy != nullptr ? hierarchy->parent : Entity{};
			const std::vector<Entity>* siblings = &world.Roots();
			if (parent.IsValid())
			{
				const auto* parentHierarchy = world.TryGet<HierarchyComponent>(parent);
				if (parentHierarchy == nullptr)
				{
					return {parent.id, -1};
				}
				siblings = &parentHierarchy->children;
			}
			const auto it = std::find(siblings->begin(), siblings->end(), entity);
			return {parent.id, it != siblings->end() ? static_cast<int>(std::distance(siblings->begin(), it)) : -1};
		}

		std::vector<Entity> CollectSelectionRoots(World& world, const SceneSelection& selection)
		{
			std::vector<Entity> roots;
			roots.reserve(selection.All().size());
			auto& reg = world.GetRegistry();
			for (const Entity e: selection.All())
			{
				if (!reg.valid(World::ToEntt(e)))
				{
					continue;
				}
				bool ancestorSelected = false;
				Entity cur = e;
				while (true)
				{
					const auto* h = world.TryGet<HierarchyComponent>(cur);
					if (h == nullptr || !h->parent.IsValid())
					{
						break;
					}
					cur = h->parent;
					if (selection.Contains(cur))
					{
						ancestorSelected = true;
						break;
					}
				}
				if (!ancestorSelected)
				{
					roots.push_back(e);
				}
			}
			return roots;
		}
	} // namespace

	void HierarchyPanel::DrawRowBackdrop(Entity e, int rowIndex, bool selected)
	{
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const ImVec2 rowMin = ImGui::GetCursorScreenPos();
		const ImVec2 rowMax = ImVec2(rowMin.x + ImGui::GetContentRegionAvail().x, rowMin.y + ImGui::GetFrameHeight());
		const double now = ImGui::GetTime();

		if ((rowIndex & 1) == 1)
		{
			drawList->AddRectFilled(rowMin, rowMax, chrome::U32(chrome::WithAlpha(chrome::kText, 0.02f)));
		}

		if (selected)
		{
			drawList->AddRectFilled(rowMin, rowMax, chrome::U32(chrome::kSelectionBg));
			drawList->AddRectFilled(rowMin, ImVec2(rowMin.x + 3.0f, rowMax.y), chrome::U32(chrome::kSelectionBar));
		}

		if (const auto it = m_spawnFlash.find(e.id); it != m_spawnFlash.end())
		{
			const float t = static_cast<float>((now - it->second) / 0.75);
			if (t < 1.0f)
			{
				const float eased = (1.0f - t) * (1.0f - t);
				drawList->AddRectFilled(rowMin, rowMax, chrome::U32(chrome::WithAlpha(chrome::kSuccess, eased * 0.30f)));
			}
		}

		if (m_pulseStart >= 0.0 && selected)
		{
			const float t = static_cast<float>((now - m_pulseStart) / 0.20);
			if (t < 1.0f)
			{
				const float eased = (1.0f - t) * (1.0f - t);
				drawList->AddRectFilled(rowMin, rowMax, chrome::U32(chrome::WithAlpha(chrome::kAccent, eased * 0.35f)));
			}
		}
	}

	void HierarchyPanel::BeginRename(const World& world, Entity e)
	{
		m_renaming = e;
		m_renameFocusPending = true;
		std::snprintf(m_renameBuf, sizeof(m_renameBuf), "%s", EntityDisplayName(world, e));
	}

	void HierarchyPanel::HandleRowClick(SceneSelection& selection, Entity e)
	{
		const ImGuiIO& io = ImGui::GetIO();
		const bool inMultiSelection = selection.Contains(e) && selection.All().size() > 1;

		if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
		{
			if (!io.KeyCtrl && !io.KeyShift && inMultiSelection)
			{
				// Pressing a row that is part of a multi-selection must NOT
				m_pendingCollapse = e;
				m_pendingClick = {};
			}
			else
			{
				m_pendingClick = e;
				m_pendingClickCtrl = io.KeyCtrl;
				m_pendingClickShift = io.KeyShift;
				m_pendingCollapse = {};
			}
		}

		const bool released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
		const bool becameDrag = ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left, 4.0f) || ImGui::IsDragDropActive();
		if (m_pendingClick == e && released)
		{
			if (ImGui::IsItemHovered() && !becameDrag)
			{
				if (m_pendingClickCtrl)
				{
					selection.ToggleSelection(e);
					m_rangeAnchor = e;
				}
				else if (m_pendingClickShift && m_rangeAnchor.IsValid())
				{
					const auto& rows = m_rowsPrev;
					const auto ia = std::find(rows.begin(), rows.end(), m_rangeAnchor);
					const auto ib = std::find(rows.begin(), rows.end(), e);
					if (ia != rows.end() && ib != rows.end())
					{
						const auto lo = std::min(ia, ib);
						const auto hi = std::max(ia, ib);
						selection.Clear();
						for (auto it = lo; it != hi + 1; ++it)
						{
							selection.AddToSelection(*it);
						}
					}
					else
					{
						selection.Select(e);
						m_rangeAnchor = e;
					}
				}
				else if (!inMultiSelection)
				{
					selection.Select(e);
					m_rangeAnchor = e;
				}
			}
			m_pendingClick = {};
		}

		if (m_pendingCollapse == e && released)
		{
			if (inMultiSelection && !io.KeyCtrl && !io.KeyShift && ImGui::IsItemHovered() && !becameDrag)
			{
				selection.Select(e);
				m_rangeAnchor = e;
			}
			m_pendingCollapse = {};
		}
	}

	void HierarchyPanel::GroupSelectionUnderNewParent(app::LayerContext& context, World& world, SceneSelection& selection, Entity fallback)
	{
		// Whatever is selected, or the row that was right-clicked when it is not part of the
		// selection - the same rule the other row commands follow.
		std::vector<Entity> members;
		if (selection.Contains(fallback))
		{
			for (const Entity candidate: selection.All())
			{
				if (candidate.IsValid() && world.GetRegistry().valid(World::ToEntt(candidate)))
				{
					members.push_back(candidate);
				}
			}
		}
		else if (fallback.IsValid() && world.GetRegistry().valid(World::ToEntt(fallback)))
		{
			members.push_back(fallback);
		}
		if (members.empty())
		{
			return;
		}

		// An entity whose ancestor is also selected comes along with that ancestor; moving it
		// separately would tear it out of the subtree the user can see they picked.
		std::vector<Entity> roots;
		for (const Entity candidate: members)
		{
			if (!HasSelectedAncestor(world, candidate, selection))
			{
				roots.push_back(candidate);
			}
		}
		if (roots.empty())
		{
			return;
		}

		// The group lands beside its members: under their shared parent when they have one, at
		// the scene root when they do not, so grouping never changes where things sit.
		Entity sharedParent{};
		bool shared = true;
		for (std::size_t i = 0; i < roots.size(); ++i)
		{
			const auto* hierarchy = world.TryGet<HierarchyComponent>(roots[i]);
			const Entity parent = hierarchy != nullptr ? hierarchy->parent : Entity{};
			if (i == 0)
			{
				sharedParent = parent;
			}
			else if (parent != sharedParent)
			{
				shared = false;
				break;
			}
		}

		auto* undo = context.services.TryGet<UndoStack>();
		UndoStack::ScopedGroup group(undo, "Group Entities");

		const Entity parent = world.Create();
		world.Emplace<NameComponent>(parent, NameComponent{.name = "Group"});
		// Centred on what it contains, so the gizmo appears where the group visually is.
		TransformComponent transform;
		if (const auto box = ComputeSelectionFocusBox(world, roots))
		{
			transform.localToWorld = glm::translate(glm::mat4(1.0f), box->center);
		}
		world.Emplace<TransformComponent>(parent, transform);
		if (shared && sharedParent.IsValid())
		{
			ecs::SetParent(world, parent, sharedParent);
		}

		// Captured while the parent is still EMPTY. A composite undoes in reverse, so this
		// runs last: the reparents below put the members back first, and only the bare parent
		// is left to remove. Capturing it after the members moved in would have swept them
		// into the same subtree and deleted them on undo.
		if (undo != nullptr)
		{
			if (auto command = SubtreeLifetimeCommand::Capture(world, context.services, {parent}, /*createdByThisEdit=*/true, "Group Entities"))
			{
				undo->Record(std::move(command));
			}
		}

		for (const Entity member: roots)
		{
			const auto* hierarchy = world.TryGet<HierarchyComponent>(member);
			const std::uint32_t previousParent = hierarchy != nullptr ? hierarchy->parent.id : 0u;
			if (ecs::SetParent(world, member, parent) && undo != nullptr)
			{
				undo->Record(std::make_unique<ReparentCommand>(member.id, previousParent, parent.id));
			}
		}

		selection.Select(parent);
		m_dirty = true;
	}

	void HierarchyPanel::HandleRowDragDrop(app::LayerContext& context, World& world, SceneSelection& selection, Entity e, float dropMinY, float dropMaxY, float visualMaxX)
	{
		if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip))
		{
			m_pendingClick = {};
			m_pendingCollapse = {};
			ImGui::SetDragDropPayload(dragdrop::kEntityPayload, &e.id, sizeof(e.id));
			DrawEntityDragPreview(world, e, EntitiesMovedByDrag(world, selection, e).size());
			ImGui::EndDragDropSource();
		}
		const ImRect itemRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
		const ImRect dropRect(itemRect.Min, ImVec2(visualMaxX, itemRect.Max.y));
		const ImRect extendedDropRect(ImVec2(dropRect.Min.x, dropMinY), ImVec2(dropRect.Max.x, dropMaxY));
		if (ImGui::BeginDragDropTargetCustom(extendedDropRect, ImGui::GetID("##rowDropTarget")))
		{
			const float relY = ImGui::GetMousePos().y - extendedDropRect.Min.y;
			const float rowH = extendedDropRect.GetHeight();

			// Three bands, the way every other hierarchy behaves: the top and bottom edges of a
			// row insert above or below it, and the whole middle drops INTO it. Parenting used
			// to require Ctrl, which is not something anyone expects to have to discover - the
			// common operation was the hidden one.
			constexpr float kReorderBand = 0.28f;
			DropZone zone{};
			if (ImGui::GetIO().KeyCtrl)
			{
				// Still forces parenting, which helps when a row is too short to aim at.
				zone = DropZone::Inside;
			}
			else if (relY < rowH * kReorderBand)
			{
				zone = DropZone::Before;
			}
			else if (relY > rowH * (1.0f - kReorderBand))
			{
				zone = DropZone::After;
			}
			else
			{
				zone = DropZone::Inside;
			}

			Entity dragged{};
			bool hasEntityPayload = false;
			if (const ImGuiPayload* activePayload = ImGui::GetDragDropPayload(); activePayload && activePayload->IsDataType(dragdrop::kEntityPayload) && activePayload->DataSize == sizeof(std::uint32_t))
			{
				dragged = Entity{*static_cast<const std::uint32_t*>(activePayload->Data)};
				hasEntityPayload = true;
			}
			const bool hasScriptPayload = []()
			{
				const ImGuiPayload* activePayload = ImGui::GetDragDropPayload();
				return activePayload != nullptr && activePayload->IsDataType(dragdrop::kScriptPayload) && activePayload->DataSize == sizeof(dragdrop::ScriptPayload);
			}();
			const bool hasFilePayload = []()
			{
				const ImGuiPayload* activePayload = ImGui::GetDragDropPayload();
				if (activePayload == nullptr || !activePayload->IsDataType(dragdrop::kFilePayload) || activePayload->DataSize != sizeof(dragdrop::FilePayload))
				{
					return false;
				}
				return CanApplyFilePayloadInHierarchy(*static_cast<const dragdrop::FilePayload*>(activePayload->Data));
			}();

			const auto* targetHierarchy = world.TryGet<HierarchyComponent>(e);
			const Entity targetParent = targetHierarchy ? targetHierarchy->parent : Entity{};
			const bool canParentHere = !hasEntityPayload || (dragged != e && !ecs::IsAncestor(world, e, dragged));
			const bool canReorderHere = !hasEntityPayload || (dragged != e && (!targetParent.IsValid() || (targetParent != dragged && !ecs::IsAncestor(world, targetParent, dragged))));
			const bool canDropHere = zone == DropZone::Inside ? canParentHere : canReorderHere;

			// Spring-loaded expansion. Hovering a collapsed parent while dragging opens it after
			// a short dwell, which is the only way to reach a nested drop target without
			// abandoning the drag to click the arrow. The dwell keeps rows you merely drag ACROSS
			// from all popping open on the way past.
			const auto* hoverHierarchy = world.TryGet<HierarchyComponent>(e);
			const bool hoverHasKids = hoverHierarchy != nullptr && !hoverHierarchy->children.empty();
			if (zone == DropZone::Inside && canDropHere && hoverHasKids && !m_expandedNodes.contains(e.id))
			{
				constexpr float kSpringLoadDelay = 0.5f;
				if (m_dragHoverEntity != e.id)
				{
					m_dragHoverEntity = e.id;
					m_dragHoverSeconds = 0.0f;
				}
				m_dragHoverSeconds += ImGui::GetIO().DeltaTime;
				if (m_dragHoverSeconds >= kSpringLoadDelay)
				{
					m_expandedNodes.insert(e.id);
					m_dragHoverEntity = 0;
					m_dragHoverSeconds = 0.0f;
				}
			}
			else if (m_dragHoverEntity == e.id)
			{
				m_dragHoverEntity = 0;
				m_dragHoverSeconds = 0.0f;
			}

			if (ImGui::IsDragDropActive() && (hasScriptPayload || hasFilePayload || canDropHere))
			{
				ImDrawList* drawList = ImGui::GetWindowDrawList();
				const ImU32 lineCol = chrome::U32(chrome::kDropTarget);
				const ImU32 fillCol = chrome::U32(chrome::kDropTargetBg);
				if (hasScriptPayload || hasFilePayload)
				{
					drawList->AddRectFilled(dropRect.Min, dropRect.Max, fillCol);
					drawList->AddRectFilled(dropRect.Min, ImVec2(dropRect.Min.x + 3.0f, dropRect.Max.y), lineCol);
				}
				else if (zone == DropZone::Before)
				{
					drawList->AddLine(ImVec2(dropRect.Min.x, dropRect.Min.y), ImVec2(dropRect.Max.x, dropRect.Min.y), lineCol, 2.0f);
				}
				else if (zone == DropZone::After)
				{
					drawList->AddLine(ImVec2(dropRect.Min.x, dropRect.Max.y), ImVec2(dropRect.Max.x, dropRect.Max.y), lineCol, 2.0f);
				}
				else
				{
					drawList->AddRectFilled(dropRect.Min, dropRect.Max, fillCol);
					drawList->AddRectFilled(dropRect.Min, ImVec2(dropRect.Min.x + 3.0f, dropRect.Max.y), lineCol);
				}
			}

			if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(dragdrop::kFilePayload, ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
			{
				if (p->DataSize == sizeof(dragdrop::FilePayload))
				{
					const auto* file = static_cast<const dragdrop::FilePayload*>(p->Data);
					if (CanApplyFilePayloadInHierarchy(*file))
					{
						ApplyFilePayloadToEntity(context, world, selection, e, *file);
					}
				}
			}

			if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(dragdrop::kScriptPayload, ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
			{
				if (p->DataSize == sizeof(dragdrop::ScriptPayload))
				{
					const auto* script = static_cast<const dragdrop::ScriptPayload*>(p->Data);
					// Dropping onto the hierarchy can target an entity the inspector is
					// not showing, so this path records its own script command.
					const auto scriptsBefore = CaptureScripts(world, e);
					AddScriptToEntity(world, e, script->typeName);
					if (auto* scriptUndo = context.TryGet<UndoStack>())
					{
						RecordScriptEdits(*scriptUndo, world, e, scriptsBefore);
					}
				}
			}

			if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(dragdrop::kEntityPayload, ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
			{
				const auto draggedId = *static_cast<const std::uint32_t*>(p->Data);
				const Entity draggedEntity{draggedId};
				const bool canParentOnRelease = draggedEntity != e && !ecs::IsAncestor(world, e, draggedEntity);
				const bool canReorderOnRelease =
				        draggedEntity != e
				        && (!targetParent.IsValid()
				                || (targetParent != draggedEntity && !ecs::IsAncestor(world, targetParent, draggedEntity))); // NOLINT(readability-suspicious-call-argument): tests whether the dragged entity is an ancestor of the prospective parent.
				if ((zone == DropZone::Inside && canParentOnRelease) || (zone != DropZone::Inside && canReorderOnRelease))
				{
					m_pendingReparent = PendingReparent{draggedEntity, e, zone};
				}
			}
			ImGui::EndDragDropTarget();
		}
	}

	bool HierarchyPanel::DrawRowContextMenu(app::LayerContext& context, World& world, SceneSelection& selection, Entity e)
	{
		const bool open = viewportui::BeginContextMenu("ctx");
		const bool destroyed = open && DrawRowContextRows(context, world, selection, e);
		viewportui::EndMenu(open);
		return destroyed;
	}

	bool HierarchyPanel::DrawRowContextRows(app::LayerContext& context, World& world, SceneSelection& selection, Entity e)
	{
		namespace ui = viewportui;
		const auto selectRow = [&]
		{
			if (!selection.Contains(e))
			{
				selection.Select(e);
			}
		};
		if (ui::MenuRow(ICON_FA_LOCATION_CROSSHAIRS, "Frame in Viewport", {.enabled = m_viewport != nullptr && m_viewport->CanFrameSelection(world)}))
		{
			selectRow();
			m_viewport->RequestFrameSelection(world);
		}
		if (ui::MenuRow(ICON_FA_PEN, "Rename", {.shortcut = shortcuts::kRename.display}))
		{
			selection.Select(e);
			BeginRename(world, e);
		}
		if (ui::MenuRow(ICON_FA_CLONE, "Duplicate", {.shortcut = shortcuts::kDuplicate.display}))
		{
			selectRow();
			m_pendingDuplicate = true;
		}
		ui::MenuDivider();
		if (ui::MenuRow(ICON_FA_SCISSORS, "Cut", {.shortcut = shortcuts::kCut.display}))
		{
			selectRow();
			m_pendingCut = true;
		}
		if (ui::MenuRow(ICON_FA_COPY, "Copy", {.shortcut = shortcuts::kCopy.display}))
		{
			selectRow();
			m_pendingCopy = true;
		}
		if (ui::MenuRow(ICON_FA_PASTE, "Paste", {.shortcut = shortcuts::kPaste.display}))
		{
			m_pendingPaste = true;
		}
		ui::MenuDivider();
		if (ui::MenuRow(ICON_FA_PLUS, "Create Child"))
		{
			auto* childUndo = context.services.TryGet<UndoStack>();
			UndoStack::ScopedGroup childGroup(childUndo, "Create Child");
			const Entity child = world.Create();
			world.Emplace<NameComponent>(child, NameComponent{.name = "Entity"});
			ecs::SetParent(world, child, e);
			if (childUndo != nullptr)
			{
				if (auto command = SubtreeLifetimeCommand::Capture(world, context.services, {child}, /*createdByThisEdit=*/true, "Create Child"))
				{
					childUndo->Record(std::move(command));
				}
			}
			selection.Select(child);
		}
		// Wrapping a selection in a fresh parent is how a hierarchy actually gets built, and
		// there was no way to do it but create an empty and drag each entity onto it.
		if (ui::MenuRow(ICON_FA_OBJECT_GROUP, "Group Under New Parent", {.shortcut = shortcuts::kGroup.display}))
		{
			GroupSelectionUnderNewParent(context, world, selection, e);
		}
		ui::SubMenu(ICON_FA_LIST_UL, "Select", "Children, Siblings", [&]
		{
			const auto* hierarchy = world.TryGet<HierarchyComponent>(e);
			if (ui::MenuRow("", "Children", {.enabled = hierarchy != nullptr && !hierarchy->children.empty()}))
			{
				selection.Clear();
				for (const Entity child: hierarchy->children)
				{
					selection.AddToSelection(child);
				}
			}
			if (ui::MenuRow("", "Siblings"))
			{
				const Entity parent = hierarchy != nullptr ? hierarchy->parent : Entity{};
				selection.Clear();
				if (const auto* ph = parent.IsValid() ? world.TryGet<HierarchyComponent>(parent) : nullptr)
				{
					for (const Entity child: ph->children)
					{
						selection.AddToSelection(child);
					}
				}
				else
				{
					for (const Entity root: world.Roots())
					{
						if (root.IsValid() && world.GetRegistry().valid(World::ToEntt(root)))
						{
							selection.AddToSelection(root);
						}
					}
				}
			}
		});
		if (ui::MenuRow(ICON_FA_BOX_OPEN, "Save as Prefab"))
		{
			m_prefabSaveTarget = e;
			std::snprintf(m_prefabNameBuf, sizeof(m_prefabNameBuf), "%s", EntityDisplayName(world, e));
			for (char* c = m_prefabNameBuf; *c != '\0'; ++c)
			{
				*c = *c == ' ' ? '_' : static_cast<char>(std::tolower(static_cast<unsigned char>(*c)));
			}
			m_openPrefabSave = true;
		}
		if (world.Has<PrefabInstanceComponent>(e))
		{
			ui::MenuDivider();
			if (ui::MenuRow(ICON_FA_FLOPPY_DISK, "Apply to Prefab"))
			{
				if (auto* assetMgr = context.services.TryGet<AssetManager>())
				{
					// Rebuilds this prefab's other instances too, so the edit shows at once
					// rather than only after a scene reload.
					app::scene::ApplyPrefabInstanceToPrefab(world, e, app::scene::MakeApplySceneDeps(context.services), assetMgr->GetMaterialRegistry(), assetMgr->GetTextureRegistry());
					m_dirty = true;
				}
			}
			if (ui::MenuRow(ICON_FA_ROTATE_LEFT, "Revert to Prefab"))
			{
				const std::string prefabName = world.Get<PrefabInstanceComponent>(e).prefabPath;
				glm::mat4 xform(1.0f);
				if (const auto* tc = world.TryGet<TransformComponent>(e))
				{
					xform = tc->localToWorld;
				}
				if (const auto prefab = app::scene::ReadPrefabFile(prefabName))
				{
					Entity newRoot;
					{
						// Reverting throws away every override on the instance. Recorded as one
						// entry - the subtree that went, and the one that replaced it - so a
						// mis-click is a Ctrl+Z rather than lost work.
						auto* undo = context.services.TryGet<UndoStack>();
						UndoStack::ScopedGroup group(undo, "Revert Prefab");
						if (undo != nullptr)
						{
							if (auto before = SubtreeLifetimeCommand::Capture(world, context.services, {e}, /*createdByThisEdit=*/false, "Revert Prefab"))
							{
								undo->Record(std::move(before));
							}
						}
						ecs::DestroyHierarchy(world, e);
						newRoot = app::scene::InstantiatePrefabInstance(prefabName, *prefab, world, app::scene::MakeApplySceneDeps(context.services), xform);
						if (undo != nullptr)
						{
							if (auto after = SubtreeLifetimeCommand::Capture(world, context.services, {newRoot}, /*createdByThisEdit=*/true, "Revert Prefab"))
							{
								undo->Record(std::move(after));
							}
						}
					}
					selection.Select(newRoot);
					m_dirty = true;
					return true; // e was destroyed
				}
			}
			if (ui::MenuRow(ICON_FA_LINK_SLASH, "Unlink from Prefab"))
			{
				// Snapshot the linkage before stripping it so undo can re-link in place - the
				// control endpoint already did this, and severing a prefab link is not
				// something a mis-click should make permanent.
				auto unpackCommand = UnpackPrefabCommand::Capture(world, e);
				std::vector<Entity> subtree{e};
				for (std::size_t i = 0; i < subtree.size(); ++i)
				{
					if (const auto* h = world.TryGet<HierarchyComponent>(subtree[i]))
					{
						subtree.insert(subtree.end(), h->children.begin(), h->children.end());
					}
				}
				for (const Entity se: subtree)
				{
					world.Remove<PrefabLinkComponent>(se);
					world.Remove<SceneTransientComponent>(se);
				}
				world.Remove<PrefabInstanceComponent>(e);
				if (unpackCommand)
				{
					if (auto* undo = context.services.TryGet<UndoStack>())
					{
						undo->Record(std::move(unpackCommand));
					}
				}
				m_dirty = true;
			}
		}
		ui::MenuDivider();
		const bool selfDisabled = world.Has<DisabledComponent>(e);
		if (ui::MenuRow(selfDisabled ? ICON_FA_EYE : ICON_FA_EYE_SLASH, selfDisabled ? "Enable" : "Disable"))
		{
			SetEntitiesEnabled(world, selection.Contains(e) ? std::span(selection.All()) : std::span(&e, 1), context.services.TryGet<UndoStack>(), selfDisabled);
			m_dirty = true;
		}
		if (ui::MenuRow(ICON_FA_TRASH, "Delete", {.shortcut = shortcuts::kDelete.display, .danger = true}))
		{
			selectRow();
			m_pendingDelete = true;
		}
		return false;
	}

	void HierarchyPanel::DrawRowContent(World& world, Entity e, bool searching, std::string_view needle, UndoStack* undo, bool continuePreviousItem)
	{
		const KindBadge badge = EntityKindBadge(world, e);
		if (continuePreviousItem)
		{
			ImGui::SameLine();
		}
		ImGui::AlignTextToFramePadding();

		const bool inactive = ecs::HasDisabledAncestor(world, e);
		ImVec4 iconColor = badge.color;
		if (inactive)
		{
			iconColor.w *= 0.4f;
		}
		ImGui::TextColored(iconColor, "%s", badge.icon);
		if (inactive)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, chrome::WithAlpha(chrome::kMuted, 0.62f));
		}

		if (m_renaming == e)
		{
			ImGui::SameLine();
			if (m_renameFocusPending)
			{
				ImGui::SetKeyboardFocusHere();
				m_renameFocusPending = false;
			}
			ImGui::SetNextItemWidth(-60.0f);
			const bool entered = ImGui::InputText("##rename", m_renameBuf, sizeof(m_renameBuf), ImGuiInputTextFlags_EnterReturnsTrue);
			const bool deactivated = ImGui::IsItemDeactivated();
			if (entered || deactivated)
			{
				if ((entered || !ImGui::IsKeyPressed(ImGuiKey_Escape)) && m_renameBuf[0] != '\0')
				{
					// Recorded like the control endpoint's rename: a name is scene data, so
					// renaming and pressing Ctrl+Z should put the old name back rather than
					// undo whatever came before.
					const auto* existing = world.TryGet<NameComponent>(e);
					const std::string previousName = existing != nullptr ? existing->name : std::string{};
					if (previousName != m_renameBuf)
					{
						if (undo != nullptr)
						{
							undo->Record(std::make_unique<RenameCommand>(e.id, previousName, m_renameBuf));
						}
						world.EmplaceOrReplace<NameComponent>(e, NameComponent{.name = m_renameBuf});
						m_dirty = true;
					}
				}
				m_renaming = {};
			}
		}
		else
		{
			ImGui::SameLine();
			// Prefab-linked entities (instance root + its expanded subtree) render in a
			// distinct blue so it is clear at a glance they come from a prefab.
			const bool prefabLinked = world.Has<PrefabLinkComponent>(e) || world.Has<PrefabInstanceComponent>(e);
			if (prefabLinked)
			{
				ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.46f, 0.66f, 1.0f, 1.0f));
			}
			const std::string name = EntityDisplayName(world, e);
			if (searching && !needle.empty())
			{
				const std::string lower = ToLower(name);
				const size_t pos = lower.find(needle);
				if (pos != std::string::npos)
				{
					if (pos > 0)
					{
						ImGui::TextUnformatted(name.substr(0, pos).c_str());
						ImGui::SameLine(0, 0);
					}
					ImGui::PushStyleColor(ImGuiCol_Text, chrome::kAccentHi);
					ImGui::TextUnformatted(name.substr(pos, needle.length()).c_str());
					ImGui::PopStyleColor();
					ImGui::SameLine(0, 0);
					if (pos + needle.length() < name.length())
					{
						ImGui::TextUnformatted(name.substr(pos + needle.length()).c_str());
					}
				}
				else
				{
					ImGui::TextUnformatted(name.c_str());
				}
			}
			else
			{
				ImGui::TextUnformatted(name.c_str());
			}
			if (prefabLinked)
			{
				ImGui::PopStyleColor();
			}
		}
		// The id is in the Inspector; here it only earns its space while searching for one.
		if (searching)
		{
			ImGui::SameLine();
			ImGui::TextDisabled("#%u", e.id);
		}

		if (inactive)
		{
			ImGui::PopStyleColor();
		}
	}

	void HierarchyPanel::FlattenNode(World& world, Entity e, int depth)
	{
		m_flatTree.push_back({e, depth});
		if (m_expandedNodes.contains(e.id))
		{
			if (const auto* h = world.TryGet<HierarchyComponent>(e))
			{
				FlattenSiblings(world, h->children, depth + 1);
			}
		}
	}

	void HierarchyPanel::FlattenSiblings(World& world, const std::vector<Entity>& siblings, const int depth)
	{
		// Fewer are left alone: folding two or three rows hides more than it saves.
		constexpr std::size_t kMinGroup = 4;

		// Numbered copies belong together wherever they sit among their siblings: lights made in
		// two sittings are still one set. The group takes the place of its first member.
		struct Row
		{
			Entity entity;
			const std::vector<Entity>* copies = nullptr;
		};
		std::unordered_map<std::string_view, std::vector<Entity>> copiesByStem;
		std::vector<Row> rows;
		rows.reserve(siblings.size());
		for (const Entity entity: siblings)
		{
			if (!entity.IsValid() || !world.GetRegistry().valid(World::ToEntt(entity)))
			{
				continue;
			}
			// Only leaves group together: similar SUBTREES may differ inside, and hiding that
			// would hide real structure rather than noise.
			const auto* hierarchy = world.TryGet<HierarchyComponent>(entity);
			const auto* name = world.TryGet<NameComponent>(entity);
			Row& row = rows.emplace_back(entity);
			if (name == nullptr || name->name.empty() || (hierarchy != nullptr && !hierarchy->children.empty()))
			{
				continue;
			}
			std::vector<Entity>& copies = copiesByStem[NumberedStem(name->name)];
			if (copies.empty() || std::string_view(EntityKindBadge(world, copies.front()).icon) == EntityKindBadge(world, entity).icon)
			{
				copies.push_back(entity);
				row.copies = &copies;
			}
		}
		std::erase_if(rows,
		        [](Row& row)
		        {
			        if (row.copies != nullptr && row.copies->size() < kMinGroup)
			        {
				        row.copies = nullptr;
			        }
			        return row.copies != nullptr && row.copies->front() != row.entity;
		        });

		for (const Row& row: rows)
		{
			if (row.copies == nullptr)
			{
				FlattenNode(world, row.entity, depth);
				continue;
			}

			const std::vector<Entity>& members = *row.copies;
			const std::size_t run = members.size();
			if (m_revealSelection)
			{
				const auto wanted = std::ranges::count_if(members, [this](const Entity member) { return m_selectedForFlatten.contains(member.id); });
				if (wanted > 0 && static_cast<std::size_t>(wanted) < run)
				{
					m_expandedRuns.insert(members.front().id);
				}
			}
			const bool open = m_expandedRuns.contains(members.front().id);
			m_flatTree.push_back({members.front(), depth, static_cast<int>(run), m_groupMembers.size(), open});
			m_groupMembers.insert(m_groupMembers.end(), members.begin(), members.end());
			for (std::size_t k = 0; open && k < run; ++k)
			{
				FlattenNode(world, members[k], depth + 1);
			}
		}
	}

	void HierarchyPanel::UpdateKeyboardFocusScopeFromMouse(const ImVec2& sceneListMin, const ImVec2& sceneListMax)
	{
		if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsMouseClicked(ImGuiMouseButton_Right))
		{
			return;
		}

		m_keyboardFocusScope = ImGui::IsMouseHoveringRect(sceneListMin, sceneListMax, false) ? KeyboardFocusScope::SceneList : KeyboardFocusScope::None;
	}

	bool HierarchyPanel::SceneListOwnsKeyboard() const noexcept
	{
		return m_keyboardFocusScope == KeyboardFocusScope::SceneList;
	}

	void HierarchyPanel::DrawRowUtilityToggles(World& world, const std::span<const Entity> targets, UndoStack* undo, const bool hovered, const bool selected)
	{
		const Entity e = targets.front();
		const float rowEndX = ImGui::GetContentRegionMax().x;
		const ImGuiStyle& style = ImGui::GetStyle();

		const bool selfDisabled = world.Has<DisabledComponent>(e);
		const bool inactive = ecs::HasDisabledAncestor(world, e);
		const bool hidden = world.Has<HiddenTag>(e);
		const bool notPickable = world.Has<NotPickableTag>(e);

		struct Toggle
		{
			const char* icon;
			ImVec4 color;
			const char* tip;
			int kind;
			bool changed;
		};

		const Toggle toggles[3] = {
		        {ICON_FA_POWER_OFF,
		                selfDisabled ? ImVec4(0.86f, 0.45f, 0.40f, 0.95f) : (inactive ? chrome::WithAlpha(chrome::kFaint, 0.55f) : chrome::WithAlpha(chrome::kMuted, 0.9f)),
		                selfDisabled ? "Enable entity" : "Disable entity (and children)",
		                0,
		                selfDisabled},
		        {notPickable ? ICON_FA_LOCK : ICON_FA_UNLOCK, chrome::WithAlpha(chrome::kMuted, 0.9f), notPickable ? "Allow picking in Scene View" : "Disable picking in Scene View", 2, notPickable},
		        {hidden ? ICON_FA_EYE_SLASH : ICON_FA_EYE, chrome::WithAlpha(chrome::kMuted, 0.9f), hidden ? "Show in Scene View" : "Hide in Scene View", 1, hidden},
		};

		float totalWidth = style.ItemSpacing.x * 2.0f;
		for (const Toggle& t: toggles)
		{
			totalWidth += ImGui::CalcTextSize(t.icon).x + style.FramePadding.x * 2.0f;
		}

		ImGui::SameLine();
		ImGui::SetCursorPosX(rowEndX - totalWidth);
		// SmallButton sits on the text baseline of the row, so the marker does too.
		const float rowTextY = ImGui::GetCursorScreenPos().y + ImGui::GetCurrentWindow()->DC.CurrLineTextBaseOffset;
		for (int i = 0; i < 3; ++i)
		{
			if (i > 0)
			{
				ImGui::SameLine();
			}
			const bool isEye = toggles[i].kind == 1;
			if (!hovered && !toggles[i].changed && !(selected && isEye))
			{
				// Keeps its place, so the ones that do show never shift under the mouse.
				const ImVec2 slot(ImGui::CalcTextSize(toggles[i].icon).x + style.FramePadding.x * 2.0f, ImGui::GetTextLineHeight());
				const ImVec2 at = ImGui::GetCursorScreenPos();
				ImGui::Dummy(slot);
				if (isEye && world.Has<ScriptComponent>(e))
				{
					ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + style.FramePadding.x, rowTextY), chrome::U32(chrome::kMuted), ICON_FA_CODE);
				}
				continue;
			}
			ImGui::PushStyleColor(ImGuiCol_Text, toggles[i].color);
			ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
			ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
			ImGui::PushID(i);
			const bool clicked = ImGui::SmallButton(toggles[i].icon);
			ImGui::PopID();
			ImGui::PopStyleVar();
			ImGui::PopStyleColor(2);
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
			{
				ImGui::SetTooltip("%s", toggles[i].tip);
			}
			if (!clicked)
			{
				continue;
			}
			switch (toggles[i].kind)
			{
				case 0:
					SetEntitiesEnabled(world, targets, undo, selfDisabled);
					m_dirty = true;
					break;
				// Deliberately not m_dirty and not undoable: neither tag is written to the
				// scene file, so they are view state for this session rather than an edit
				// to the scene. Marking the scene unsaved for them asked the user to save
				// something that would not be saved.
				case 1:
					SetTag<HiddenTag>(world, targets, !hidden);
					break;
				default:
					SetTag<NotPickableTag>(world, targets, !notPickable);
					break;
			}
		}
	}

	void HierarchyPanel::DrawGroupRow(app::LayerContext& context, World& world, SceneSelection& selection, const int flatTreeIndex)
	{
		const FlatTreeEntry& entry = m_flatTree[static_cast<std::size_t>(flatTreeIndex)];
		const Entity head = entry.entity;
		const auto members = std::span<const Entity>(m_groupMembers).subspan(entry.groupStart, static_cast<std::size_t>(entry.runLength));
		const bool allSelected = std::ranges::all_of(members, [this](const Entity member) { return m_selectedForFlatten.contains(member.id); });
		const auto selectAll = [&] { selection.Replace({members.begin(), members.end()}, head); };

		// Its first member has a row of its own while the group is open.
		ImGui::PushID("group");
		ImGui::PushID(static_cast<int>(head.id));
		DrawRowBackdrop(head, flatTreeIndex, allSelected);

		const float arrowSlot = ImGui::GetFontSize();
		const ImVec2 rowStart = ImGui::GetCursorScreenPos();
		const float fullRowWidth = ImGui::GetContentRegionAvail().x;
		ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
		app::NameNextWidget(std::format("{} ({})", NumberedStem(EntityDisplayName(world, head)), entry.runLength));
		ImGui::InvisibleButton("##row", ImVec2(std::max(1.0f, fullRowWidth - ImGui::GetFrameHeight() * 5.0f), ImGui::GetFrameHeight()), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
		ImGui::PopItemFlag();
		const bool rowHovered = ImGui::IsItemHovered();
		const ImVec2 rowMax = ImGui::GetItemRectMax();
		const ImVec2 visualRowMax(rowStart.x + fullRowWidth, rowMax.y);
		const bool visualRowHovered = ImGui::IsMouseHoveringRect(rowStart, visualRowMax) && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
		const ImVec2 afterRow = ImGui::GetCursorScreenPos();

		if (!entry.groupOpen && std::ranges::find(members, m_scrollToEntity) != members.end())
		{
			ImGui::SetScrollHereY(0.5f);
			m_scrollToEntity = {};
		}
		if (visualRowHovered && !allSelected && !ImGui::IsDragDropActive())
		{
			ImGui::GetWindowDrawList()->AddRectFilled(rowStart, visualRowMax, chrome::U32(chrome::kHoverBg));
		}

		const ImVec2 arrowMin(rowStart.x + static_cast<float>(entry.depth) * (ImGui::GetStyle().IndentSpacing + 6.0f), rowStart.y);
		const ImVec2 arrowMax(arrowMin.x + arrowSlot, rowMax.y);
		const bool arrowHovered = rowHovered && ImGui::IsMouseHoveringRect(arrowMin, arrowMax);
		if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoPreviewTooltip))
		{
			if (!allSelected)
			{
				selectAll();
			}
			ImGui::SetDragDropPayload(dragdrop::kEntityPayload, &head.id, sizeof(head.id));
			DrawEntityDragPreview(world, head, EntitiesMovedByDrag(world, selection, head).size());
			ImGui::EndDragDropSource();
		}
		if (arrowHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		{
			if (entry.groupOpen)
			{
				m_expandedRuns.erase(head.id);
			}
			else
			{
				m_expandedRuns.insert(head.id);
			}
		}
		else if (rowHovered && !arrowHovered && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && ImGui::IsItemDeactivated() && !ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left, 4.0f))
		{
			if (ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift)
			{
				std::vector<Entity> next = selection.All();
				std::erase_if(next, [&](const Entity picked) { return std::ranges::find(members, picked) != members.end(); });
				if (!allSelected)
				{
					next.insert(next.end(), members.begin(), members.end());
				}
				selection.Replace(std::move(next), allSelected ? Entity{} : head);
			}
			else
			{
				selectAll();
			}
			m_rangeAnchor = head;
		}

		const bool menuOpen = viewportui::BeginContextMenu("groupCtx");
		if (menuOpen)
		{
			namespace ui = viewportui;
			if (ImGui::IsWindowAppearing() && !allSelected)
			{
				selectAll();
			}
			if (ui::MenuRow(ICON_FA_LOCATION_CROSSHAIRS, "Frame in Viewport", {.enabled = m_viewport != nullptr && m_viewport->CanFrameSelection(world)}))
			{
				m_viewport->RequestFrameSelection(world);
			}
			m_pendingDuplicate |= ui::MenuRow(ICON_FA_CLONE, "Duplicate", {.shortcut = shortcuts::kDuplicate.display});
			ui::MenuDivider();
			m_pendingCut |= ui::MenuRow(ICON_FA_SCISSORS, "Cut", {.shortcut = shortcuts::kCut.display});
			m_pendingCopy |= ui::MenuRow(ICON_FA_COPY, "Copy", {.shortcut = shortcuts::kCopy.display});
			ui::MenuDivider();
			if (ui::MenuRow(ICON_FA_OBJECT_GROUP, "Group Under New Parent", {.shortcut = shortcuts::kGroup.display}))
			{
				GroupSelectionUnderNewParent(context, world, selection, head);
			}
			ui::MenuDivider();
			const bool disabled = world.Has<DisabledComponent>(head);
			if (ui::MenuRow(disabled ? ICON_FA_EYE : ICON_FA_EYE_SLASH, disabled ? "Enable" : "Disable"))
			{
				SetEntitiesEnabled(world, members, context.services.TryGet<UndoStack>(), disabled);
				m_dirty = true;
			}
			m_pendingDelete |= ui::MenuRow(ICON_FA_TRASH, "Delete", {.shortcut = shortcuts::kDelete.display, .danger = true});
		}
		viewportui::EndMenu(menuOpen);

		DrawTreeArrow(arrowMin, arrowMax, entry.groupOpen, arrowHovered);

		ImGui::SetCursorScreenPos(ImVec2(arrowMax.x + ImGui::GetStyle().ItemInnerSpacing.x, rowStart.y));
		ImGui::AlignTextToFramePadding();
		const KindBadge badge = EntityKindBadge(world, head);
		ImGui::TextColored(badge.color, "%s", badge.icon);
		ImGui::SameLine();
		const std::string_view stem = NumberedStem(EntityDisplayName(world, head));
		ImGui::TextUnformatted(stem.data(), stem.data() + stem.size());

		DrawCountPill(std::to_string(entry.runLength), rowStart.y, rowMax.y);

		DrawRowUtilityToggles(world, members, context.services.TryGet<UndoStack>(), visualRowHovered, allSelected);

		ImGui::SetCursorScreenPos(afterRow);
		ImGui::Dummy(ImVec2(0.0f, 0.0f));
		ImGui::PopID();
		ImGui::PopID();
	}

	void HierarchyPanel::DrawNode(app::LayerContext& context, World& world, SceneSelection& selection, Entity e, int depth, int flatTreeIndex, bool searching, std::string_view needle)
	{
		const auto* h = world.TryGet<HierarchyComponent>(e);
		// The arrow is hit-tested by hand rather than being an ImGui item, which is why it works
		// where a button drawn over the row does not: the row's drag source claims the press first.
		const bool hasKids = (h != nullptr) && !h->children.empty();
		const bool isExpanded = hasKids && m_expandedNodes.contains(e.id);
		const int rowIndex = flatTreeIndex;

		ImGui::PushID(static_cast<int>(e.id));

		DrawRowBackdrop(e, rowIndex, selection.Contains(e));

		const float indentSp = ImGui::GetStyle().IndentSpacing + 6.0f;
		const float depthOffset = static_cast<float>(depth) * indentSp;
		const float arrowSlot = ImGui::GetFontSize();
		const ImVec2 rowStart = ImGui::GetCursorScreenPos();

		const float utilityReserve = ImGui::GetFrameHeight() * 5.0f;
		const float fullRowWidth = ImGui::GetContentRegionAvail().x;
		const float rowWidth = std::max(1.0f, fullRowWidth - utilityReserve);
		ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
		app::NameNextWidget(EntityDisplayName(world, e));
		ImGui::InvisibleButton("##row", ImVec2(rowWidth, ImGui::GetFrameHeight()), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
		ImGui::PopItemFlag();
		const ImVec2 rowMin = ImGui::GetItemRectMin();
		const ImVec2 rowMax = ImGui::GetItemRectMax();
		const ImVec2 visualRowMax(rowMin.x + fullRowWidth, rowMax.y);
		const bool visualRowHovered = ImGui::IsMouseHoveringRect(rowMin, visualRowMax) && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
		const ImVec2 afterSelectable = ImGui::GetCursorScreenPos();

		if (m_scrollToEntity == e)
		{
			ImGui::SetScrollHereY(0.5f);
			m_scrollToEntity = {};
		}

		if (visualRowHovered && !selection.Contains(e) && !ImGui::IsDragDropActive())
		{
			ImGui::GetWindowDrawList()->AddRectFilled(rowMin, visualRowMax, chrome::U32(chrome::kHoverBg));
		}

		const ImVec2 arrowMin(rowStart.x + depthOffset, rowMin.y);
		const ImVec2 arrowMax(arrowMin.x + arrowSlot, rowMax.y);
		const bool arrowHovered = hasKids && ImGui::IsMouseHoveringRect(arrowMin, arrowMax);
		if (arrowHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsDragDropActive())
		{
			if (isExpanded)
			{
				m_expandedNodes.erase(e.id);
			}
			else
			{
				m_expandedNodes.insert(e.id);
			}
		}

		if (!arrowHovered || ImGui::IsDragDropActive())
		{
			HandleRowClick(selection, e);
			const float gapHalf = ImGui::GetStyle().ItemSpacing.y * 0.5f;
			HandleRowDragDrop(context, world, selection, e, rowMin.y - gapHalf, rowMax.y + gapHalf, visualRowMax.x);
		}
		const bool destroyed = DrawRowContextMenu(context, world, selection, e);

		const ImVec2 contentStart(rowStart.x + depthOffset + arrowSlot + ImGui::GetStyle().ItemInnerSpacing.x, rowStart.y);
		ImGui::SetCursorScreenPos(contentStart);
		if (!destroyed)
		{
			DrawRowContent(world, e, searching, needle, context.services.TryGet<UndoStack>(), false);
			if (hasKids && m_renaming != e)
			{
				const auto meshes = std::ranges::count_if(h->children, [&world](const Entity child) { return world.Has<MeshComponent>(child) && !world.Has<SkinnedMeshComponent>(child); });
				if (meshes > 1 && static_cast<std::size_t>(meshes) == h->children.size())
				{
					DrawCountPill(std::format("{} meshes", meshes), rowStart.y, rowMax.y);
				}
			}
		}

		if (hasKids)
		{
			DrawTreeArrow(arrowMin, arrowMax, isExpanded, arrowHovered);
		}

		if (!destroyed)
		{
			DrawRowUtilityToggles(world, std::span(&e, 1), context.services.TryGet<UndoStack>(), visualRowHovered, selection.Contains(e));
		}

		ImGui::SetCursorScreenPos(afterSelectable);
		ImGui::Dummy(ImVec2(0.0f, 0.0f));
		ImGui::PopID();
	}

	void HierarchyPanel::RequestSaveAsPopup()
	{
		m_requestSaveAsPopup = true;
		SetVisible(true);
	}

	void HierarchyPanel::RequestOpenPopup()
	{
		m_requestOpenPopup = true;
		SetVisible(true);
	}

	void HierarchyPanel::RequestEdit(const Edit edit)
	{
		switch (edit)
		{
			case Edit::Cut:
				m_pendingCut = true;
				break;
			case Edit::Copy:
				m_pendingCopy = true;
				break;
			case Edit::Paste:
				m_pendingPaste = true;
				break;
			case Edit::Duplicate:
				m_pendingDuplicate = true;
				break;
			case Edit::Rename:
				m_pendingRename = true;
				break;
			case Edit::Group:
				m_pendingGroup = true;
				break;
			case Edit::Delete:
				m_pendingDelete = true;
				break;
		}
		// A hidden window never draws, so the request would wait until it is opened.
		SetVisible(true);
	}

	bool HierarchyPanel::OpenScene(app::LayerContext& context, const std::string& name)
	{
		if (!app::scene::LoadSceneFile(name, context.Get<World>(), app::scene::MakeApplySceneDeps(context.services)))
		{
			return false;
		}
		context.Get<SceneSelection>().Clear();
		if (auto* scenes = context.TryGet<aether::SceneSubsystem>())
		{
			scenes->SetCurrentScene(name);
		}
		// A different document is open now: the previous scene's undo history
		// addresses entity ids this one does not have, and this one is unedited.
		editor::ResetEditHistory(context.services);
		return true;
	}

	// Centered "Open Scene" dialog: searchable scene list with kind badges,
	// entity counts, and a startup-scene toggle. Double-click or Enter opens.
	void HierarchyPanel::DrawOpenSceneModal(app::LayerContext& context)
	{
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
		ImGui::SetNextWindowSize(ImVec2(560.0f, 480.0f), ImGuiCond_Appearing);
		ImGui::SetNextWindowSizeConstraints(ImVec2(420.0f, 320.0f), ImVec2(FLT_MAX, FLT_MAX));
		bool open = true;
		if (!ImGui::BeginPopupModal("Open Scene", &open, ImGuiWindowFlags_NoCollapse))
		{
			return;
		}

		if (m_sceneListDirty)
		{
			m_sceneListDirty = false;
			m_sceneEntries.clear();
			for (const std::string& name: app::scene::ListSceneFiles())
			{
				SceneListEntry entry;
				entry.name = name;
				if (const auto desc = app::scene::ReadSceneFile(name))
				{
					entry.kindLabel = desc->kind == SceneKind::Scene2D ? "2D" : desc->kind == SceneKind::Mixed ? "Mixed" : "3D";
					entry.entityCount = desc->entities.size();
				}
				m_sceneEntries.push_back(std::move(entry));
			}
		}

		auto* settingsService = context.TryGet<aether::SettingsService>();
		auto* scenes = context.TryGet<aether::SceneSubsystem>();
		const std::string currentScene = scenes != nullptr ? scenes->GetCurrentScene() : std::string{};

		const auto loadScene = [&](const std::string& name)
		{
			OpenScene(context, name);
			ImGui::CloseCurrentPopup();
		};

		// ── Search row ────────────────────────────────────────────────────────
		ImGui::TextColored(chrome::kAccentHi, ICON_FA_MAGNIFYING_GLASS);
		ImGui::SameLine();
		if (m_sceneSearchFocusPending)
		{
			ImGui::SetKeyboardFocusHere();
			m_sceneSearchFocusPending = false;
		}
		ImGui::SetNextItemWidth(-64.0f);
		ImGui::InputTextWithHint("##sceneSearch", "Search scenes...", m_sceneSearch, sizeof(m_sceneSearch));
		const bool searchEntered = ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Enter, false);
		ImGui::SameLine();
		if (chrome::GhostIconButton(ICON_FA_ROTATE, "##refreshScenes", ImVec2(28.0f, 0.0f)))
		{
			m_sceneListDirty = true;
		}
		ImGui::SetItemTooltip("Rescan the scenes folder");

		// ── Scene list ────────────────────────────────────────────────────────
		const float footerHeight = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2.0f;
		ImGui::PushStyleColor(ImGuiCol_ChildBg, chrome::WithAlpha(chrome::kPanel, 0.6f));
		ImGui::BeginChild("##sceneRows", ImVec2(0.0f, -footerHeight), ImGuiChildFlags_Borders);
		const std::string_view needle{m_sceneSearch};
		std::size_t shown = 0;
		std::string firstVisible;
		for (const SceneListEntry& entry: m_sceneEntries)
		{
			if (!needle.empty()
			        && std::search(entry.name.begin(), entry.name.end(), needle.begin(), needle.end(), [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); }) == entry.name.end())
			{
				continue;
			}
			++shown;
			if (firstVisible.empty())
			{
				firstVisible = entry.name;
			}
			ImGui::PushID(entry.name.c_str());
			const bool isCurrent = entry.name == currentScene;
			const bool isStartup = settingsService != nullptr && settingsService->Get().app.startupScene == entry.name;
			const bool isSelected = m_openSceneSelected == entry.name;

			const float rowStart = ImGui::GetCursorPosX();
			app::NameNextWidget(entry.name);
			if (ImGui::Selectable("##row", isSelected, ImGuiSelectableFlags_AllowOverlap | ImGuiSelectableFlags_AllowDoubleClick, ImVec2(0.0f, ImGui::GetFrameHeight() + 6.0f)))
			{
				m_openSceneSelected = entry.name;
				if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
				{
					loadScene(entry.name);
				}
			}
			const ImVec2 rowMin = ImGui::GetItemRectMin();
			const ImVec2 rowMax = ImGui::GetItemRectMax();
			const float rowMidY = (rowMin.y + rowMax.y) * 0.5f - ImGui::GetTextLineHeight() * 0.5f;

			// Kind badge + name + metadata, drawn over the selectable.
			ImGui::SetCursorScreenPos(ImVec2(rowMin.x + 8.0f, rowMidY));
			ImGui::TextColored(chrome::WithAlpha(chrome::kAccentHi, 0.9f), "%s", entry.kindLabel.empty() ? "?" : entry.kindLabel.c_str());
			ImGui::SameLine(rowStart + 52.0f);
			ImGui::TextUnformatted(entry.name.c_str());
			if (isCurrent)
			{
				ImGui::SameLine();
				ImGui::TextColored(chrome::kMuted, "(current)");
			}

			// Right side: entity count + startup star.
			char meta[48]{};
			std::snprintf(meta, sizeof(meta), "%zu %s", entry.entityCount, entry.entityCount == 1 ? "entity" : "entities");
			const float starWidth = 26.0f;
			const float metaWidth = ImGui::CalcTextSize(meta).x;
			ImGui::SameLine(ImGui::GetContentRegionMax().x - metaWidth - starWidth - 16.0f);
			ImGui::TextColored(chrome::kMuted, "%s", meta);
			ImGui::SameLine(ImGui::GetContentRegionMax().x - starWidth - 4.0f);
			ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 2.0f);
			if (isStartup)
			{
				ImGui::TextColored(chrome::kAccentHi, ICON_FA_STAR);
				ImGui::SetItemTooltip("Startup scene (loaded when the game boots)");
			}
			else if (settingsService != nullptr)
			{
				ImGui::PushStyleColor(ImGuiCol_Text, chrome::WithAlpha(chrome::kMuted, 0.35f));
				const bool setStartup = ImGui::SmallButton(ICON_FA_STAR "##startup");
				ImGui::SetItemTooltip("Make this the startup scene");
				ImGui::PopStyleColor();
				if (setStartup)
				{
					std::string error;
					if (!SetStartupScene(context, entry.name, error))
					{
						AE_ERROR(LogCategory::App, "Could not set startup scene '{}': {}", entry.name, error);
						Notifications::Get().Post({.kind = NoticeKind::Error, .title = "Startup scene not changed", .detail = error});
					}
				}
				ImGui::SetItemTooltip("Make this the startup scene");
			}
			ImGui::PopID();
		}
		if (m_sceneEntries.empty())
		{
			ImGui::TextColored(chrome::kMuted, "No scenes in %s", app::scene::ScenesDirectory().c_str());
		}
		else if (shown == 0)
		{
			ImGui::TextColored(chrome::kMuted, "No scene matches '%s'", m_sceneSearch);
		}
		ImGui::EndChild();
		ImGui::PopStyleColor();

		// ── Footer ────────────────────────────────────────────────────────────
		const bool canOpen = !m_openSceneSelected.empty() || (shown == 1 && !firstVisible.empty());
		const std::string openTarget = !m_openSceneSelected.empty() ? m_openSceneSelected : firstVisible;
		ImGui::Spacing();
		ImGui::SameLine(ImGui::GetContentRegionMax().x - 196.0f);
		if (chrome::OutlineButton("Cancel", ImVec2(90.0f, 0.0f)))
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		ImGui::BeginDisabled(!canOpen);
		if (chrome::PrimaryButton(ICON_FA_FOLDER_OPEN "  Open", ImVec2(98.0f, 0.0f)) || (canOpen && (searchEntered || ImGui::IsKeyPressed(ImGuiKey_Enter, false))))
		{
			loadScene(openTarget);
		}
		ImGui::EndDisabled();

		ImGui::EndPopup();
	}

	void HierarchyPanel::OnImGui(app::LayerContext& context)
	{
		AE_PROFILE_ZONE();
		World& world = context.Get<World>();
		auto& selection = context.Get<SceneSelection>();
		auto& reg = world.GetRegistry();

		m_rowsPrev = std::move(m_rowsCur);
		m_rowsCur.clear();

		const double now = ImGui::GetTime();
		{
			m_knownIdsScratch.clear();
			m_knownIdsScratch.reserve(m_knownIds.size());
			for (const auto handle: reg.storage<entt::entity>())
			{
				if (!reg.valid(handle))
				{
					continue;
				}
				const Entity e = World::FromEntt(handle);
				if (!e.IsValid())
				{
					continue;
				}
				m_knownIdsScratch.insert(e.id);
				if (m_knownSeeded && !m_knownIds.contains(e.id))
				{
					m_spawnFlash[e.id] = now;
				}
			}
			m_knownIds.swap(m_knownIdsScratch);
			m_knownSeeded = true;

			for (auto it = m_spawnFlash.begin(); it != m_spawnFlash.end();)
			{
				it = (now - it->second > 1.0) ? m_spawnFlash.erase(it) : std::next(it);
			}
		}
		if (selection.ChangeSerial() != m_seenSelectionSerial)
		{
			m_seenSelectionSerial = selection.ChangeSerial();
			m_pulseStart = now;
			m_revealSelection = true;
		}

		BeginWindow();
		{
			if (m_requestSaveAsPopup)
			{
				m_requestSaveAsPopup = false;
				ImGui::OpenPopup("Save Scene As");
			}
			if (m_requestOpenPopup)
			{
				m_requestOpenPopup = false;
				m_sceneListDirty = true;
				m_sceneSearch[0] = '\0';
				m_sceneSearchFocusPending = true;
				m_openSceneSelected.clear();
				ImGui::OpenPopup("Open Scene");
			}

			KindFilter kinds[] = {
			        {ICON_FA_CUBE, "meshes", kMeshKindColor, &m_filterMesh, [](const World& w, const Entity e) { return w.Has<MeshComponent>(e); }},
			        {ICON_FA_LIGHTBULB, "lights", iw::ToImVec4(colors::Yellow), &m_filterLight, [](const World& w, const Entity e) { return w.Has<PointLightComponent>(e) || w.Has<SpotLightComponent>(e); }},
			        {ICON_FA_WAND_MAGIC_SPARKLES, "effects", kEffectKindColor,&m_filterEffect, [](const World& w, const Entity e) { return w.Has<EffectParamsComponent>(e) || w.Has<ParticleEmitterComponent>(e); }},
			        {ICON_FA_CODE, "scripts", chrome::kAccentHi, &m_filterScript, [](const World& w, const Entity e) { return w.Has<ScriptComponent>(e); }},
			        {ICON_FA_WEIGHT_HANGING, "physics bodies", iw::ToImVec4(colors::Orange),&m_filterPhysics, [](const World& w, const Entity e) { return w.Has<RigidBodyComponent>(e) || w.Has<RigidBody2DComponent>(e); }},
			};
			std::size_t count = 0;
			for (const auto handle: reg.storage<entt::entity>())
			{
				const Entity e = World::FromEntt(handle);
				if (reg.valid(handle) && e.IsValid())
				{
					++count;
					for (KindFilter& kind: kinds)
					{
						kind.count += kind.matches(world, e) ? 1 : 0;
					}
				}
			}
			{
				const auto* scenes = context.TryGet<aether::SceneSubsystem>();
				const char* sceneName = (scenes != nullptr && !scenes->GetCurrentScene().empty()) ? scenes->GetCurrentScene().c_str() : "Untitled";
				char countText[32]{};
				std::snprintf(countText, sizeof(countText), "%zu entities", count);
				chrome::PanelHeader(sceneName, countText);
			}

			if (chrome::OutlineButton(ICON_FA_PLUS "##addEntity", ImVec2(ImGui::GetFrameHeight() + 4.0f, ImGui::GetFrameHeight())))
			{
				ImGui::OpenPopup("CreateEntity");
			}
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
			{
				ImGui::SetTooltip("Add to scene");
			}
			const bool addOpen = viewportui::BeginMenu("CreateEntity", false, 300.0f);
			if (addOpen)
			{
				DrawAddMenu(context);
			}
			viewportui::EndMenu(addOpen);

			{
				const ImGuiViewport* viewport = ImGui::GetMainViewport();
				ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
				ImGui::SetNextWindowSize(ImVec2(440.0f, 0.0f), ImGuiCond_Appearing);
				bool saveSceneOpen = true;
				if (ImGui::BeginPopupModal("Save Scene As", &saveSceneOpen, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize))
				{
					if (ImGui::IsWindowAppearing())
					{
						m_saveExistingNames = app::scene::ListSceneFiles();
					}
					ImGui::TextColored(chrome::kAccentHi, ICON_FA_FLOPPY_DISK);
					ImGui::SameLine();
					if (ImGui::IsWindowAppearing())
					{
						ImGui::SetKeyboardFocusHere();
					}
					ImGui::SetNextItemWidth(-FLT_MIN);
					const bool entered = ImGui::InputTextWithHint("##sceneName", "Scene name...", m_sceneNameBuf, sizeof(m_sceneNameBuf), ImGuiInputTextFlags_EnterReturnsTrue);
					ImGui::TextColored(chrome::kMuted, ICON_FA_FOLDER_OPEN "  %s", app::scene::ScenesDirectory().c_str());
					const bool exists = m_sceneNameBuf[0] != '\0' && std::ranges::find(m_saveExistingNames, m_sceneNameBuf) != m_saveExistingNames.end();
					if (exists)
					{
						ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.35f, 1.0f), ICON_FA_TRIANGLE_EXCLAMATION "  Overwrites the existing '%s' scene", m_sceneNameBuf);
					}
					// The name becomes a filename, so it is refused rather than written
					// somewhere else. Say so while they type instead of failing the click.
					const bool nameOk = app::scene::IsValidAssetName(m_sceneNameBuf);
					if (m_sceneNameBuf[0] != '\0' && !nameOk)
					{
						ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.40f, 1.0f), ICON_FA_TRIANGLE_EXCLAMATION "  A scene name cannot contain  <>:\"/\\|?*");
					}
					ImGui::Spacing();
					ImGui::SameLine(ImGui::GetContentRegionMax().x - 196.0f);
					if (chrome::OutlineButton("Cancel", ImVec2(90.0f, 0.0f)))
					{
						ImGui::CloseCurrentPopup();
					}
					ImGui::SameLine();
					ImGui::BeginDisabled(m_sceneNameBuf[0] == '\0' || !nameOk);
					if (chrome::PrimaryButton(exists ? ICON_FA_FLOPPY_DISK "  Overwrite" : ICON_FA_FLOPPY_DISK "  Save", ImVec2(98.0f, 0.0f)) || (entered && m_sceneNameBuf[0] != '\0' && nameOk))
					{
						if (auto* assets = context.TryGet<AssetManager>())
						{
							const auto captured = app::scene::CaptureScene(world, assets->GetMaterialRegistry(), assets->GetTextureRegistry(), context.TryGet<Renderer>());
							// Only call it saved if it was. Renaming the current scene after a
							// failed write told the user their work was somewhere it was not.
							if (app::scene::SaveSceneFile(m_sceneNameBuf, captured))
							{
								m_sceneListDirty = true;
								if (auto* scenes = context.TryGet<aether::SceneSubsystem>())
								{
									scenes->SetCurrentScene(m_sceneNameBuf);
								}
								ImGui::CloseCurrentPopup();
							}
						}
					}
					ImGui::EndDisabled();
					ImGui::EndPopup();
				}
			}
			DrawOpenSceneModal(context);

			if (m_openPrefabSave)
			{
				ImGui::OpenPopup("Save Prefab");
				m_openPrefabSave = false;
			}
			{
				const ImGuiViewport* viewport = ImGui::GetMainViewport();
				ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
				ImGui::SetNextWindowSize(ImVec2(440.0f, 0.0f), ImGuiCond_Appearing);
				bool savePrefabOpen = true;
				if (ImGui::BeginPopupModal("Save Prefab", &savePrefabOpen, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize))
				{
					auto& reg2 = world.GetRegistry();
					if (!m_prefabSaveTarget.IsValid() || !reg2.valid(World::ToEntt(m_prefabSaveTarget)))
					{
						ImGui::CloseCurrentPopup();
					}
					else
					{
						if (ImGui::IsWindowAppearing())
						{
							m_saveExistingNames = app::scene::ListPrefabFiles();
						}
						ImGui::TextColored(chrome::kMuted, ICON_FA_BOX_OPEN "  Prefab of '%s' (includes children)", EntityDisplayName(world, m_prefabSaveTarget));
						ImGui::Spacing();
						ImGui::TextColored(chrome::kAccentHi, ICON_FA_FLOPPY_DISK);
						ImGui::SameLine();
						if (ImGui::IsWindowAppearing())
						{
							ImGui::SetKeyboardFocusHere();
						}
						ImGui::SetNextItemWidth(-FLT_MIN);
						const bool entered = ImGui::InputTextWithHint("##prefabName", "Prefab name...", m_prefabNameBuf, sizeof(m_prefabNameBuf), ImGuiInputTextFlags_EnterReturnsTrue);
						ImGui::TextColored(chrome::kMuted, ICON_FA_FOLDER_OPEN "  %s", app::scene::PrefabsDirectory().c_str());
						const bool exists = m_prefabNameBuf[0] != '\0' && std::ranges::find(m_saveExistingNames, m_prefabNameBuf) != m_saveExistingNames.end();
						if (exists)
						{
							ImGui::TextColored(ImVec4(1.0f, 0.72f, 0.35f, 1.0f), ICON_FA_TRIANGLE_EXCLAMATION "  Overwrites the existing '%s' prefab", m_prefabNameBuf);
						}
						// The name becomes a filename, so it is refused rather than written
						// somewhere else. Say so while they type instead of failing the click.
						const bool prefabNameOk = app::scene::IsValidAssetName(m_prefabNameBuf);
						if (m_prefabNameBuf[0] != '\0' && !prefabNameOk)
						{
							ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.40f, 1.0f), ICON_FA_TRIANGLE_EXCLAMATION "  A prefab name cannot contain  <>:\"/\\|?*");
						}
						ImGui::Spacing();
						ImGui::SameLine(ImGui::GetContentRegionMax().x - 196.0f);
						if (chrome::OutlineButton("Cancel", ImVec2(90.0f, 0.0f)))
						{
							ImGui::CloseCurrentPopup();
						}
						ImGui::SameLine();
						ImGui::BeginDisabled(m_prefabNameBuf[0] == '\0' || !prefabNameOk);
						if (chrome::PrimaryButton(exists ? ICON_FA_FLOPPY_DISK "  Overwrite" : ICON_FA_FLOPPY_DISK "  Save", ImVec2(98.0f, 0.0f)) || (entered && m_prefabNameBuf[0] != '\0' && prefabNameOk))
						{
							if (auto* assets = context.TryGet<AssetManager>())
							{
								if (app::scene::SavePrefabFile(m_prefabNameBuf, app::scene::CapturePrefab(world, m_prefabSaveTarget, assets->GetMaterialRegistry(), assets->GetTextureRegistry())))
								{
									ImGui::CloseCurrentPopup();
								}
							}
						}
						ImGui::EndDisabled();
					}
					ImGui::EndPopup();
				}
			}

			ImGui::SameLine();
			constexpr const char* kFullHint = ICON_FA_MAGNIFYING_GLASS "  Search name, type or #id";
			const bool hintFits = ImGui::CalcTextSize(kFullHint).x + 2.0f * ImGui::GetStyle().FramePadding.x <= ImGui::GetContentRegionAvail().x;
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::InputTextWithHint("##search", hintFits ? kFullHint : ICON_FA_MAGNIFYING_GLASS "  Search", m_search, sizeof(m_search));

			// Only the kinds this scene has, and any still switched on so it can be switched off.
			bool firstChip = true;
			for (const KindFilter& kind: kinds)
			{
				if (kind.count > 0 || *kind.state)
				{
					FilterChip(kind, firstChip);
				}
			}

			const bool anyChip = std::ranges::any_of(kinds, [](const KindFilter& kind) { return *kind.state; });
			const bool searching = m_search[0] != '\0';
			const bool filtering = searching || anyChip;

			auto passesChips = [&](Entity e)
			{
				return !anyChip || std::ranges::any_of(kinds, [&](const KindFilter& kind) { return *kind.state && kind.matches(world, e); });
			};

			ImGui::BeginChild("SceneList", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,ImGuiWindowFlags_NoNavInputs | ImGuiWindowFlags_NoNavFocus);
			// Rows bring their own height, so they need almost nothing between them.
			ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
			const ImVec2 sceneListMin = ImGui::GetWindowPos();
			const ImVec2 sceneListMax(sceneListMin.x + ImGui::GetWindowSize().x, sceneListMin.y + ImGui::GetWindowSize().y);
			UpdateKeyboardFocusScopeFromMouse(sceneListMin, sceneListMax);
			if (filtering)
			{
				const std::string needle = ToLower(m_search);
				// "point light" or "camera" finds everything that has one.
				std::vector<const reflect::ComponentType*> wantedTypes;
				for (const reflect::ComponentType& type: reflect::ComponentTypes())
				{
					// Every entity has these two, so matching them would find the whole scene.
					if (searching && type.name != "Transform" && type.name != "Name" && ContainsCaseInsensitive(type.name, needle))
					{
						wantedTypes.push_back(&type);
					}
				}
				m_filteredRowsScratch.clear();
				m_filteredRowsScratch.reserve(count);
				for (const auto handle: reg.storage<entt::entity>())
				{
					if (!reg.valid(handle))
					{
						continue;
					}
					const Entity e = World::FromEntt(handle);
					if (!e.IsValid() || !passesChips(e))
					{
						continue;
					}
					if (searching)
					{
						char idText[16]{};
						std::snprintf(idText, sizeof(idText), "#%u", e.id);
						const bool hasType = std::ranges::any_of(wantedTypes, [&](const reflect::ComponentType* type) { return type->tryGetRawConst(world, e) != nullptr; });
						if (!hasType && !ContainsCaseInsensitive(EntityDisplayName(world, e), needle) && !std::string_view(idText).contains(needle))
						{
							continue;
						}
					}
					m_filteredRowsScratch.push_back(e);
				}

				// The registry walks newest first; read in the order things were made.
				std::ranges::reverse(m_filteredRowsScratch);

				m_rowsCur = m_filteredRowsScratch;
				int scrollToIndex = -1;
				if (m_scrollToEntity.IsValid())
				{
					if (const auto it = std::find(m_filteredRowsScratch.begin(), m_filteredRowsScratch.end(), m_scrollToEntity); it != m_filteredRowsScratch.end())
					{
						scrollToIndex = static_cast<int>(std::distance(m_filteredRowsScratch.begin(), it));
					}
				}

				ImGuiListClipper clipper;
				clipper.Begin(static_cast<int>(m_filteredRowsScratch.size()));
				if (scrollToIndex >= 0)
				{
					clipper.IncludeItemByIndex(scrollToIndex);
				}
				while (clipper.Step())
				{
					for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
					{
						const Entity e = m_filteredRowsScratch[static_cast<std::size_t>(i)];
						ImGui::PushID(static_cast<int>(e.id));
						DrawRowBackdrop(e, i, selection.Contains(e));
						ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
						// The backdrop above already shows the selection.
						ImGui::PushStyleColor(ImGuiCol_HeaderHovered, chrome::kHoverBg);
						ImGui::PushStyleColor(ImGuiCol_HeaderActive, chrome::kHoverBg);
						app::NameNextWidget(EntityDisplayName(world, e));
						ImGui::Selectable("##row", false, ImGuiSelectableFlags_SpanAllColumns, ImVec2(0.0f, ImGui::GetFrameHeight()));
						ImGui::PopStyleColor(2);
						ImGui::PopItemFlag();
						const ImVec2 rowMin = ImGui::GetItemRectMin();
						const ImVec2 rowMax = ImGui::GetItemRectMax();
						if (m_scrollToEntity == e)
						{
							ImGui::SetScrollHereY(0.5f);
							m_scrollToEntity = {};
						}
						HandleRowClick(selection, e);
						HandleRowDragDrop(context, world, selection, e, rowMin.y, rowMax.y, rowMax.x);
						if (!DrawRowContextMenu(context, world, selection, e))
						{
							DrawRowContent(world, e, searching, needle, context.services.TryGet<UndoStack>());
						}
						ImGui::PopID();
					}
				}
				if (m_filteredRowsScratch.empty())
				{
					ImGui::Dummy(ImVec2(0.0f, ImGui::GetContentRegionAvail().y * 0.4f));
					const char* msg = "No entities match";
					ImGui::SetCursorPosX((ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(msg).x) * 0.5f);
					ImGui::TextDisabled("%s", msg);
				}
			}
			else if (count == 0)
			{
				ImGui::Dummy(ImVec2(0.0f, ImGui::GetContentRegionAvail().y * 0.4f));
				const char* msg = "Scene is empty";
				ImGui::SetCursorPosX((ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(msg).x) * 0.5f);
				ImGui::TextDisabled("%s", msg);
			}
			else
			{
				m_flatTree.clear();
				m_selectedForFlatten.clear();
				for (const Entity selected: selection.All())
				{
					m_selectedForFlatten.insert(selected.id);
				}
				if (m_scrollToEntity.IsValid())
				{
					// Also whatever is being scrolled to, or the scroll lands on a row that
					// was folded away.
					m_selectedForFlatten.insert(m_scrollToEntity.id);
				}
				m_groupMembers.clear();
				FlattenSiblings(world, world.Roots(), 0);
				m_revealSelection = false;

				// Arrow keys and Shift ranges walk entities, so a closed group stands for all of
				// its members here and an open one adds nothing of its own.
				m_rowsCur.reserve(m_flatTree.size());
				int scrollToIndex = -1;
				for (std::size_t i = 0; i < m_flatTree.size(); ++i)
				{
					const FlatTreeEntry& entry = m_flatTree[i];
					const std::size_t before = m_rowsCur.size();
					if (entry.runLength == 1)
					{
						m_rowsCur.push_back(entry.entity);
					}
					else if (!entry.groupOpen)
					{
						const auto first = m_groupMembers.begin() + static_cast<std::ptrdiff_t>(entry.groupStart);
						m_rowsCur.insert(m_rowsCur.end(), first, first + entry.runLength);
					}
					if (m_scrollToEntity.IsValid() && std::find(m_rowsCur.begin() + static_cast<std::ptrdiff_t>(before), m_rowsCur.end(), m_scrollToEntity) != m_rowsCur.end())
					{
						scrollToIndex = static_cast<int>(i);
					}
				}

				ImGuiListClipper clipper;
				clipper.Begin(static_cast<int>(m_flatTree.size()));
				if (scrollToIndex >= 0)
				{
					clipper.IncludeItemByIndex(scrollToIndex);
				}
				while (clipper.Step())
				{
					for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
					{
						const FlatTreeEntry& entry = m_flatTree[static_cast<std::size_t>(i)];
						if (entry.runLength > 1)
						{
							DrawGroupRow(context, world, selection, i);
							continue;
						}
						DrawNode(context, world, selection, entry.entity, entry.depth, i, false, {});
					}
				}

				const float remaining = std::min(ImGui::GetFrameHeight(), ImGui::GetContentRegionAvail().y);
				if (remaining > 4.0f)
				{
					ImGui::InvisibleButton("##emptyDrop", ImVec2(ImGui::GetContentRegionAvail().x, remaining));
					if (ImGui::BeginDragDropTarget())
					{
						if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(dragdrop::kEntityPayload, ImGuiDragDropFlags_AcceptNoDrawDefaultRect))
						{
							const auto draggedId = *static_cast<const std::uint32_t*>(p->Data);
							m_pendingReparent = PendingReparent{Entity{draggedId}, Entity{}, DropZone::Inside};
						}
						ImGui::EndDragDropTarget();
					}
				}
			}
			ImGui::PopStyleVar();
			ImGui::EndChild();

			// After the rows had their chance at it, so a press whose row has scrolled away can
			// never collapse a later selection.
			if (ImGui::IsMouseReleased(ImGuiMouseButton_Left))
			{
				m_pendingCollapse = {};
			}

			if (!filtering && SceneListOwnsKeyboard())
			{
				HandleKeyboardNavigation(selection);
				HandleTypeToJump(world, selection);
			}

			// gizmo drag then Ctrl+D again must work without re-clicking the
			const bool panelKeys = !ImGui::GetIO().WantTextInput && !GameKeyboardCaptured(world) && !m_documentOwnsEditingKeys && ImGui::GetIO().KeyCtrl;
			auto* clipAssets = context.TryGet<AssetManager>();
			auto* undo = context.TryGet<UndoStack>();

			if (panelKeys && ImGui::IsKeyPressed(shortcuts::kDuplicate.key, false))
			{
				m_pendingDuplicate = true;
			}
			const bool groupAsked = std::exchange(m_pendingGroup, false);
			if ((groupAsked || (panelKeys && ImGui::IsKeyPressed(shortcuts::kGroup.key, false))) && !selection.All().empty())
			{
				GroupSelectionUnderNewParent(context, world, selection, selection.Primary());
			}
			const bool copyKey = m_pendingCopy || (panelKeys && ImGui::IsKeyPressed(shortcuts::kCopy.key, false));
			const bool cutKey = m_pendingCut || (panelKeys && ImGui::IsKeyPressed(shortcuts::kCut.key, false));
			const bool pasteKey = m_pendingPaste || (panelKeys && ImGui::IsKeyPressed(shortcuts::kPaste.key, false));
			m_pendingCopy = m_pendingCut = m_pendingPaste = false;

			if ((copyKey || cutKey) && clipAssets != nullptr && !selection.All().empty())
			{
				const std::vector<Entity> roots = CollectSelectionRoots(world, selection);
				if (!roots.empty())
				{
					ImGui::SetClipboardText(app::scene::WriteToml(app::scene::CaptureSubtrees(world, roots, clipAssets->GetMaterialRegistry(), clipAssets->GetTextureRegistry())).c_str());
					if (cutKey)
					{
						// Snapshot the subtrees before they are destroyed; undo restores
						// them under their original ids and parents.
						std::unique_ptr<SubtreeLifetimeCommand> cutCommand;
						if (undo != nullptr)
						{
							cutCommand = SubtreeLifetimeCommand::Capture(world, context.services, roots, /*createdByThisEdit=*/false, "Cut");
						}
						for (const Entity r: roots)
						{
							if (reg.valid(World::ToEntt(r)))
							{
								ecs::DestroyHierarchy(world, r);
							}
						}
						if (cutCommand != nullptr)
						{
							undo->Record(std::move(cutCommand));
						}
						selection.Clear();
					}
				}
			}
			if (pasteKey)
			{
				if (const char* clip = ImGui::GetClipboardText(); clip != nullptr && clip[0] != '\0')
				{
					if (const auto parsed = app::scene::ParseToml(clip); parsed.has_value() && !parsed->entities.empty())
					{
						const auto created = app::scene::ApplyScene(*parsed, world, app::scene::MakeApplySceneDeps(context.services));
						std::vector<Entity> pastedRoots;
						bool first = true;
						for (std::size_t i = 0; i < parsed->entities.size() && i < created.size(); ++i)
						{
							if (parsed->entities[i].parentIndex >= 0)
							{
								continue;
							}
							if (auto* tc = world.TryGet<TransformComponent>(created[i]))
							{
								glm::mat4 m = tc->localToWorld;
								m[3].x += 1.0f;
								ecs::SetWorldTransform(world, created[i], m);
							}
							pastedRoots.push_back(created[i]);
							if (first)
							{
								selection.Select(created[i]);
								first = false;
							}
							else
							{
								selection.ToggleSelection(created[i]);
							}
						}
						// Captured after the paste offset lands, so redo recreates them in place.
						if (undo != nullptr && !pastedRoots.empty())
						{
							if (auto pasteCommand = SubtreeLifetimeCommand::Capture(world, context.services, pastedRoots, /*createdByThisEdit=*/true, "Paste"))
							{
								undo->Record(std::move(pasteCommand));
							}
						}
					}
				}
			}

			if (m_pendingDuplicate)
			{
				m_pendingDuplicate = false;
				auto* dupAssets = context.TryGet<AssetManager>();
				if (dupAssets != nullptr)
				{
					const std::vector<Entity> roots = CollectSelectionRoots(world, selection);
					std::vector<Entity> duplicated;
					bool first = true;
					for (const Entity root: roots)
					{
						const auto prefab = app::scene::CapturePrefab(world, root, dupAssets->GetMaterialRegistry(), dupAssets->GetTextureRegistry());
						glm::mat4 placed(1.0f);
						if (const auto* tc = world.TryGet<TransformComponent>(root))
						{
							placed = tc->localToWorld;
						}
						placed[3].x += 1.0f;
						const Entity copy = app::scene::InstantiatePrefab(prefab, world, app::scene::MakeApplySceneDeps(context.services), placed);
						if (copy.IsValid())
						{
							duplicated.push_back(copy);
							if (first)
							{
								selection.Select(copy);
								first = false;
							}
							else
							{
								selection.ToggleSelection(copy);
							}
						}
					}
					if (undo != nullptr && !duplicated.empty())
					{
						if (auto dupCommand = SubtreeLifetimeCommand::Capture(world, context.services, duplicated, /*createdByThisEdit=*/true, "Duplicate"))
						{
							undo->Record(std::move(dupCommand));
						}
					}
				}
			}

			if (m_pendingReparent)
			{
				const PendingReparent pr = *m_pendingReparent;
				m_pendingReparent.reset();
				if (world.GetRegistry().valid(World::ToEntt(pr.child)))
				{
					const std::vector<Entity> moved = EntitiesMovedByDrag(world, selection, pr.child);
					// Snapshot each mover's slot up front; the post-move slots are read
					// back below so one drag becomes one undo step.
					std::vector<HierarchyMoveCommand::Item> moveItems;
					moveItems.reserve(moved.size());
					for (const Entity e: moved)
					{
						const HierarchySlot slot = HierarchySlotOf(world, e);
						moveItems.push_back({e.id, slot.parent, slot.index, 0, -1});
					}

					int afterOffset = 0;
					bool changed = false;
					for (const Entity e: moved)
					{
						if (pr.zone == DropZone::Inside || !pr.target.IsValid())
						{
							changed = ecs::SetParent(world, e, pr.target) || changed;
							continue;
						}

						const auto* targetHierarchy = world.TryGet<HierarchyComponent>(pr.target);
						const Entity parent = targetHierarchy ? targetHierarchy->parent : Entity{};
						const std::vector<Entity>* siblings = nullptr;
						if (parent.IsValid())
						{
							const auto* parentHierarchy = world.TryGet<HierarchyComponent>(parent);
							if (!parentHierarchy)
							{
								continue;
							}
							siblings = &parentHierarchy->children;
						}
						else
						{
							siblings = &world.Roots();
						}

						const auto targetIt = std::find(siblings->begin(), siblings->end(), pr.target);
						if (targetIt == siblings->end())
						{
							continue;
						}

						int insertIndex = static_cast<int>(std::distance(siblings->begin(), targetIt));
						if (pr.zone == DropZone::After)
						{
							insertIndex += 1 + afterOffset;
						}

						const auto childIt = std::find(siblings->begin(), siblings->end(), e);
						if (childIt != siblings->end())
						{
							const int childIndex = static_cast<int>(std::distance(siblings->begin(), childIt));
							if (childIndex < insertIndex)
							{
								--insertIndex;
							}
						}

						if (ecs::InsertChildAt(world, e, parent, insertIndex))
						{
							changed = true;
							if (pr.zone == DropZone::After)
							{
								++afterOffset;
							}
						}
					}
					if (changed)
					{
						m_dirty = true;
						if (undo != nullptr)
						{
							for (std::size_t i = 0; i < moveItems.size() && i < moved.size(); ++i)
							{
								const HierarchySlot slot = HierarchySlotOf(world, moved[i]);
								moveItems[i].newParent = slot.parent;
								moveItems[i].newIndex = slot.index;
							}
							std::erase_if(moveItems, [](const HierarchyMoveCommand::Item& item) { return item.oldParent == item.newParent && item.oldIndex == item.newIndex; });
							if (!moveItems.empty())
							{
								undo->Record(std::make_unique<HierarchyMoveCommand>(std::move(moveItems)));
							}
						}
					}
				}
			}

			const bool deleteAsked = std::exchange(m_pendingDelete, false);
			const bool keysFree = !ImGui::GetIO().WantTextInput && !GameKeyboardCaptured(world) && !m_documentOwnsEditingKeys;
			if (deleteAsked || keysFree)
			{
				if ((deleteAsked || ImGui::IsKeyPressed(shortcuts::kDelete.key)) && !selection.All().empty())
				{
					const std::vector<Entity> doomed = CollectSelectionRoots(world, selection);
					// Snapshot before destroying so undo brings the subtrees back in place.
					std::unique_ptr<SubtreeLifetimeCommand> deleteCommand;
					auto* undoStack = context.TryGet<UndoStack>();
					if (undoStack != nullptr)
					{
						deleteCommand = SubtreeLifetimeCommand::Capture(world, context.services, doomed, /*createdByThisEdit=*/false, "Delete");
					}
					for (const Entity e: doomed)
					{
						if (world.GetRegistry().valid(World::ToEntt(e)))
						{
							ecs::DestroyHierarchy(world, e);
						}
					}
					if (deleteCommand != nullptr)
					{
						const std::size_t count = deleteCommand->EntityCount();
						undoStack->Record(std::move(deleteCommand));
						NotifyDeleted(context, count);
					}
					selection.Clear();
				}
				if (keysFree && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsKeyPressed(shortcuts::kRename.key) && selection.Primary().IsValid())
				{
					BeginRename(world, selection.Primary());
				}
			}
			if (std::exchange(m_pendingRename, false) && selection.Primary().IsValid())
			{
				ImGui::SetWindowFocus();
				m_revealSelection = true;
				BeginRename(world, selection.Primary());
			}
		}
		ImGui::End();
	}

	void HierarchyPanel::HandleKeyboardNavigation(SceneSelection& selection)
	{
		const auto& rows = m_rowsCur;
		if (rows.empty() || ImGui::GetIO().WantTextInput)
		{
			return;
		}

		const auto selectedIt = std::find(rows.begin(), rows.end(), selection.Primary());
		if (selectedIt != rows.end())
		{
			m_focusedRowIndex = static_cast<int>(std::distance(rows.begin(), selectedIt));
		}
		else if (m_focusedRowIndex < 0 || m_focusedRowIndex >= static_cast<int>(rows.size()))
		{
			m_focusedRowIndex = 0;
		}

		int delta = 0;
		if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true))
		{
			delta = 1;
		}
		else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))
		{
			delta = -1;
		}

		if (delta != 0)
		{
			m_focusedRowIndex = std::clamp(m_focusedRowIndex + delta, 0, static_cast<int>(rows.size()) - 1);
			selection.Select(rows[m_focusedRowIndex]);
			m_scrollToEntity = rows[m_focusedRowIndex];
		}
	}

	void HierarchyPanel::HandleTypeToJump(const World& world, SceneSelection& selection)
	{
		const double now = ImGui::GetTime();
		constexpr double kTypeTimeout = 0.8;

		if (!m_typeJumpText.empty() && (now - m_typeJumpTime) > kTypeTimeout)
		{
			m_typeJumpText.clear();
		}

		for (int ch = ImGuiKey_A; ch <= ImGuiKey_Z; ++ch)
		{
			if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(ch), false))
			{
				m_typeJumpText += static_cast<char>('a' + (ch - ImGuiKey_A));
				m_typeJumpTime = now;
				break;
			}
		}

		if (m_typeJumpText.empty())
		{
			return;
		}

		const auto& rows = m_rowsCur;
		for (auto row: rows)
		{
			const std::string name = EntityDisplayName(world, row);
			std::string lower;
			lower.reserve(name.size());
			for (const unsigned char c: name)
			{
				lower.push_back(static_cast<char>(std::tolower(c)));
			}
			if (lower.starts_with(m_typeJumpText))
			{
				selection.Select(row);
				m_scrollToEntity = row;
				break;
			}
		}
	}

	void HierarchyPanel::LoadSettings(TomlConfig& config, app::LayerContext& context)
	{
		(void) context;
		m_filterMesh = config.GetBool("debug.hierarchy.filterMesh", m_filterMesh);
		m_filterPhysics = config.GetBool("debug.hierarchy.filterPhysics", m_filterPhysics);
		m_filterEffect = config.GetBool("debug.hierarchy.filterEffect", m_filterEffect);
		m_filterLight = config.GetBool("debug.hierarchy.filterLight", m_filterLight);
		m_filterScript = config.GetBool("debug.hierarchy.filterScript", m_filterScript);
	}

	void HierarchyPanel::SaveSettings(TomlConfig& config, app::LayerContext& context) const
	{
		(void) context;
		config.Set("debug.hierarchy.filterMesh", m_filterMesh);
		config.Set("debug.hierarchy.filterPhysics", m_filterPhysics);
		config.Set("debug.hierarchy.filterEffect", m_filterEffect);
		config.Set("debug.hierarchy.filterLight", m_filterLight);
		config.Set("debug.hierarchy.filterScript", m_filterScript);
	}
} // namespace aether::editor
