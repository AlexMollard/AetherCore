#pragma once

#include <cstdint>
#include <optional>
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
	// Edits one .timeline.toml: the animations of its characters and a row of keys for each
	// animated field. Follows the file or entity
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
		// A row is the index of a track, this, or below it a clip track. On screen the events come
		// first, then the clips, then the keys.
		static constexpr std::int32_t kEvents = -1;

		[[nodiscard]] static bool IsClips(std::int32_t row)
		{
			return row < kEvents;
		}
		// There and back: a clip track's index for its row, and its row for its index.
		[[nodiscard]] static std::int32_t ClipRow(std::int32_t other)
		{
			return kEvents - 1 - other;
		}
		[[nodiscard]] Timeline::ClipTrack& ClipsOf(std::int32_t row)
		{
			return m_timeline.clipTracks[static_cast<std::size_t>(ClipRow(row))];
		}
		[[nodiscard]] std::int32_t RowAt(std::int32_t slot) const;
		[[nodiscard]] std::int32_t SlotOf(std::int32_t row) const;

		// A key of a track, a clip or an event.
		struct Pick
		{
			std::int32_t row = kEvents;
			float time = 0.0f;

			[[nodiscard]] bool operator==(const Pick&) const = default;
		};
		struct Copied
		{
			Timeline::Track track; // with the one key; its component is empty for the others
			Timeline::ClipTrack clip; // with the one clip, or none
			std::string event;
			float time = 0.0f; // after the first one copied
		};
		enum class Drag : std::uint8_t
		{
			None,
			Keys,
			Box,
			ClipStart,
			ClipEnd,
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
		void DrawClipRow(app::LayerContext& context, std::int32_t row, ImVec2 min);
		void DrawLanes(app::LayerContext& context, ImVec2 min, float rowHeight);
		void DrawClip(std::int32_t row, std::size_t index, float top, float bottom, bool pointed);
		void DrawAddMenu();
		// A menu row for each of a character's animations, to put on the timeline at `time`.
		void DrawClipChoices(const std::string& child, const std::vector<Animator>& animators, float time, const std::string& wanted);
		void DrawBoneChoices(const std::string& child, const std::vector<Animator>& animators, const std::string& wanted);
		void DrawSidebar(app::LayerContext& context);
		void DrawClipDetails(app::LayerContext& context, const Pick& pick);
		void DrawClipEvents(app::LayerContext& context, std::int32_t row, const Timeline::Clip& clip);
		void DrawCurve(Timeline::Key& key);
		void HandleKeys();

		void AddClip(const std::string& child, std::string name, float length, float time);
		void SplitClip(const Pick& pick, float time);
		void TrimClip(Drag side, float time);
		// The seconds a clip's animation lasts, or 0 when its character does not have it.
		[[nodiscard]] float ClipLength(std::int32_t row, const Timeline::Clip& clip) const;
		// Where the events of a track's animations are kept: on whichever entity has them already.
		[[nodiscard]] Entity EventsOwner(std::int32_t row) const;
		void AddClipEvent(app::LayerContext& context, std::int32_t row, const Timeline::Clip& clip, float time);
		// The edge, event or playhead a few pixels from `time`, other than the picked clip's own.
		[[nodiscard]] std::optional<float> Magnet(float time) const;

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
		// Hands the viewport the selected character's bones, as they stand in the shown moment.
		void OfferBones(World& world, BonePosing& posing);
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
		std::vector<std::vector<Animator>> m_characters; // one per clip track, for this frame only
		bool m_live = false; // the game runs, and its own clock is shown

		float m_time = 0.0f;
		bool m_playing = false;
		bool m_showing = false;
		bool m_recording = false;
		TimelinePreview m_preview;
		std::string m_recordedPath; // what the windows were shown while recording
		Entity m_recordedUser{};
		float m_recordedTime = 0.0f;
		std::string m_posedChild; // how tracks name the character whose bones are offered

		std::vector<Pick> m_picks;
		std::vector<Copied> m_copied;
		Drag m_drag = Drag::None;
		Timeline m_dragFrom;
		std::vector<Pick> m_dragPicks;
		float m_dragTime = 0.0f;
		ImVec2 m_dragStart;
		float m_contextTime = 0.0f;
		std::int32_t m_contextRow = kEvents;
		std::optional<Pick> m_contextPick;
		std::int32_t m_choosingRow = kEvents; // whose animations to offer, once it is drawn
		float m_choosingTime = 0.0f;
		std::int32_t m_editedEvent = -1; // kept apart until it is done, to be one undo step
		AnimationEvent m_eventDraft;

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
