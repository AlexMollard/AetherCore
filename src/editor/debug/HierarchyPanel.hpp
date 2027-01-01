#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "debug/DebugPanel.hpp"
#include "SceneSelection.hpp"
#include "scene/Entity.hpp"

namespace aether
{
	class TomlConfig;
	class World;
} // namespace aether

namespace aether::editor
{
	class UndoStack;
	class ViewportPanel;

	class HierarchyPanel final : public DebugPanel
	{
	public:
		std::string_view GetName() const override
		{
			return "Scene";
		}


		// Part of the default layout: what is in the scene.
		[[nodiscard]] bool DefaultVisible() const override
		{
			return true;
		}

		void OnImGui(app::LayerContext& context) override;
		void LoadSettings(TomlConfig& config, app::LayerContext& context) override;
		void SaveSettings(TomlConfig& config, app::LayerContext& context) const override;

		void RequestSaveAsPopup();
		void RequestOpenPopup();

		// The commands on the selection, for the Edit menu. They run when this window next draws.
		enum class Edit
		{
			Cut,
			Copy,
			Paste,
			Duplicate,
			Rename,
			Group,
			Delete,
		};
		void RequestEdit(Edit edit);

		void SetViewport(ViewportPanel* viewport)
		{
			m_viewport = viewport;
		}

		// Replaces the scene without asking about unsaved work, which is the caller's to check.
		static bool OpenScene(app::LayerContext& context, const std::string& name);

	private:
		struct FlatTreeEntry
		{
			Entity entity;
			int depth;
			// How many numbered siblings this row stands for. 1 is an ordinary row; more makes
			// it a group row whose members start at `groupStart` in m_groupMembers.
			// A spawner that makes 40 "Orb" entities turns the hierarchy into 40 rows saying
			// the same word, which buries everything you actually authored.
			int runLength = 1;
			std::size_t groupStart = 0;
			bool groupOpen = false;
		};

		enum class DropZone : std::uint8_t
		{
			Before,
			Inside,
			After
		};
		enum class KeyboardFocusScope : std::uint8_t
		{
			None,
			SceneList
		};

		struct PendingReparent
		{
			Entity child;
			Entity target;
			DropZone zone;
		};

		void DrawNode(app::LayerContext& context, World& world, SceneSelection& selection, Entity e, int depth, int flatTreeIndex, bool searching, std::string_view needle);
		void DrawGroupRow(app::LayerContext& context, World& world, SceneSelection& selection, int flatTreeIndex);
		void FlattenNode(World& world, Entity e, int depth);
		// Shared by the root list and by every child list, so both group by the same rule.
		void FlattenSiblings(World& world, const std::vector<Entity>& siblings, int depth);
		void DrawRowBackdrop(Entity e, int rowIndex, bool selected);
		// `undo` may be null; the inline rename still applies, it just leaves no history.
		void DrawRowContent(World& world, Entity e, bool searching, std::string_view needle, UndoStack* undo, bool continuePreviousItem = true);
		void HandleRowClick(SceneSelection& selection, Entity e);
		void HandleRowDragDrop(app::LayerContext& context, World& world, SceneSelection& selection, Entity e, float dropMinY, float dropMaxY, float visualMaxX);
		// Returns true if the menu destroyed `e` (callers must not touch it after).
		bool DrawRowContextMenu(app::LayerContext& context, World& world, SceneSelection& selection, Entity e);
		bool DrawRowContextRows(app::LayerContext& context, World& world, SceneSelection& selection, Entity e);
		// Where "Frame in Viewport" goes. Null in an app without that window.
		ViewportPanel* m_viewport = nullptr;
		void BeginRename(const World& world, Entity e);
		// Shows the first target's state and applies a click to all of them. Every toggle on
		// the hovered row, the eye on selected ones, and otherwise only those away from their
		// default. `undo` may be null (no editor undo stack); the toggles still apply.
		void DrawRowUtilityToggles(World& world, std::span<const Entity> targets, UndoStack* undo, bool hovered, bool selected);
		// Wrap the selection (or `fallback`) in a fresh empty parent, as one undo step.
		void GroupSelectionUnderNewParent(app::LayerContext& context, World& world, SceneSelection& selection, Entity fallback);
		void UpdateKeyboardFocusScopeFromMouse(const ImVec2& sceneListMin, const ImVec2& sceneListMax);
		bool SceneListOwnsKeyboard() const noexcept;

	public:
		// Set by DebugLayer each frame: a focused document panel that binds Delete /
		// Ctrl+D / Ctrl+C-V for its own contents. Those keys act on the scene selection
		// from anywhere so the viewport can use them, which meant Delete over a pixel
		// canvas destroyed a selected entity instead of erasing.
		void SetDocumentPanelOwnsEditingKeys(bool owns) noexcept
		{
			m_documentOwnsEditingKeys = owns;
		}

	private:
		void HandleKeyboardNavigation(SceneSelection& selection);
		void HandleTypeToJump(const World& world, SceneSelection& selection);
		void DrawOpenSceneModal(app::LayerContext& context);

		// Open Scene dialog: metadata scanned once per open/refresh.
		struct SceneListEntry
		{
			std::string name;
			std::string kindLabel;
			std::size_t entityCount = 0;
		};

		char m_search[64] = {};
		char m_sceneNameBuf[48] = "scene";
		std::vector<std::string> m_sceneList;
		std::vector<SceneListEntry> m_sceneEntries;
		char m_sceneSearch[64] = {};
		std::string m_openSceneSelected;
		bool m_sceneSearchFocusPending = false;
		bool m_sceneListDirty = true;
		bool m_requestSaveAsPopup = false;
		bool m_requestOpenPopup = false;
		Entity m_prefabSaveTarget{};
		char m_prefabNameBuf[48] = "";
		bool m_openPrefabSave = false;
		// Existing file names, snapshotted when a save modal appears (overwrite warnings).
		std::vector<std::string> m_saveExistingNames;
		bool m_filterMesh = false;
		bool m_filterPhysics = false;
		bool m_filterEffect = false;
		bool m_filterLight = false;
		bool m_filterScript = false;

		Entity m_renaming{};
		char m_renameBuf[64] = {};
		bool m_renameFocusPending = false;

		std::vector<Entity> m_rowsCur;
		std::vector<Entity> m_rowsPrev;
		std::vector<Entity> m_filteredRowsScratch;
		std::vector<FlatTreeEntry> m_flatTree;
		std::unordered_set<std::uint32_t> m_expandedNodes;
		// Members of every group row in m_flatTree, back to back.
		std::vector<Entity> m_groupMembers;
		// Groups that are open, keyed by the first entity in the run.
		std::unordered_set<std::uint32_t> m_expandedRuns;
		// Set when the selection changes: a closed group holding only part of it opens, or a
		// spawned entity picked in the viewport would be invisible here with the user having
		// hidden nothing. Only on a change, so the arrow can still close the group again.
		bool m_revealSelection = false;
		// What to reveal, captured before the tree is flattened.
		std::unordered_set<std::uint32_t> m_selectedForFlatten;
		// Drag-hover spring-loading: hovering a collapsed row mid-drag opens it, so a subtree
		// can be dropped into without breaking the drag to expand it first.
		std::uint32_t m_dragHoverEntity = 0;
		float m_dragHoverSeconds = 0.0f;
		Entity m_rangeAnchor{};
		Entity m_pendingCollapse{};
		Entity m_pendingClick{};
		bool m_pendingClickCtrl = false;
		bool m_pendingClickShift = false;

		std::optional<PendingReparent> m_pendingReparent;
		bool m_pendingDuplicate = false;
		bool m_pendingCopy = false;
		bool m_pendingCut = false;
		bool m_pendingPaste = false;
		bool m_pendingDelete = false;
		bool m_pendingGroup = false;
		bool m_pendingRename = false;

		std::unordered_set<std::uint32_t> m_knownIds;
		std::unordered_set<std::uint32_t> m_knownIdsScratch;
		std::unordered_map<std::uint32_t, double> m_spawnFlash;
		bool m_knownSeeded = false;
		std::uint64_t m_seenSelectionSerial = 0;
		double m_pulseStart = -1.0;

		bool m_dirty = false;

		int m_focusedRowIndex = -1;
		KeyboardFocusScope m_keyboardFocusScope = KeyboardFocusScope::None;
		bool m_documentOwnsEditingKeys = false;

		std::string m_typeJumpText;
		double m_typeJumpTime = -1.0;

		Entity m_scrollToEntity{};

	};
} // namespace aether::editor
