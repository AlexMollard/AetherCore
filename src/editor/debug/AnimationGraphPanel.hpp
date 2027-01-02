#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "animation/AnimationGraph.hpp"
#include "debug/DebugPanel.hpp"
#include "scene/Entity.hpp"

struct ImNodesContext;

namespace aether
{
	class World;
	struct AnimationGraphComponent;
}

namespace aether::editor
{
	// Edits one .animgraph.toml: its states on a canvas, and its parameters and whatever is picked
	// beside it. Follows the file or the character selected elsewhere, and shows the character's
	// current state while the game runs.
	class AnimationGraphPanel final : public DebugPanel
	{
	public:
		AnimationGraphPanel() = default;
		~AnimationGraphPanel() override;
		AnimationGraphPanel(const AnimationGraphPanel&) = delete;
		AnimationGraphPanel& operator=(const AnimationGraphPanel&) = delete;

		std::string_view GetName() const override
		{
			return "Animation Graph";
		}

		[[nodiscard]] bool OwnsEditingKeys() const override
		{
			return m_focused && m_visible;
		}

		void OnImGui(app::LayerContext& context) override;

		[[nodiscard]] bool HasUnsavedWork(app::LayerContext& context) const override;
		bool SaveUnsavedWork(app::LayerContext& context) override;
		bool SaveIfFocusedAndDirty(app::LayerContext& context);
		bool UndoIfFocused();
		bool RedoIfFocused();

	private:
		enum class Pick : std::uint8_t
		{
			None,
			State, // kAnyState too
			Transition,
		};

		[[nodiscard]] bool Dirty() const;
		void FollowSelection(app::LayerContext& context);
		void RequestOpen(std::string path);
		void Open(std::string path);
		// Takes over a change made to the file elsewhere, such as by an agent or git.
		void CheckFile(app::LayerContext& context);
		void DrawUnsavedPrompt(app::LayerContext& context);
		// The entity whose clips and progress are shown: the selected one, or else the first that
		// uses this graph.
		void FindUser(app::LayerContext& context);

		void DrawToolbar(app::LayerContext& context);
		void DrawSidebar();
		void DrawParameters();
		void DrawState(std::int32_t index);
		void DrawTransition(std::int32_t index);
		void DrawTransitionList(std::int32_t from);
		void DrawCanvas();
		void DrawNode(std::int32_t index);
		// Draws the transitions, and returns the one under the mouse or -1. `origin` is the screen
		// position of the grid's zero.
		std::int32_t DrawArrows(ImVec2 origin);
		void DrawAddMenu();

		void AddState(std::string_view clip, ImVec2 position);
		void Connect(std::int32_t from, std::int32_t to);
		void DeletePicked();
		void Select(Pick pick, std::int32_t index);
		// Makes the edits since the last call one undo step, once no widget is being held.
		void CommitEdit();
		void Step(std::vector<AnimationGraph>& from, std::vector<AnimationGraph>& to);

		static constexpr std::size_t kMaxUndo = 64;

		// Its own, or the canvas would share its scroll position and selection with the Material
		// window's.
		ImNodesContext* m_nodes = nullptr;

		std::string m_path;
		AnimationGraph m_graph;
		AnimationGraph m_saved;
		AnimationGraph m_committed;
		std::vector<AnimationGraph> m_undo;
		std::vector<AnimationGraph> m_redo;
		std::string m_fileText; // as last read or written
		double m_nextFileCheck = 0.0;
		std::string m_followed;
		std::string m_pendingPath;
		std::string m_status;
		bool m_focused = false;

		World* m_world = nullptr; // for this frame only, like m_user
		AnimationGraphComponent* m_user = nullptr;
		std::vector<std::string> m_clips;
		float m_clipSeconds = 0.0f; // of the state that is playing

		Pick m_pick = Pick::None;
		std::int32_t m_picked = 0;
		bool m_applyPick = false; // ImNodes does not show m_pick yet
		bool m_placeNodes = true; // ImNodes does not have the nodes' positions yet
		bool m_resetView = true;
		bool m_openAddMenu = false;
		std::optional<std::int32_t> m_connectFrom; // what the added state is to follow
		std::optional<std::int32_t> m_hoveredState;
		std::vector<ImVec2> m_nodeSizes; // by ImNodes id, as last drawn
		ImVec2 m_addAt;
		ImVec2 m_viewCentre;
		char m_addFilter[64]{};
		float m_sidebarWidth = 330.0f;

		std::string m_shownState;
		std::int32_t m_flashLink = -1;
		float m_flash = 0.0f;
	};
} // namespace aether::editor
