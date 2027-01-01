#include "layers/DebugLayer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

#include "Icons.hpp"
#include "PlaySession.hpp"
#include "PlayState.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/EditorShortcuts.hpp"
#include "debug/HierarchyPanel.hpp"
#include "debug/LayoutPins.hpp"
#include "debug/ViewportPanel.hpp"
#include "debug/ViewportWidgets.hpp"
#include "debug/WorkflowLayouts.hpp"
#include "editor/Notifications.hpp"
#include "platform/Input.hpp"
#include "platform/Window.hpp"
#include "project/ProjectStartupScene.hpp"
#include "scene/SceneSerializer.hpp"
#include "scene/SceneSubsystem.hpp"
#include "scene/SceneWorkflow.hpp"
#include "scene/World.hpp"

// The top bar between the logo and the window buttons: the menus, the layouts as tabs, the scene
// and Play at the centre, search and publish.
namespace aether::editor
{
	namespace ui = viewportui;

	namespace
	{
		constexpr const char* kPinnedLayoutsKey = "editor.pinned_layouts";
		constexpr std::array<float, 6> kPlaySpeeds{0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f};
		constexpr float kCaretWidth = 26.0f;

		float TextWidth(const std::string& text)
		{
			return ImGui::CalcTextSize(text.c_str()).x;
		}

		// Centred on a point, however wide the glyph is.
		void Icon(ImDrawList* drawList, const char* icon, const float x, const float y, const ImVec4& color, const float scale = 1.0f)
		{
			const float size = ImGui::GetFontSize() * scale;
			const ImVec2 extent = chrome::MeasureSized(size, icon);
			drawList->AddText(ImGui::GetFont(), size, ImVec2(std::floor(x - extent.x * 0.5f), std::floor(y - size * 0.5f)), ImGui::GetColorU32(color), icon);
		}

		void Text(ImDrawList* drawList, const float x, const float y, const ImVec4& color, const std::string& text)
		{
			drawList->AddText(ImVec2(std::floor(x), std::floor(y - ImGui::GetFontSize() * 0.5f)), ImGui::GetColorU32(color), text.c_str());
		}

		// The editor has one weight of its font; a second pass just beside the first thickens it.
		void BoldText(ImDrawList* drawList, const float x, const float y, const ImVec4& color, const std::string& text)
		{
			Text(drawList, x, y, color, text);
			drawList->AddText(ImVec2(std::floor(x) + 0.6f, std::floor(y - ImGui::GetFontSize() * 0.5f)), ImGui::GetColorU32(color), text.c_str());
		}
	} // namespace

	std::vector<DebugLayer::LayoutTab> DebugLayer::AllLayouts() const
	{
		std::vector<LayoutTab> layouts;
		for (const WorkflowLayoutDef& layout: kWorkflowLayouts)
		{
			layouts.push_back({layout.name, std::string(LayoutTabLabel(layout.name)), layout.icon});
		}
		for (const LayoutPreset& preset: m_layoutPresets)
		{
			layouts.push_back({preset.name, preset.name, ICON_FA_FLOPPY_DISK});
		}
		return layouts;
	}

	void DebugLayer::ApplyLayout(const std::string_view name)
	{
		for (const WorkflowLayoutDef& layout: kWorkflowLayouts)
		{
			if (layout.name == name)
			{
				ApplyWorkflowLayout(layout);
				return;
			}
		}
		if (const auto preset = std::ranges::find(m_layoutPresets, name, &LayoutPreset::name); preset != m_layoutPresets.end())
		{
			ApplyLayoutPreset(*preset);
		}
	}

	void DebugLayer::StartPlay(app::LayerContext& context, std::function<void(app::LayerContext&)> prepare)
	{
		if (app::StartPlaySession(context, std::move(prepare)))
		{
			Notifications::Get().Resolve("play");
			return;
		}
		const auto ready = app::ValidatePlaySessionGameplay(context.services);
		Notifications::Get().Post({
		        .kind = NoticeKind::Error,
		        .title = "Could not start the game",
		        .detail = ready ? std::string("The last script build is still finishing. Try again in a moment.") : ready.error().message,
		        .key = "play",
		        .replaces = true,
		});
	}

	void DebugLayer::TogglePlay(app::LayerContext& context)
	{
		if (!app::StopPlaySession(context))
		{
			StartPlay(context);
		}
	}

	void DebugLayer::DrawPlayMenu(app::LayerContext& context)
	{
		auto& play = context.Get<app::PlayState>();
		const World& world = context.Get<World>();
		const bool idle = !play.IsPlaying() && !play.IsCompiling();
		if (ui::MenuRow(ICON_FA_PLAY, "Play this scene", {.enabled = idle}))
		{
			StartPlay(context);
		}
		const bool canStand = m_viewportPanel->CanStandGameAtView(world);
		if (ui::MenuRow(ICON_FA_VIDEO, "Play from this view", {.enabled = idle && canStand}))
		{
			StartPlay(context, [this](app::LayerContext& now) { m_viewportPanel->StandGameAtView(now); });
		}
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
		{
			ImGui::SetTooltip("%s", canStand ? "Starts with the game's camera where the editor's is now" : "Needs a main camera in the scene");
		}
		if (ui::MenuRow(ICON_FA_CUBE, "Play the startup scene", {.enabled = idle && !m_startupScene.empty(), .shortcut = m_startupScene.c_str()}))
		{
			StartPlay(context, [scene = m_startupScene](app::LayerContext& now)
			{
				auto& scenes = now.Get<SceneSubsystem>();
				if (scene == scenes.GetCurrentScene())
				{
					return;
				}
				if (app::scene::SwitchScene(scene, now.Get<World>(), app::scene::MakeApplySceneDeps(now.services), app::scene::OnLoadFailure::KeepCurrent))
				{
					scenes.SetCurrentScene(scene);
					return;
				}
				app::StopPlaySession(now);
				Notifications::Get().Post({.kind = NoticeKind::Error, .title = "Could not open " + scene, .detail = "It is this project's startup scene. The file is missing or cannot be read."});
			});
		}
		ui::MenuDivider();
		ui::MenuCaption("When Play starts");
		if (ui::MenuRow("", "Stay in this layout", {.checked = !m_viewportPanel->FillsOnPlay(), .keepOpen = true}))
		{
			m_viewportPanel->SetFillOnPlay(false);
		}
		if (ui::MenuRow("", "Fill the viewport", {.checked = m_viewportPanel->FillsOnPlay(), .keepOpen = true}))
		{
			m_viewportPanel->SetFillOnPlay(true);
		}
		ui::MenuDivider();
		ui::SubMenu(ICON_FA_GAUGE_HIGH, "Game speed", std::format("{:g}x", play.TimeScale()).c_str(), [&]
		{
			for (const float speed: kPlaySpeeds)
			{
				if (ui::MenuRow("", std::format("{:g}x", speed).c_str(), {.checked = std::abs(play.TimeScale() - speed) < 0.001f}))
				{
					play.SetTimeScale(speed);
				}
			}
		}, 150.0f);
	}

	void DebugLayer::DrawSceneMenu(app::LayerContext& context)
	{
		constexpr std::size_t kMostScenes = 12;
		const auto& play = context.Get<app::PlayState>();
		const bool editable = !play.IsPlaying() && !play.IsCompiling();
		const std::string current = context.Get<SceneSubsystem>().GetCurrentScene();
		if (ui::MenuRow(ICON_FA_FLOPPY_DISK, current.empty() ? "Save" : ("Save " + current).c_str(), {.enabled = editable, .shortcut = shortcuts::kSave.display}))
		{
			SaveCurrentScene(context);
		}
		if (ui::MenuRow(ICON_FA_COPY, "Save as...", {.enabled = editable, .shortcut = shortcuts::kSaveAs.display}))
		{
			m_hierarchyPanel->RequestSaveAsPopup();
		}
		if (ui::MenuRow(ICON_FA_ROTATE_LEFT, "Discard changes", {.enabled = editable && !current.empty() && HasUnsavedWork(context)}))
		{
			ConfirmDiscard(context, PendingNav::RevertScene);
		}
		ui::MenuDivider();
		ui::MenuCaption(("Scenes in " + m_projects.CurrentProject().name).c_str());
		for (std::size_t i = 0; i < std::min(m_sceneFiles.size(), kMostScenes); ++i)
		{
			const std::string& scene = m_sceneFiles[i];
			if (ui::MenuRow(ICON_FA_CUBE, scene.c_str(), {.checked = scene == current, .enabled = editable, .filled = false}) && scene != current)
			{
				m_pendingSceneName = scene;
				ConfirmDiscard(context, PendingNav::OpenNamedScene);
			}
		}
		if (m_sceneFiles.size() > kMostScenes && ui::MenuRow("", std::format("All {} scenes...", m_sceneFiles.size()).c_str(), {.enabled = editable}))
		{
			ConfirmDiscard(context, PendingNav::OpenScene);
		}
		ui::MenuDivider();
		if (ui::MenuRow(ICON_FA_PLUS, "New 3D scene", {.enabled = editable}))
		{
			ConfirmDiscard(context, PendingNav::NewScene3D);
		}
		if (ui::MenuRow(ICON_FA_PLUS, "New 2D scene", {.enabled = editable}))
		{
			ConfirmDiscard(context, PendingNav::NewScene2D);
		}
	}

	void DebugLayer::DrawLayoutMenu()
	{
		if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsMouseReleased(ImGuiMouseButton_Left))
		{
			m_layoutDragged = false;
		}
		const std::string current = CurrentLayout();
		const std::vector<LayoutTab> layouts = AllLayouts();
		std::vector<std::string> pins = m_pinnedLayouts;

		// The right end of a row pins it or takes it off the bar; the rest of it switches to it.
		const auto row = [&](const LayoutTab& layout, const bool pinned, const std::string& key)
		{
			const float height = ImGui::GetFontSize() + 10.0f;
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const float right = pos.x + ImGui::GetContentRegionAvail().x;
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			const bool over = mouse.y >= pos.y && mouse.y < pos.y + height && mouse.x < right;
			const bool onPin = over && mouse.x >= right - 64.0f;
			const bool isCurrent = layout.name == current;
			ImGui::PushID(layout.name.c_str());
			const std::string hint = !pinned ? std::string("Pin") : onPin ? std::string("Unpin") : key;
			if (ui::MenuRow(layout.icon, layout.label.c_str(), {.keepOpen = onPin || m_layoutDragged, .shortcut = hint.c_str()}) && !m_layoutDragged)
			{
				if (!onPin)
				{
					ApplyLayout(layout.name);
				}
				else if (pinned)
				{
					std::erase(pins, layout.name);
				}
				else
				{
					pins.push_back(layout.name);
				}
			}
			if (isCurrent)
			{
				ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(pos.x, pos.y + 3.0f), ImVec2(pos.x + 3.0f, pos.y + height - 3.0f), chrome::U32(chrome::kAccent));
			}
			if (onPin)
			{
				ImGui::SetItemTooltip("%s", pinned ? "Take its tab off the bar" : "Give it a tab on the bar");
			}
			else if (const auto def = std::ranges::find_if(kWorkflowLayouts, [&](const WorkflowLayoutDef& each) { return layout.name == each.name; }); def != kWorkflowLayouts.end())
			{
				ImGui::SetItemTooltip("%s\n%s", def->name, def->tooltip);
			}
			ImGui::PopID();
		};

		ui::MenuCaption(m_pinnedLayouts.size() > 1 ? "On the bar, drag to reorder" : "On the bar");
		for (std::size_t i = 0; i < m_pinnedLayouts.size(); ++i)
		{
			const auto layout = std::ranges::find(layouts, m_pinnedLayouts[i], &LayoutTab::name);
			if (layout == layouts.end())
			{
				continue;
			}
			row(*layout, true, i < 9 ? std::format("Ctrl+{}", i + 1) : std::string());
			const float drag = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f).y;
			const std::size_t to = drag < 0.0f ? i - 1 : i + 1;
			if (ImGui::IsItemActive() && !ImGui::IsItemHovered() && drag != 0.0f && to < pins.size() && pins == m_pinnedLayouts)
			{
				std::swap(pins[i], pins[to]);
				m_layoutDragged = true;
				ImGui::ResetMouseDragDelta();
			}
		}
		ui::MenuDivider();
		for (const LayoutTab& layout: layouts)
		{
			if (!std::ranges::contains(m_pinnedLayouts, layout.name))
			{
				row(layout, false, {});
			}
		}
		ui::MenuDivider();
		if (ui::MenuRow(ICON_FA_FLOPPY_DISK, "Save this layout..."))
		{
			m_openSavePresetPopup = true;
		}
		if (pins != m_pinnedLayouts)
		{
			m_pinnedLayouts = std::move(pins);
			m_debugConfig.Set(kPinnedLayoutsKey, std::string_view(JoinLayoutPins(m_pinnedLayouts)));
		}
	}

	void DebugLayer::DrawLayoutTabs(app::LayerContext& context, const std::vector<LayoutTab>& tabs, const bool icons, TitleBarLayout& regions)
	{
		const ImVec2 bar = ImGui::GetWindowPos();
		const float height = regions.height - 1.0f;
		const float middle = bar.y + height * 0.5f;
		const std::string current = CurrentLayout();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		float x = ImGui::GetCursorScreenPos().x;
		const float start = x;
		for (std::size_t i = 0; i < tabs.size(); ++i)
		{
			const LayoutTab& tab = tabs[i];
			const float width = icons ? 34.0f : 46.0f + TextWidth(tab.label);
			const bool chosen = tab.name == current;
			ImGui::SetCursorScreenPos(ImVec2(x, bar.y));
			if (ImGui::InvisibleButton(tab.name.c_str(), ImVec2(width, height)))
			{
				ApplyLayout(tab.name);
			}
			const bool hovered = ImGui::IsItemHovered();
			if (i < 9 && i < m_pinnedLayouts.size() && tab.name == m_pinnedLayouts[i])
			{
				ImGui::SetItemTooltip("%s layout (Ctrl+%d)", tab.name.c_str(), static_cast<int>(i) + 1);
			}
			else
			{
				ImGui::SetItemTooltip("%s layout", tab.name.c_str());
			}
			if (hovered)
			{
				drawList->AddRectFilled(ImVec2(x, bar.y), ImVec2(x + width, bar.y + height), chrome::U32(chrome::kHoverBg));
			}
			if (chosen)
			{
				drawList->AddRectFilled(ImVec2(x, bar.y + height - 2.0f), ImVec2(x + width, bar.y + height), chrome::U32(chrome::kAccent));
			}
			Icon(drawList, tab.icon, x + (icons ? width * 0.5f : 20.0f), middle, chosen ? chrome::kAccent : hovered ? chrome::kText : chrome::kMuted, 0.9f);
			if (!icons)
			{
				Text(drawList, x + 34.0f, middle, chosen || hovered ? chrome::kText : chrome::kMuted, tab.label);
			}
			x += width;
		}

		ImGui::SetCursorScreenPos(ImVec2(x, bar.y));
		const bool pressed = ImGui::InvisibleButton("Layouts", ImVec2(kCaretWidth, height));
		if (ImGui::IsItemHovered())
		{
			drawList->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), chrome::U32(chrome::kHoverBg));
		}
		Icon(drawList, ICON_FA_CARET_DOWN, x + kCaretWidth * 0.5f, middle, chrome::kMuted, 0.75f);
		ImGui::SetItemTooltip("All layouts");
		const bool open = ui::BeginMenu("LayoutMenu", pressed, 420.0f);
		if (open)
		{
			DrawLayoutMenu();
		}
		ui::EndMenu(open);
		regions.controls.push_back({start - bar.x, 0.0f, x + kCaretWidth - bar.x, regions.height});

		const ImGuiIO& io = ImGui::GetIO();
		if (io.KeyCtrl && !io.KeyShift && !io.KeyAlt && !io.WantTextInput && !context.Get<app::PlayState>().IsPlaying() && !context.Get<Input>().IsEditorModalInputBlocked())
		{
			for (std::size_t i = 0; i < std::min<std::size_t>(m_pinnedLayouts.size(), 9); ++i)
			{
				if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(shortcuts::kLayoutTab.key + static_cast<int>(i)), false))
				{
					ApplyLayout(m_pinnedLayouts[i]);
				}
			}
		}
	}

	void DebugLayer::DrawTitleBarTools(app::LayerContext& context, const float left, const float right, TitleBarLayout& regions)
	{
		if (!m_pinnedLayoutsRead)
		{
			m_pinnedLayoutsRead = true;
			m_pinnedLayouts = ParseLayoutPins(m_debugConfig.GetString(kPinnedLayoutsKey, kDefaultLayoutPins));
		}
		const ImVec2 bar = ImGui::GetWindowPos();
		const float height = regions.height - 1.0f;
		const float middle = bar.y + height * 0.5f;
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const auto takesClicks = [&] { regions.controls.push_back({ImGui::GetItemRectMin().x - bar.x, 0.0f, ImGui::GetItemRectMax().x - bar.x, regions.height}); };

		// ── Play, on the exact centre ──
		auto& play = context.Get<app::PlayState>();
		const bool playing = play.IsPlaying();
		const bool compiling = play.IsCompiling();
		if (m_scriptProblems.Broken() && ImGui::GetTime() >= m_scriptsCheckAgain)
		{
			m_scriptsCheckAgain = ImGui::GetTime() + 0.5;
			m_scriptsEdited = m_scriptProblems.EditedSince();
		}
		// Once the file is saved again it may well compile, so the button goes back to Play.
		const bool broken = !playing && !compiling && m_scriptProblems.Broken() && !m_scriptsEdited;
		const std::size_t errors = m_scriptProblems.All().size();
		const std::string label = playing ? "Stop" : compiling ? "Compiling" : broken ? std::format("{} error{}", errors, errors == 1 ? "" : "s") : "Play";
		const char* icon = playing ? ICON_FA_STOP : compiling ? ICON_FA_GEAR : broken ? ICON_FA_CIRCLE_EXCLAMATION : ICON_FA_PLAY;
		const ImVec4 front = playing ? chrome::kOnAccent : broken ? chrome::kError : chrome::kAccentHi;
		const ImVec4 quiet = playing ? chrome::kOnAccent : chrome::kFaint;
		const std::string speed = std::abs(play.TimeScale() - 1.0f) > 0.001f ? std::format("{:g}x", play.TimeScale()) : std::string();

		const float chipHeight = regions.height - 12.0f;
		const float chipTop = bar.y + std::floor((height - chipHeight) * 0.5f);
		constexpr float kSmall = 32.0f;
		const float mainWidth = std::floor(43.0f + TextWidth(label));
		const float moreWidth = 24.0f + (speed.empty() ? 0.0f : TextWidth(speed) + 6.0f);
		const float playWidth = mainWidth + kSmall * 2.0f + moreWidth;
		const float playX = std::floor(bar.x + (ImGui::GetWindowWidth() - playWidth) * 0.5f);
		{
			const ImVec2 min(playX, chipTop);
			const ImVec2 max(playX + playWidth, chipTop + chipHeight);
			constexpr float kRound = 5.0f;
			drawList->AddRectFilled(min, max, chrome::U32(playing ? chrome::kAccent : chrome::WithAlpha(broken ? chrome::kError : chrome::kAccent, broken ? 0.14f : 0.16f)), kRound);
			float x = min.x;
			const auto segment = [&](const char* id, const float width, const bool enabled, const ImDrawFlags corners)
			{
				ImGui::SetCursorScreenPos(ImVec2(x, chipTop));
				ImGui::BeginDisabled(!enabled);
				const bool pressed = ImGui::InvisibleButton(id, ImVec2(width, chipHeight));
				ImGui::EndDisabled();
				if (ImGui::IsItemHovered())
				{
					drawList->AddRectFilled(ImVec2(x, min.y), ImVec2(x + width, max.y), playing ? IM_COL32(0, 0, 0, 30) : chrome::U32(chrome::WithAlpha(broken ? chrome::kError : chrome::kAccent, 0.16f)), kRound, corners);
				}
				x += width;
				return pressed;
			};
			const auto divider = [&] { drawList->AddLine(ImVec2(x, middle - 8.0f), ImVec2(x, middle + 8.0f), playing ? IM_COL32(18, 15, 11, 77) : chrome::U32(chrome::WithAlpha(broken ? chrome::kError : chrome::kAccent, 0.25f))); };

			if (segment(label.c_str(), mainWidth, true, ImDrawFlags_RoundCornersLeft))
			{
				if (!broken)
				{
					TogglePlay(context);
				}
				else if (Notifications::Get().Find(kScriptNotice) != nullptr)
				{
					Notifications::Get().Raise(kScriptNotice, ImGui::GetTime());
				}
				else
				{
					ShowScriptErrors();
				}
			}
			ImGui::SetItemTooltip("%s", playing ? "Stop, and put the scene back as it was" : compiling ? "Building scripts. Click to cancel" : broken ? "The scripts do not compile. Click to see why" : "Run the game");
			if (compiling)
			{
				// No telling how long the compiler takes, so the line only says that it is at it.
				const float sweep = static_cast<float>(std::fmod(ImGui::GetTime() * 0.8, 1.0)) * mainWidth * 1.5f;
				drawList->PushClipRect(ImVec2(min.x + 2.0f, min.y), ImVec2(min.x + mainWidth, max.y), true);
				drawList->AddRectFilled(ImVec2(min.x + sweep - mainWidth * 0.5f, max.y - 2.0f), ImVec2(min.x + sweep, max.y), chrome::U32(chrome::kAccentHi));
				drawList->PopClipRect();
			}
			Icon(drawList, icon, min.x + 17.0f, middle, front);
			(compiling ? Text : BoldText)(drawList, min.x + 31.0f, middle, front, label);

			divider();
			const bool paused = play.IsPaused();
			const float pauseX = x;
			if (paused)
			{
				drawList->AddRectFilled(ImVec2(pauseX, min.y), ImVec2(pauseX + kSmall, max.y), IM_COL32(0, 0, 0, 46));
			}
			if (segment("Pause", kSmall, playing, ImDrawFlags_RoundCornersNone))
			{
				app::TogglePausePlaySession(context);
			}
			ImGui::SetItemTooltip("%s (%s)", paused ? "Resume" : "Pause", shortcuts::kPausePlay.display);
			Icon(drawList, paused ? ICON_FA_PLAY : ICON_FA_PAUSE, pauseX + kSmall * 0.5f, middle, quiet, 0.9f);
			if (segment("Step", kSmall, playing, ImDrawFlags_RoundCornersNone))
			{
				app::StepPlaySession(context);
			}
			ImGui::SetItemTooltip("Advance one frame (%s)", shortcuts::kStepFrame.display);
			Icon(drawList, ICON_FA_FORWARD_STEP, pauseX + kSmall * 1.5f, middle, quiet, 0.9f);
			divider();

			const float moreX = x;
			const bool more = segment("Play options", moreWidth, true, ImDrawFlags_RoundCornersRight);
			ImGui::SetItemTooltip("Ways to play");
			if (!speed.empty())
			{
				Text(drawList, moreX + 8.0f, middle, front, speed);
			}
			Icon(drawList, ICON_FA_CARET_DOWN, max.x - 12.0f, middle, playing ? chrome::kOnAccent : chrome::kMuted, 0.75f);
			if (more)
			{
				m_startupScene = app::ReadProjectStartupScene(m_projects.CurrentProject().projectFile);
			}
			const bool open = ui::BeginMenu("PlayMenu", more, 380.0f);
			if (open)
			{
				DrawPlayMenu(context);
			}
			ui::EndMenu(open);
			regions.controls.push_back({min.x - bar.x, 0.0f, max.x - bar.x, regions.height});
		}

		// ── The scene it runs, hanging off its left ──
		const auto* scenes = context.TryGet<SceneSubsystem>();
		const std::string scene = scenes != nullptr && !scenes->GetCurrentScene().empty() ? scenes->GetCurrentScene() : std::string("Untitled");
		const bool unsaved = HasUnsavedWork(context);
		const float nameWidth = std::ceil(std::min(TextWidth(scene), 180.0f));
		const float sceneWidth = 32.0f + nameWidth + (unsaved ? 14.0f : 0.0f) + 28.0f;
		const float sceneX = playX - 8.0f - sceneWidth;
		{
			ImGui::SetCursorScreenPos(ImVec2(sceneX, chipTop));
			const bool pressed = ImGui::InvisibleButton("Scene", ImVec2(sceneWidth, chipHeight));
			takesClicks();
			const ImVec2 min = ImGui::GetItemRectMin();
			const ImVec2 max = ImGui::GetItemRectMax();
			if (ImGui::IsItemHovered() || ImGui::IsPopupOpen("SceneMenu"))
			{
				drawList->AddRectFilled(min, max, chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.16f)), 5.0f);
			}
			ImGui::SetItemTooltip("%s%s", scene.c_str(), unsaved ? "\nHas changes that are not saved" : "");
			Icon(drawList, ICON_FA_CUBE, min.x + 17.0f, middle, chrome::kMuted, 0.95f);
			const ImVec2 name(min.x + 32.0f, std::floor(middle - ImGui::GetFontSize() * 0.5f));
			ImGui::RenderTextEllipsis(drawList, name, ImVec2(name.x + nameWidth + 1.0f, max.y), name.x + nameWidth + 1.0f, scene.c_str(), nullptr, nullptr);
			if (unsaved)
			{
				drawList->AddCircleFilled(ImVec2(name.x + nameWidth + 10.5f, middle + 0.5f), 3.5f, chrome::U32(chrome::kAccent));
			}
			Icon(drawList, ICON_FA_CARET_DOWN, max.x - 15.0f, middle, chrome::kMuted, 0.75f);
			if (pressed)
			{
				m_sceneFiles = app::scene::ListSceneFiles();
			}
			const bool open = ui::BeginMenu("SceneMenu", pressed, 380.0f);
			if (open)
			{
				DrawSceneMenu(context);
			}
			ui::EndMenu(open);
		}

		// ── Menus and layouts, folding as the room runs out ──
		const std::vector<LayoutTab> layouts = AllLayouts();
		std::vector<LayoutTab> tabs;
		const auto add = [&](const std::string& name)
		{
			if (const auto layout = std::ranges::find(layouts, name, &LayoutTab::name); layout != layouts.end())
			{
				tabs.push_back(*layout);
			}
		};
		std::ranges::for_each(m_pinnedLayouts, add);
		// The one in use has a tab even when it is not pinned, or the bar would show none of them as on.
		if (const std::string current = CurrentLayout(); !std::ranges::contains(m_pinnedLayouts, current))
		{
			add(current);
		}
		constexpr float kSeparator = 25.0f;
		float menusWidth = 0.0f;
		for (const char* name: {"File", "Edit", "Window", "View", "Project", "Help"})
		{
			menusWidth += ImGui::CalcTextSize(name).x + ImGui::GetStyle().ItemSpacing.x * 2.0f;
		}
		float tabsWidth = kCaretWidth;
		for (const LayoutTab& tab: tabs)
		{
			tabsWidth += 46.0f + TextWidth(tab.label);
		}
		const float iconsWidth = kCaretWidth + 34.0f * static_cast<float>(tabs.size());
		const float foldedWidth = ImGui::CalcTextSize("Menu").x + 38.0f;
		const float leftRoom = sceneX - left - 16.0f;
		const bool tabsFit = menusWidth + kSeparator + tabsWidth <= leftRoom;
		const bool menusFit = tabsFit || menusWidth + kSeparator + iconsWidth <= leftRoom;
		float x = left;
		if (menusFit)
		{
			ImGui::SetCursorScreenPos(ImVec2(left, bar.y));
			// A menu bar puts each item on the line of the one before, which was the Play group.
			ImGui::GetCurrentWindow()->DC.IsSameLine = false;
			DrawTitleBarMenus(context, false);
			x = ImGui::GetCursorScreenPos().x;
			regions.controls.push_back({left - bar.x, 0.0f, x - bar.x, regions.height});
		}
		else
		{
			ImGui::SetCursorScreenPos(ImVec2(left, chipTop));
			const bool pressed = ImGui::InvisibleButton("Menu", ImVec2(foldedWidth, chipHeight));
			takesClicks();
			if (ImGui::IsItemHovered() || ImGui::IsPopupOpen("FoldedMenu"))
			{
				drawList->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.16f)), 5.0f);
			}
			Icon(drawList, ICON_FA_LIST_UL, left + 16.0f, middle, chrome::kText, 0.9f);
			Text(drawList, left + 30.0f, middle, chrome::kText, "Menu");
			const bool open = ui::BeginMenu("FoldedMenu", pressed, 200.0f);
			if (open)
			{
				DrawTitleBarMenus(context, true);
			}
			ui::EndMenu(open);
			x = left + foldedWidth;
		}
		drawList->AddLine(ImVec2(x + 12.0f, middle - 9.0f), ImVec2(x + 12.0f, middle + 9.0f), chrome::U32(chrome::kStroke));
		x += kSeparator;
		if (!menusFit && foldedWidth + kSeparator + iconsWidth > leftRoom)
		{
			tabs.clear();
		}
		ImGui::SetCursorScreenPos(ImVec2(x, bar.y));
		DrawLayoutTabs(context, tabs, !tabsFit, regions);

		// ── Search and publish ──
		const float boxHeight = regions.height - 14.0f;
		const float boxTop = bar.y + std::floor((height - boxHeight) * 0.5f);
		constexpr float kSearch = 300.0f;
		// Some bare bar is left on this side, to drag the window by.
		constexpr float kBare = 60.0f;
		const float rightRoom = right - playX - playWidth - kBare;
		const float publishWidth = ImGui::CalcTextSize("Publish").x + 40.0f;
		float end = right;
		if (rightRoom >= kSearch + 8.0f + publishWidth)
		{
			end -= publishWidth;
			ImGui::SetCursorScreenPos(ImVec2(end, boxTop));
			if (ImGui::InvisibleButton("Publish", ImVec2(publishWidth, boxHeight)))
			{
				ShowPanel("Build");
			}
			takesClicks();
			const bool hovered = ImGui::IsItemHovered();
			ImGui::SetItemTooltip("Open the Build window");
			if (hovered)
			{
				drawList->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.14f)), 4.0f);
			}
			drawList->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), chrome::U32(hovered ? chrome::WithAlpha(chrome::kAccent, 0.7f) : chrome::kStroke), 4.0f);
			Icon(drawList, ICON_FA_ARROW_RIGHT, end + 16.0f, middle, chrome::kMuted, 0.9f);
			Text(drawList, end + 29.0f, middle, chrome::kText, "Publish");
			end -= 8.0f;
		}
		const bool box = rightRoom >= kSearch + kBare;
		const float searchWidth = box ? kSearch : 30.0f;
		const ImVec2 min(end - searchWidth, boxTop);
		const ImVec2 max(end, boxTop + boxHeight);
		ImGui::SetCursorScreenPos(min);
		if (ImGui::InvisibleButton("Search", ImVec2(searchWidth, boxHeight)))
		{
			m_openCommandPalette = true;
		}
		takesClicks();
		const bool hovered = ImGui::IsItemHovered();
		ImGui::SetItemTooltip("Search actions, entities and files (%s)", shortcuts::kCommandPalette.display);
		if (box)
		{
			drawList->AddRectFilled(min, max, chrome::U32(chrome::kBg), 4.0f);
			drawList->AddRect(min, max, chrome::U32(hovered ? chrome::WithAlpha(chrome::kAccent, 0.7f) : chrome::kStroke), 4.0f);
			Text(drawList, min.x + 30.0f, middle, hovered ? chrome::kText : chrome::kMuted, "Search");
			const char* key = shortcuts::kCommandPalette.display;
			const float size = ImGui::GetFontSize() * 0.86f;
			chrome::TextSized(drawList, size, ImVec2(max.x - 9.0f - chrome::MeasureSized(size, key).x, std::floor(middle - size * 0.5f)), chrome::kFaint, key);
		}
		else if (hovered)
		{
			drawList->AddRectFilled(min, max, chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.16f)), 4.0f);
		}
		Icon(drawList, ICON_FA_MAGNIFYING_GLASS, min.x + (box ? 16.0f : searchWidth * 0.5f), middle, hovered ? chrome::kText : chrome::kMuted, box ? 0.85f : 1.0f);
	}
} // namespace aether::editor
