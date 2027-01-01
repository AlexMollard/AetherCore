#include "layers/DebugLayer.hpp"

#include <algorithm>
#include <format>
#include <functional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "Color.hpp"
#include "Icons.hpp"
#include "PlaySession.hpp"
#include "PlayState.hpp"
#include "debug/AddToScene.hpp"
#include "debug/ComponentDrawers.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/EditorShortcuts.hpp"
#include "debug/FileExplorerPanel.hpp"
#include "debug/HierarchyPanel.hpp"
#include "debug/InspectorWidgets.hpp"
#include "debug/ViewportWidgets.hpp"
#include "debug/WorkflowLayouts.hpp"
#include "editor/TextMatch.hpp"
#include "platform/Input.hpp"
#include "scene/CameraComponents.hpp"
#include "scene/Components.hpp"
#include "scene/LightComponents.hpp"
#include "scene/World.hpp"
#include "scripting/CSharpScriptingSubsystem.hpp"

// Ctrl+P and the search box in the top bar.
namespace aether::editor
{
	namespace ui = viewportui;

	namespace
	{
		struct Row
		{
			std::string icon;
			ImVec4 tint;
			std::string label;
			std::string detail;
			std::function<void()> run;
			TextMatch match{};
		};

		struct Section
		{
			const char* caption;
			std::vector<Row> rows;
		};

		// Keeps the best rows for what was typed. Scattered letters count only when nothing holds
		// the text in one piece.
		void Filter(std::vector<Row>& rows, std::string_view query, std::size_t most)
		{
			std::erase_if(rows, [&](Row& row)
			{
				const auto match = MatchText(query, row.label);
				row.match = match.value_or(TextMatch{});
				return !match.has_value();
			});
			if (std::ranges::any_of(rows, [](const Row& row) { return row.match.length > 0; }))
			{
				std::erase_if(rows, [](const Row& row) { return row.match.length == 0; });
			}
			std::ranges::stable_sort(rows, std::ranges::greater{}, [](const Row& row) { return row.match.score; });
			if (rows.size() > most)
			{
				rows.resize(most);
			}
		}

		const char* GroupName(AddGroup group)
		{
			switch (group)
			{
				case AddGroup::Shapes:
					return "Shapes";
				case AddGroup::Lights:
					return "Lights";
				case AddGroup::TwoD:
					return "2D";
				case AddGroup::Ui:
					return "UI";
				default:
					return "";
			}
		}

		bool DrawRow(const Row& row, int index, bool chosen)
		{
			const float height = ImGui::GetFontSize() + 12.0f;
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const float width = ImGui::GetContentRegionAvail().x;
			ImGui::PushID(index);
			const bool pressed = ImGui::InvisibleButton(row.label.c_str(), ImVec2(width, height));
			ImGui::PopID();

			ImDrawList* drawList = ImGui::GetWindowDrawList();
			if (chosen)
			{
				drawList->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.30f)));
				drawList->AddRectFilled(pos, ImVec2(pos.x + 3.0f, pos.y + height), chrome::U32(chrome::kAccent));
			}
			const float y = pos.y + (height - ImGui::GetFontSize()) * 0.5f;
			const float textX = pos.x + 41.0f;
			const float detailX = pos.x + width - 13.0f - ImGui::CalcTextSize(row.detail.c_str()).x;
			drawList->AddText(ImVec2(pos.x + 22.0f - ImGui::CalcTextSize(row.icon.c_str()).x * 0.5f, y), chrome::U32(row.tint), row.icon.c_str());
			drawList->PushClipRect(ImVec2(textX, pos.y), ImVec2(detailX - 10.0f, pos.y + height), true);
			const char* text = row.label.c_str();
			const char* from = text + row.match.begin;
			const char* to = from + row.match.length;
			float x = textX;
			const auto part = [&](const char* begin, const char* end, const ImVec4& color)
			{
				if (begin != end)
				{
					drawList->AddText(ImVec2(x, y), chrome::U32(color), begin, end);
					x += ImGui::CalcTextSize(begin, end).x;
				}
			};
			part(text, from, chrome::kText);
			part(from, to, chrome::kAccentHi);
			part(to, text + row.label.size(), chrome::kText);
			drawList->PopClipRect();
			drawList->AddText(ImVec2(detailX, y), chrome::U32(chrome::kMuted), row.detail.c_str());
			return pressed;
		}
	} // namespace

	void DebugLayer::DrawCommandPalette(app::LayerContext& context)
	{
		const ImGuiIO& io = ImGui::GetIO();
		if ((!context.Get<Input>().IsEditorModalInputBlocked() && io.KeyCtrl && !io.WantTextInput && ImGui::IsKeyPressed(shortcuts::kCommandPalette.key, false)) || m_openCommandPalette)
		{
			m_openCommandPalette = false;
			m_paletteQuery[0] = '\0';
			m_paletteSelected = 0;
			ImGui::OpenPopup("##CommandPalette");
		}

		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		const float width = std::min(600.0f, viewport->WorkSize.x - 40.0f);
		ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + viewport->WorkSize.y * 0.12f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
		ImGui::SetNextWindowSize(ImVec2(width, 0.0f));
		ImGui::PushStyleColor(ImGuiCol_PopupBg, chrome::kPanel);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		// The arrows move through the rows below, not through ImGui's own focus.
		const bool open = ImGui::BeginPopup("##CommandPalette", ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar);
		if (open)
		{
			ImGui::SetCursorPos(ImVec2(8.0f, 8.0f));
			if (ImGui::IsWindowAppearing())
			{
				ImGui::SetKeyboardFocusHere();
			}
			ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 7.0f));
			const bool entered = ui::SearchInput("##palettequery", "Search actions, entities and files", m_paletteQuery, sizeof(m_paletteQuery), width - 16.0f, ImGuiInputTextFlags_EnterReturnsTrue);
			ImGui::PopStyleVar();
			if (ImGui::IsItemEdited())
			{
				m_paletteSelected = 0;
			}
			ImGui::Dummy(ImVec2(0.0f, 2.0f));

			const auto* play = context.TryGet<app::PlayState>();
			const bool playing = play != nullptr && play->IsPlaying();
			const bool editable = play == nullptr || (!playing && !play->IsCompiling());
			const ImVec4 accent = chrome::kAccent;
			const ImVec4 muted = chrome::kMuted;

			const auto save = [&] { return Row{ICON_FA_FLOPPY_DISK, accent, "Save Scene", shortcuts::kSave.display, [&] { SaveCurrentScene(context); }}; };
			const auto togglePlay = [&] { return Row{playing ? ICON_FA_STOP : ICON_FA_PLAY, accent, playing ? "Stop" : "Play", "", [&] { app::TogglePlaySession(context); }}; };
			auto* scripting = context.TryGet<app::scripting::CSharpScriptingSubsystem>();
			const bool csharp = scripting != nullptr && m_projects.HasCurrentProject() && m_projects.CurrentProject().language == app::GameplayLanguage::CSharp;
			const auto reload = [&] { return Row{ICON_FA_CODE, accent, "Reload C# Scripts", shortcuts::kReloadScripts.display, [scripting] { scripting->RequestReload(); }}; };
			const auto window = [&](DebugPanel& panel)
			{
				return Row{PanelIcon(panel.GetName()), muted, std::string(PanelLabel(panel.GetName())), panel.IsVisible() ? "Open" : "Window", [this, &panel]
				{
					panel.SetVisible(true);
					m_pendingFocusWindow = panel.GetName();
					RememberWindow(panel.GetName());
				}};
			};
			const std::string current = CurrentLayout();
			const auto layouts = [&](std::size_t most)
			{
				std::vector<Row> rows;
				for (const WorkflowLayoutDef& layout: kWorkflowLayouts)
				{
					rows.push_back({layout.icon, muted, layout.name, current == layout.name ? "Current" : "Layout", [this, &layout] { ApplyWorkflowLayout(layout); }});
				}
				for (const LayoutPreset& preset: m_layoutPresets)
				{
					rows.push_back({ICON_FA_TABLE_CELLS_LARGE, muted, preset.name, current == preset.name ? "Current" : "Layout", [this, preset] { ApplyLayoutPreset(preset); }});
				}
				// The one in use first, so it is always among those shown.
				std::ranges::stable_partition(rows, [](const Row& row) { return row.detail == "Current"; });
				rows.resize(std::min(rows.size(), most));
				return rows;
			};

			std::vector<Section> sections;
			std::string_view query = m_paletteQuery;
			query.remove_prefix(std::min(query.find_first_not_of(' '), query.size()));
			if (query.starts_with('>'))
			{
				query.remove_prefix(1);
				query.remove_prefix(std::min(query.find_first_not_of(' '), query.size()));
				Section windows{"Windows", {}};
				for (const auto& panel: m_panels)
				{
					windows.rows.push_back(window(*panel));
				}
				Filter(windows.rows, query, windows.rows.size());
				sections.push_back(std::move(windows));
			}
			else if (query.empty())
			{
				Section often{"Often used", {}};
				if (editable)
				{
					often.rows.push_back(save());
				}
				often.rows.push_back(togglePlay());
				if (csharp)
				{
					often.rows.push_back(reload());
				}
				often.rows.push_back({ICON_FA_PLUS, accent, "Add Entity", "", [&] { AddToScene(context, "Empty Entity"); }});
				sections.push_back(std::move(often));

				Section recent{"Recent windows", {}};
				for (const std::string& name: m_recentWindows)
				{
					if (DebugPanel* panel = FindPanelByName(name))
					{
						recent.rows.push_back(window(*panel));
					}
				}
				sections.push_back(std::move(recent));
				sections.push_back({"Layouts", layouts(4)});
				for (Row& row: sections.back().rows)
				{
					// The caption above already says what they are.
					row.detail = row.detail == "Current" ? row.detail : "";
				}
			}
			else
			{
				Section actions{"Actions", {}};
				auto& rows = actions.rows;
				if (editable)
				{
					rows.push_back(save());
					rows.push_back({ICON_FA_FLOPPY_DISK, accent, "Save Scene As...", shortcuts::kSaveAs.display, [this] { m_hierarchyPanel->RequestSaveAsPopup(); }});
					if (m_undoStack.UndoDepth() > 0)
					{
						rows.push_back({ICON_FA_ROTATE_LEFT, accent, std::format("Undo {}", m_undoStack.UndoLabel()), "Ctrl+Z", [&] { ApplyHistoryStep(context, false); }});
					}
					if (m_undoStack.RedoDepth() > 0)
					{
						rows.push_back({ICON_FA_ROTATE_RIGHT, accent, std::format("Redo {}", m_undoStack.RedoLabel()), "Ctrl+Y", [&] { ApplyHistoryStep(context, true); }});
					}
				}
				rows.push_back({ICON_FA_FOLDER_OPEN, accent, "Open Scene...", "", [&] { ConfirmDiscard(context, PendingNav::OpenScene); }});
				rows.push_back({ICON_FA_FILE, accent, "New 3D Scene", "", [&] { ConfirmDiscard(context, PendingNav::NewScene3D); }});
				rows.push_back({ICON_FA_FILE, accent, "New 2D Scene", "", [&] { ConfirmDiscard(context, PendingNav::NewScene2D); }});
				rows.push_back(togglePlay());
				if (playing)
				{
					rows.push_back({ICON_FA_PAUSE, accent, "Pause or Resume", shortcuts::kPausePlay.display, [&] { app::TogglePausePlaySession(context); }});
					rows.push_back({ICON_FA_FORWARD_STEP, accent, "Step One Frame", shortcuts::kStepFrame.display, [&] { app::StepPlaySession(context); }});
				}
				if (auto* speed = context.TryGet<app::PlayState>())
				{
					for (const float scale: {0.5f, 1.0f, 2.0f})
					{
						rows.push_back({ICON_FA_GAUGE_HIGH, accent, std::format("Play Speed {}x", scale), "", [speed, scale] { speed->SetTimeScale(scale); }});
					}
				}
				if (csharp)
				{
					rows.push_back(reload());
				}
				for (const AddItem& item: AddItems())
				{
					rows.push_back({item.icon, item.group == AddGroup::Lights ? iw::ToImVec4(colors::Yellow) : accent, "Add " + item.label, GroupName(item.group), [&] { AddToScene(context, item); }});
				}

				World& world = context.Get<World>();
				const auto selectAll = [&](const char* label, auto&& belongs)
				{
					std::vector<Entity> found;
					world.View<NameComponent>().each([&](entt::entity handle, const NameComponent&)
					{
						if (belongs(World::FromEntt(handle)))
						{
							found.push_back(World::FromEntt(handle));
						}
					});
					if (!found.empty())
					{
						const std::string count = std::to_string(found.size());
						rows.push_back({ICON_FA_OBJECT_GROUP, accent, label, count, [this, found = std::move(found)]() mutable { m_selection.Replace(found, found.back()); }});
					}
				};
				selectAll("Select all lights", [&](Entity e) { return world.Has<PointLightComponent>(e) || world.Has<SpotLightComponent>(e); });
				selectAll("Select all cameras", [&](Entity e) { return world.Has<CameraComponent>(e); });
				selectAll("Select all meshes", [&](Entity e) { return world.Has<MeshComponent>(e); });

				for (const auto& panel: m_panels)
				{
					rows.push_back(window(*panel));
				}
				std::ranges::move(layouts(kWorkflowLayouts.size() + m_layoutPresets.size()), std::back_inserter(rows));
				rows.push_back({ICON_FA_KEYBOARD, accent, "Keyboard Shortcuts", shortcuts::kShortcuts.display, [this] { m_openShortcuts = true; }});
				Filter(rows, query, 6);
				sections.push_back(std::move(actions));

				// Names must hold the typed text in one piece: with thousands of them, scattered
				// letters would match nearly everything.
				constexpr std::size_t kMost = 4;
				Section inScene{"In this scene", {}};
				struct Hit
				{
					Entity entity;
					TextMatch match;
				};
				std::vector<Hit> hits;
				world.View<NameComponent>().each([&](entt::entity handle, const NameComponent& name)
				{
					if (const auto match = MatchText(query, name.name); match && match->length > 0)
					{
						hits.push_back({World::FromEntt(handle), *match});
					}
				});
				const std::size_t shown = std::min(hits.size(), kMost);
				std::ranges::partial_sort(hits, hits.begin() + static_cast<std::ptrdiff_t>(shown), [](const Hit& a, const Hit& b)
				{
					return a.match.score != b.match.score ? a.match.score > b.match.score : a.entity.id < b.entity.id;
				});
				for (std::size_t i = 0; i < shown; ++i)
				{
					const Entity entity = hits[i].entity;
					const KindBadge badge = EntityKindBadge(world, entity);
					const bool last = i + 1 == shown && hits.size() > shown;
					inScene.rows.push_back({badge.icon, badge.color, world.Get<NameComponent>(entity).name, last ? std::format("{} more", hits.size() - shown) : std::format("#{}", entity.id), [this, entity]
					{
						m_selection.Select(entity);
						m_hierarchyPanel->SetVisible(true);
					}, hits[i].match});
				}
				sections.push_back(std::move(inScene));

				if (auto* files = static_cast<FileExplorerPanel*>(FindPanelByName("File Explorer")))
				{
					Section inFiles{"Files", {}};
					for (FileExplorerPanel::FoundFile& file: files->FindFiles(context, query, kMost))
					{
						inFiles.rows.push_back({file.icon, file.tint, file.name, file.folder, [this, &context, files, path = file.path]
						{
							files->Reveal(context, path);
							m_pendingFocusWindow = files->GetName();
						}, file.match});
					}
					sections.push_back(std::move(inFiles));
				}

				// Actions found only by scattered letters give way to something that really has the name.
				auto& found = sections.front().rows;
				if (!found.empty() && found.front().match.length == 0 && std::ranges::any_of(sections | std::views::drop(1), [](const Section& section) { return !section.rows.empty(); }))
				{
					found.clear();
				}
			}

			int count = 0;
			for (const Section& section: sections)
			{
				count += static_cast<int>(section.rows.size());
			}
			bool moved = false;
			if (count > 0)
			{
				const int step = (ImGui::IsKeyPressed(ImGuiKey_DownArrow) ? 1 : 0) - (ImGui::IsKeyPressed(ImGuiKey_UpArrow) ? 1 : 0);
				moved = step != 0;
				m_paletteSelected = (std::min(m_paletteSelected, count - 1) + step + count) % count;
			}

			std::function<void()> run;
			ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, viewport->WorkSize.y * 0.7f));
			if (ImGui::BeginChild("##rows", ImVec2(width, 0.0f), ImGuiChildFlags_AutoResizeY, ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBackground))
			{
				int index = 0;
				for (const Section& section: sections)
				{
					if (section.rows.empty())
					{
						continue;
					}
					ui::MenuCaption(section.caption);
					for (const Row& row: section.rows)
					{
						const bool chosen = index == m_paletteSelected;
						if (DrawRow(row, index, chosen) || (entered && chosen))
						{
							run = row.run;
						}
						if (chosen && moved)
						{
							ImGui::SetScrollHereY();
						}
						// Only a mouse that moves takes the highlight, or the one resting here would fight the arrows.
						if (ImGui::IsItemHovered() && (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f))
						{
							m_paletteSelected = index;
						}
						++index;
					}
				}
				if (count == 0)
				{
					ImGui::SetCursorPos(ImVec2(14.0f, 10.0f));
					ImGui::TextColored(muted, "Nothing matches");
					ImGui::Dummy(ImVec2(0.0f, 10.0f));
				}
			}
			ImGui::EndChild();

			ui::MenuDivider();
			const float size = ImGui::GetFontSize() * 0.9f;
			const ImVec2 foot = ImGui::GetCursorScreenPos();
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const char* windowsOnly = "Type > for windows only";
			chrome::TextSized(drawList, size, ImVec2(foot.x + 14.0f, foot.y + 1.0f), muted, "Up / Down to move     Enter to run");
			chrome::TextSized(drawList, size, ImVec2(foot.x + width - 14.0f - chrome::MeasureSized(size, windowsOnly).x, foot.y + 1.0f), muted, windowsOnly);
			ImGui::Dummy(ImVec2(0.0f, size + 9.0f));

			if (run)
			{
				ImGui::CloseCurrentPopup();
				run();
			}
			else if (ImGui::IsKeyPressed(ImGuiKey_Escape))
			{
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
		}
		ImGui::PopStyleVar(2);
		ImGui::PopStyleColor();
	}

	void DebugLayer::RememberWindow(const std::string_view name)
	{
		constexpr std::size_t kMost = 3;
		std::erase(m_recentWindows, name);
		m_recentWindows.insert(m_recentWindows.begin(), std::string(name));
		m_recentWindows.resize(std::min(m_recentWindows.size(), kMost));
	}
} // namespace aether::editor
