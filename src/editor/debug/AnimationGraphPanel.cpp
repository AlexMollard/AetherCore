#define IMGUI_DEFINE_MATH_OPERATORS
#include "debug/AnimationGraphPanel.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <utility>

#include <imgui.h>
#include <imgui_internal.h>
#include <imnodes.h>
#include <misc/cpp/imgui_stdlib.h>

#include "animation/ClipCatalog.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/EditorShortcuts.hpp"
#include "debug/GraphTheme.hpp"
#include "debug/InspectorWidgets.hpp"
#include "debug/SpriteAuthoringUi.hpp"
#include "debug/ViewportWidgets.hpp"
#include "Icons.hpp"
#include "SceneSelection.hpp"
#include "io/FileSystem.hpp"
#include "layers/AppLayer.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"
#include "scripting/Gameplay3D.hpp"

namespace aether::editor
{
	namespace
	{
		using Graph = AnimationGraph;
		constexpr const char* kTypeLabels[] = {"Number", "Flag", "Trigger"};
		constexpr std::array kTypeIcons{ICON_FA_SLIDERS, ICON_FA_TOGGLE_ON, ICON_FA_BOLT};

		// ImNodes id of a node and of its one pin: 0 for any state, i + 1 for state i.
		[[nodiscard]] int NodeId(const std::int32_t state) { return state + 1; }

		// How far along `direction` from `point`, which is inside `box`, the box ends.
		[[nodiscard]] float ExitDistance(const ImVec2 point, const ImVec2 direction, const ImRect& box)
		{
			const auto along = [](const float at, const float step, const float low, const float high) { return step == 0.0f ? FLT_MAX : ((step > 0.0f ? high : low) - at) / step; };
			return std::min(along(point.x, direction.x, box.Min.x, box.Max.x), along(point.y, direction.y, box.Min.y, box.Max.y));
		}

		[[nodiscard]] bool IsNumber(const Graph::Parameter& parameter) { return parameter.type == Graph::ParameterType::Number; }

		[[nodiscard]] std::string UniqueName(const auto& items, const std::string_view base)
		{
			std::string name(base);
			for (int number = 2; std::ranges::contains(items, name, [](const auto& item) -> const std::string& { return item.name; }); ++number)
			{
				name = std::format("{} {}", base, number);
			}
			return name;
		}

		// Takes each letter that leaves the name usable, so the graph never holds one it could not
		// be saved with.
		void EditName(const char* id, auto& items, const std::int32_t index)
		{
			std::string& name = items[static_cast<std::size_t>(index)].name;
			std::string edited = name;
			if (ImGui::InputText(id, &edited) && !edited.empty() && !std::ranges::contains(items, edited, [](const auto& item) -> const std::string& { return item.name; }))
			{
				name = edited;
			}
		}

		// Blender exports clips as "Armature|Walk", and the armature says nothing here.
		[[nodiscard]] std::string ShortClip(const std::string& clip) { return clip.substr(clip.rfind('|') + 1); }

		[[nodiscard]] const char* StateName(const Graph& graph, const std::int32_t index)
		{
			return index >= 0 ? graph.states[static_cast<std::size_t>(index)].name.c_str() : "Any state";
		}

		// What starts a transition, in a few words.
		[[nodiscard]] std::string Summary(const Graph& graph, const Graph::Transition& transition)
		{
			std::string text;
			const auto add = [&text](const std::string& part) { text += (text.empty() ? "" : " and ") + part; };
			for (const Graph::Condition& condition: transition.conditions)
			{
				const std::string& name = graph.parameters[static_cast<std::size_t>(condition.parameter)].name;
				switch (condition.test)
				{
					case Graph::Test::Greater:
						add(std::format("{} > {:g}", name, condition.value));
						break;
					case Graph::Test::Less:
						add(std::format("{} < {:g}", name, condition.value));
						break;
					case Graph::Test::On:
						add(name);
						break;
					case Graph::Test::Off:
						add("not " + name);
						break;
				}
			}
			if (transition.exitTime >= 0.0f)
			{
				add(transition.exitTime == 1.0f ? std::string("the clip ends") : std::format("{:.0f}% played", transition.exitTime * 100.0f));
			}
			return text.empty() ? "at once" : text;
		}
	} // namespace

	AnimationGraphPanel::~AnimationGraphPanel()
	{
		if (m_nodes != nullptr)
		{
			ImNodesContext* others = ImNodes::GetCurrentContext();
			ImNodes::DestroyContext(m_nodes);
			ImNodes::SetCurrentContext(others);
		}
	}

	bool AnimationGraphPanel::Dirty() const
	{
		return !m_path.empty() && m_graph != m_saved;
	}

	bool AnimationGraphPanel::HasUnsavedWork(app::LayerContext& /*context*/) const
	{
		return Dirty();
	}

	bool AnimationGraphPanel::SaveUnsavedWork(app::LayerContext& context)
	{
		if (!Dirty())
		{
			return true;
		}
		std::string text = m_graph.ToToml();
		if (const auto written = io::FileSystem::WriteFileText(m_path, text); !written)
		{
			m_status = written.error().ToString();
			return false;
		}
		m_fileText = std::move(text);
		m_saved = m_graph;
		m_status.clear();
		if (auto* world = context.TryGet<World>())
		{
			PublishAnimationGraph(*world, m_path, m_graph);
		}
		return true;
	}

	bool AnimationGraphPanel::SaveIfFocusedAndDirty(app::LayerContext& context)
	{
		return m_focused && Dirty() && SaveUnsavedWork(context);
	}

	void AnimationGraphPanel::CommitEdit()
	{
		if (m_graph == m_committed || ImGui::IsAnyItemActive() || ImGui::IsMouseDown(ImGuiMouseButton_Left))
		{
			return;
		}
		if (m_undo.size() >= kMaxUndo)
		{
			m_undo.erase(m_undo.begin());
		}
		m_undo.push_back(std::exchange(m_committed, m_graph));
		m_redo.clear();
	}

	void AnimationGraphPanel::Step(std::vector<AnimationGraph>& from, std::vector<AnimationGraph>& to)
	{
		to.push_back(std::move(m_graph));
		m_graph = m_committed = std::move(from.back());
		from.pop_back();
		m_placeNodes = true;
		Select(Pick::None, 0);
	}

	bool AnimationGraphPanel::UndoIfFocused()
	{
		if (!m_focused || m_undo.empty())
		{
			return false;
		}
		Step(m_undo, m_redo);
		return true;
	}

	bool AnimationGraphPanel::RedoIfFocused()
	{
		if (!m_focused || m_redo.empty())
		{
			return false;
		}
		Step(m_redo, m_undo);
		return true;
	}

	void AnimationGraphPanel::Select(const Pick pick, const std::int32_t index)
	{
		m_pick = pick;
		m_picked = index;
		m_applyPick = true;
	}

	void AnimationGraphPanel::FollowSelection(app::LayerContext& context)
	{
		const auto* selection = context.TryGet<SceneSelection>();
		auto* world = context.TryGet<World>();
		if (selection == nullptr || world == nullptr)
		{
			return;
		}
		std::string path;
		if (selection->HasAsset())
		{
			path = selection->SelectedAsset().path;
		}
		else if (const Entity entity = selection->Primary(); entity.IsValid() && world->GetRegistry().valid(World::ToEntt(entity)))
		{
			if (const auto* component = world->TryGet<AnimationGraphComponent>(entity); component != nullptr && !component->graphPath.empty())
			{
				path = io::FileSystem::ResolveAssetPath(component->graphPath);
			}
		}
		// Only a new selection, so that one opened from here stays.
		if (path != m_followed)
		{
			m_followed = path;
			if (spriteui::MatchesRole(spriteui::AssetRole::AnimationGraph, path))
			{
				RequestOpen(path);
			}
		}
	}

	void AnimationGraphPanel::RequestOpen(std::string path)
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

	void AnimationGraphPanel::Open(std::string path)
	{
		m_status.clear();
		auto text = io::FileSystem::ReadFileText(path);
		auto graph = text ? Graph::Parse(*text) : Expected<Graph>(std::unexpected(text.error()));
		if (!graph)
		{
			m_status = std::format("{} could not be opened: {}", spriteui::DisplayName(path), graph.error().ToString());
			return;
		}
		m_path = std::move(path);
		m_fileText = std::move(*text);
		m_graph = m_saved = m_committed = std::move(*graph);
		m_undo.clear();
		m_redo.clear();
		m_placeNodes = m_resetView = true;
		m_shownState.clear();
		Select(Pick::None, 0);
	}

	void AnimationGraphPanel::CheckFile(app::LayerContext& context)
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
		auto graph = Graph::Parse(*text);
		if (!graph)
		{
			return; // perhaps half written; the next look decides
		}
		m_fileText = std::move(*text);
		if (Dirty())
		{
			m_saved = std::move(*graph);
			m_status = "The file was changed elsewhere. Save replaces that change, Revert takes it.";
			return;
		}
		// An undo step like any other edit.
		m_graph = m_saved = std::move(*graph);
		m_placeNodes = true;
		Select(Pick::None, 0);
		if (auto* world = context.TryGet<World>())
		{
			PublishAnimationGraph(*world, m_path, m_graph);
		}
	}

	void AnimationGraphPanel::DrawUnsavedPrompt(app::LayerContext& context)
	{
		if (m_pendingPath.empty())
		{
			return;
		}
		ImGui::OpenPopup("Unsaved animation graph");
		if (!ImGui::BeginPopupModal("Unsaved animation graph", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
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

	void AnimationGraphPanel::FindUser(app::LayerContext& context)
	{
		m_user = nullptr;
		m_clips.clear();
		m_clipSeconds = 0.0f;
		m_world = context.TryGet<World>();
		if (m_world == nullptr || m_path.empty())
		{
			return;
		}
		Entity user;
		const auto uses = [&](const Entity entity)
		{
			const auto* component = m_world->TryGet<AnimationGraphComponent>(entity);
			return component != nullptr && io::FileSystem::ResolveAssetPath(component->graphPath) == m_path;
		};
		const auto* selection = context.TryGet<SceneSelection>();
		const Entity selected = selection != nullptr ? selection->Primary() : Entity{};
		const bool alive = selected.IsValid() && m_world->GetRegistry().valid(World::ToEntt(selected));
		if (alive && uses(selected))
		{
			user = selected;
		}
		else
		{
			for (const auto entity: m_world->View<AnimationGraphComponent>())
			{
				if (uses(World::FromEntt(entity)))
				{
					user = World::FromEntt(entity);
					break;
				}
			}
		}
		// Without a user yet, the selected model still offers its clips.
		const Entity model = user.IsValid() ? user : alive ? selected : Entity{};
		if (!model.IsValid())
		{
			return;
		}
		if (user.IsValid())
		{
			m_user = m_world->TryGet<AnimationGraphComponent>(user);
		}
		if (const auto animator = scripting::gameplay3d::FindAnimator(*m_world, model.id); animator.smc != nullptr)
		{
			const ClipSource source(*animator.smc, animator.entity, nullptr);
			for (std::uint32_t clip = 0; clip < source.ClipCount(); ++clip)
			{
				m_clips.emplace_back(source.ClipName(clip));
			}
			m_clipSeconds = m_user != nullptr ? source.Duration(m_user->clip) : 0.0f;
		}
	}

	void AnimationGraphPanel::OnImGui(app::LayerContext& context)
	{
		if (!m_visible)
		{
			return;
		}
		ImGui::SetNextWindowSize(ImVec2(1100.0f, 680.0f), ImGuiCond_FirstUseEver);
		const bool open = BeginWindow(UnsavedMark(Dirty()));
		m_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
		if (!open)
		{
			ImGui::End();
			return;
		}

		ImNodesContext* others = ImNodes::GetCurrentContext();
		if (m_nodes == nullptr)
		{
			m_nodes = ImNodes::CreateContext();
		}
		ImNodes::SetCurrentContext(m_nodes);

		FollowSelection(context);
		CheckFile(context);
		DrawUnsavedPrompt(context);
		FindUser(context);
		if (m_path.empty())
		{
			chrome::EmptyState(ICON_FA_DIAGRAM_PROJECT, "No animation graph open", "Pick one in Files, or make one there with New > Animation graph. Then give it to a character with an Animation Graph component.");
			const char* label = ICON_FA_FOLDER_OPEN "  Open";
			ImGui::SetCursorPosX(std::max(0.0f, (ImGui::GetWindowWidth() - chrome::ButtonWidth(label)) * 0.5f));
			if (const auto opened = spriteui::OpenAssetButton(context, label, {spriteui::AssetRole::AnimationGraph}); opened.changed)
			{
				RequestOpen(opened.path);
			}
			spriteui::DrawStatus(m_status, true);
		}
		else
		{
			DrawToolbar(context);
			spriteui::DrawStatus(m_status, true);

			m_sidebarWidth = std::clamp(m_sidebarWidth, 240.0f, std::max(240.0f, ImGui::GetContentRegionAvail().x - 240.0f));
			ImGui::BeginChild("##details", ImVec2(m_sidebarWidth, 0.0f));
			DrawSidebar();
			ImGui::EndChild();

			ImGui::SameLine(0.0f, 0.0f);
			ImGui::InvisibleButton("##split", ImVec2(8.0f, std::max(1.0f, ImGui::GetContentRegionAvail().y)));
			if (ImGui::IsItemActive())
			{
				m_sidebarWidth += ImGui::GetIO().MouseDelta.x;
			}
			if (ImGui::IsItemActive() || ImGui::IsItemHovered())
			{
				ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
			}
			ImGui::SameLine(0.0f, 0.0f);

			ImGui::BeginChild("##canvas", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
			DrawCanvas();
			ImGui::EndChild();
			// Out here, because a popup opened inside the canvas's own child never appears.
			DrawAddMenu();
			CommitEdit();
		}
		ImNodes::SetCurrentContext(others);
		ImGui::End();
	}

	void AnimationGraphPanel::DrawToolbar(app::LayerContext& context)
	{
		const std::string file = spriteui::DisplayName(m_path);
		chrome::PanelHeader(file.substr(0, file.find('.')).c_str(), m_user == nullptr ? "Nothing in the scene uses it" : m_user->state >= 0 ? "Running" : "", ICON_FA_DIAGRAM_PROJECT);
		ImGui::SetItemTooltip("%s", m_path.c_str());
		ImGui::BeginDisabled(!Dirty());
		if (chrome::PrimaryButton(ICON_FA_FLOPPY_DISK "  Save"))
		{
			SaveUnsavedWork(context);
		}
		ImGui::SetItemTooltip("Write the file and update every character that uses it, also in a running game");
		ImGui::SameLine();
		if (chrome::OutlineButton(ICON_FA_ROTATE_LEFT "  Revert"))
		{
			Open(m_path);
		}
		ImGui::SetItemTooltip("Go back to what the file holds");
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (const auto opened = spriteui::OpenAssetButton(context, ICON_FA_FOLDER_OPEN "  Open", {spriteui::AssetRole::AnimationGraph}); opened.changed)
		{
			RequestOpen(opened.path);
		}
		ImGui::SameLine();
		if (chrome::OutlineButton(ICON_FA_PLUS "  Add state"))
		{
			m_addAt = m_viewCentre;
			m_openAddMenu = true;
		}
		ImGui::SetItemTooltip("Or right-click the canvas");
		ImGui::Dummy(ImVec2(0.0f, 2.0f));
	}

	void AnimationGraphPanel::DrawSidebar()
	{
		DrawParameters();
		if (m_pick == Pick::Transition && m_picked < std::ssize(m_graph.transitions))
		{
			DrawTransition(m_picked);
		}
		else if (m_pick == Pick::State && m_picked < std::ssize(m_graph.states))
		{
			DrawState(m_picked);
		}
		else
		{
			ImGui::Dummy(ImVec2(0.0f, 4.0f));
			ImGui::PushStyleColor(ImGuiCol_Text, chrome::kMuted);
			ImGui::TextWrapped("%s", m_graph.states.empty() ? "Right-click the canvas to add the first state." : "Pick a state or an arrow to edit it. Drag from the dot at a state's right to another state to connect them.");
			ImGui::PopStyleColor();
		}
	}

	void AnimationGraphPanel::DrawParameters()
	{
		// The running character's own values, while there are any.
		const bool live = m_user != nullptr && m_user->state >= 0 && m_user->graph != nullptr;
		const bool open = iw::SectionHeader(ICON_FA_SLIDERS "  Parameters", ImGuiTreeNodeFlags_DefaultOpen);
		iw::SectionNote(live ? "Live values" : "Set by scripts");
		if (!open)
		{
			return;
		}
		const float edge = ImGui::GetFrameHeight();
		const float font = ImGui::GetFontSize();
		const float gap = ImGui::GetStyle().ItemSpacing.x;
		const float typeWidth = font * 5.6f;
		const float valueWidth = font * 4.6f;
		std::optional<std::int32_t> remove;
		for (std::int32_t index = 0; index < std::ssize(m_graph.parameters); ++index)
		{
			Graph::Parameter& parameter = m_graph.parameters[static_cast<std::size_t>(index)];
			ImGui::PushID(index);
			ImGui::SetNextItemWidth(std::max(font * 4.0f, ImGui::GetContentRegionAvail().x - typeWidth - valueWidth - edge - gap * 3.0f));
			EditName("##name", m_graph.parameters, index);
			ImGui::SameLine();
			ImGui::SetNextItemWidth(typeWidth);
			int type = static_cast<int>(parameter.type);
			if (ImGui::Combo("##type", &type, kTypeLabels, static_cast<int>(std::size(kTypeLabels))))
			{
				m_graph.SetParameterType(index, static_cast<Graph::ParameterType>(type));
				parameter.value = 0.0f;
			}
			ImGui::SetItemTooltip("Number: compared, or a speed\nFlag: on or off\nTrigger: on until a transition uses it");
			ImGui::SameLine();

			float* value = &parameter.value;
			if (live)
			{
				const std::int32_t running = m_user->graph->FindParameter(parameter.name);
				value = running >= 0 ? &m_user->parameters[static_cast<std::size_t>(running)] : nullptr;
			}
			const float left = ImGui::GetCursorPosX();
			if (value == nullptr)
			{
				ImGui::TextDisabled("not saved");
			}
			else if (IsNumber(parameter))
			{
				ImGui::SetNextItemWidth(valueWidth);
				ImGui::DragFloat("##value", value, 0.02f, 0.0f, 0.0f, "%.2f");
				ImGui::SetItemTooltip("%s", live ? "The running character's value" : "Value at the start");
			}
			else
			{
				bool on = *value != 0.0f;
				if (ImGui::Checkbox("##on", &on))
				{
					*value = on ? 1.0f : 0.0f;
				}
				ImGui::SetItemTooltip("%s", live ? "Turn it on for the running character" : "On at the start");
			}
			ImGui::SameLine(left + valueWidth + gap);
			if (chrome::GhostIconButton(ICON_FA_XMARK, "##remove", ImVec2(edge, edge)))
			{
				remove = index;
			}
			ImGui::SetItemTooltip("Remove it, with the conditions on it");
			ImGui::PopID();
		}
		if (remove)
		{
			m_graph.RemoveParameter(*remove);
			m_placeNodes = true;
			Select(Pick::None, 0);
		}

		const bool menu = viewportui::BeginMenu("##addParameter", chrome::GhostButton(ICON_FA_PLUS "  Add parameter"), 180.0f);
		if (menu)
		{
			for (std::size_t type = 0; type < std::size(kTypeLabels); ++type)
			{
				if (viewportui::MenuRow(kTypeIcons[type], kTypeLabels[type]))
				{
					m_graph.parameters.push_back({.name = UniqueName(m_graph.parameters, type == 0 ? "speed" : type == 1 ? "grounded" : "jump"), .type = static_cast<Graph::ParameterType>(type)});
				}
			}
		}
		viewportui::EndMenu(menu);
	}

	void AnimationGraphPanel::DrawState(const std::int32_t index)
	{
		if (index == Graph::kAnyState)
		{
			iw::SectionHeader(ICON_FA_ASTERISK "  Any state", ImGuiTreeNodeFlags_DefaultOpen);
			ImGui::PushStyleColor(ImGuiCol_Text, chrome::kMuted);
			ImGui::TextWrapped("Arrows from here can start whatever state is playing, and are looked at first.");
			ImGui::PopStyleColor();
			DrawTransitionList(index);
			return;
		}
		Graph::State& state = m_graph.states[static_cast<std::size_t>(index)];
		if (iw::SectionHeader(ICON_FA_FILM "  State", ImGuiTreeNodeFlags_DefaultOpen))
		{
			ImGui::PushID(index);
			iw::PropLabel("Name");
			EditName("##stateName", m_graph.states, index);

			iw::PropLabel("Clip");
			if (m_clips.empty())
			{
				ImGui::InputText("##clip", &state.clip);
				ImGui::SetItemTooltip("The clip's name. Select the character to pick from a list.");
			}
			else
			{
				const bool known = std::ranges::contains(m_clips, state.clip);
				ImGui::PushStyleColor(ImGuiCol_Text, known ? chrome::kText : chrome::kWarning);
				const bool opened = ImGui::BeginCombo("##clip", state.clip.empty() ? "Pick a clip" : state.clip.c_str());
				ImGui::PopStyleColor();
				if (!known && !state.clip.empty())
				{
					ImGui::SetItemTooltip("This model has no clip of that name");
				}
				if (opened)
				{
					for (const std::string& clip: m_clips)
					{
						if (ImGui::Selectable(clip.c_str(), clip == state.clip))
						{
							state.clip = clip;
						}
					}
					ImGui::EndCombo();
				}
			}
			iw::PropFloat("Speed", &state.speed, 0.01f, 0.0f, 0.0f, "%.2f", "Below 0 plays it backwards");
			iw::PropLabel("Times");
			if (ImGui::BeginCombo("##speedParameter", state.speedParameter >= 0 ? m_graph.parameters[static_cast<std::size_t>(state.speedParameter)].name.c_str() : "Nothing"))
			{
				if (ImGui::Selectable("Nothing", state.speedParameter < 0))
				{
					state.speedParameter = Graph::kNone;
				}
				for (std::int32_t parameter = 0; parameter < std::ssize(m_graph.parameters); ++parameter)
				{
					if (IsNumber(m_graph.parameters[static_cast<std::size_t>(parameter)]) && ImGui::Selectable(m_graph.parameters[static_cast<std::size_t>(parameter)].name.c_str(), state.speedParameter == parameter))
					{
						state.speedParameter = parameter;
					}
				}
				ImGui::EndCombo();
			}
			ImGui::SetItemTooltip("A parameter the speed is multiplied by, such as how fast the character walks");
			iw::PropCheckbox("Repeat", &state.looping, "Off holds the last pose until an arrow leaves");
			bool starts = m_graph.entry == index;
			ImGui::BeginDisabled(starts);
			if (iw::PropCheckbox("Starts here", &starts, "The state a character begins in"))
			{
				m_graph.entry = index;
			}
			ImGui::EndDisabled();
			ImGui::PopID();
		}
		DrawTransitionList(index);
		ImGui::Dummy(ImVec2(0.0f, 4.0f));
		if (iw::DangerButton(ICON_FA_TRASH "  Delete state"))
		{
			DeletePicked();
		}
	}

	void AnimationGraphPanel::DrawTransitionList(const std::int32_t from)
	{
		if (!iw::SectionHeader(ICON_FA_ARROW_RIGHT "  Leaves to", ImGuiTreeNodeFlags_DefaultOpen))
		{
			return;
		}
		iw::SectionNote("First that fits wins");
		const float edge = ImGui::GetFrameHeight();
		std::int32_t previous = -1;
		std::optional<std::pair<std::int32_t, std::int32_t>> swap;
		for (std::int32_t index = 0; index < std::ssize(m_graph.transitions); ++index)
		{
			const Graph::Transition& transition = m_graph.transitions[static_cast<std::size_t>(index)];
			if (transition.from != from)
			{
				continue;
			}
			ImGui::PushID(index);
			if (chrome::GhostButton(std::format("{}   {}###open", StateName(m_graph, transition.to), Summary(m_graph, transition)).c_str(), ImVec2(std::max(edge, ImGui::GetContentRegionAvail().x - edge - 4.0f), 0.0f), chrome::kText))
			{
				Select(Pick::Transition, index);
			}
			ImGui::SameLine(0.0f, 4.0f);
			ImGui::BeginDisabled(previous < 0);
			if (chrome::GhostIconButton(ICON_FA_ARROW_UP, "##earlier", ImVec2(edge, edge)))
			{
				swap = {previous, index};
			}
			ImGui::SetItemTooltip("Look at this one earlier");
			ImGui::EndDisabled();
			ImGui::PopID();
			previous = index;
		}
		if (swap)
		{
			std::swap(m_graph.transitions[static_cast<std::size_t>(swap->first)], m_graph.transitions[static_cast<std::size_t>(swap->second)]);
		}
		if (previous < 0)
		{
			ImGui::TextDisabled("%s", from == Graph::kAnyState ? "Nothing yet. Drag from its dot to a state." : "Nothing. It stays here.");
		}
	}

	void AnimationGraphPanel::DrawTransition(const std::int32_t index)
	{
		Graph::Transition& transition = m_graph.transitions[static_cast<std::size_t>(index)];
		if (!iw::SectionHeader(std::format("{}  {} to {}###transition", ICON_FA_ARROW_RIGHT, StateName(m_graph, transition.from), StateName(m_graph, transition.to)).c_str(), ImGuiTreeNodeFlags_DefaultOpen))
		{
			return;
		}
		ImGui::PushID(index);
		iw::PropFloat("Fade", &transition.fadeSeconds, 0.01f, 0.0f, 10.0f, "%.2f s", "How long the old clip takes to blend into the new one");
		bool waits = transition.exitTime >= 0.0f;
		if (iw::PropCheckbox("Wait for clip", &waits, "Only start once this much of the clip has played"))
		{
			transition.exitTime = waits ? 1.0f : -1.0f;
		}
		if (waits)
		{
			float percent = transition.exitTime * 100.0f;
			if (iw::PropFloat("Played", &percent, 1.0f, 0.0f, 1000.0f, "%.0f%%", "100% is the end of the clip, 200% its second round"))
			{
				transition.exitTime = std::max(0.0f, percent / 100.0f);
			}
		}

		ImGui::SeparatorText("And when");
		const float edge = ImGui::GetFrameHeight();
		const float font = ImGui::GetFontSize();
		const float gap = ImGui::GetStyle().ItemSpacing.x;
		std::optional<std::size_t> remove;
		for (std::size_t row = 0; row < transition.conditions.size(); ++row)
		{
			Graph::Condition& condition = transition.conditions[row];
			const Graph::ParameterType type = m_graph.parameters[static_cast<std::size_t>(condition.parameter)].type;
			const float testWidth = font * 3.6f;
			const float valueWidth = font * 4.2f;
			ImGui::PushID(static_cast<int>(row));
			ImGui::SetNextItemWidth(std::max(font * 4.0f, ImGui::GetContentRegionAvail().x - testWidth - valueWidth - edge - gap * 3.0f));
			if (ImGui::BeginCombo("##parameter", m_graph.parameters[static_cast<std::size_t>(condition.parameter)].name.c_str()))
			{
				for (std::int32_t parameter = 0; parameter < std::ssize(m_graph.parameters); ++parameter)
				{
					if (ImGui::Selectable(m_graph.parameters[static_cast<std::size_t>(parameter)].name.c_str(), parameter == condition.parameter) && parameter != condition.parameter)
					{
						condition = {.parameter = parameter, .test = IsNumber(m_graph.parameters[static_cast<std::size_t>(parameter)]) ? Graph::Test::Greater : Graph::Test::On};
					}
				}
				ImGui::EndCombo();
			}
			ImGui::SameLine();
			const float left = ImGui::GetCursorPosX();
			ImGui::SetNextItemWidth(testWidth);
			if (type == Graph::ParameterType::Number)
			{
				int less = condition.test == Graph::Test::Less ? 1 : 0;
				if (ImGui::Combo("##compare", &less, ">\0<\0"))
				{
					condition.test = less != 0 ? Graph::Test::Less : Graph::Test::Greater;
				}
				ImGui::SameLine();
				ImGui::SetNextItemWidth(valueWidth);
				ImGui::DragFloat("##value", &condition.value, 0.02f, 0.0f, 0.0f, "%.2f");
			}
			else if (type == Graph::ParameterType::Flag)
			{
				int off = condition.test == Graph::Test::Off ? 1 : 0;
				if (ImGui::Combo("##state", &off, "on\0off\0"))
				{
					condition.test = off != 0 ? Graph::Test::Off : Graph::Test::On;
				}
			}
			else
			{
				ImGui::AlignTextToFramePadding();
				ImGui::TextDisabled("is fired");
			}
			ImGui::SameLine(left + testWidth + valueWidth + gap * 2.0f);
			if (chrome::GhostIconButton(ICON_FA_XMARK, "##removeCondition", ImVec2(edge, edge)))
			{
				remove = row;
			}
			ImGui::PopID();
		}
		if (remove)
		{
			transition.conditions.erase(transition.conditions.begin() + static_cast<std::ptrdiff_t>(*remove));
		}
		ImGui::BeginDisabled(m_graph.parameters.empty());
		if (chrome::GhostButton(ICON_FA_PLUS "  Add condition"))
		{
			transition.conditions.push_back({.test = IsNumber(m_graph.parameters.front()) ? Graph::Test::Greater : Graph::Test::On});
		}
		ImGui::EndDisabled();
		if (m_graph.parameters.empty())
		{
			ImGui::SetItemTooltip("Add a parameter first");
		}
		if (transition.conditions.empty() && !waits)
		{
			ImGui::TextColored(chrome::kWarning, ICON_FA_TRIANGLE_EXCLAMATION "  Starts at once, every time");
		}

		ImGui::Dummy(ImVec2(0.0f, 4.0f));
		if (chrome::OutlineButton(ICON_FA_CLONE "  Add an alternative"))
		{
			m_graph.transitions.push_back(Graph::Transition(transition));
			Select(Pick::Transition, static_cast<std::int32_t>(std::ssize(m_graph.transitions)) - 1);
			ImGui::PopID();
			return;
		}
		ImGui::SetItemTooltip("Another arrow between the same states, for \"or\"");
		ImGui::SameLine();
		if (iw::DangerButton(ICON_FA_TRASH "  Delete"))
		{
			DeletePicked();
		}
		ImGui::PopID();
	}

	void AnimationGraphPanel::DrawNode(const std::int32_t index)
	{
		const bool any = index == Graph::kAnyState;
		const Graph::State* state = any ? nullptr : &m_graph.states[static_cast<std::size_t>(index)];
		const glm::vec2 position = any ? m_graph.anyPosition : state->position;
		const bool playing = !any && m_shownState == state->name;
		if (m_placeNodes)
		{
			ImNodes::SetNodeGridSpacePos(NodeId(index), ImVec2(position.x, position.y));
		}
		if (playing)
		{
			ImNodes::PushColorStyle(ImNodesCol_TitleBar, chrome::U32(chrome::WithAlpha(chrome::kSuccess, 0.45f)));
			ImNodes::PushColorStyle(ImNodesCol_TitleBarHovered, chrome::U32(chrome::WithAlpha(chrome::kSuccess, 0.60f)));
			ImNodes::PushColorStyle(ImNodesCol_NodeOutline, chrome::U32(chrome::kSuccess));
		}
		ImNodes::BeginNode(NodeId(index));
		ImNodes::BeginNodeTitleBar();
		if (any)
		{
			ImGui::TextColored(chrome::kMuted, ICON_FA_ASTERISK "  Any state");
		}
		else
		{
			if (m_graph.entry == index)
			{
				ImGui::TextColored(chrome::kAccentHi, ICON_FA_FLAG);
				ImGui::SetItemTooltip("Starts here");
				ImGui::SameLine();
			}
			ImGui::TextUnformatted(state->name.c_str());
		}
		ImNodes::EndNodeTitleBar();

		const float font = ImGui::GetFontSize();
		const float rowStart = ImGui::GetCursorPosX();
		const float width = std::max(font * 8.0f, ImGui::CalcTextSize(any ? "" : state->name.c_str()).x + font * 2.0f);
		std::string detail = "from wherever it is";
		if (!any)
		{
			detail = state->clip.empty() ? "no clip" : ShortClip(state->clip);
			if (state->speed != 1.0f)
			{
				detail += std::format("  x{:g}", state->speed);
			}
			if (state->speedParameter >= 0)
			{
				detail += "  x " + m_graph.parameters[static_cast<std::size_t>(state->speedParameter)].name;
			}
		}
		const bool missing = !any && (state->clip.empty() || (!m_clips.empty() && !std::ranges::contains(m_clips, state->clip)));
		ImGui::TextColored(missing ? chrome::kWarning : chrome::kMuted, "%s", detail.c_str());
		ImGui::SameLine(0.0f, 0.0f);
		ImNodes::BeginOutputAttribute(NodeId(index));
		ImGui::Dummy(ImVec2(std::max(font, rowStart + width - ImGui::GetCursorPosX()), font));
		ImNodes::EndOutputAttribute();
		if (m_user != nullptr && m_user->state >= 0)
		{
			// Every node keeps room for it, so none changes size as the state does.
			ImGui::Dummy(ImVec2(font, 3.0f));
			if (playing && m_clipSeconds > 0.0f)
			{
				const float played = state->looping ? std::fmod(m_user->stateTime, m_clipSeconds) / m_clipSeconds : std::min(1.0f, m_user->stateTime / m_clipSeconds);
				const ImVec2 at = ImGui::GetItemRectMin();
				ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + width, at.y + 3.0f), chrome::U32(chrome::kStroke), 1.5f);
				ImGui::GetWindowDrawList()->AddRectFilled(at, ImVec2(at.x + width * played, at.y + 3.0f), chrome::U32(chrome::kSuccess), 1.5f);
			}
		}
		ImNodes::EndNode();
		if (playing)
		{
			ImNodes::PopColorStyle();
			ImNodes::PopColorStyle();
			ImNodes::PopColorStyle();
		}
	}

	std::int32_t AnimationGraphPanel::DrawArrows(const ImVec2 origin)
	{
		ImDrawList* draw = ImGui::GetWindowDrawList();
		const ImVec2 mouse = ImGui::GetMousePos();
		const auto box = [&](const std::int32_t state)
		{
			const glm::vec2 position = state == Graph::kAnyState ? m_graph.anyPosition : m_graph.states[static_cast<std::size_t>(state)].position;
			const ImVec2 min = origin + ImVec2(position.x, position.y);
			return ImRect(min, min + m_nodeSizes[static_cast<std::size_t>(NodeId(state))]);
		};
		m_nodeSizes.resize(m_graph.states.size() + 1);
		m_hoveredState.reset();
		for (std::int32_t state = Graph::kAnyState; state < std::ssize(m_graph.states); ++state)
		{
			if (box(state).Contains(mouse))
			{
				m_hoveredState = state;
			}
		}

		const bool pointing = ImGui::IsWindowHovered() && !m_hoveredState && !ImGui::IsMouseDragging(ImGuiMouseButton_Left);
		std::int32_t hovered = -1;
		float nearest = 8.0f;
		std::vector<std::pair<ImVec2, ImVec2>> arrows(m_graph.transitions.size());
		for (std::size_t index = 0; index < arrows.size(); ++index)
		{
			const Graph::Transition& transition = m_graph.transitions[index];
			const ImRect from = box(transition.from);
			const ImRect to = box(transition.to);
			const ImVec2 between = to.GetCenter() - from.GetCenter();
			const float length = std::sqrt(between.x * between.x + between.y * between.y);
			// A node's size is known once it has been drawn.
			if (transition.from == transition.to || from.GetWidth() <= 0.0f || to.GetWidth() <= 0.0f || length < 1.0f)
			{
				continue;
			}
			const ImVec2 direction = between / length;
			// Beside the centre line, so that the way back and alternatives each get their own.
			const auto before = std::ranges::count_if(m_graph.transitions.begin(), m_graph.transitions.begin() + static_cast<std::ptrdiff_t>(index), [&](const Graph::Transition& other) { return other.from == transition.from && other.to == transition.to; });
			const ImVec2 aside = ImVec2(-direction.y, direction.x) * std::min(7.0f + 12.0f * static_cast<float>(before), from.GetHeight() * 0.45f);
			const ImVec2 start = from.GetCenter() + aside;
			const ImVec2 end = to.GetCenter() + aside;
			const ImVec2 tail = start + direction * ExitDistance(start, direction, from);
			const ImVec2 tip = end - direction * (ExitDistance(end, direction * -1.0f, to) + 2.0f);
			const ImVec2 shown = tip - tail;
			if (shown.x * direction.x + shown.y * direction.y <= 0.0f)
			{
				continue; // the nodes overlap
			}
			arrows[index] = {tail, tip};
			const ImVec2 away = mouse - ImLineClosestPoint(tail, tip, mouse);
			if (const float distance = std::sqrt(away.x * away.x + away.y * away.y); pointing && distance < nearest)
			{
				nearest = distance;
				hovered = static_cast<std::int32_t>(index);
			}
		}

		for (std::size_t index = 0; index < arrows.size(); ++index)
		{
			const auto& [tail, tip] = arrows[index];
			const ImVec2 along = tip - tail;
			const float length = std::sqrt(along.x * along.x + along.y * along.y);
			if (length <= 0.0f)
			{
				continue;
			}
			const auto transition = static_cast<std::int32_t>(index);
			const float flash = transition == m_flashLink ? m_flash : 0.0f;
			const bool picked = m_pick == Pick::Transition && m_picked == transition;
			const ImU32 colour = chrome::U32(ImLerp(picked ? chrome::kAccent : transition == hovered ? chrome::kAccentHi : chrome::kMuted, chrome::kSuccess, flash));
			const ImVec2 direction = along / length;
			const ImVec2 side(-direction.y, direction.x);
			const ImVec2 neck = tip - direction * 11.0f;
			draw->AddLine(tail, neck, colour, (picked ? 3.0f : 2.0f) + flash * 2.0f);
			draw->AddTriangleFilled(tip, neck + side * 5.5f, neck - side * 5.5f, colour);
			if (flash > 0.0f)
			{
				draw->AddCircleFilled(tail + along * (1.0f - flash * flash), 5.0f, chrome::U32(chrome::kSuccess));
			}
		}
		return hovered;
	}

	void AnimationGraphPanel::DrawCanvas()
	{
		ApplyGraphTheme();

		// The running graph may be older than this one, so states meet by name.
		const std::string_view running = m_user != nullptr && m_user->graph != nullptr && m_user->state >= 0 ? std::string_view(m_user->graph->states[static_cast<std::size_t>(m_user->state)].name) : std::string_view{};
		if (running != m_shownState)
		{
			const std::int32_t from = m_graph.FindState(m_shownState);
			const std::int32_t to = m_graph.FindState(running);
			const auto taken = std::ranges::find_if(m_graph.transitions, [&](const Graph::Transition& transition) { return transition.to == to && (transition.from == from || transition.from == Graph::kAnyState); });
			m_flashLink = !m_shownState.empty() && taken != m_graph.transitions.end() ? static_cast<std::int32_t>(taken - m_graph.transitions.begin()) : -1;
			m_flash = 1.0f;
			m_shownState = running;
		}
		m_flash = std::max(0.0f, m_flash - ImGui::GetIO().DeltaTime * 1.5f);

		const ImVec2 size = ImGui::GetContentRegionAvail();
		if (m_resetView)
		{
			glm::vec2 corner = m_graph.anyPosition;
			for (const Graph::State& state: m_graph.states)
			{
				corner = glm::min(corner, state.position);
			}
			ImNodes::EditorContextResetPanning(ImVec2(40.0f - corner.x, 40.0f - corner.y));
			m_resetView = false;
		}
		ImNodes::BeginNodeEditor();
		const ImVec2 origin = ImGui::GetCursorScreenPos() + ImNodes::EditorContextGetPanning();
		// ImNodes' own links leave only rightwards, have no heads and allow one per pair of pins.
		const std::int32_t arrow = DrawArrows(origin);
		const bool onCanvas = ImGui::IsWindowHovered();
		DrawNode(Graph::kAnyState);
		for (std::int32_t index = 0; index < std::ssize(m_graph.states); ++index)
		{
			DrawNode(index);
		}
		ImNodes::MiniMap(0.16f, ImNodesMiniMapLocation_BottomRight);
		ImNodes::EndNodeEditor();
		m_placeNodes = false;

		const auto read = [this](const std::int32_t index, glm::vec2& position)
		{
			const ImVec2 at = ImNodes::GetNodeGridSpacePos(NodeId(index));
			position = {at.x, at.y};
			m_nodeSizes[static_cast<std::size_t>(NodeId(index))] = ImNodes::GetNodeDimensions(NodeId(index));
		};
		read(Graph::kAnyState, m_graph.anyPosition);
		for (std::int32_t index = 0; index < std::ssize(m_graph.states); ++index)
		{
			read(index, m_graph.states[static_cast<std::size_t>(index)].position);
		}

		if (arrow >= 0)
		{
			ImGui::SetTooltip("%s", Summary(m_graph, m_graph.transitions[static_cast<std::size_t>(arrow)]).c_str());
		}
		const bool clicked = onCanvas && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
		if (clicked && arrow >= 0)
		{
			Select(Pick::Transition, arrow);
		}
		if (m_applyPick)
		{
			m_applyPick = false;
			ImNodes::ClearNodeSelection();
			if (m_pick == Pick::State)
			{
				ImNodes::SelectNode(NodeId(m_picked));
			}
		}
		else if (ImNodes::NumSelectedNodes() == 1)
		{
			int node = 0;
			ImNodes::GetSelectedNodes(&node);
			m_pick = Pick::State;
			m_picked = node - 1;
		}
		else if (clicked || m_pick == Pick::State || ImNodes::NumSelectedNodes() > 1)
		{
			m_pick = Pick::None;
		}

		m_viewCentre = ImGui::GetItemRectMin() + ImVec2(size.x * 0.5f, size.y * 0.4f) - origin;
		const ImVec2 mouse = ImGui::GetMousePos() - origin;
		if (int pin = 0; ImNodes::IsLinkDropped(&pin))
		{
			const std::int32_t from = pin - 1;
			if (!m_hoveredState)
			{
				m_connectFrom = from;
				m_addAt = mouse;
				m_openAddMenu = true;
			}
			else if (*m_hoveredState != from && *m_hoveredState != Graph::kAnyState)
			{
				Connect(from, *m_hoveredState);
			}
		}

		const bool typing = ImGui::GetIO().WantTextInput;
		if (m_focused && !typing && !ImGui::GetIO().KeyCtrl && (ImGui::IsKeyPressed(shortcuts::kGraphDelete.key, false) || ImGui::IsKeyPressed(ImGuiKey_X, false)))
		{
			DeletePicked();
		}
		if (onCanvas && (ImGui::IsMouseClicked(ImGuiMouseButton_Right) || (!typing && ImGui::IsKeyPressed(shortcuts::kGraphAddNode.key, false))))
		{
			m_addAt = mouse;
			m_openAddMenu = true;
		}
	}

	void AnimationGraphPanel::Connect(const std::int32_t from, const std::int32_t to)
	{
		Graph::Transition transition{.from = from, .to = to};
		// From any state, waiting for the clip to end would cut off every state at its end.
		const auto trigger = std::ranges::find(m_graph.parameters, Graph::ParameterType::Trigger, &Graph::Parameter::type);
		if (from == Graph::kAnyState && trigger != m_graph.parameters.end())
		{
			transition.conditions = {{.parameter = static_cast<std::int32_t>(trigger - m_graph.parameters.begin())}};
		}
		else
		{
			transition.exitTime = 1.0f;
		}
		m_graph.transitions.push_back(std::move(transition));
		Select(Pick::Transition, static_cast<std::int32_t>(std::ssize(m_graph.transitions)) - 1);
	}

	void AnimationGraphPanel::DrawAddMenu()
	{
		const bool opening = std::exchange(m_openAddMenu, false);
		if (opening)
		{
			m_addFilter[0] = '\0';
			ImGui::OpenPopup("##addState");
		}
		if (!ImGui::BeginPopup("##addState"))
		{
			m_connectFrom.reset();
			return;
		}
		const float width = ImGui::GetFontSize() * 17.0f;
		if (opening)
		{
			ImGui::SetKeyboardFocusHere();
		}
		ImGui::SetNextItemWidth(width);
		ImGui::InputTextWithHint("##filter", ICON_FA_MAGNIFYING_GLASS "  Search clips", m_addFilter, sizeof(m_addFilter));
		const auto add = [&](const std::string_view clip)
		{
			AddState(clip, m_addAt);
			ImGui::CloseCurrentPopup();
		};
		if (ImGui::Selectable(ICON_FA_PLUS "  Empty state"))
		{
			add({});
		}
		if (m_clips.empty())
		{
			ImGui::TextDisabled("Select the character to list its clips.");
		}
		else
		{
			ImGui::Separator();
			const std::string wanted = spriteui::Lower(m_addFilter);
			ImGui::BeginChild("##clips", ImVec2(width, std::min(ImGui::GetFontSize() * 18.0f, ImGui::GetTextLineHeightWithSpacing() * static_cast<float>(m_clips.size()) + 4.0f)));
			for (const std::string& clip: m_clips)
			{
				if (spriteui::Lower(clip).contains(wanted) && ImGui::Selectable(clip.c_str()))
				{
					add(clip);
				}
			}
			ImGui::EndChild();
		}
		ImGui::EndPopup();
	}

	void AnimationGraphPanel::AddState(const std::string_view clip, const ImVec2 position)
	{
		m_graph.states.push_back({.name = UniqueName(m_graph.states, clip.empty() ? "State" : ShortClip(std::string(clip))), .clip = std::string(clip), .position = {position.x, position.y}});
		m_placeNodes = true;
		const auto added = static_cast<std::int32_t>(std::ssize(m_graph.states)) - 1;
		if (m_connectFrom)
		{
			Connect(*std::exchange(m_connectFrom, std::nullopt), added);
			return;
		}
		Select(Pick::State, added);
	}

	void AnimationGraphPanel::DeletePicked()
	{
		std::vector<int> nodes(static_cast<std::size_t>(ImNodes::NumSelectedNodes()));
		if (!nodes.empty())
		{
			ImNodes::GetSelectedNodes(nodes.data());
		}
		if (m_pick == Pick::Transition)
		{
			m_graph.transitions.erase(m_graph.transitions.begin() + m_picked);
			nodes.clear();
		}
		// From the back, so that the indices still to go stay right.
		std::ranges::sort(nodes, std::greater{});
		for (const int node: nodes)
		{
			if (node != NodeId(Graph::kAnyState))
			{
				m_graph.RemoveState(node - 1);
			}
		}
		m_placeNodes = true;
		Select(Pick::None, 0);
	}
} // namespace aether::editor
