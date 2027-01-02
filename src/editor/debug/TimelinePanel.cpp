#define IMGUI_DEFINE_MATH_OPERATORS
#include "debug/TimelinePanel.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <format>
#include <iterator>
#include <optional>
#include <utility>

#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include "AetherCore.hpp"
#include "animation/AnimationDatabase.hpp"
#include "animation/ClipCatalog.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/FieldLabel.hpp"
#include "debug/InspectorWidgets.hpp"
#include "debug/SpriteAuthoringUi.hpp"
#include "debug/ViewportWidgets.hpp"
#include "editor/UndoStack.hpp"
#include "Icons.hpp"
#include "PlayState.hpp"
#include "SceneSelection.hpp"
#include "imgui/UiAutomation.hpp"
#include "io/FileSystem.hpp"
#include "layers/AppLayer.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"

namespace aether::editor
{
	namespace
	{
		constexpr float kPad = 12.0f;
		constexpr float kGrab = 7.0f;
		constexpr float kRowGap = 2.0f;
		constexpr float kSidebar = 270.0f;
		constexpr float kShortestClip = 0.05f;

		struct Preset
		{
			const char* label;
			glm::vec4 curve;
		};
		constexpr std::array kPresets{
		        Preset{"Smooth", Timeline::kSmooth},
		        Preset{"Straight", Timeline::kLinear},
		        Preset{"Ease in", Timeline::kEaseIn},
		        Preset{"Ease out", Timeline::kEaseOut},
		        Preset{"Overshoot", Timeline::kOvershoot},
		};

		[[nodiscard]] bool Alive(const World& world, const Entity entity)
		{
			return entity.IsValid() && world.GetRegistry().valid(World::ToEntt(entity));
		}

		[[nodiscard]] std::string NameOf(const World& world, const Entity entity)
		{
			const auto* name = world.TryGet<NameComponent>(entity);
			return name != nullptr && !name->name.empty() ? name->name : std::format("Entity {}", entity.id);
		}

		// Exporters put the armature before every animation's name, as in "Armature|Walk".
		[[nodiscard]] std::string ShortClipName(const std::string_view name)
		{
			const std::size_t bar = name.rfind('|');
			return std::string(bar == std::string_view::npos || bar + 1 == name.size() ? name : name.substr(bar + 1));
		}

		[[nodiscard]] std::string LabelOf(const reflect::ComponentType& component, const reflect::FieldDesc& field)
		{
			return component.name == "Transform" && field.name == "euler" ? "Rotation" : field.meta.label.empty() ? FieldLabel(field.name) : field.meta.label;
		}

		// A value of the field in `width`, in the widgets the Inspector would use. `field` is null for
		// a bone's degrees, and for a track that finds nothing.
		bool EditValue(const reflect::FieldDesc* field, const std::int32_t channels, glm::vec4& value, const float width)
		{
			if (field != nullptr && field->type == reflect::FieldType::Bool)
			{
				bool on = value.x != 0.0f;
				const bool changed = ImGui::Checkbox("##value", &on);
				value.x = on ? 1.0f : 0.0f;
				return changed;
			}
			ImGui::SetNextItemWidth(width);
			if (field != nullptr && field->type == reflect::FieldType::Enum && field->meta.enumTable != nullptr)
			{
				bool changed = false;
				if (ImGui::BeginCombo("##value", field->meta.enumTable->NameOf(static_cast<int>(value.x)).c_str()))
				{
					for (const auto& [name, number]: field->meta.enumTable->values)
					{
						if (ImGui::Selectable(name.c_str(), number == static_cast<int>(value.x)))
						{
							value.x = static_cast<float>(number);
							changed = true;
						}
					}
					ImGui::EndCombo();
				}
				return changed;
			}
			if (field != nullptr && (field->type == reflect::FieldType::Color3 || field->type == reflect::FieldType::Color4))
			{
				const ImGuiColorEditFlags flags = ImGuiColorEditFlags_Float | ImGuiColorEditFlags_NoLabel | ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_HDR;
				return channels == 4 ? ImGui::ColorEdit4("##value", &value.x, flags) : ImGui::ColorEdit3("##value", &value.x, flags);
			}
			const bool whole = field != nullptr && (field->type == reflect::FieldType::Int || field->type == reflect::FieldType::UInt);
			const float speed = field == nullptr ? 0.5f : field->meta.speed > 0.0f ? field->meta.speed : 0.05f;
			return ImGui::DragScalarN("##value", ImGuiDataType_Float, &value.x, channels, whole ? 1.0f : speed, nullptr, nullptr, whole ? "%.0f" : "%.2f");
		}

		void Diamond(ImDrawList* drawList, const ImVec2 centre, const float radius, const ImU32 fill, const ImU32 edge)
		{
			const ImVec2 up(centre.x, centre.y - radius);
			const ImVec2 right(centre.x + radius, centre.y);
			const ImVec2 down(centre.x, centre.y + radius);
			const ImVec2 left(centre.x - radius, centre.y);
			drawList->AddQuadFilled(up, right, down, left, fill);
			drawList->AddQuad(up, right, down, left, edge, 1.5f);
		}

		[[nodiscard]] float LastTime(const Timeline& timeline)
		{
			float last = 0.0f;
			for (const Timeline::Track& track: timeline.tracks)
			{
				last = std::max(last, track.keys.back().time);
			}
			for (const Timeline::ClipTrack& track: timeline.clipTracks)
			{
				last = std::max(last, std::ranges::max(track.clips, {}, &Timeline::Clip::End).End());
			}
			return timeline.events.empty() ? last : std::max(last, timeline.events.back().time);
		}

		// So that the file says 0.5, not 0.50000006.
		[[nodiscard]] float Tidy(const float time)
		{
			return std::round(time * 10000.0f) / 10000.0f;
		}
	} // namespace

	std::int32_t TimelinePanel::RowAt(const std::int32_t slot) const
	{
		const auto clips = static_cast<std::int32_t>(m_timeline.clipTracks.size());
		return slot <= 0 ? kEvents : slot <= clips ? ClipRow(slot - 1) : slot - 1 - clips;
	}

	std::int32_t TimelinePanel::SlotOf(const std::int32_t row) const
	{
		return IsClips(row) ? ClipRow(row) + 1 : row == kEvents ? 0 : row + 1 + static_cast<std::int32_t>(m_timeline.clipTracks.size());
	}

	bool TimelinePanel::Dirty() const
	{
		return !m_path.empty() && m_timeline != m_saved;
	}

	bool TimelinePanel::HasUnsavedWork(app::LayerContext& /*context*/) const
	{
		return Dirty();
	}

	bool TimelinePanel::SaveUnsavedWork(app::LayerContext& context)
	{
		if (!Dirty())
		{
			return true;
		}
		std::string text = m_timeline.ToToml();
		if (const auto written = io::FileSystem::WriteFileText(m_path, text); !written)
		{
			m_status = written.error().ToString();
			return false;
		}
		m_fileText = std::move(text);
		m_saved = m_timeline;
		m_status.clear();
		if (auto* world = context.TryGet<World>())
		{
			PublishTimeline(*world, m_path, m_timeline);
		}
		return true;
	}

	bool TimelinePanel::SaveIfFocusedAndDirty(app::LayerContext& context)
	{
		return m_focused && Dirty() && SaveUnsavedWork(context);
	}

	void TimelinePanel::CommitEdit()
	{
		if (m_timeline == m_committed || ImGui::IsAnyItemActive() || ImGui::IsMouseDown(ImGuiMouseButton_Left))
		{
			return;
		}
		if (m_undo.size() >= kMaxUndo)
		{
			m_undo.erase(m_undo.begin());
		}
		m_undo.push_back(std::exchange(m_committed, m_timeline));
		m_redo.clear();
	}

	void TimelinePanel::Step(std::vector<Timeline>& from, std::vector<Timeline>& to)
	{
		to.push_back(std::move(m_timeline));
		m_timeline = m_committed = std::move(from.back());
		from.pop_back();
		m_picks.clear();
		m_time = std::min(m_time, m_timeline.seconds);
	}

	bool TimelinePanel::UndoIfFocused()
	{
		if (!m_focused && !m_recording)
		{
			return false;
		}
		if (m_undo.empty())
		{
			return m_recording;
		}
		Step(m_undo, m_redo);
		return true;
	}

	bool TimelinePanel::RedoIfFocused()
	{
		if (!m_focused && !m_recording)
		{
			return false;
		}
		if (m_redo.empty())
		{
			return m_recording;
		}
		Step(m_redo, m_undo);
		return true;
	}

	bool TimelinePanel::CanShow(app::LayerContext& context) const
	{
		const auto* world = context.TryGet<World>();
		const auto* play = context.TryGet<app::PlayState>();
		if (world == nullptr || !m_visible || !m_open || m_path.empty() || (play != nullptr && play->GetMode() != app::PlayState::Mode::Editing) || !Alive(*world, m_user))
		{
			return false;
		}
		const auto* component = world->TryGet<TimelineComponent>(m_user);
		return component != nullptr && io::FileSystem::ResolveAssetPath(component->path) == m_path;
	}

	void TimelinePanel::ShowMoment(app::LayerContext& context)
	{
		if ((m_showing || m_recording) && CanShow(context))
		{
			m_preview.Show(context.Get<World>(), m_user, m_timeline, m_time);
		}
	}

	void TimelinePanel::HideMoment(app::LayerContext& context)
	{
		if (auto* world = context.TryGet<World>())
		{
			m_preview.Restore(*world);
		}
	}

	void TimelinePanel::OfferBones(World& world, BonePosing& posing)
	{
		const Entity character = Alive(world, m_selected) ? CharacterOf(world, m_user, m_selected) : Entity{};
		const auto child = character.IsValid() ? app::scene::TimelineChildPath(world, m_user, character) : std::nullopt;
		const auto animators = child ? AnimatorsOf(world, character) : std::vector<Animator>{};
		const AnimationDatabase* db = animators.empty() ? nullptr : animators.front().smc->animDb;
		if (db == nullptr || !db->IsAlive())
		{
			return;
		}
		if (const auto pose = db->SampleNodeWorld(*animators.front().smc))
		{
			posing.character = character;
			posing.bones = BonesOf(db->GetNodeNames(), db->GetNodeParents(), db->GetSkinJoints(), *pose, world.Get<TransformComponent>(animators.front().entity).localToWorld);
			m_posedChild = *child;
		}
	}

	void TimelinePanel::BeforePanels(app::LayerContext& context)
	{
		auto& posing = context.Get<BonePosing>();
		posing.bones.clear();
		posing.turned.reset();
		m_recording = m_recording && CanShow(context);
		if (!m_recording || m_playing)
		{
			return;
		}
		ShowMoment(context);
		OfferBones(context.Get<World>(), posing);
		m_recordedPath = m_path;
		m_recordedUser = m_user;
		m_recordedTime = m_time;
		// shortcut: removing a component while recording lets undo bring it back with the shown
		// values, give RemoveComponentCommand the scene's own ones if that bites.
		if (auto* undo = context.TryGet<UndoStack>())
		{
			undo->SetKeyedFields([this](const std::uint32_t entity, const std::string_view component, const std::string_view field) { return m_preview.Covers(entity, component, field); });
		}
	}

	void TimelinePanel::AfterPanels(app::LayerContext& context)
	{
		if (auto* undo = context.TryGet<UndoStack>())
		{
			undo->SetKeyedFields({});
		}
		if (m_preview.Shown())
		{
			auto& world = context.Get<World>();
			for (const TimelinePreview::Change& change: m_path == m_recordedPath ? m_preview.Changes(world) : std::vector<TimelinePreview::Change>{})
			{
				if (RecordKey(m_timeline, world, m_recordedUser, m_recordedTime, change))
				{
					m_popTime = m_recordedTime;
					m_popAt = ImGui::GetTime();
				}
				else
				{
					m_status = std::format("{} was not recorded: another child is found first under that name. Give it a name of its own.", NameOf(world, change.target.entity));
				}
			}
			if (const auto& posing = context.Get<BonePosing>(); posing.turned && m_path == m_recordedPath)
			{
				TurnBone(m_timeline, m_posedChild, posing.picked, m_recordedTime, *posing.turned);
				m_popTime = m_recordedTime;
				m_popAt = ImGui::GetTime();
			}
			HideMoment(context);
		}
		if (!m_path.empty())
		{
			CommitEdit();
		}
		ShowMoment(context);
	}

	void TimelinePanel::FollowSelection(app::LayerContext& context)
	{
		const auto* selection = context.TryGet<SceneSelection>();
		m_selected = {};
		if (selection == nullptr || m_world == nullptr)
		{
			return;
		}
		std::string path;
		if (selection->HasAsset())
		{
			path = selection->SelectedAsset().path;
		}
		else if (Alive(*m_world, selection->Primary()))
		{
			m_selected = selection->Primary();
			for (Entity entity = m_selected; Alive(*m_world, entity);)
			{
				if (const auto* component = m_world->TryGet<TimelineComponent>(entity); component != nullptr && !component->path.empty())
				{
					m_owner = entity;
					path = io::FileSystem::ResolveAssetPath(component->path);
					break;
				}
				const auto* hierarchy = m_world->TryGet<HierarchyComponent>(entity);
				entity = hierarchy != nullptr ? hierarchy->parent : Entity{};
			}
		}
		// Only a new selection, so that one opened from here stays.
		if (path != m_followed)
		{
			m_followed = path;
			if (spriteui::MatchesRole(spriteui::AssetRole::Timeline, path))
			{
				RequestOpen(path);
			}
		}
	}

	void TimelinePanel::RequestOpen(std::string path)
	{
		if (path == m_path)
		{
			return;
		}
		if (Dirty())
		{
			m_pendingPath = std::move(path);
			return;
		}
		Open(std::move(path));
	}

	void TimelinePanel::Open(std::string path)
	{
		m_status.clear();
		auto text = io::FileSystem::ReadFileText(path);
		auto timeline = text ? Timeline::Parse(*text) : Expected<Timeline>(std::unexpected(text.error()));
		if (!timeline)
		{
			m_status = std::format("{} could not be opened: {}", spriteui::DisplayName(path), timeline.error().ToString());
			return;
		}
		if (path != m_path)
		{
			m_time = m_viewStart = 0.0f;
			m_zoom = 1.0f;
			m_playing = m_recording = m_showing = false;
		}
		m_path = std::move(path);
		m_fileText = std::move(*text);
		m_timeline = m_saved = m_committed = std::move(*timeline);
		m_time = std::min(m_time, m_timeline.seconds);
		m_undo.clear();
		m_redo.clear();
		m_picks.clear();
		m_drag = Drag::None;
	}

	void TimelinePanel::CheckFile()
	{
		if (m_path.empty() || ImGui::GetTime() < m_nextFileCheck || ImGui::IsAnyItemActive())
		{
			return;
		}
		m_nextFileCheck = ImGui::GetTime() + 1.0;
		auto text = io::FileSystem::ReadFileText(m_path);
		if (!text || *text == m_fileText)
		{
			return;
		}
		auto timeline = Timeline::Parse(*text);
		if (!timeline)
		{
			return; // perhaps half written; the next look decides
		}
		m_fileText = std::move(*text);
		if (Dirty())
		{
			m_saved = std::move(*timeline);
			m_status = "The file was changed elsewhere. Save replaces that change, Revert takes it.";
			return;
		}
		// An undo step like any other edit.
		m_timeline = m_saved = std::move(*timeline);
		m_time = std::min(m_time, m_timeline.seconds);
		m_picks.clear();
		m_drag = Drag::None;
		if (m_world != nullptr)
		{
			PublishTimeline(*m_world, m_path, m_timeline);
		}
	}

	void TimelinePanel::DrawUnsavedPrompt(app::LayerContext& context)
	{
		if (m_pendingPath.empty())
		{
			return;
		}
		ImGui::OpenPopup("Unsaved timeline");
		if (!ImGui::BeginPopupModal("Unsaved timeline", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			return;
		}
		ImGui::Text("%s has changes that are not saved.", spriteui::DisplayName(m_path).c_str());
		ImGui::TextDisabled("Opening %s would lose them.", spriteui::DisplayName(m_pendingPath).c_str());
		ImGui::Spacing();
		const bool save = chrome::PrimaryButton(ICON_FA_FLOPPY_DISK "  Save and open", ImVec2(150.0f, 0.0f));
		ImGui::SameLine();
		const bool discard = chrome::GhostButton("Discard", ImVec2(110.0f, 0.0f));
		ImGui::SameLine();
		const bool keep = chrome::GhostButton("Keep editing", ImVec2(130.0f, 0.0f));
		if (save || discard || keep)
		{
			const std::string next = std::exchange(m_pendingPath, {});
			if (discard || (save && SaveUnsavedWork(context)))
			{
				Open(next);
			}
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}

	void TimelinePanel::FindUser()
	{
		m_component = nullptr;
		m_targets.assign(m_timeline.tracks.size(), {});
		m_characters.assign(m_timeline.clipTracks.size(), {});
		if (m_world == nullptr || m_path.empty())
		{
			m_user = {};
			return;
		}
		const auto uses = [&](const Entity entity)
		{
			const auto* component = Alive(*m_world, entity) ? m_world->TryGet<TimelineComponent>(entity) : nullptr;
			return component != nullptr && io::FileSystem::ResolveAssetPath(component->path) == m_path;
		};
		m_user = uses(m_owner) ? m_owner : uses(m_user) ? m_user : Entity{};
		if (!m_user.IsValid())
		{
			for (const auto entity: m_world->View<TimelineComponent>())
			{
				if (uses(World::FromEntt(entity)))
				{
					m_user = World::FromEntt(entity);
					break;
				}
			}
		}
		if (m_user.IsValid())
		{
			m_component = m_world->TryGet<TimelineComponent>(m_user);
			std::ranges::transform(m_timeline.tracks, m_targets.begin(), [&](const Timeline::Track& track) { return app::scene::FindTimelineTarget(*m_world, m_user, track); });
			std::ranges::transform(m_timeline.clipTracks, m_characters.begin(), [&](const Timeline::ClipTrack& track) { return app::scene::TimelineAnimators(*m_world, m_user, track.child); });
		}
	}

	void TimelinePanel::CreateFor(app::LayerContext& context, const Entity entity)
	{
		std::string name = NameOf(*m_world, entity);
		std::ranges::replace_if(name, [](const char c) { return std::isalnum(static_cast<unsigned char>(c)) == 0 && c != '-' && c != ' '; }, '_');
		std::string path = std::format("project://animations/{}.timeline.toml", name);
		for (int number = 2; io::FileSystem::ReadFileText(path).has_value(); ++number)
		{
			path = std::format("project://animations/{} {}.timeline.toml", name, number);
		}
		if (const auto written = io::FileSystem::WriteFileText(path, Timeline{}.ToToml()); !written)
		{
			m_status = written.error().ToString();
			return;
		}
		AssignTimeline(context.services, *m_world, entity, path);
		m_owner = entity;
		RequestOpen(io::FileSystem::ResolveAssetPath(path));
	}

	void TimelinePanel::OnImGui(app::LayerContext& context)
	{
		if (!m_visible)
		{
			return;
		}
		ImGui::SetNextWindowSize(ImVec2(1100.0f, 420.0f), ImGuiCond_FirstUseEver);
		m_open = BeginWindow(UnsavedMark(Dirty()));
		m_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
		if (!m_open)
		{
			ImGui::End();
			return;
		}
		m_world = context.TryGet<World>();
		FollowSelection(context);
		CheckFile();
		DrawUnsavedPrompt(context);
		FindUser();

		const auto* play = context.TryGet<app::PlayState>();
		m_live = m_component != nullptr && play != nullptr && play->IsPlaying();
		if (m_live)
		{
			m_playing = false;
			m_time = std::clamp(m_component->time, 0.0f, m_timeline.seconds);
		}
		else if (m_playing && CanShow(context))
		{
			m_time += ImGui::GetIO().DeltaTime;
			if (m_time >= m_timeline.seconds)
			{
				m_time = std::fmod(m_time, m_timeline.seconds);
			}
			if (auto* engine = context.TryGet<AetherCore>())
			{
				engine->RequestActivity();
			}
		}
		else
		{
			m_playing = false;
		}

		if (m_path.empty())
		{
			DrawEmpty(context);
		}
		else
		{
			DrawToolbar(context);
			spriteui::DrawStatus(m_status, true);
			const float side = std::min(kSidebar, ImGui::GetContentRegionAvail().x * 0.35f);
			ImGui::BeginChild("##timeline", ImVec2(-side - 8.0f, 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
			DrawTracks(context);
			ImGui::EndChild();
			ImGui::SameLine(0.0f, 8.0f);
			ImGui::BeginChild("##key", ImVec2(0.0f, 0.0f));
			DrawSidebar(context);
			ImGui::EndChild();
			HandleKeys();
		}
		ImGui::End();
	}

	void TimelinePanel::DrawEmpty(app::LayerContext& context)
	{
		const bool selected = m_world != nullptr && m_selected.IsValid();
		chrome::EmptyState(ICON_FA_TIMELINE, "No timeline open", selected ? "Makes a file of keyframes that moves, lights or changes this entity and its children." : "Select the door, lamp or camera to animate, or pick a timeline in Files.");
		const std::string create = selected ? std::format("{}  Animate {}###create", ICON_FA_PLUS, NameOf(*m_world, m_selected)) : std::string{};
		const char* open = ICON_FA_FOLDER_OPEN "  Open";
		const float width = chrome::ButtonWidth(open) + (selected ? chrome::ButtonWidth(create.c_str()) + ImGui::GetStyle().ItemSpacing.x : 0.0f);
		ImGui::SetCursorPosX(std::max(0.0f, (ImGui::GetWindowWidth() - width) * 0.5f));
		if (selected)
		{
			if (chrome::PrimaryButton(create.c_str()))
			{
				CreateFor(context, m_selected);
			}
			ImGui::SameLine();
		}
		if (const auto opened = spriteui::OpenAssetButton(context, open, {spriteui::AssetRole::Timeline}); opened.changed)
		{
			RequestOpen(opened.path);
		}
		spriteui::DrawStatus(m_status, true);
	}

	void TimelinePanel::DrawToolbar(app::LayerContext& context)
	{
		const std::string file = spriteui::DisplayName(m_path);
		const std::string user = m_user.IsValid() ? std::format("{}{}", m_live ? "Running on " : "Animates ", NameOf(*m_world, m_user)) : "Nothing in the scene uses it";
		chrome::PanelHeader(file.substr(0, file.find('.')).c_str(), user.c_str(), ICON_FA_TIMELINE);
		ImGui::SetItemTooltip("%s", m_path.c_str());

		const float edge = ImGui::GetFrameHeight();
		const ImVec2 square(edge * 1.25f, edge);
		ImGui::BeginDisabled(!m_user.IsValid());
		if (chrome::GhostIconButton(ICON_FA_BACKWARD, "##start", square))
		{
			SetTime(0.0f);
		}
		ImGui::SetItemTooltip("Back to the start");
		ImGui::SameLine(0.0f, 2.0f);
		const bool running = m_live ? m_component->playing : m_playing;
		if (chrome::GhostIconButton(running ? ICON_FA_PAUSE : ICON_FA_PLAY, "##play", square, running ? chrome::kAccentHi : chrome::kText))
		{
			if (!m_live)
			{
				m_playing = !running;
				m_showing = true;
			}
			else if (running)
			{
				StopTimeline(*m_component);
			}
			else
			{
				PlayTimeline(*m_component);
			}
		}
		ImGui::SetItemTooltip("%s", running ? "Pause" : "Play it in the viewport, again and again");
		ImGui::SameLine(0.0f, 2.0f);

		ImGui::BeginDisabled(m_live);
		if (m_recording ? iw::DangerButton(ICON_FA_CIRCLE "  Recording###record") : chrome::GhostButton(ICON_FA_CIRCLE "  Record###record", ImVec2(0.0f, 0.0f), chrome::kError))
		{
			m_recording = !m_recording;
			m_showing = m_showing || m_recording;
			m_playing = false;
		}
		ImGui::SetItemTooltip("While it is on, whatever you move or change on the entity and its children becomes a key at the playhead.\nSelect a character to pick its bones in the viewport and turn them.\nThe scene itself stays as it is.");
		ImGui::SameLine(0.0f, 2.0f);
		if (chrome::GhostButton(ICON_FA_EYE "  Show###show", ImVec2(0.0f, 0.0f), m_showing ? chrome::kAccentHi : chrome::kMuted))
		{
			m_showing = !m_showing;
			m_playing = m_recording = false;
		}
		ImGui::SetItemTooltip("%s", m_showing ? "The viewport shows the playhead's moment. Click to see the scene as it is saved." : "Show the playhead's moment in the viewport");
		ImGui::EndDisabled();
		ImGui::EndDisabled();

		const float number = ImGui::GetFontSize() * 5.0f;
		chrome::SameLineOrWrap(number * 3.0f, 14.0f);
		float time = m_time;
		ImGui::SetNextItemWidth(number);
		if (ImGui::DragFloat("##time", &time, 0.01f, 0.0f, m_timeline.seconds, "%.2f s", ImGuiSliderFlags_AlwaysClamp))
		{
			SetTime(time);
		}
		ImGui::SetItemTooltip("The playhead");
		ImGui::SameLine(0.0f, 6.0f);
		ImGui::AlignTextToFramePadding();
		ImGui::TextDisabled("of");
		ImGui::SameLine(0.0f, 6.0f);
		ImGui::SetNextItemWidth(number);
		ImGui::DragFloat("##length", &m_timeline.seconds, 0.02f, std::max(0.05f, LastTime(m_timeline)), 3600.0f, "%.2f s", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SetItemTooltip("How long it is, at least up to its last key or clip");
		m_time = std::min(m_time, m_timeline.seconds);

		chrome::SameLineOrWrap(chrome::ButtonWidth(ICON_FA_FLOPPY_DISK "  Save") * 3.5f, 14.0f);
		ImGui::BeginDisabled(!Dirty());
		if (chrome::PrimaryButton(ICON_FA_FLOPPY_DISK "  Save"))
		{
			SaveUnsavedWork(context);
		}
		ImGui::SetItemTooltip("Write the file and update everything that uses it, also in a running game");
		ImGui::SameLine();
		if (chrome::OutlineButton(ICON_FA_ROTATE_LEFT "  Revert"))
		{
			Open(m_path);
		}
		ImGui::SetItemTooltip("Go back to what the file holds");
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (const auto opened = spriteui::OpenAssetButton(context, ICON_FA_FOLDER_OPEN "  Open", {spriteui::AssetRole::Timeline}); opened.changed)
		{
			RequestOpen(opened.path);
		}
		ImGui::Dummy(ImVec2(0.0f, 2.0f));
	}

	void TimelinePanel::SetTime(const float time)
	{
		m_time = std::clamp(time, 0.0f, m_timeline.seconds);
		m_playing = false;
		m_showing = true;
		if (m_live)
		{
			SeekTimeline(*m_component, m_time);
		}
	}

	float TimelinePanel::ToX(const float time) const
	{
		return m_laneLeft + kPad + (time - m_viewStart) * m_pixelsPerSecond;
	}

	float TimelinePanel::ToTime(const float x) const
	{
		return m_viewStart + (x - m_laneLeft - kPad) / m_pixelsPerSecond;
	}

	float TimelinePanel::Snap(const float time) const
	{
		const float step = m_tick * 0.2f;
		const float snapped = ImGui::GetIO().KeyAlt ? time : std::round(time / step) * step;
		return std::clamp(Tidy(snapped), 0.0f, m_timeline.seconds);
	}

	void TimelinePanel::DrawTracks(app::LayerContext& context)
	{
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		const ImVec2 room = ImGui::GetContentRegionAvail();
		const float rowHeight = ImGui::GetFrameHeight() + kRowGap;
		const float names = std::min(m_namesWidth, room.x * 0.5f);
		const float width = std::max(40.0f, room.x - names - ImGui::GetStyle().ScrollbarSize);
		m_laneLeft = origin.x + names;
		const float fit = (width - kPad * 2.0f) / m_timeline.seconds;
		m_pixelsPerSecond = fit * m_zoom;
		m_viewStart = std::clamp(m_viewStart, 0.0f, m_timeline.seconds * (1.0f - 1.0f / m_zoom));

		const ImGuiIO& io = ImGui::GetIO();
		if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && io.MousePos.x > m_laneLeft)
		{
			if (io.KeyCtrl && io.MouseWheel != 0.0f)
			{
				const float under = ToTime(io.MousePos.x);
				m_zoom = std::clamp(m_zoom * std::pow(1.2f, io.MouseWheel), 1.0f, 200.0f);
				m_pixelsPerSecond = fit * m_zoom;
				m_viewStart = under - (io.MousePos.x - m_laneLeft - kPad) / m_pixelsPerSecond;
			}
			const float sideways = io.MouseWheelH + (io.KeyShift ? io.MouseWheel : 0.0f);
			m_viewStart -= sideways * 60.0f / m_pixelsPerSecond;
			if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
			{
				m_viewStart -= io.MouseDelta.x / m_pixelsPerSecond;
			}
			m_viewStart = std::clamp(m_viewStart, 0.0f, m_timeline.seconds * (1.0f - 1.0f / m_zoom));
		}
		constexpr std::array kTicks{0.01f, 0.02f, 0.05f, 0.1f, 0.2f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 30.0f, 60.0f, 300.0f};
		const auto tick = std::ranges::find_if(kTicks, [&](const float seconds) { return seconds * m_pixelsPerSecond >= 64.0f; });
		m_tick = tick != kTicks.end() ? *tick : kTicks.back();

		DrawAddMenu();
		DrawRuler(ImVec2(m_laneLeft, origin.y), width, rowHeight);

		ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + rowHeight));
		ImGui::BeginChild("##rows", ImVec2(room.x, 0.0f), ImGuiChildFlags_None, io.KeyCtrl || io.KeyShift ? ImGuiWindowFlags_NoScrollWithMouse : ImGuiWindowFlags_None);
		const ImVec2 top = ImGui::GetCursorScreenPos();
		const auto rows = static_cast<std::int32_t>(m_timeline.tracks.size() + m_timeline.clipTracks.size()) + 1;
		// A row can go as it is drawn, and the ones below it move up.
		for (std::int32_t slot = 0; slot < 1 + static_cast<std::int32_t>(m_timeline.clipTracks.size() + m_timeline.tracks.size()); ++slot)
		{
			const std::int32_t row = RowAt(slot);
			const ImVec2 at(top.x, top.y + static_cast<float>(slot) * rowHeight);
			ImGui::PushID(row);
			if (IsClips(row))
			{
				DrawClipRow(context, row, at);
			}
			else
			{
				DrawRow(context, row, at);
			}
			ImGui::PopID();
		}
		ImGui::SetCursorScreenPos(ImVec2(m_laneLeft, top.y));
		app::NameNextWidget("Keys");
		ImGui::InvisibleButton("##lanes", ImVec2(width, std::max(static_cast<float>(rows) * rowHeight, ImGui::GetWindowHeight() - 4.0f)), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
		DrawLanes(context, ImVec2(m_laneLeft, top.y), rowHeight);
		ImGui::EndChild();
	}

	void TimelinePanel::DrawRuler(const ImVec2 min, const float width, const float height)
	{
		const ImVec2 max(min.x + width, min.y + height - kRowGap);
		ImGui::SetCursorScreenPos(min);
		app::NameNextWidget("Ruler");
		ImGui::InvisibleButton("##ruler", ImVec2(width, height - kRowGap));
		if (ImGui::IsItemActive())
		{
			SetTime(Snap(ToTime(ImGui::GetIO().MousePos.x)));
		}
		if (ImGui::IsItemHovered() || ImGui::IsItemActive())
		{
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
		}
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, chrome::U32(chrome::kPanel), 3.0f);
		drawList->PushClipRect(min, max, true);
		drawList->AddRectFilled(ImVec2(ToX(m_timeline.seconds), min.y), max, chrome::U32(chrome::WithAlpha(chrome::kBg, 0.6f)));
		const float small = m_tick * 0.2f;
		const float font = ImGui::GetFontSize() * 0.82f;
		const auto first = static_cast<int>(std::floor(ToTime(min.x) / small));
		const auto last = static_cast<int>(std::ceil(ToTime(max.x) / small));
		for (int index = std::max(0, first); index <= last; ++index)
		{
			const bool big = index % 5 == 0;
			const float x = std::round(ToX(static_cast<float>(index) * small));
			drawList->AddLine(ImVec2(x, big ? min.y + height * 0.45f : max.y - height * 0.2f), ImVec2(x, max.y), chrome::U32(chrome::WithAlpha(chrome::kMuted, big ? 0.7f : 0.35f)));
			if (big)
			{
				chrome::TextSized(drawList, font, ImVec2(x + 4.0f, min.y + 2.0f), chrome::kMuted, std::format("{:g}", std::round(static_cast<float>(index) * small * 100.0f) / 100.0f).c_str());
			}
		}
		const float x = ToX(m_time);
		const ImU32 head = chrome::U32(m_recording ? chrome::kError : chrome::kAccentHi);
		drawList->AddTriangleFilled(ImVec2(x - 6.0f, max.y - 10.0f), ImVec2(x + 6.0f, max.y - 10.0f), ImVec2(x, max.y), head);
		drawList->PopClipRect();
	}

	void TimelinePanel::DrawRow(app::LayerContext& context, const std::int32_t row, const ImVec2 min)
	{
		const float edge = ImGui::GetFrameHeight();
		const float font = ImGui::GetFontSize();
		const float right = m_laneLeft - 8.0f;
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		ImGui::SetCursorScreenPos(min);
		if (row == kEvents)
		{
			drawList->AddText(ImVec2(min.x + 4.0f, min.y + ImGui::GetStyle().FramePadding.y), chrome::U32(chrome::kAccent), ICON_FA_BELL);
			ImGui::SetCursorScreenPos(ImVec2(min.x + font * 1.8f, min.y));
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted("Events");
			ImGui::SetItemTooltip("Names that scripts read as they are passed, for a sound or a spark");
			ImGui::SetCursorScreenPos(ImVec2(right - edge, min.y));
			if (chrome::GhostIconButton(ICON_FA_PLUS, "##addEvent", ImVec2(edge, edge)))
			{
				AddEvent(m_time);
			}
			ImGui::SetItemTooltip("Add an event at the playhead");
			return;
		}

		const auto index = static_cast<std::size_t>(row);
		const app::scene::TimelineTarget& target = m_targets[index];
		const Timeline::Track& track = m_timeline.tracks[index];
		const bool isField = target.component != nullptr;
		const bool found = isField || (m_user.IsValid() && app::scene::HasTimelineBone(*m_world, m_user, track));
		const float valueWidth = std::min(font * (track.channels == 1 ? 5.0f : 3.9f * static_cast<float>(track.channels)), (right - min.x) * 0.5f);
		const float labelWidth = std::max(font * 3.0f, right - min.x - valueWidth - edge - 10.0f);

		const auto* component = reflect::FindComponentType(track.component);
		const std::string owner = !track.child.empty() ? track.child.substr(track.child.rfind('/') + 1) : m_user.IsValid() ? NameOf(*m_world, m_user) : track.component;
		const std::string field = isField ? LabelOf(*target.component, *target.field) : track.IsBone() ? track.field : FieldLabel(track.field);
		app::NameNextWidget(std::format("{} {}", owner, field).c_str());
		if (ImGui::InvisibleButton("##name", ImVec2(labelWidth, edge)) && found)
		{
			if (auto* selection = context.TryGet<SceneSelection>())
			{
				selection->Select(isField ? target.entity : app::scene::FindTimelineChild(*m_world, m_user, track.child));
			}
			if (!isField)
			{
				context.Get<BonePosing>().picked = track.field;
			}
		}
		if (ImGui::IsItemHovered())
		{
			drawList->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), chrome::U32(chrome::kHoverBg), 3.0f);
		}
		const std::string place = std::format("{}{}{}: {}", track.child, track.child.empty() ? "" : "  ", track.component, field);
		ImGui::SetItemTooltip("%s\n%s", place.c_str(), isField ? "Click to select the entity" : found ? "Degrees on top of the animation. Click to pick the bone, and turn it in the viewport while recording." : m_user.IsValid() ? "Nothing here has this, so the track does nothing" : "Nothing in the scene uses this timeline");
		drawList->PushClipRect(min, ImVec2(min.x + labelWidth, min.y + edge), true);
		const float y = min.y + ImGui::GetStyle().FramePadding.y;
		const bool missing = !found && m_user.IsValid();
		drawList->AddText(ImVec2(min.x + 4.0f, y), chrome::U32(missing ? chrome::kWarning : chrome::kAccent), missing ? ICON_FA_TRIANGLE_EXCLAMATION : track.IsBone() ? ICON_FA_BONE : component != nullptr ? component->icon.c_str() : ICON_FA_TIMELINE);
		const float x = min.x + font * 1.8f;
		drawList->AddText(ImVec2(x, y), chrome::U32(missing ? chrome::kWarning : chrome::kText), field.c_str());
		drawList->AddText(ImVec2(x + ImGui::CalcTextSize(field.c_str()).x + 8.0f, y), chrome::U32(chrome::kMuted), owner.c_str());
		drawList->PopClipRect();

		ImGui::SetCursorScreenPos(ImVec2(right - edge - 4.0f - valueWidth, min.y));
		glm::vec4 value = track.Sample(m_time, isField && app::scene::TimelineSteps(*target.field));
		ImGui::BeginDisabled(m_playing || m_live);
		if (EditValue(target.field, track.channels, value, valueWidth))
		{
			m_timeline.tracks[index].SetKey(m_time, value);
			m_showing = true;
			m_popTime = m_time;
			m_popAt = ImGui::GetTime();
		}
		ImGui::EndDisabled();
		ImGui::SetItemTooltip("The value at the playhead. Changing it sets a key there.");
		ImGui::SetCursorScreenPos(ImVec2(right - edge, min.y));
		if (chrome::GhostIconButton(ICON_FA_XMARK, "##remove", ImVec2(edge, edge)))
		{
			m_picks.clear();
			for (const Timeline::Key& key: track.keys)
			{
				m_picks.push_back({.row = row, .time = key.time});
			}
			m_drag = Drag::None;
			DeletePicked();
		}
		ImGui::SetItemTooltip("Stop animating this");
	}

	void TimelinePanel::DrawClipRow(app::LayerContext& context, const std::int32_t row, const ImVec2 min)
	{
		const float edge = ImGui::GetFrameHeight();
		const float right = m_laneLeft - 8.0f;
		const float labelWidth = right - min.x - edge * 2.0f - 6.0f;
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		// Copied: a choice made below may add a track, which moves this one.
		const Timeline::ClipTrack track = ClipsOf(row);
		const std::vector<Animator> animators = m_characters[static_cast<std::size_t>(ClipRow(row))];
		const std::string owner = !track.child.empty() ? track.child.substr(track.child.rfind('/') + 1) : m_user.IsValid() ? NameOf(*m_world, m_user) : std::string{};

		ImGui::SetCursorScreenPos(min);
		app::NameNextWidget(std::format("{} Animations", owner).c_str());
		if (ImGui::InvisibleButton("##name", ImVec2(labelWidth, edge)) && !animators.empty())
		{
			if (auto* selection = context.TryGet<SceneSelection>())
			{
				selection->Select(app::scene::FindTimelineChild(*m_world, m_user, track.child));
			}
		}
		if (ImGui::IsItemHovered())
		{
			drawList->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), chrome::U32(chrome::kHoverBg), 3.0f);
		}
		ImGui::SetItemTooltip("%s", !animators.empty() ? "Its imported animations, over whatever it does otherwise.\nClick to select the character" : m_user.IsValid() ? "No character is found here, so these animations do nothing" : "Nothing in the scene uses this timeline");
		drawList->PushClipRect(min, ImVec2(min.x + labelWidth, min.y + edge), true);
		const float x = min.x + ImGui::GetFontSize() * 1.8f;
		const float y = min.y + ImGui::GetStyle().FramePadding.y;
		const bool missing = animators.empty() && m_user.IsValid();
		drawList->AddText(ImVec2(min.x + 4.0f, y), chrome::U32(missing ? chrome::kWarning : chrome::kAccent), missing ? ICON_FA_TRIANGLE_EXCLAMATION : ICON_FA_PERSON_RUNNING);
		drawList->AddText(ImVec2(x, y), chrome::U32(missing ? chrome::kWarning : chrome::kText), "Animations");
		drawList->AddText(ImVec2(x + ImGui::CalcTextSize("Animations").x + 8.0f, y), chrome::U32(chrome::kMuted), owner.c_str());
		drawList->PopClipRect();

		ImGui::SetCursorScreenPos(ImVec2(right - edge, min.y));
		const bool remove = chrome::GhostIconButton(ICON_FA_XMARK, "##remove", ImVec2(edge, edge));
		ImGui::SetItemTooltip("Take all of them off the timeline");
		ImGui::SetCursorScreenPos(ImVec2(right - edge * 2.0f - 2.0f, min.y));
		ImGui::BeginDisabled(animators.empty());
		const bool pressed = chrome::GhostIconButton(ICON_FA_PLUS, "##addClip", ImVec2(edge, edge));
		ImGui::EndDisabled();
		ImGui::SetItemTooltip("Add an animation at the playhead");
		if (pressed)
		{
			m_choosingTime = m_time;
		}
		const bool asked = m_choosingRow == row && !animators.empty();
		if (asked)
		{
			m_choosingRow = kEvents;
		}
		const bool menu = viewportui::BeginMenu("##clips", pressed || asked, 260.0f);
		if (menu)
		{
			ImGui::BeginChild("##clipList", ImVec2(260.0f, ImGui::GetFontSize() * 18.0f));
			DrawClipChoices(track.child, animators, m_choosingTime, {});
			ImGui::EndChild();
		}
		viewportui::EndMenu(menu);
		if (remove)
		{
			m_picks.clear();
			for (const Timeline::Clip& clip: track.clips)
			{
				m_picks.push_back({.row = row, .time = clip.time});
			}
			m_drag = Drag::None;
			DeletePicked();
		}
	}

	void TimelinePanel::DrawClipChoices(const std::string& child, const std::vector<Animator>& animators, const float time, const std::string& wanted)
	{
		if (animators.empty())
		{
			return;
		}
		const ClipSource source(*animators.front().smc, animators.front().entity, nullptr);
		bool titled = false;
		for (std::uint32_t clip = 0; clip < source.ClipCount(); ++clip)
		{
			std::string name(source.ClipName(clip));
			if (name.empty() || (!wanted.empty() && !spriteui::Lower("animation " + name).contains(wanted)))
			{
				continue;
			}
			if (!std::exchange(titled, true))
			{
				viewportui::MenuCaption("Animations");
			}
			ImGui::PushID(static_cast<int>(clip));
			const bool chosen = viewportui::MenuRow(ICON_FA_PERSON_RUNNING, ShortClipName(name).c_str(), {.shortcut = std::format("{:.2f} s", source.Duration(clip)).c_str()});
			ImGui::SetItemTooltip("%s", name.c_str());
			if (chosen)
			{
				AddClip(child, std::move(name), source.Duration(clip), time);
				ImGui::CloseCurrentPopup();
			}
			ImGui::PopID();
		}
	}

	void TimelinePanel::DrawClip(const std::int32_t row, const std::size_t index, const float top, const float bottom, const bool pointed)
	{
		const Timeline::ClipTrack& track = ClipsOf(row);
		const Timeline::Clip& clip = track.clips[index];
		const float length = ClipLength(row, clip);
		const bool picked = IsPicked(row, clip.time);
		const bool missing = length <= 0.0f && m_user.IsValid();
		const ImVec2 min(ToX(clip.time), top + 1.0f);
		const ImVec2 max(std::max(min.x + 2.0f, ToX(clip.End()) - 1.0f), bottom - 1.0f);
		const ImVec4 tint = missing ? chrome::kWarning : chrome::kAccent;
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, chrome::U32(chrome::WithAlpha(tint, picked ? 0.55f : pointed ? 0.42f : 0.30f)), 3.0f);
		drawList->PushClipRect(min, max, true);

		const auto [fadeIn, fadeOut] = track.Fades(index);
		const ImU32 shade = chrome::U32(chrome::WithAlpha(chrome::kBg, 0.45f));
		const float in = min.x + fadeIn * m_pixelsPerSecond;
		const float out = max.x - fadeOut * m_pixelsPerSecond;
		drawList->AddTriangleFilled(min, ImVec2(in, min.y), ImVec2(min.x, max.y), shade);
		drawList->AddTriangleFilled(ImVec2(out, min.y), ImVec2(max.x, min.y), max, shade);

		const auto toX = [&](const float moment) { return ToX(clip.time + (moment - clip.from) / clip.speed); };
		if (length > 0.0f && length / clip.speed * m_pixelsPerSecond > 4.0f)
		{
			const float last = clip.from + clip.seconds * clip.speed;
			for (float lap = (std::floor(clip.from / length) + 1.0f) * length; lap < last - Timeline::kSameTime; lap += length)
			{
				const float x = std::round(toX(lap));
				drawList->AddLine(ImVec2(x, min.y), ImVec2(x, max.y), chrome::U32(chrome::WithAlpha(chrome::kBg, 0.8f)), 2.0f);
			}
			const Entity owner = EventsOwner(row);
			const auto* component = owner.IsValid() ? m_world->TryGet<AnimationEventsComponent>(owner) : nullptr;
			for (const AnimationEvent& event: component != nullptr ? component->events : std::vector<AnimationEvent>{})
			{
				if (event.clip != clip.name || event.time > length)
				{
					continue;
				}
				for (float moment = event.time + std::ceil((clip.from - event.time) / length) * length; moment <= last; moment += length)
				{
					const float x = toX(moment);
					drawList->AddTriangleFilled(ImVec2(x - 4.0f, max.y), ImVec2(x, max.y - 7.0f), ImVec2(x + 4.0f, max.y), chrome::U32(chrome::kWarning));
				}
			}
		}
		drawList->PopClipRect();
		const std::string name = ShortClipName(clip.name);
		const std::string label = missing ? std::format("{}  {}", ICON_FA_TRIANGLE_EXCLAMATION, name) : name;
		const float labelX = std::max(min.x, ImGui::GetItemRectMin().x) + 7.0f;
		const float labelEnd = index + 1 < track.clips.size() ? std::min(max.x, ToX(track.clips[index + 1].time)) : max.x;
		drawList->PushClipRect(min, ImVec2(labelEnd - 3.0f, max.y), true);
		drawList->AddText(ImVec2(labelX, (top + bottom - ImGui::GetFontSize()) * 0.5f), chrome::U32(chrome::kText), label.c_str());
		drawList->PopClipRect();
		drawList->AddRect(min, max, chrome::U32(picked ? chrome::kAccentHi : chrome::WithAlpha(tint, 0.8f)), 3.0f, ImDrawFlags_None, picked ? 2.0f : 1.0f);
	}

	void TimelinePanel::DrawLanes(app::LayerContext& context, const ImVec2 min, const float rowHeight)
	{
		const ImGuiIO& io = ImGui::GetIO();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const ImVec2 max = ImGui::GetItemRectMax();
		const bool hovered = ImGui::IsItemHovered();
		const bool held = ImGui::IsItemActive();
		const auto centre = [&](const std::int32_t row) { return min.y + (static_cast<float>(SlotOf(row)) + 0.5f) * rowHeight - kRowGap * 0.5f; };
		const auto rows = static_cast<std::int32_t>(m_timeline.tracks.size());
		const auto rowAt = [&](const float y) { return RowAt(static_cast<std::int32_t>(std::floor((y - min.y) / rowHeight))); };

		std::optional<Pick> under;
		Drag grip = Drag::Keys;
		const std::int32_t hoveredRow = hovered ? rowAt(io.MousePos.y) : rows;
		if (hoveredRow < rows)
		{
			float nearest = kGrab;
			const auto look = [&](const float time)
			{
				if (const float away = std::abs(ToX(time) - io.MousePos.x); away <= nearest)
				{
					nearest = away;
					under = Pick{.row = hoveredRow, .time = time};
				}
			};
			if (hoveredRow == kEvents)
			{
				std::ranges::for_each(m_timeline.events, look, &Timeline::Event::time);
			}
			else if (IsClips(hoveredRow))
			{
				// The last one under the mouse lies on top.
				for (const Timeline::Clip& clip: ClipsOf(hoveredRow).clips)
				{
					const float left = ToX(clip.time);
					const float right = ToX(clip.End());
					if (io.MousePos.x >= left && io.MousePos.x < right)
					{
						const float reach = std::min(kGrab, (right - left) * 0.25f);
						under = Pick{.row = hoveredRow, .time = clip.time};
						grip = io.MousePos.x < left + reach ? Drag::ClipStart : io.MousePos.x > right - reach ? Drag::ClipEnd : Drag::Keys;
					}
				}
			}
			else
			{
				std::ranges::for_each(m_timeline.tracks[static_cast<std::size_t>(hoveredRow)].keys, look, &Timeline::Key::time);
			}
		}

		if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !under && hoveredRow < rows)
		{
			const float time = Snap(ToTime(io.MousePos.x));
			if (hoveredRow == kEvents)
			{
				AddEvent(time);
			}
			else if (IsClips(hoveredRow))
			{
				m_choosingRow = hoveredRow;
				m_choosingTime = time;
			}
			else
			{
				Timeline::Track& track = m_timeline.tracks[static_cast<std::size_t>(hoveredRow)];
				const auto* field = m_targets[static_cast<std::size_t>(hoveredRow)].field;
				track.SetKey(time, track.Sample(time, field != nullptr && app::scene::TimelineSteps(*field)));
				m_picks = {{.row = hoveredRow, .time = time}};
				m_popTime = time;
				m_popAt = ImGui::GetTime();
			}
			m_drag = Drag::None;
		}
		else if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
		{
			const bool add = io.KeyShift || io.KeyCtrl;
			m_dragStart = io.MousePos;
			if (under)
			{
				if (add && IsPicked(under->row, under->time))
				{
					std::erase(m_picks, *under);
				}
				else if (!IsPicked(under->row, under->time))
				{
					if (!add)
					{
						m_picks.clear();
					}
					m_picks.push_back(*under);
				}
				m_drag = grip;
				m_dragFrom = m_timeline;
				m_dragPicks = grip == Drag::Keys ? m_picks : std::vector{*under};
				m_dragTime = under->time;
			}
			else
			{
				m_drag = Drag::Box;
				m_dragPicks = add ? m_picks : std::vector<Pick>{};
				m_picks = m_dragPicks;
			}
		}
		if (!held || !ImGui::IsMouseDown(ImGuiMouseButton_Left))
		{
			m_drag = Drag::None;
		}
		if (m_drag == Drag::Keys && !m_dragPicks.empty() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0f))
		{
			const float wanted = m_dragTime + (io.MousePos.x - m_dragStart.x) / m_pixelsPerSecond;
			float time = Snap(wanted);
			if (m_dragPicks.size() == 1 && IsClips(m_dragPicks.front().row))
			{
				// Either end of a clip can meet something.
				const auto& clips = m_dragFrom.clipTracks[static_cast<std::size_t>(ClipRow(m_dragPicks.front().row))].clips;
				const float seconds = std::ranges::find(clips, m_dragTime, &Timeline::Clip::time)->seconds;
				const auto start = Magnet(wanted);
				const auto end = Magnet(wanted + seconds);
				time = start ? *start : end ? *end - seconds : time;
			}
			MovePicked(time - m_dragTime);
		}
		if ((m_drag == Drag::ClipStart || m_drag == Drag::ClipEnd) && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0f))
		{
			const float wanted = ToTime(io.MousePos.x);
			TrimClip(m_drag, Magnet(wanted).value_or(Snap(wanted)));
		}
		if ((under && grip != Drag::Keys && m_drag == Drag::None) || m_drag == Drag::ClipStart || m_drag == Drag::ClipEnd)
		{
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
		}

		drawList->PushClipRect(min, max, true);
		for (std::int32_t row = ClipRow(static_cast<std::int32_t>(m_timeline.clipTracks.size()) - 1); row < rows; ++row)
		{
			const float y = centre(row);
			const float half = (rowHeight - kRowGap) * 0.5f;
			drawList->AddRectFilled(ImVec2(min.x, y - half), ImVec2(max.x, y + half), chrome::U32(chrome::WithAlpha(chrome::kPanel, row == hoveredRow ? 0.95f : 0.6f)), 3.0f);
		}
		for (auto line = static_cast<int>(std::floor(ToTime(min.x) / m_tick)); line <= static_cast<int>(ToTime(max.x) / m_tick); ++line)
		{
			const float x = std::round(ToX(static_cast<float>(line) * m_tick));
			drawList->AddLine(ImVec2(x, min.y), ImVec2(x, max.y), chrome::U32(chrome::WithAlpha(chrome::kStroke, 0.55f)));
		}
		drawList->AddRectFilled(ImVec2(ToX(m_timeline.seconds), min.y), max, chrome::U32(chrome::WithAlpha(chrome::kBg, 0.6f)));

		const ImRect box(ImMin(m_dragStart, io.MousePos), ImMax(m_dragStart, io.MousePos));
		if (m_drag == Drag::Box)
		{
			m_picks = m_dragPicks;
		}
		const auto draw = [&](const std::int32_t row, const float time)
		{
			const ImVec2 at(ToX(time), centre(row));
			if (m_drag == Drag::Box && box.Contains(at) && !IsPicked(row, time))
			{
				m_picks.push_back({.row = row, .time = time});
			}
			const bool picked = IsPicked(row, time);
			const bool pointed = under && *under == Pick{.row = row, .time = time};
			const double since = ImGui::GetTime() - m_popAt;
			const float swell = row != kEvents && std::abs(time - m_popTime) <= Timeline::kSameTime && since < 0.25 ? 3.0f * (1.0f - static_cast<float>(since) * 4.0f) : 0.0f;
			const float radius = (pointed ? 7.0f : 6.0f) + swell;
			const ImVec4 fill = picked ? chrome::kAccentHi : pointed ? chrome::kText : row == kEvents ? chrome::kWarning : chrome::kMuted;
			if (row == kEvents)
			{
				drawList->AddCircleFilled(at, radius - 1.0f, chrome::U32(fill));
				drawList->AddCircle(at, radius - 1.0f, chrome::U32(chrome::kBg), 0, 1.5f);
			}
			else
			{
				Diamond(drawList, at, radius, chrome::U32(fill), chrome::U32(chrome::kBg));
			}
		};
		for (std::size_t index = 0; index < m_timeline.events.size(); ++index)
		{
			const Timeline::Event& event = m_timeline.events[index];
			draw(kEvents, event.time);
			const float x = ToX(event.time) + 9.0f;
			const float end = index + 1 < m_timeline.events.size() ? ToX(m_timeline.events[index + 1].time) - 8.0f : max.x;
			drawList->PushClipRect(ImVec2(x, min.y), ImVec2(std::max(x, end), max.y), true);
			drawList->AddText(ImVec2(x, centre(kEvents) - ImGui::GetFontSize() * 0.5f), chrome::U32(chrome::kText), event.name.c_str());
			drawList->PopClipRect();
		}
		for (std::size_t track = 0; track < m_timeline.clipTracks.size(); ++track)
		{
			const std::int32_t row = ClipRow(static_cast<std::int32_t>(track));
			const float half = (rowHeight - kRowGap) * 0.5f;
			const auto& clips = m_timeline.clipTracks[track].clips;
			for (std::size_t index = 0; index < clips.size(); ++index)
			{
				const Timeline::Clip& clip = clips[index];
				if (m_drag == Drag::Box && !IsPicked(row, clip.time) && box.Overlaps(ImRect(ToX(clip.time), centre(row) - half, ToX(clip.End()), centre(row) + half)))
				{
					m_picks.push_back({.row = row, .time = clip.time});
				}
				DrawClip(row, index, centre(row) - half, centre(row) + half, under && *under == Pick{.row = row, .time = clip.time});
			}
		}
		for (std::int32_t row = 0; row < rows; ++row)
		{
			const auto& keys = m_timeline.tracks[static_cast<std::size_t>(row)].keys;
			for (std::size_t index = 0; index + 1 < keys.size(); ++index)
			{
				// A bar where something changes, and a thin line where it stays.
				const float half = keys[index].value == keys[index + 1].value || keys[index].hold ? 0.5f : 2.0f;
				drawList->AddRectFilled(ImVec2(ToX(keys[index].time), centre(row) - half), ImVec2(ToX(keys[index + 1].time), centre(row) + half), chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.45f)));
			}
			std::ranges::for_each(keys, [&](const float time) { draw(row, time); }, &Timeline::Key::time);
		}
		if (m_drag == Drag::Box)
		{
			drawList->AddRectFilled(box.Min, box.Max, chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.15f)));
			drawList->AddRect(box.Min, box.Max, chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.7f)));
		}
		const float head = ToX(m_time);
		drawList->AddLine(ImVec2(head, min.y), ImVec2(head, max.y), chrome::U32(m_recording ? chrome::kError : chrome::kAccentHi), 1.5f);
		drawList->PopClipRect();

		if (under && m_drag == Drag::None && !ImGui::IsPopupOpen("##laneMenu"))
		{
			const std::int32_t clip = IsClips(under->row) ? ClipsOf(under->row).FindClip(under->time) : -1;
			ImGui::SetTooltip("%s%.2f s", clip >= 0 ? (ClipsOf(under->row).clips[static_cast<std::size_t>(clip)].name + "  ").c_str() : "", under->time);
		}
		if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
		{
			m_contextRow = hoveredRow;
			m_contextPick = under;
			m_contextTime = Snap(ToTime(io.MousePos.x));
			if (under && !IsPicked(under->row, under->time))
			{
				m_picks = {*under};
			}
		}
		const bool menu = viewportui::BeginContextMenu("##laneMenu");
		if (menu && IsClips(m_contextRow) && ClipRow(m_contextRow) < std::ssize(m_timeline.clipTracks))
		{
			const std::int32_t index = m_contextPick ? ClipsOf(m_contextRow).FindClip(m_contextPick->time) : -1;
			if (index >= 0)
			{
				const Timeline::Clip clip = ClipsOf(m_contextRow).clips[static_cast<std::size_t>(index)];
				if (viewportui::MenuRow(ICON_FA_SCISSORS, "Split here", {.enabled = m_contextTime >= clip.time + kShortestClip && m_contextTime <= clip.End() - kShortestClip}))
				{
					SplitClip(*m_contextPick, m_contextTime);
				}
				if (viewportui::MenuRow(ICON_FA_BELL, "Add event to this animation here", {.enabled = !m_live && ClipLength(m_contextRow, clip) > 0.0f}))
				{
					AddClipEvent(context, m_contextRow, clip, m_contextTime);
				}
			}
			else if (viewportui::MenuRow(ICON_FA_PLUS, "Add animation here", {.enabled = m_user.IsValid()}))
			{
				m_choosingRow = m_contextRow;
				m_choosingTime = m_contextTime;
			}
		}
		if (menu)
		{
			if (!IsClips(m_contextRow) && viewportui::MenuRow(ICON_FA_PLUS, m_contextRow == kEvents ? "Add event here" : "Add key here", {.enabled = m_contextRow < rows}))
			{
				if (m_contextRow == kEvents)
				{
					AddEvent(m_contextTime);
				}
				else
				{
					Timeline::Track& track = m_timeline.tracks[static_cast<std::size_t>(m_contextRow)];
					track.SetKey(m_contextTime, track.Sample(m_contextTime));
					m_picks = {{.row = m_contextRow, .time = m_contextTime}};
				}
			}
			viewportui::MenuDivider();
			if (viewportui::MenuRow(ICON_FA_COPY, "Copy", {.enabled = !m_picks.empty(), .shortcut = "Ctrl+C"}))
			{
				CopyPicked();
			}
			if (viewportui::MenuRow(ICON_FA_PASTE, "Paste at the playhead", {.enabled = !m_copied.empty(), .shortcut = "Ctrl+V"}))
			{
				Paste();
			}
			if (viewportui::MenuRow(ICON_FA_TRASH, "Delete", {.enabled = !m_picks.empty(), .shortcut = "Delete", .danger = true}))
			{
				DeletePicked();
			}
		}
		viewportui::EndMenu(menu);
	}

	void TimelinePanel::DrawBoneChoices(const std::string& child, const std::vector<Animator>& animators, const std::string& wanted)
	{
		const AnimationDatabase* db = animators.empty() ? nullptr : animators.front().smc->animDb;
		if (db == nullptr || !db->IsAlive())
		{
			return;
		}
		bool titled = false;
		ImGui::PushID("bones");
		for (const BonePosing::Bone& bone: BonesOf(db->GetNodeNames(), db->GetNodeParents(), db->GetSkinJoints(), std::vector<glm::mat4>(db->GetNodeCount()), glm::mat4(1.0f)))
		{
			if (!wanted.empty() && !spriteui::Lower("bone " + bone.name).contains(wanted))
			{
				continue;
			}
			if (!std::exchange(titled, true))
			{
				viewportui::MenuCaption("Bones");
			}
			const bool there = m_timeline.FindTrack(child, Timeline::kBone, bone.name) >= 0;
			if (viewportui::MenuRow(ICON_FA_BONE, bone.name.c_str(), {.checked = there, .enabled = !there}))
			{
				TurnBone(m_timeline, child, bone.name, m_time, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
				m_picks = {{.row = static_cast<std::int32_t>(m_timeline.tracks.size()) - 1, .time = m_time}};
				FindUser();
				ImGui::CloseCurrentPopup();
			}
		}
		ImGui::PopID();
	}

	void TimelinePanel::DrawAddMenu()
	{
		ImGui::BeginDisabled(!m_user.IsValid());
		const bool pressed = chrome::OutlineButton(ICON_FA_PLUS "  Animate");
		ImGui::EndDisabled();
		if (!m_user.IsValid())
		{
			ImGui::SetItemTooltip("Give an entity this file with a Timeline component first");
		}
		const bool menu = viewportui::BeginMenu("##addTrack", pressed, 300.0f);
		if (menu)
		{
			// Whatever is selected, as long as it belongs to what is animated here.
			const auto selected = m_selected.IsValid() ? app::scene::TimelineChildPath(*m_world, m_user, m_selected) : std::nullopt;
			const Entity entity = selected ? m_selected : m_user;
			const std::string child = selected.value_or(std::string{});
			ImGui::Dummy(ImVec2(0.0f, 2.0f));
			ImGui::Indent(10.0f);
			if (ImGui::IsWindowAppearing())
			{
				m_addFilter[0] = '\0';
				ImGui::SetKeyboardFocusHere();
			}
			viewportui::SearchInput("##find", std::format("Find on {}", NameOf(*m_world, entity)).c_str(), m_addFilter, sizeof(m_addFilter), 280.0f);
			ImGui::Unindent(10.0f);
			ImGui::BeginChild("##fields", ImVec2(300.0f, ImGui::GetFontSize() * 22.0f));
			const std::string wanted = spriteui::Lower(m_addFilter);
			// Of the whole character, also when one of its parts is selected.
			const Entity character = CharacterOf(*m_world, m_user, entity);
			const std::string characterPath = app::scene::TimelineChildPath(*m_world, m_user, character).value_or(child);
			const auto animators = AnimatorsOf(*m_world, character);
			DrawClipChoices(characterPath, animators, m_time, wanted);
			for (const reflect::ComponentType& component: reflect::ComponentTypes())
			{
				if (!component.has || !component.has(*m_world, entity))
				{
					continue;
				}
				bool titled = false;
				ImGui::PushID(component.name.c_str());
				for (const reflect::FieldDesc& field: component.fields)
				{
					const std::int32_t channels = app::scene::TimelineChannels(component, field);
					const std::string label = LabelOf(component, field);
					if (channels == 0 || (!wanted.empty() && !spriteui::Lower(component.name + ' ' + label).contains(wanted)))
					{
						continue;
					}
					if (!std::exchange(titled, true))
					{
						viewportui::MenuCaption(component.name.c_str());
					}
					const bool there = m_timeline.FindTrack(child, component.name, field.name) >= 0;
					if (viewportui::MenuRow(component.icon.c_str(), label.c_str(), {.checked = there, .enabled = !there}))
					{
						Timeline::Track track{.child = child, .component = component.name, .field = field.name, .channels = channels};
						track.SetKey(m_time, app::scene::ReadTimelineValue(*m_world, {.entity = entity, .component = &component, .field = &field}));
						m_timeline.tracks.push_back(std::move(track));
						m_picks = {{.row = static_cast<std::int32_t>(m_timeline.tracks.size()) - 1, .time = m_time}};
						FindUser();
						ImGui::CloseCurrentPopup();
					}
				}
				ImGui::PopID();
			}
			DrawBoneChoices(characterPath, animators, wanted);
			ImGui::EndChild();
			ImGui::Dummy(ImVec2(0.0f, 2.0f));
			viewportui::MenuCaption("Select a child in Scene to animate that instead");
		}
		viewportui::EndMenu(menu);
	}

	void TimelinePanel::DrawClipDetails(app::LayerContext& context, const Pick& pick)
	{
		Timeline::ClipTrack& track = ClipsOf(pick.row);
		const auto index = static_cast<std::size_t>(track.FindClip(pick.time));
		Timeline::Clip& clip = track.clips[index];
		const float length = ClipLength(pick.row, clip);
		if (iw::SectionHeader(ICON_FA_PERSON_RUNNING "  Animation", ImGuiTreeNodeFlags_DefaultOpen))
		{
			const auto& animators = m_characters[static_cast<std::size_t>(ClipRow(pick.row))];
			iw::PropLabel("Plays");
			if (ImGui::BeginCombo("##clip", ShortClipName(clip.name).c_str()))
			{
				if (!animators.empty())
				{
					const ClipSource source(*animators.front().smc, animators.front().entity, nullptr);
					for (std::uint32_t other = 0; other < source.ClipCount(); ++other)
					{
						ImGui::PushID(static_cast<int>(other));
						if (ImGui::Selectable(ShortClipName(source.ClipName(other)).c_str(), source.ClipName(other) == clip.name))
						{
							clip.name = source.ClipName(other);
							m_showing = true;
						}
						ImGui::PopID();
					}
				}
				ImGui::EndCombo();
			}
			iw::PropLabel("From");
			ImGui::DragFloat("##from", &clip.from, 0.005f, 0.0f, length > 0.0f ? length : 3600.0f, "%.3f s", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetItemTooltip("Where in the animation it starts. Dragging the clip's left end trims that too.");
			iw::PropLabel("Length");
			ImGui::DragFloat("##seconds", &clip.seconds, 0.005f, kShortestClip, std::max(kShortestClip, m_timeline.seconds - clip.time), "%.3f s", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetItemTooltip("Longer than the animation repeats it");
			iw::PropLabel("Speed");
			float speed = clip.speed;
			if (ImGui::DragFloat("##speed", &speed, 0.01f, 0.05f, 10.0f, "%.2f x", ImGuiSliderFlags_AlwaysClamp))
			{
				// The same piece of the animation, in more or less time.
				clip.seconds = std::clamp(Tidy(clip.seconds * clip.speed / speed), kShortestClip, std::max(kShortestClip, m_timeline.seconds - clip.time));
				clip.speed = speed;
			}
			ImGui::BeginDisabled(length <= 0.0f);
			if (chrome::OutlineButton(ICON_FA_EXPAND "  Whole animation"))
			{
				clip.from = 0.0f;
				clip.seconds = std::max(kShortestClip, Tidy(length / clip.speed));
				m_timeline.seconds = std::max(m_timeline.seconds, clip.End());
			}
			ImGui::EndDisabled();
			ImGui::SetItemTooltip("All of it once");
		}
		if (iw::SectionHeader(ICON_FA_WAVE_SQUARE "  Blending", ImGuiTreeNodeFlags_DefaultOpen))
		{
			const auto fades = track.Fades(index);
			const auto fade = [&](const char* label, const char* id, float& value, const float effective)
			{
				// A neighbour decides it where they overlap or touch.
				const bool decided = effective != value;
				float shown = effective;
				iw::PropLabel(label);
				ImGui::BeginDisabled(decided);
				if (ImGui::DragFloat(id, &shown, 0.005f, 0.0f, clip.seconds, "%.2f s", ImGuiSliderFlags_AlwaysClamp))
				{
					value = shown;
				}
				ImGui::EndDisabled();
				if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
				{
					ImGui::SetTooltip("%s", decided ? "Set by the clip next to it: overlap the two to blend them" : "From or to whatever the character does without this timeline");
				}
			};
			fade("Fade in", "##fadeIn", clip.fadeIn, fades.first);
			fade("Fade out", "##fadeOut", clip.fadeOut, fades.second);
		}
		const Timeline::Clip shown = clip;
		DrawClipEvents(context, pick.row, shown);
		if (iw::DangerButton(ICON_FA_TRASH "  Delete###deleteClip"))
		{
			DeletePicked();
		}
	}

	void TimelinePanel::DrawClipEvents(app::LayerContext& context, const std::int32_t row, const Timeline::Clip& clip)
	{
		if (!iw::SectionHeader(ICON_FA_BELL "  Events of the animation", ImGuiTreeNodeFlags_DefaultOpen))
		{
			return;
		}
		ImGui::SetItemTooltip("They come every time the character plays this animation, here or anywhere else.\nThey are saved with the scene, in its Animation Events.");
		const Entity owner = EventsOwner(row);
		const auto* component = owner.IsValid() ? m_world->TryGet<AnimationEventsComponent>(owner) : nullptr;
		const std::vector<AnimationEvent> events = component != nullptr ? component->events : std::vector<AnimationEvent>{};
		const float length = ClipLength(row, clip);
		const float edge = ImGui::GetFrameHeight();
		ImGui::BeginDisabled(m_live);
		for (std::size_t index = 0; index < events.size(); ++index)
		{
			if (events[index].clip != clip.name)
			{
				continue;
			}
			const auto number = static_cast<std::int32_t>(index);
			const bool editing = m_editedEvent == number;
			AnimationEvent event = editing ? m_eventDraft : events[index];
			ImGui::PushID(number);
			ImGui::SetNextItemWidth(ImGui::GetFontSize() * 4.5f);
			ImGui::DragFloat("##time", &event.time, 0.005f, 0.0f, length > 0.0f ? length : 3600.0f, "%.3f s", ImGuiSliderFlags_AlwaysClamp);
			bool active = ImGui::IsItemActive();
			ImGui::SetItemTooltip("Seconds into the animation");
			ImGui::SameLine(0.0f, 4.0f);
			ImGui::SetNextItemWidth(std::max(40.0f, ImGui::GetContentRegionAvail().x - edge - 4.0f));
			ImGui::InputText("##name", &event.name);
			active = active || ImGui::IsItemActive();
			ImGui::SetItemTooltip("Scripts read it with TryPopAnimationEvent");
			ImGui::SameLine(0.0f, 4.0f);
			const bool remove = chrome::GhostIconButton(ICON_FA_XMARK, "##removeEvent", ImVec2(edge, edge));
			ImGui::PopID();
			if (remove)
			{
				auto fewer = events;
				fewer.erase(fewer.begin() + number);
				m_editedEvent = -1;
				SetAnimationEvents(context.services, *m_world, owner, std::move(fewer));
				break;
			}
			if (active)
			{
				m_editedEvent = number;
				m_eventDraft = event;
			}
			else if (editing)
			{
				m_editedEvent = -1;
				if (!event.name.empty() && (event.name != events[index].name || event.time != events[index].time))
				{
					auto changed = events;
					changed[index] = event;
					SetAnimationEvents(context.services, *m_world, owner, std::move(changed));
					break;
				}
			}
		}
		const bool inside = m_time >= clip.time && m_time <= clip.End();
		ImGui::BeginDisabled(!inside || length <= 0.0f);
		if (chrome::OutlineButton(ICON_FA_PLUS "  Add at the playhead"))
		{
			AddClipEvent(context, row, clip, m_time);
		}
		ImGui::EndDisabled();
		if (!inside && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
		{
			ImGui::SetTooltip("Move the playhead onto this clip first");
		}
		ImGui::EndDisabled();
	}

	void TimelinePanel::DrawSidebar(app::LayerContext& context)
	{
		if (m_picks.size() == 1 && IsClips(m_picks.front().row) && ClipRow(m_picks.front().row) < std::ssize(m_timeline.clipTracks) && ClipsOf(m_picks.front().row).FindClip(m_picks.front().time) >= 0)
		{
			DrawClipDetails(context, m_picks.front());
			return;
		}
		if (m_picks.size() > 1 && std::ranges::any_of(m_picks, IsClips, &Pick::row))
		{
			ImGui::TextDisabled("%d picked", static_cast<int>(m_picks.size()));
			if (iw::DangerButton(ICON_FA_TRASH "  Delete###deleteAll"))
			{
				DeletePicked();
			}
			return;
		}
		Timeline::Key* key = m_picks.empty() ? nullptr : FindPicked(m_picks.front());
		if (m_picks.size() == 1 && m_picks.front().row == kEvents)
		{
			const auto event = std::ranges::find(m_timeline.events, m_picks.front().time, &Timeline::Event::time);
			if (event != m_timeline.events.end())
			{
				if (iw::SectionHeader(ICON_FA_BELL "  Event", ImGuiTreeNodeFlags_DefaultOpen))
				{
					iw::PropLabel("Name");
					std::string name = event->name;
					if (ImGui::InputText("##eventName", &name) && !name.empty())
					{
						event->name = name;
					}
					ImGui::SetItemTooltip("Scripts read it with TryPopAnimationEvent");
				}
				if (iw::DangerButton(ICON_FA_TRASH "  Delete event"))
				{
					DeletePicked();
				}
				return;
			}
		}
		if (key == nullptr)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, chrome::kMuted);
			ImGui::TextWrapped("%s", m_timeline.tracks.empty() && m_timeline.clipTracks.empty() ? "Press Record, move the playhead and change something, or pick an animation or a field with Animate." : "Pick a key or clip to edit it. Double-click a row to add one. Drag a clip's ends to trim it. Ctrl+wheel zooms.");
			ImGui::PopStyleColor();
			return;
		}

		const Pick first = m_picks.front();
		const auto index = static_cast<std::size_t>(first.row);
		const reflect::FieldDesc* field = m_targets[index].field;
		const std::string title = m_picks.size() == 1 ? std::string(ICON_FA_DIAMOND "  Key") : std::format("{}  {} keys", ICON_FA_DIAMOND, m_picks.size());
		if (iw::SectionHeader((title + "###keySection").c_str(), ImGuiTreeNodeFlags_DefaultOpen) && m_picks.size() == 1)
		{
			iw::PropLabel("Time");
			float time = first.time;
			if (ImGui::DragFloat("##keyTime", &time, 0.005f, 0.0f, m_timeline.seconds, "%.3f s", ImGuiSliderFlags_AlwaysClamp) && m_timeline.tracks[index].FindKey(time) < 0)
			{
				m_dragFrom = m_timeline;
				m_dragPicks = m_picks;
				MovePicked(time - first.time);
				key = FindPicked(m_picks.front());
			}
			iw::PropLabel("Value");
			if (key != nullptr && EditValue(field, m_timeline.tracks[index].channels, key->value, -FLT_MIN))
			{
				m_showing = true;
			}
		}
		if (key == nullptr)
		{
			return;
		}
		if (iw::SectionHeader(ICON_FA_WAVE_SQUARE "  On to the next key", ImGuiTreeNodeFlags_DefaultOpen))
		{
			if (field != nullptr && app::scene::TimelineSteps(*field))
			{
				ImGui::TextDisabled("Stays like this until then");
			}
			else
			{
				DrawCurve(*key);
			}
		}
		if (iw::DangerButton(ICON_FA_TRASH "  Delete###deleteKeys"))
		{
			DeletePicked();
		}
	}

	void TimelinePanel::DrawCurve(Timeline::Key& key)
	{
		glm::vec4 curve = key.curve;
		bool hold = key.hold;
		bool changed = false;

		const auto preset = std::ranges::find(kPresets, curve, &Preset::curve);
		iw::PropLabel("Movement");
		if (ImGui::BeginCombo("##curve", hold ? "Hold, then jump" : preset != kPresets.end() ? preset->label : "Custom"))
		{
			for (const Preset& option: kPresets)
			{
				if (ImGui::Selectable(option.label, !hold && option.curve == curve))
				{
					curve = option.curve;
					hold = false;
					changed = true;
				}
			}
			if (ImGui::Selectable("Hold, then jump", hold))
			{
				hold = changed = true;
			}
			ImGui::EndCombo();
		}

		const float width = ImGui::GetContentRegionAvail().x;
		const float height = std::min(width * 0.75f, 190.0f);
		ImGui::Dummy(ImVec2(0.0f, 2.0f));
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const ImVec2 max(min.x + width, min.y + height);
		// Room above and below for a curve that overshoots.
		const auto place = [&](const float x, const float y) { return ImVec2(min.x + 10.0f + x * (width - 20.0f), max.y - height * 0.25f - y * height * 0.45f); };
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, chrome::U32(chrome::kPanel), 3.0f);
		drawList->AddRect(place(0.0f, 1.0f), place(1.0f, 0.0f), chrome::U32(chrome::WithAlpha(chrome::kStroke, 0.8f)));
		std::array<ImVec2, 49> line;
		for (std::size_t step = 0; step < line.size(); ++step)
		{
			const float x = static_cast<float>(step) / static_cast<float>(line.size() - 1);
			line[step] = place(x, hold ? (step + 1 == line.size() ? 1.0f : 0.0f) : EvaluateCurve(curve, x));
		}
		for (int handle = 0; handle < 2 && !hold; ++handle)
		{
			float* at = handle == 0 ? &curve.x : &curve.z;
			const ImVec2 end = handle == 0 ? place(0.0f, 0.0f) : place(1.0f, 1.0f);
			const ImVec2 point = place(at[0], at[1]);
			ImGui::SetCursorScreenPos(point - ImVec2(9.0f, 9.0f));
			ImGui::PushID(handle);
			app::NameNextWidget(handle == 0 ? "Start handle" : "End handle");
			ImGui::InvisibleButton("##handle", ImVec2(18.0f, 18.0f));
			ImGui::PopID();
			if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.0f))
			{
				const ImVec2 mouse = ImGui::GetIO().MousePos;
				at[0] = std::round(std::clamp((mouse.x - min.x - 10.0f) / (width - 20.0f), 0.0f, 1.0f) * 100.0f) / 100.0f;
				at[1] = std::round(std::clamp((max.y - height * 0.25f - mouse.y) / (height * 0.45f), -0.5f, 1.6f) * 100.0f) / 100.0f;
				changed = true;
			}
			const bool lit = ImGui::IsItemActive() || ImGui::IsItemHovered();
			drawList->AddLine(end, point, chrome::U32(chrome::WithAlpha(chrome::kMuted, 0.7f)), 1.5f);
			drawList->AddCircleFilled(point, lit ? 6.5f : 5.0f, chrome::U32(lit ? chrome::kText : chrome::kAccentHi));
		}
		drawList->AddPolyline(line.data(), static_cast<int>(line.size()), chrome::U32(chrome::kAccent), ImDrawFlags_None, 2.5f);
		// Where the playhead is on it.
		const Pick& pick = m_picks.front();
		const auto& keys = m_timeline.tracks[static_cast<std::size_t>(pick.row)].keys;
		const auto next = std::ranges::upper_bound(keys, key.time, {}, &Timeline::Key::time);
		if (next != keys.end() && m_time >= key.time && m_time <= next->time && !hold)
		{
			const float x = (m_time - key.time) / (next->time - key.time);
			drawList->AddCircleFilled(place(x, EvaluateCurve(curve, x)), 4.0f, chrome::U32(chrome::kText));
		}
		ImGui::SetCursorScreenPos(min);
		ImGui::Dummy(ImVec2(width, height + 4.0f));
		if (next == keys.end() && m_picks.size() == 1)
		{
			ImGui::TextDisabled("The last key, so nothing follows yet");
		}
		if (changed)
		{
			for (const Pick& picked: m_picks)
			{
				if (Timeline::Key* other = FindPicked(picked))
				{
					other->curve = curve;
					other->hold = hold;
				}
			}
		}
	}

	void TimelinePanel::HandleKeys()
	{
		const ImGuiIO& io = ImGui::GetIO();
		if (!m_focused || io.WantTextInput || ImGui::IsAnyItemActive())
		{
			return;
		}
		if (ImGui::IsKeyPressed(ImGuiKey_Delete, false))
		{
			DeletePicked();
		}
		if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false))
		{
			CopyPicked();
		}
		if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false))
		{
			Paste();
		}
		if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false))
		{
			m_picks.clear();
			for (const Timeline::Event& event: m_timeline.events)
			{
				m_picks.push_back({.row = kEvents, .time = event.time});
			}
			for (std::size_t track = 0; track < m_timeline.clipTracks.size(); ++track)
			{
				for (const Timeline::Clip& clip: m_timeline.clipTracks[track].clips)
				{
					m_picks.push_back({.row = ClipRow(static_cast<std::int32_t>(track)), .time = clip.time});
				}
			}
			for (std::size_t row = 0; row < m_timeline.tracks.size(); ++row)
			{
				for (const Timeline::Key& key: m_timeline.tracks[row].keys)
				{
					m_picks.push_back({.row = static_cast<std::int32_t>(row), .time = key.time});
				}
			}
		}
	}

	bool TimelinePanel::IsPicked(const std::int32_t row, const float time) const
	{
		return std::ranges::contains(m_picks, Pick{.row = row, .time = time});
	}

	Timeline::Key* TimelinePanel::FindPicked(const Pick& pick)
	{
		if (pick.row < 0 || pick.row >= std::ssize(m_timeline.tracks))
		{
			return nullptr;
		}
		Timeline::Track& track = m_timeline.tracks[static_cast<std::size_t>(pick.row)];
		const std::int32_t index = track.FindKey(pick.time);
		return index >= 0 ? &track.keys[static_cast<std::size_t>(index)] : nullptr;
	}

	// From where the drag began, so that keys passed over on the way come back.
	void TimelinePanel::MovePicked(float delta)
	{
		m_timeline.tracks = m_dragFrom.tracks;
		m_timeline.clipTracks = m_dragFrom.clipTracks;
		m_timeline.events = m_dragFrom.events;
		m_picks = m_dragPicks;
		float first = m_dragFrom.seconds;
		float last = 0.0f;
		for (const Pick& pick: m_dragPicks)
		{
			first = std::min(first, pick.time);
			const std::int32_t clip = IsClips(pick.row) ? ClipsOf(pick.row).FindClip(pick.time) : -1;
			last = std::max(last, clip >= 0 ? ClipsOf(pick.row).clips[static_cast<std::size_t>(clip)].End() : pick.time);
		}
		delta = std::max(std::min(delta, m_dragFrom.seconds - last), -first);
		for (std::size_t row = 0; row < m_timeline.tracks.size(); ++row)
		{
			auto& keys = m_timeline.tracks[row].keys;
			const auto picked = [&](const Timeline::Key& key) { return std::ranges::contains(m_dragPicks, Pick{.row = static_cast<std::int32_t>(row), .time = key.time}); };
			std::vector<Timeline::Key> moved;
			std::ranges::copy_if(keys, std::back_inserter(moved), picked);
			std::erase_if(keys, picked);
			for (Timeline::Key& key: moved)
			{
				key.time += delta;
				std::erase_if(keys, [&](const Timeline::Key& other) { return std::abs(other.time - key.time) <= Timeline::kSameTime; });
			}
			keys.insert(keys.end(), moved.begin(), moved.end());
			std::ranges::sort(keys, {}, &Timeline::Key::time);
		}
		for (Timeline::Event& event: m_timeline.events)
		{
			if (std::ranges::contains(m_dragPicks, Pick{.row = kEvents, .time = event.time}))
			{
				event.time += delta;
			}
		}
		std::ranges::stable_sort(m_timeline.events, {}, &Timeline::Event::time);
		for (Pick& pick: m_picks)
		{
			if (!IsClips(pick.row))
			{
				pick.time += delta;
			}
		}
		// All out before any goes back in, so that they do not get in each other's way.
		std::vector<std::pair<Pick*, Timeline::Clip>> moved;
		for (Pick& pick: m_picks)
		{
			if (const std::int32_t index = IsClips(pick.row) ? ClipsOf(pick.row).FindClip(pick.time) : -1; index >= 0)
			{
				auto& clips = ClipsOf(pick.row).clips;
				moved.emplace_back(&pick, std::move(clips[static_cast<std::size_t>(index)]));
				clips.erase(clips.begin() + index);
			}
		}
		for (auto& [pick, clip]: moved)
		{
			clip.time = Tidy(clip.time + delta);
			pick->time = ClipsOf(pick->row).Add(std::move(clip));
		}
	}

	void TimelinePanel::TrimClip(const Drag side, float time)
	{
		const Pick& pick = m_dragPicks.front();
		Timeline::ClipTrack& track = ClipsOf(pick.row);
		track = m_dragFrom.clipTracks[static_cast<std::size_t>(ClipRow(pick.row))];
		const std::int32_t index = track.FindClip(pick.time);
		Timeline::Clip clip = std::move(track.clips[static_cast<std::size_t>(index)]);
		track.clips.erase(track.clips.begin() + index);
		const float end = clip.End();
		if (side == Drag::ClipEnd)
		{
			clip.seconds = Tidy(std::max(time - clip.time, kShortestClip));
		}
		else
		{
			// Not past where the animation itself starts.
			time = std::max(std::min(time, end - kShortestClip), std::max(0.0f, clip.time - clip.from / clip.speed));
			clip.from = std::max(0.0f, Tidy(clip.from + (time - clip.time) * clip.speed));
			clip.seconds = Tidy(end - time);
			clip.time = Tidy(time);
		}
		m_picks = {{.row = pick.row, .time = track.Add(std::move(clip))}};
	}

	void TimelinePanel::SplitClip(const Pick& pick, const float time)
	{
		Timeline::ClipTrack& track = ClipsOf(pick.row);
		Timeline::Clip& first = track.clips[static_cast<std::size_t>(track.FindClip(pick.time))];
		Timeline::Clip second = first;
		second.time = time;
		second.seconds = first.End() - time;
		second.from = first.from + (time - first.time) * first.speed;
		if (const float length = ClipLength(pick.row, first); length > 0.0f)
		{
			second.from = std::fmod(second.from, length);
		}
		second.from = Tidy(second.from);
		first.seconds = time - first.time;
		m_picks = {{.row = pick.row, .time = track.Add(std::move(second))}};
	}

	void TimelinePanel::AddClip(const std::string& child, std::string name, const float length, const float time)
	{
		Timeline::Clip clip{.name = std::move(name), .time = time, .seconds = std::max(kShortestClip, Tidy(length > 0.0f ? length : 1.0f))};
		m_timeline.seconds = std::max(m_timeline.seconds, clip.End());
		auto track = std::ranges::find(m_timeline.clipTracks, child, &Timeline::ClipTrack::child);
		if (track == m_timeline.clipTracks.end())
		{
			track = m_timeline.clipTracks.insert(track, {.child = child});
		}
		const float start = track->Add(std::move(clip));
		m_picks = {{.row = ClipRow(static_cast<std::int32_t>(track - m_timeline.clipTracks.begin())), .time = start}};
		m_showing = true;
		FindUser();
	}

	float TimelinePanel::ClipLength(const std::int32_t row, const Timeline::Clip& clip) const
	{
		const auto index = static_cast<std::size_t>(ClipRow(row));
		if (index >= m_characters.size() || m_characters[index].empty())
		{
			return 0.0f;
		}
		const Animator& animator = m_characters[index].front();
		const ClipSource source(*animator.smc, animator.entity, nullptr);
		return source.Duration(source.FindClip(clip.name));
	}

	Entity TimelinePanel::EventsOwner(const std::int32_t row) const
	{
		const auto index = static_cast<std::size_t>(ClipRow(row));
		if (index >= m_characters.size() || m_characters[index].empty())
		{
			return {};
		}
		const Entity character = app::scene::FindTimelineChild(*m_world, m_user, m_timeline.clipTracks[index].child);
		if (!m_world->Has<AnimationEventsComponent>(character))
		{
			for (const Animator& animator: m_characters[index])
			{
				if (m_world->Has<AnimationEventsComponent>(animator.entity))
				{
					return animator.entity;
				}
			}
		}
		return character;
	}

	void TimelinePanel::AddClipEvent(app::LayerContext& context, const std::int32_t row, const Timeline::Clip& clip, const float time)
	{
		const Entity owner = EventsOwner(row);
		if (!owner.IsValid())
		{
			return;
		}
		const float moment = clip.from + (time - clip.time) * clip.speed;
		const auto* component = m_world->TryGet<AnimationEventsComponent>(owner);
		auto events = component != nullptr ? component->events : std::vector<AnimationEvent>{};
		events.push_back({.clip = clip.name, .time = Tidy(std::fmod(moment, ClipLength(row, clip))), .name = "event"});
		SetAnimationEvents(context.services, *m_world, owner, std::move(events));
		m_picks = {{.row = row, .time = clip.time}};
	}

	std::optional<float> TimelinePanel::Magnet(const float time) const
	{
		if (ImGui::GetIO().KeyAlt || m_dragPicks.empty())
		{
			return std::nullopt;
		}
		std::optional<float> nearest;
		float reach = kGrab / m_pixelsPerSecond;
		const auto look = [&](const float candidate)
		{
			if (const float away = std::abs(candidate - time); away <= reach)
			{
				reach = away;
				nearest = candidate;
			}
		};
		const Pick& own = m_dragPicks.front();
		look(m_time);
		std::ranges::for_each(m_dragFrom.events, look, &Timeline::Event::time);
		for (std::size_t track = 0; track < m_dragFrom.clipTracks.size(); ++track)
		{
			for (const Timeline::Clip& clip: m_dragFrom.clipTracks[track].clips)
			{
				if (own != Pick{.row = ClipRow(static_cast<std::int32_t>(track)), .time = clip.time})
				{
					look(clip.time);
					look(clip.End());
				}
				else if (const float length = ClipLength(own.row, clip); length > 0.0f && m_drag == Drag::ClipEnd)
				{
					look(Tidy(clip.time + (length - clip.from) / clip.speed)); // where the animation ends
				}
			}
		}
		return nearest && *nearest <= m_timeline.seconds ? nearest : std::nullopt;
	}

	void TimelinePanel::DeletePicked()
	{
		for (std::size_t row = 0; row < m_timeline.tracks.size(); ++row)
		{
			std::erase_if(m_timeline.tracks[row].keys, [&](const Timeline::Key& key) { return IsPicked(static_cast<std::int32_t>(row), key.time); });
		}
		std::erase_if(m_timeline.events, [&](const Timeline::Event& event) { return IsPicked(kEvents, event.time); });
		for (std::size_t track = 0; track < m_timeline.clipTracks.size(); ++track)
		{
			std::erase_if(m_timeline.clipTracks[track].clips, [&](const Timeline::Clip& clip) { return IsPicked(ClipRow(static_cast<std::int32_t>(track)), clip.time); });
		}
		std::erase_if(m_timeline.clipTracks, [](const Timeline::ClipTrack& track) { return track.clips.empty(); });
		std::erase_if(m_timeline.tracks, [](const Timeline::Track& track) { return track.keys.empty(); });
		m_picks.clear();
		FindUser();
	}

	void TimelinePanel::CopyPicked()
	{
		if (m_picks.empty())
		{
			return;
		}
		m_copied.clear();
		const float first = std::ranges::min(m_picks, {}, &Pick::time).time;
		for (const Pick& pick: m_picks)
		{
			if (const Timeline::Key* key = FindPicked(pick))
			{
				Copied copied{.track = m_timeline.tracks[static_cast<std::size_t>(pick.row)], .time = pick.time - first};
				copied.track.keys = {*key};
				m_copied.push_back(std::move(copied));
			}
			else if (const std::int32_t index = IsClips(pick.row) ? ClipsOf(pick.row).FindClip(pick.time) : -1; index >= 0)
			{
				const Timeline::ClipTrack& track = ClipsOf(pick.row);
				m_copied.push_back({.clip = {.child = track.child, .clips = {track.clips[static_cast<std::size_t>(index)]}}, .time = pick.time - first});
			}
			else if (const auto event = std::ranges::find(m_timeline.events, pick.time, &Timeline::Event::time); pick.row == kEvents && event != m_timeline.events.end())
			{
				m_copied.push_back({.event = event->name, .time = pick.time - first});
			}
		}
	}

	void TimelinePanel::Paste()
	{
		if (m_copied.empty())
		{
			return;
		}
		m_picks.clear();
		for (const Copied& copied: m_copied)
		{
			const float time = m_time + copied.time;
			if (time > m_timeline.seconds)
			{
				m_timeline.seconds = time;
			}
			if (!copied.clip.clips.empty())
			{
				Timeline::Clip clip = copied.clip.clips.front();
				clip.time = time;
				m_timeline.seconds = std::max(m_timeline.seconds, clip.End());
				auto track = std::ranges::find(m_timeline.clipTracks, copied.clip.child, &Timeline::ClipTrack::child);
				if (track == m_timeline.clipTracks.end())
				{
					track = m_timeline.clipTracks.insert(track, {.child = copied.clip.child});
				}
				const float start = track->Add(std::move(clip));
				m_picks.push_back({.row = ClipRow(static_cast<std::int32_t>(track - m_timeline.clipTracks.begin())), .time = start});
				continue;
			}
			if (copied.track.component.empty())
			{
				m_timeline.events.push_back({.time = time, .name = copied.event});
				m_picks.push_back({.row = kEvents, .time = time});
				continue;
			}
			std::int32_t row = m_timeline.FindTrack(copied.track.child, copied.track.component, copied.track.field);
			if (row < 0)
			{
				row = static_cast<std::int32_t>(m_timeline.tracks.size());
				m_timeline.tracks.push_back(copied.track);
				m_timeline.tracks.back().keys.clear();
			}
			Timeline::Track& track = m_timeline.tracks[static_cast<std::size_t>(row)];
			Timeline::Key& key = track.keys[static_cast<std::size_t>(track.SetKey(time, copied.track.keys.front().value))];
			key.curve = copied.track.keys.front().curve;
			key.hold = copied.track.keys.front().hold;
			m_picks.push_back({.row = row, .time = key.time});
		}
		std::ranges::stable_sort(m_timeline.events, {}, &Timeline::Event::time);
		FindUser();
	}

	void TimelinePanel::AddEvent(const float time)
	{
		m_timeline.events.push_back({.time = time, .name = "event"});
		std::ranges::stable_sort(m_timeline.events, {}, &Timeline::Event::time);
		m_picks = {{.row = kEvents, .time = time}};
	}
} // namespace aether::editor
