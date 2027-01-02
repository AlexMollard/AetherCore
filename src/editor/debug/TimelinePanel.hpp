#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "animation/Timeline.hpp"
#include "debug/DebugPanel.hpp"
#include "editor/TimelineEditing.hpp"
#include "scene/Entity.hpp"

namespace aether
{
	class World;
	struct TimelineComponent;
} // namespace aether

namespace aether::editor
{
	// Edits one .timeline.toml: a row of keys for each animated field. Follows the file or entity
	// selected elsewhere, shows the playhead's moment in the viewport, and makes keys of what is
	// edited anywhere in the editor while it records.
	class TimelinePanel final : public DebugPanel
	{
	public:
		std::string_view GetName() const override
		{
			return "Timeline";
		}

		[[nodiscard]] bool OwnsEditingKeys() const override
		{
			return m_focused && m_visible;
		}

		void OnImGui(app::LayerContext& context) override;

		[[nodiscard]] bool HasUnsavedWork(app::LayerContext& context) const override;
		bool SaveUnsavedWork(app::LayerContext& context) override;
		bool SaveIfFocusedAndDirty(app::LayerContext& context);
		// Recording takes the keys from anywhere, since anything edited then lands here.
		bool UndoIfFocused();
		bool RedoIfFocused();

		// Around the frame's windows. Between them the windows work on the scene itself, or, while
		// recording, on the moment that is shown.
		void BeforePanels(app::LayerContext& context);
		void AfterPanels(app::LayerContext& context);
		// The moment stays in the world only until the frame is drawn; everything else that runs
		// must find the scene itself.
		void ShowMoment(app::LayerContext& context);
		void HideMoment(app::LayerContext& context);

	private:
		static constexpr std::int32_t kEvents = -1;

		// A key of a track, or an event.
		struct Pick
		{
			std::int32_t row = kEvents;
			float time = 0.0f;

			[[nodiscard]] bool operator==(const Pick&) const = default;
		};
		struct Copied
		{
			Timeline::Track track; // with the one key; its component is empty for an event
			std::string event;
			float time = 0.0f; // after the first one copied
		};
		enum class Drag : std::uint8_t
		{
			None,
			Keys,
			Box,
		};

		[[nodiscard]] bool Dirty() const;
		void FollowSelection(app::LayerContext& context);
		void RequestOpen(std::string path);
		void Open(std::string path);
		void CheckFile();
		void DrawUnsavedPrompt(app::LayerContext& context);
		void FindUser();
		void CreateFor(app::LayerContext& context, Entity entity);

		void DrawEmpty(app::LayerContext& context);
		void DrawToolbar(app::LayerContext& context);
		void DrawTracks(app::LayerContext& context);
		void DrawRuler(ImVec2 min, float width, float height);
		void DrawRow(app::LayerContext& context, std::int32_t row, ImVec2 min);
		void DrawLanes(ImVec2 min, float rowHeight);
		void DrawAddMenu();
		void DrawSidebar();
		void DrawCurve(Timeline::Key& key);
		void HandleKeys();

		void SetTime(float time);
		void MovePicked(float delta);
		void DeletePicked();
		void CopyPicked();
		void Paste();
		void AddEvent(float time);
		[[nodiscard]] bool IsPicked(std::int32_t row, float time) const;
		[[nodiscard]] Timeline::Key* FindPicked(const Pick& pick);
		[[nodiscard]] float ToX(float time) const;
		[[nodiscard]] float ToTime(float x) const;
		// To the ruler's small ticks, unless Alt is held.
		[[nodiscard]] float Snap(float time) const;
		[[nodiscard]] bool CanShow(app::LayerContext& context) const;
		void CommitEdit();
		void Step(std::vector<Timeline>& from, std::vector<Timeline>& to);

		static constexpr std::size_t kMaxUndo = 64;

		std::string m_path;
		Timeline m_timeline;
		Timeline m_saved;
		Timeline m_committed;
		std::vector<Timeline> m_undo;
		std::vector<Timeline> m_redo;
		std::string m_fileText; // as last read or written
		double m_nextFileCheck = 0.0;
		std::string m_followed;
		std::string m_pendingPath;
		std::string m_status;
		bool m_focused = false;
		bool m_open = false; // in front, as last drawn

		World* m_world = nullptr; // for this frame only, like m_component
		TimelineComponent* m_component = nullptr;
		Entity m_owner{};    // the last selected entity with a timeline, or whose parent has one
		Entity m_selected{}; // whatever is selected now
		Entity m_user{};     // the one that is animated here
		std::vector<app::scene::TimelineTarget> m_targets; // one per track
		bool m_live = false; // the game runs, and its own clock is shown

		float m_time = 0.0f;
		bool m_playing = false;
		bool m_showing = false;
		bool m_recording = false;
		TimelinePreview m_preview;
		std::string m_recordedPath; // what the windows were shown while recording
		Entity m_recordedUser{};
		float m_recordedTime = 0.0f;

		std::vector<Pick> m_picks;
		std::vector<Copied> m_copied;
		Drag m_drag = Drag::None;
		Timeline m_dragFrom;
		std::vector<Pick> m_dragPicks;
		float m_dragTime = 0.0f;
		ImVec2 m_dragStart;
		float m_contextTime = 0.0f;
		std::int32_t m_contextRow = kEvents;

		float m_zoom = 1.0f;
		float m_viewStart = 0.0f;
		float m_laneLeft = 0.0f; // this frame's, for ToX and ToTime
		float m_pixelsPerSecond = 1.0f;
		float m_tick = 0.1f;
		float m_namesWidth = 390.0f;
		char m_addFilter[64]{};
		float m_popTime = -1.0f; // keys just made here swell for a moment
		double m_popAt = -1.0;
	};
} // namespace aether::editor
