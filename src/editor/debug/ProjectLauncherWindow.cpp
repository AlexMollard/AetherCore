#include "debug/ProjectLauncherWindow.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>

#include "Color.hpp"
#include "Icons.hpp"
#include "assets/AssetManager.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/ViewportWidgets.hpp"
#include "imgui/ImguiSubsystem.hpp"
#include "project/ProjectPaths.hpp"
#include "utils/Logger.hpp"
#include "utils/ServiceContainer.hpp"
#include "utils/TextIni.hpp"

namespace aether::app
{
	namespace
	{
		using namespace aether::editor::chrome;

		const ImVec4 kBgTop = kBg;
		const ImVec4 kBgBottom = kPanel;

		constexpr float kBaseFontPx = 15.0f;

		struct Px
		{
			float scale = 1.0f;

			[[nodiscard]] float operator()(const float v) const
			{
				return v * scale;
			}

			[[nodiscard]] ImVec2 operator()(const float x, const float y) const
			{
				return ImVec2(x * scale, y * scale);
			}
		};

		[[nodiscard]] Px MakeScale()
		{
			return Px{ImGui::GetFontSize() / kBaseFontPx};
		}

		// Keep design geometry beside the painter that owns it. Px is the only shared
		// layout primitive: it converts the readable design values below to UI scale.

		[[nodiscard]] ImU32 ToU32(const ImVec4& color)
		{
			return U32(color);
		}

		[[nodiscard]] ImVec2 Add(const ImVec2& a, const ImVec2& b)
		{
			return ImVec2(a.x + b.x, a.y + b.y);
		}

		[[nodiscard]] ImVec2 Sub(const ImVec2& a, const ImVec2& b)
		{
			return ImVec2(a.x - b.x, a.y - b.y);
		}

		[[nodiscard]] std::string DisplayPath(const std::filesystem::path& path)
		{
			return project::DisplayPath(path);
		}

		// Trim a path from the LEFT, keeping the end.
		//
		// Clipping it from the right - which is what a clip rect does - removes exactly the
		// part that identifies the project. Four cards reading "C:\Users\alex.mollard\AppData\
		// Local" tell you nothing about which is which, while "...\scratchpad\SeedCheck2D"
		// tells you everything. The front of a path is the part every project shares.
		[[nodiscard]] std::string ElideLeft(const std::string& text, const float maxWidth, const float fontSize)
		{
			if (text.empty() || maxWidth <= 0.0f || MeasureSized(fontSize, text.c_str()).x <= maxWidth)
			{
				return text;
			}

			constexpr std::string_view kLead = "...";
			// Longest suffix that still fits behind the ellipsis. Linear from the end is fine:
			// paths are short and this runs once per visible card.
			for (std::size_t drop = 1; drop < text.size(); ++drop)
			{
				std::string candidate = std::string(kLead) + text.substr(drop);
				if (MeasureSized(fontSize, candidate.c_str()).x <= maxWidth)
				{
					return candidate;
				}
			}
			return std::string(kLead);
		}

		template<std::size_t N>
		void CopyToBuffer(std::array<char, N>& buffer, const std::filesystem::path& path)
		{
			std::snprintf(buffer.data(), buffer.size(), "%s", DisplayPath(path).c_str());
		}

		void SectionLabel(ImDrawList* drawList, const ImVec2 pos, const std::string& label, const std::size_t count, const Px& dp)
		{
			drawList->AddRectFilled(pos, Add(pos, dp(3.0f, 14.0f)), ToU32(kAccent));
			TextSized(drawList, dp(15.0f), Add(pos, dp(12.0f, -1.0f)), kText, label.c_str());
			const float end = dp(12.0f) + MeasureSized(dp(15.0f), label.c_str()).x;
			TextSized(drawList, dp(15.0f), Add(pos, ImVec2(end + dp(10.0f), dp(-1.0f))), kMuted, std::to_string(count).c_str());
		}

		enum class CardAction
		{
			None,
			Open,
			Remove,
			Reveal,
			Relocate,
		};

		struct ProjectCard
		{
			const EditorProjectContext* project = nullptr;
			ProjectPreview preview;
			std::string caption;
			bool recent = false;
			bool current = false;
		};

		CardAction DrawProjectCard(const ProjectCard& card, const ImVec2& start, const ImVec2& size, const ProjectLauncherWindowActions& actions, const bool launching, const Px& dp)
		{
			namespace ui = aether::editor::viewportui;
			const std::string path = DisplayPath(card.project->root);
			const ImVec2 end = Add(start, size);
			ImGui::PushID(path.c_str());
			ImGui::SetCursorScreenPos(start);
			// Pressing anywhere on the card opens it; the folder button sits on top.
			ImGui::SetNextItemAllowOverlap();
			CardAction action = ImGui::InvisibleButton("##projectCard", size) ? CardAction::Open : CardAction::None;
			const bool focused = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
			ImGui::SetItemTooltip("%s", path.c_str());
			const bool menu = ui::BeginContextMenu("##cardMenu");
			if (menu)
			{
				if (ui::MenuRow(ICON_FA_PLAY, "Open"))
				{
					action = CardAction::Open;
				}
				if (actions.revealProjectFolder && ui::MenuRow(ICON_FA_FOLDER_OPEN, "Open its folder"))
				{
					action = CardAction::Reveal;
				}
				if (card.recent && actions.removeRecent && ui::MenuRow(ICON_FA_XMARK, "Remove from recent"))
				{
					action = CardAction::Remove;
				}
			}
			ui::EndMenu(menu);

			const bool lit = !launching && (focused || menu || (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(start, end)));
			float* lift = ImGui::GetStateStorage()->GetFloatRef(ImGui::GetID("##lift"), 0.0f);
			*lift += ((lit ? 1.0f : 0.0f) - *lift) * std::min(1.0f, ImGui::GetIO().DeltaTime * 14.0f);

			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const float corner = dp(3.0f);
			const ImVec2 thumbMin = Add(start, dp(1.0f, 1.0f));
			const ImVec2 thumbMax(end.x - dp(1.0f), start.y + std::floor(size.x * 9.0f / 16.0f));
			drawList->AddRectFilled(start, end, ToU32(kPanel), corner);
			if (card.preview.textureId != 0)
			{
				// Cropped to fill: pictures are saved at whatever shape the viewport had.
				const float shape = (thumbMax.x - thumbMin.x) / (thumbMax.y - thumbMin.y) / card.preview.aspect;
				const float scale = 0.5f - 0.015f * *lift;
				const ImVec2 half(scale * std::min(1.0f, shape), scale * std::min(1.0f, 1.0f / shape));
				drawList->AddImageRounded(ImTextureRef(static_cast<ImTextureID>(card.preview.textureId)), thumbMin, thumbMax, ImVec2(0.5f - half.x, 0.5f - half.y), ImVec2(0.5f + half.x, 0.5f + half.y), IM_COL32_WHITE, corner, ImDrawFlags_RoundCornersTop);
			}
			else
			{
				drawList->AddRectFilled(thumbMin, thumbMax, ToU32(kBg), corner, ImDrawFlags_RoundCornersTop);
				const ImVec2 icon = MeasureSized(dp(34.0f), ICON_FA_CUBE);
				TextSized(drawList, dp(34.0f), ImVec2((thumbMin.x + thumbMax.x - icon.x) * 0.5f, (thumbMin.y + thumbMax.y - icon.y) * 0.5f), WithAlpha(kAccent, 0.5f), ICON_FA_CUBE);
			}
			drawList->AddRect(start, end, ToU32(kStroke), corner, 0, dp(1.0f));
			drawList->AddRect(start, end, ToU32(WithAlpha(kAccent, card.current ? 1.0f : *lift)), corner, 0, dp(1.5f));

			ImGui::PushClipRect(ImVec2(start.x, thumbMax.y), Sub(end, dp(12.0f, 0.0f)), true);
			TextSized(drawList, dp(16.0f), ImVec2(start.x + dp(14.0f), thumbMax.y + dp(13.0f)), kText, card.project->name.c_str());
			TextSized(drawList, dp(13.0f), ImVec2(start.x + dp(14.0f), thumbMax.y + dp(38.0f)), kMuted, card.caption.c_str());
			ImGui::PopClipRect();

			if (lit)
			{
				const float height = dp(30.0f);
				const char* label = ICON_FA_PLAY "  Open";
				const ImVec2 text = MeasureSized(dp(14.0f), label);
				const ImVec2 open(thumbMin.x + dp(12.0f), thumbMax.y - height - dp(12.0f));
				const float openWidth = text.x + dp(24.0f);
				drawList->AddRectFilled(open, Add(open, ImVec2(openWidth, height)), ToU32(kAccent), dp(2.0f));
				TextSized(drawList, dp(14.0f), Add(open, ImVec2(dp(12.0f), (height - text.y) * 0.5f)), kOnAccent, label);
				if (actions.revealProjectFolder)
				{
					const ImVec2 folder(open.x + openWidth + dp(6.0f), open.y);
					const ImVec2 folderSize(height * 1.15f, height);
					ImGui::SetCursorScreenPos(folder);
					if (ImGui::InvisibleButton("##reveal", folderSize))
					{
						action = CardAction::Reveal;
					}
					const bool over = ImGui::IsItemHovered();
					ImGui::SetItemTooltip("Open its folder");
					drawList->AddRectFilled(folder, Add(folder, folderSize), ToU32(WithAlpha(over ? kPanelHi : kBg, 0.9f)), dp(2.0f));
					const ImVec2 icon = MeasureSized(dp(14.0f), ICON_FA_FOLDER_OPEN);
					TextSized(drawList, dp(14.0f), Add(folder, ImVec2((folderSize.x - icon.x) * 0.5f, (height - icon.y) * 0.5f)), kText, ICON_FA_FOLDER_OPEN);
				}
			}
			ImGui::PopID();
			return action;
		}

		void PushInputStyles(const Px& dp)
		{
			ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, dp(3.0f));
			ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, dp(12.0f, 9.0f));
			ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
			ImGui::PushStyleColor(ImGuiCol_FrameBg, kPanel);
			ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, kPanelHi);
			ImGui::PushStyleColor(ImGuiCol_FrameBgActive, kPanelHi);
			ImGui::PushStyleColor(ImGuiCol_Border, kStroke);
			ImGui::PushStyleColor(ImGuiCol_Text, kText);
			ImGui::PushStyleColor(ImGuiCol_TextDisabled, kFaint);
			ImGui::PushStyleColor(ImGuiCol_CheckMark, kAccent);
		}

		void PopInputStyles()
		{
			ImGui::PopStyleColor(7);
			ImGui::PopStyleVar(3);
		}

		struct Frame
		{
			ImDrawList* drawList = nullptr;
			Px dp;
			ImVec2 contentMin, contentMax;
			float contentX = 0.0f, contentWidth = 0.0f;
			float wordmarkSize = 0.0f;
			float gridTop = 0.0f, gridBottom = 0.0f;
		};

		void PaintBackground(const Frame& f, const ImVec2 min, const ImVec2 max)
		{
			ImDrawList* dl = f.drawList;
			const Px& dp = f.dp;

			dl->AddRectFilledMultiColor(min, max, ToU32(kBgTop), ToU32(kBgTop), ToU32(kBgBottom), ToU32(kBgBottom));

			const float pitch = dp(56.0f);
			const ImU32 gridColor = ToU32(WithAlpha(kStroke, 0.16f));
			for (float x = min.x + pitch; x < max.x; x += pitch)
			{
				dl->AddLine(ImVec2(x, min.y), ImVec2(x, max.y), gridColor, 1.0f);
			}
			for (float y = min.y + pitch; y < max.y; y += pitch)
			{
				dl->AddLine(ImVec2(min.x, y), ImVec2(max.x, y), gridColor, 1.0f);
			}

			const ImVec2 washMax(min.x + (max.x - min.x) * 0.55f, min.y + dp(240.0f));
			dl->AddRectFilledMultiColor(min, washMax, ToU32(WithAlpha(kAccent, 0.05f)), ToU32(WithAlpha(kAccent, 0.0f)), ToU32(WithAlpha(kAccent, 0.0f)), ToU32(WithAlpha(kAccent, 0.0f)));

			dl->AddRectFilledMultiColor(ImVec2(min.x, max.y - dp(2.0f)), max, ToU32(WithAlpha(kAccent, 0.85f)), ToU32(WithAlpha(kAccent, 0.0f)), ToU32(WithAlpha(kAccent, 0.0f)), ToU32(WithAlpha(kAccent, 0.85f)));

			const ImVec2 slashOrigin(max.x - dp(96.0f), min.y + dp(44.0f));
			for (int i = 0; i < 3; ++i)
			{
				const float x = slashOrigin.x + static_cast<float>(i) * dp(18.0f);
				dl->AddLine(ImVec2(x + dp(14.0f), slashOrigin.y), ImVec2(x, slashOrigin.y + dp(26.0f)), ToU32(WithAlpha(kAccent, 0.65f - static_cast<float>(i) * 0.2f)), dp(3.0f));
			}
		}

		void PaintHeader(const Frame& f, const ProjectLauncherWindowModel& model, const ProjectLauncherWindowState& state)
		{
			ImDrawList* dl = f.drawList;
			const Px& dp = f.dp;
			const float wordmark = f.wordmarkSize;

			const bool hasLogo = model.logoTextureId != 0;
			const float logoSize = wordmark + dp(16.0f);
			if (hasLogo)
			{
				dl->AddImage(ImTextureRef(static_cast<ImTextureID>(model.logoTextureId)), f.contentMin, Add(f.contentMin, ImVec2(logoSize, logoSize)), ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), ToU32(kAccent));
			}

			const ImVec2 wordmarkPos = Add(f.contentMin, ImVec2(hasLogo ? logoSize + dp(14.0f) : 0.0f, 0.0f));
			const ImVec2 aetherSize = MeasureSized(wordmark, "AETHER");
			TextSized(dl, wordmark, wordmarkPos, kText, "AETHER");
			TextSized(dl, wordmark, Add(wordmarkPos, ImVec2(aetherSize.x, 0.0f)), kAccent, "CORE");
			const ImVec2 coreSize = MeasureSized(wordmark, "CORE");

			const ImVec2 tagPadding = dp(8.0f, 5.0f);
			const ImVec2 tagText = MeasureSized(dp(12.0f), "EDITOR");
			const ImVec2 tagMin = Add(wordmarkPos, ImVec2(aetherSize.x + coreSize.x + dp(16.0f), dp(10.0f)));
			const ImVec2 tagMax = Add(tagMin, Add(tagText, ImVec2(tagPadding.x * 2.0f, tagPadding.y * 2.0f)));
			dl->AddRect(tagMin, tagMax, ToU32(WithAlpha(kAccent, 0.5f)), dp(2.0f), 0, dp(1.0f));
			TextSized(dl, dp(12.0f), Add(tagMin, tagPadding), kAccentHi, "EDITOR");

			const ImVec2 underlineMin = Add(wordmarkPos, ImVec2(dp(2.0f), wordmark + dp(10.0f)));
			dl->AddRectFilled(underlineMin, Add(underlineMin, dp(56.0f, 3.0f)), ToU32(kAccent));
			const std::string subtitle = state.launching ? "Opening project in the editor…" : !state.autoOpenName.empty() ? "Opening " + state.autoOpenName + ". Click or press Esc to stay here." : "Select a project to begin.";
			const ImVec4 subtitleColor = state.launching || !state.autoOpenName.empty() ? kAccentHi : kMuted;
			TextSized(dl, dp(14.5f), Add(wordmarkPos, ImVec2(dp(2.0f), wordmark + dp(24.0f))), subtitleColor, subtitle.c_str());
		}

		void DrawProjectDialog(ProjectLauncherWindowState& state, const ProjectLauncherWindowActions& actions, const Frame& f)
		{
			if (state.dialog == ProjectLauncherDialog::None)
			{
				return;
			}

			const Px& dp = f.dp;
			const bool opening = state.dialog == ProjectLauncherDialog::Open;
			const char* popupName = opening ? "Open Project" : "Create Project";
			const ImGuiViewport* viewport = ImGui::GetMainViewport();
			const float viewportInset = dp(20.0f);
			const float viewportWidth = std::max(1.0f, viewport->WorkSize.x - viewportInset * 2.0f);
			const float dialogWidth = std::min(f.contentWidth * 0.5f, viewportWidth);
			ImGui::OpenPopup(popupName);
			ImGui::SetNextWindowSizeConstraints(ImVec2(dialogWidth, 0.0f), ImVec2(dialogWidth, std::numeric_limits<float>::max()));
			if (!ImGui::BeginPopupModal(popupName, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings))
			{
				return;
			}

			PushInputStyles(dp);
			const float width = ImGui::GetContentRegionAvail().x;
			const float browseSize = ImGui::GetFrameHeight();
			const float controlGap = dp(8.0f);
			bool submit = false;
			if (opening)
			{
				ImGui::TextUnformatted("Open an existing AetherCore project");
				ImGui::TextDisabled("Choose the project folder (or its ProjectSettings.toml).");
				ImGui::Spacing();
				ImGui::SetNextItemWidth(width - browseSize - controlGap);
				submit = ImGui::InputTextWithHint("##openProjectPath", "Project folder...", state.openPath.data(), state.openPath.size(), ImGuiInputTextFlags_EnterReturnsTrue);
				ImGui::SameLine(0.0f, controlGap);
				const bool browsed = OutlineIconButton(ICON_FA_FOLDER_OPEN, "##browseOpen", ImVec2(browseSize, browseSize));
				ImGui::SetItemTooltip("Browse for a project folder");
				if (browsed && actions.browseFolder)
				{
					if (const auto folder = actions.browseFolder())
					{
						CopyToBuffer(state.openPath, *folder);
					}
				}
				ImGui::Spacing();
				if (state.openPath[0] != '\0')
				{
					const bool found = project::HasProjectDescriptor(project::ResolveProjectRoot(std::filesystem::u8path(state.openPath.data())));
					ImGui::PushStyleColor(ImGuiCol_Text, found ? kAccentHi : kError);
					ImGui::TextWrapped("%s", found ? "Project found" : ICON_FA_XMARK "  No ProjectSettings.toml here");
					ImGui::PopStyleColor();
				}
			}
			else
			{
				ImGui::TextUnformatted("Create a new AetherCore project");
				ImGui::TextDisabled("Pick a template, name it, and choose where it lives.");
				ImGui::Spacing();

				const project::ProjectTemplateInfo* selectedTemplate = &project::kProjectTemplates.front();
				for (const project::ProjectTemplateInfo& info: project::kProjectTemplates)
				{
					if (info.value == state.newTemplate)
					{
						selectedTemplate = &info;
						break;
					}
				}
				ImGui::TextUnformatted("Template");
				ImGui::SetNextItemWidth(width);
				if (ImGui::BeginCombo("##newProjectTemplate", selectedTemplate->name.data()))
				{
					for (const project::ProjectTemplateInfo& info: project::kProjectTemplates)
					{
						const bool selected = info.value == state.newTemplate;
						if (ImGui::Selectable(info.name.data(), selected))
						{
							state.newTemplate = info.value;
							selectedTemplate = &info;
						}
						if (selected)
						{
							ImGui::SetItemDefaultFocus();
						}
					}
					ImGui::EndCombo();
				}
				ImGui::TextDisabled("%s", selectedTemplate->description.data());
				ImGui::Spacing();
				ImGui::TextUnformatted("Gameplay language");
				ImGui::SetNextItemWidth(width);
				int languageIndex = state.newLanguage == GameplayLanguage::Rust ? 1 : 0;
				if (ImGui::Combo("##newProjectLanguage", &languageIndex, "C#\0Rust\0"))
				{
					state.newLanguage = languageIndex == 1 ? GameplayLanguage::Rust : GameplayLanguage::CSharp;
				}
				if (state.newLanguage == GameplayLanguage::Rust)
				{
					ImGui::TextWrapped("Desktop Rust gameplay uses Cargo and the safe AetherCore SDK. Multiplayer templates require C#.");
				}
				ImGui::Spacing();

				ImGui::TextUnformatted("Name");
				ImGui::SetNextItemWidth(width);
				submit = ImGui::InputTextWithHint("##newProjectName", "My Game", state.newName.data(), state.newName.size(), ImGuiInputTextFlags_EnterReturnsTrue);

				ImGui::TextUnformatted("Location");
				ImGui::SetNextItemWidth(width - browseSize - controlGap);
				submit = ImGui::InputTextWithHint("##newProjectPath", "Parent folder for the new project...", state.newPath.data(), state.newPath.size(), ImGuiInputTextFlags_EnterReturnsTrue) || submit;
				ImGui::SameLine(0.0f, controlGap);
				const bool browsed = OutlineIconButton(ICON_FA_FOLDER_OPEN, "##browseNew", ImVec2(browseSize, browseSize));
				ImGui::SetItemTooltip("Browse for the folder to create the project in");
				if (browsed && actions.browseFolder)
				{
					if (const auto folder = actions.browseFolder())
					{
						CopyToBuffer(state.newPath, *folder);
					}
				}

				// Live preview + inline validation.
				const std::filesystem::path composed = project::ComposeNewProjectRoot(std::filesystem::u8path(state.newPath.data()), state.newName.data());
				ImGui::Spacing();
				if (!composed.empty())
				{
					ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
					ImGui::TextWrapped("Creates: %s", project::DisplayPath(composed).c_str());
					ImGui::PopStyleColor();
					std::error_code existsEc;
					if (project::HasProjectDescriptor(composed))
					{
						ImGui::PushStyleColor(ImGuiCol_Text, kError);
						ImGui::TextWrapped("There is already a project here. Choose another name.");
						ImGui::PopStyleColor();
					}
					else if (std::filesystem::exists(composed, existsEc) && !std::filesystem::is_empty(composed, existsEc))
					{
						ImGui::PushStyleColor(ImGuiCol_Text, kWarning);
						ImGui::TextWrapped("This folder already has files in it. The project is added beside them.");
						ImGui::PopStyleColor();
					}
				}
				else if (state.newName[0] != '\0' && project::SanitizeProjectFolderName(state.newName.data()).empty())
				{
					ImGui::PushStyleColor(ImGuiCol_Text, kError);
					ImGui::TextWrapped("That name has no usable characters.");
					ImGui::PopStyleColor();
				}
			}

			if (!state.error.empty())
			{
				ImGui::Spacing();
				ImGui::PushStyleColor(ImGuiCol_Text, kError);
				ImGui::TextWrapped("%s", state.error.c_str());
				ImGui::PopStyleColor();
			}

			ImGui::Spacing();
			const bool openReady = opening && state.openPath[0] != '\0' && project::HasProjectDescriptor(project::ResolveProjectRoot(std::filesystem::u8path(state.openPath.data())));
			const std::filesystem::path createRoot = opening ? std::filesystem::path{} : project::ComposeNewProjectRoot(std::filesystem::u8path(state.newPath.data()), state.newName.data());
			const bool incomplete = opening ? !openReady : createRoot.empty() || project::HasProjectDescriptor(createRoot);
			const float cancelWidth = dp(100.0f);
			const float actionWidth = dp(108.0f);
			const float buttonHeight = dp(38.0f);
			ImGui::SetCursorPosX(ImGui::GetContentRegionAvail().x - cancelWidth - controlGap - actionWidth);
			if (OutlineButton("Cancel", ImVec2(cancelWidth, buttonHeight)))
			{
				state.dialog = ProjectLauncherDialog::None;
				state.error.clear();
				ImGui::CloseCurrentPopup();
			}
			ImGui::SameLine(0.0f, controlGap);
			ImGui::BeginDisabled(incomplete);
			const char* actionLabel = opening ? ICON_FA_FOLDER_OPEN "  Open" : ICON_FA_PLUS "  Create";
			submit = PrimaryButton(actionLabel, ImVec2(actionWidth, buttonHeight)) || submit;
			ImGui::EndDisabled();
			if (submit && !incomplete)
			{
				if (opening && actions.openProject)
				{
					actions.openProject(std::filesystem::u8path(state.openPath.data()));
				}
				else if (!opening && actions.createProject)
				{
					actions.createProject(std::filesystem::u8path(state.newPath.data()), state.newName.data(), state.newTemplate, state.newLanguage);
				}
				state.dialog = ProjectLauncherDialog::None;
				ImGui::CloseCurrentPopup();
			}
			PopInputStyles();
			ImGui::EndPopup();
		}

		void PaintRecentsGrid(const Frame& f, ProjectLauncherWindowState& state, const ProjectLauncherWindowModel& model, const ProjectLauncherWindowActions& actions)
		{
			ImDrawList* dl = f.drawList;
			const Px& dp = f.dp;

			const ImVec2 leftMin(f.contentMin.x, f.gridTop);
			const ImVec2 leftMax(f.contentMax.x, f.gridBottom);
			if (leftMax.y - leftMin.y <= dp(96.0f) || leftMax.x - leftMin.x <= dp(220.0f))
			{
				return;
			}

			namespace ui = aether::editor::viewportui;
			const float gridWidth = leftMax.x - leftMin.x;
			const float newWidth = dp(150.0f);
			const float openWidth = dp(108.0f);
			const float sortWidth = dp(144.0f);
			const float actionGap = dp(10.0f);
			const float buttonHeight = dp(38.0f);

			// The editor draws this screen over a project that is still open, so it needs a way
			// back. The standalone launcher passes hasCurrentProject=false.
			const bool canGoBack = model.hasCurrentProject && model.currentProject != nullptr && static_cast<bool>(actions.closeLauncher);
			float x = leftMin.x;
			if (canGoBack)
			{
				const std::string backLabel = std::string(ICON_FA_ARROW_LEFT "  Back to ") + model.currentProject->name;
				const float backWidth = ImGui::CalcTextSize(backLabel.c_str()).x + dp(28.0f);
				ImGui::SetCursorScreenPos(leftMin);
				const bool goBack = OutlineButton(backLabel.c_str(), ImVec2(backWidth, buttonHeight));
				ImGui::SetItemTooltip("Return to the open project without reloading it (Esc)");
				const bool escape = ImGui::IsKeyPressed(ImGuiKey_Escape) && state.dialog == ProjectLauncherDialog::None && !ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup);
				if (goBack || escape)
				{
					actions.closeLauncher();
				}
				x += backWidth + actionGap;
			}

			PushInputStyles(dp);
			ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(dp(14.0f), (buttonHeight - ImGui::GetFontSize()) * 0.5f));
			ImGui::SetCursorScreenPos(ImVec2(x, leftMin.y));
			ui::SearchInput("##projectSearch", "Search projects", state.search.data(), state.search.size(), std::max(dp(80.0f), leftMax.x - x - newWidth - openWidth - sortWidth - actionGap * 3.0f));
			ImGui::SameLine(0.0f, actionGap);
			ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
			ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
			const bool sort = ImGui::Button(state.sortByName ? ICON_FA_ARROW_DOWN_A_Z "  Name###sort" : ICON_FA_ARROW_DOWN_SHORT_WIDE "  Last opened###sort", ImVec2(sortWidth, buttonHeight));
			ImGui::PopStyleColor(2);
			ImGui::PopStyleVar();
			PopInputStyles();
			const bool sortMenu = ui::BeginMenu("##sortMenu", sort, dp(180.0f));
			if (sortMenu)
			{
				if (ui::MenuRow(ICON_FA_CLOCK, "Last opened", {.checked = !state.sortByName}))
				{
					state.sortByName = false;
				}
				if (ui::MenuRow(ICON_FA_ARROW_DOWN_A_Z, "Name", {.checked = state.sortByName}))
				{
					state.sortByName = true;
				}
			}
			ui::EndMenu(sortMenu);

			ImGui::SetCursorScreenPos(ImVec2(leftMax.x - newWidth - actionGap - openWidth, leftMin.y));
			if (OutlineButton(ICON_FA_FOLDER_OPEN "  Open", ImVec2(openWidth, buttonHeight)))
			{
				state.dialog = ProjectLauncherDialog::Open;
				state.error.clear();
			}
			ImGui::SetItemTooltip("Open a project folder that is not listed here");
			ImGui::SameLine(0.0f, actionGap);
			if (PrimaryButton(ICON_FA_PLUS "  New Project", ImVec2(newWidth, buttonHeight)))
			{
				state.dialog = ProjectLauncherDialog::Create;
				state.error.clear();
			}

			float gridStart = leftMin.y + buttonHeight + dp(24.0f);
			if (const launcher::UpdateStatus& update = model.update; !update.version.empty())
			{
				const bool downloading = update.downloadPercent >= 0;
				const std::string title = downloading ? "Downloading AetherCore " + update.version + "… " + std::to_string(update.downloadPercent) + "%" : "AetherCore " + update.version + " is available";
				const bool failed = !update.error.empty();
				const char* detail = failed ? update.error.c_str() : update.mayChangeProjects ? "Back up your projects first: this version may change project files." : "The Launcher restarts to finish the update.";
				TextSized(dl, dp(15.0f), ImVec2(leftMin.x, gridStart), kText, title.c_str());
				TextSized(dl, dp(13.0f), ImVec2(leftMin.x, gridStart + dp(21.0f)), failed ? kError : kMuted, detail);

				const float notesWidth = dp(130.0f);
				const float updateWidth = dp(100.0f);
				ImGui::SetCursorScreenPos(ImVec2(leftMax.x - updateWidth - actionGap - notesWidth, gridStart));
				if (OutlineButton("Release notes", ImVec2(notesWidth, buttonHeight)))
				{
					ImGui::GetPlatformIO().Platform_OpenInShellFn(ImGui::GetCurrentContext(), ("https://github.com/AlexMollard/AetherCore/releases/tag/v" + update.version).c_str());
				}
				ImGui::SameLine(0.0f, actionGap);
				ImGui::BeginDisabled(downloading);
				if (PrimaryButton("Update", ImVec2(updateWidth, buttonHeight)) && actions.installUpdate)
				{
					actions.installUpdate();
				}
				ImGui::EndDisabled();
				gridStart += buttonHeight + dp(20.0f);
			}
			if (!state.error.empty())
			{
				TextSized(dl, dp(14.0f), ImVec2(leftMin.x, gridStart - dp(6.0f)), kError, state.error.c_str());
				gridStart += dp(30.0f);
			}

			const float bleed = dp(6.0f);
			ImGui::SetCursorScreenPos(ImVec2(leftMin.x - bleed, gridStart));
			ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4{0.0f, 0.0f, 0.0f, 0.0f});
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(bleed, bleed));
			ImGui::BeginChild("##launcherRecentProjects", ImVec2(gridWidth + bleed * 2.0f, leftMax.y - gridStart + bleed), ImGuiChildFlags_AlwaysUseWindowPadding);

			const std::string needle = text::ToLowerAscii(text::TrimAscii(state.search.data()));
			const auto wanted = [&needle](const EditorProjectContext& project)
			{
				return needle.empty() || text::ToLowerAscii(project.name).contains(needle) || text::ToLowerAscii(DisplayPath(project.root)).contains(needle);
			};
			const auto cardFor = [&model](const EditorProjectContext& project, const bool recent)
			{
				ProjectCard card{.project = &project, .recent = recent};
				card.preview = model.preview ? model.preview(project) : ProjectPreview{};
				card.caption = recent && model.modifiedLabel ? model.modifiedLabel(project) : DisplayPath(project.root.filename());
				for (const auto& projects: {model.recentProjects, std::span<const EditorProjectContext>(model.nearbyProjects)})
				{
					const auto twin = std::ranges::find_if(projects, [&project](const EditorProjectContext& other) { return other.name == project.name && other.root != project.root; });
					if (twin != projects.end())
					{
						card.caption += "  in " + DisplayPath(project::DistinctFolder(project.root, twin->root));
						break;
					}
				}
				card.current = model.hasCurrentProject && model.currentProject != nullptr && model.currentProject->root == project.root;
				return card;
			};
			std::vector<ProjectCard> recent;
			std::vector<ProjectCard> nearby;
			std::vector<const EditorProjectContext*> missing;
			for (const EditorProjectContext& project: model.recentProjects)
			{
				if (!wanted(project))
				{
					continue;
				}
				if (project::HasProjectDescriptor(project.root))
				{
					recent.push_back(cardFor(project, true));
				}
				else
				{
					missing.push_back(&project);
				}
			}
			for (const EditorProjectContext& project: model.nearbyProjects)
			{
				if (wanted(project))
				{
					nearby.push_back(cardFor(project, false));
				}
			}
			if (state.sortByName)
			{
				std::ranges::stable_sort(recent, {}, [](const ProjectCard& card) { return text::ToLowerAscii(card.project->name); });
			}

			// Run after everything is drawn: each of these can change the lists above.
			CardAction pending = CardAction::None;
			std::vector<std::filesystem::path> pendingRoots;
			const auto choose = [&](const CardAction action, const EditorProjectContext& project)
			{
				pending = action;
				pendingRoots = {project.root};
			};

			const ImVec2 origin = ImGui::GetCursorScreenPos();
			const float avail = ImGui::GetContentRegionAvail().x;
			ImDrawList* list = ImGui::GetWindowDrawList();
			float y = origin.y;
			const float gap = std::min(dp(34.0f), avail * 0.03f);
			const int columns = std::max(1, static_cast<int>(std::lround(avail / dp(420.0f))));
			const float cardWidth = std::floor((avail - gap * static_cast<float>(columns - 1)) / static_cast<float>(columns));
			const ImVec2 cardSize(cardWidth, std::floor(cardWidth * 9.0f / 16.0f) + dp(68.0f));
			const auto section = [&](const std::string& label, const std::vector<ProjectCard>& cards)
			{
				if (cards.empty())
				{
					return;
				}
				SectionLabel(list, ImVec2(origin.x, y), label, cards.size(), dp);
				y += dp(30.0f);
				for (std::size_t i = 0; i < cards.size(); ++i)
				{
					const auto column = static_cast<float>(i % static_cast<std::size_t>(columns));
					const ImVec2 at(origin.x + column * (cardWidth + gap), y);
					if (const CardAction action = DrawProjectCard(cards[i], at, cardSize, actions, state.launching, dp); action != CardAction::None)
					{
						choose(action, *cards[i].project);
					}
					if (i + 1 == cards.size() || (i + 1) % static_cast<std::size_t>(columns) == 0)
					{
						y += cardSize.y + gap * 0.7f;
					}
				}
				y += dp(16.0f);
			};
			section("Recent", recent);
			if (!model.nearbyProjects.empty())
			{
				const std::filesystem::path folder = model.nearbyProjects.front().root.parent_path();
				const std::filesystem::path above = folder.parent_path().parent_path();
				section("Also in " + DisplayPath(above.has_relative_path() ? folder.lexically_relative(above.parent_path()) : folder), nearby);
			}

			if (recent.empty() && nearby.empty() && missing.empty())
			{
				const bool nothing = model.recentProjects.empty() && model.nearbyProjects.empty();
				TextSized(list, dp(16.0f), ImVec2(origin.x, y), kText, nothing ? "No projects yet" : "No projects match");
				TextSized(list, dp(14.0f), ImVec2(origin.x, y + dp(26.0f)), kMuted, nothing ? "Open an existing project or create a new one." : "Try part of the name or its folder.");
				y += dp(50.0f);
			}

			if (!missing.empty())
			{
				const float row = dp(40.0f);
				const float inset = dp(18.0f);
				const ImVec2 min(origin.x, y);
				const ImVec2 max(origin.x + avail, y + row);
				ImGui::SetCursorScreenPos(min);
				ImGui::SetNextItemAllowOverlap();
				if (ImGui::InvisibleButton("##missing", ImVec2(avail, row)))
				{
					state.showMissing = !state.showMissing;
				}
				const bool over = ImGui::IsItemHovered();
				const float height = row + (state.showMissing ? static_cast<float>(missing.size()) * row : 0.0f);
				list->AddRectFilled(min, ImVec2(max.x, y + height), ToU32(WithAlpha(over ? kPanelHi : kPanel, 0.7f)), dp(3.0f));
				list->AddRect(min, ImVec2(max.x, y + height), ToU32(kStroke), dp(3.0f), 0, dp(1.0f));
				const float textY = y + (row - dp(14.0f)) * 0.5f - dp(1.0f);
				TextSized(list, dp(14.0f), ImVec2(min.x + inset, textY), kText, state.showMissing ? ICON_FA_CARET_DOWN : ICON_FA_CARET_RIGHT);
				TextSized(list, dp(14.0f), ImVec2(min.x + inset + dp(20.0f), textY), kWarning, ICON_FA_TRIANGLE_EXCLAMATION);
				const std::string title = std::to_string(missing.size()) + (missing.size() == 1 ? " project is no longer on disk" : " projects are no longer on disk");
				const float titleX = min.x + inset + dp(46.0f);
				TextSized(list, dp(14.0f), ImVec2(titleX, textY), kText, title.c_str());

				const char* clearLabel = ICON_FA_XMARK "  Clear from list";
				const float clearWidth = actions.removeRecent ? ImGui::CalcTextSize(clearLabel).x + dp(24.0f) : 0.0f;
				if (actions.removeRecent)
				{
					ImGui::SetCursorScreenPos(ImVec2(max.x - clearWidth - dp(4.0f), y + dp(4.0f)));
					if (GhostButton(clearLabel, ImVec2(clearWidth, row - dp(8.0f)), kAccentHi))
					{
						pending = CardAction::Remove;
						pendingRoots.clear();
						for (const EditorProjectContext* project: missing)
						{
							pendingRoots.push_back(project->root);
						}
					}
					ImGui::SetItemTooltip("Only edits this list. No files are touched.");
				}
				if (!state.showMissing)
				{
					std::string names;
					for (std::size_t i = 0; i < std::min<std::size_t>(missing.size(), 3); ++i)
					{
						names += (i == 0 ? "" : ", ") + missing[i]->name;
					}
					if (missing.size() > 3)
					{
						names += " and " + std::to_string(missing.size() - 3) + " more";
					}
					const float namesX = titleX + MeasureSized(dp(14.0f), title.c_str()).x + dp(12.0f);
					ImGui::PushClipRect(ImVec2(namesX, min.y), ImVec2(std::max(namesX, max.x - clearWidth - dp(12.0f)), max.y), true);
					TextSized(list, dp(14.0f), ImVec2(namesX, textY), kMuted, names.c_str());
					ImGui::PopClipRect();
				}
				y += row;
				for (std::size_t i = 0; state.showMissing && i < missing.size(); ++i, y += row)
				{
					const EditorProjectContext& project = *missing[i];
					ImGui::PushID(DisplayPath(project.root).c_str());
					list->AddLine(ImVec2(min.x + inset, y), ImVec2(max.x - inset, y), ToU32(WithAlpha(kStroke, 0.6f)), 1.0f);
					const float lineY = y + (row - dp(14.0f)) * 0.5f - dp(1.0f);
					TextSized(list, dp(14.0f), ImVec2(titleX, lineY), kText, project.name.c_str());
					float right = max.x - dp(4.0f);
					if (actions.removeRecent)
					{
						right -= row;
						ImGui::SetCursorScreenPos(ImVec2(right, y + dp(4.0f)));
						if (GhostIconButton(ICON_FA_XMARK, "##remove", ImVec2(row - dp(4.0f), row - dp(8.0f))))
						{
							choose(CardAction::Remove, project);
						}
						ImGui::SetItemTooltip("Remove from this list");
					}
					if (actions.relocateRecent)
					{
						const float width = ImGui::CalcTextSize("Find it").x + dp(28.0f);
						right -= width;
						ImGui::SetCursorScreenPos(ImVec2(right, y + dp(4.0f)));
						if (GhostButton("Find it", ImVec2(width, row - dp(8.0f)), kAccentHi))
						{
							choose(CardAction::Relocate, project);
						}
						ImGui::SetItemTooltip("Choose the folder it moved to");
					}
					const float pathX = titleX + MeasureSized(dp(14.0f), project.name.c_str()).x + dp(14.0f);
					TextSized(list, dp(13.0f), ImVec2(pathX, lineY + dp(1.0f)), kMuted, ElideLeft(DisplayPath(project.root), right - pathX - dp(10.0f), dp(13.0f)).c_str());
					ImGui::PopID();
				}
			}
			ImGui::SetCursorScreenPos(ImVec2(origin.x, y));
			ImGui::Dummy(ImVec2(0.0f, 0.0f));
			ImGui::EndChild();
			ImGui::PopStyleVar();
			ImGui::PopStyleColor();

			for (const std::filesystem::path& root: pendingRoots)
			{
				const auto& run = pending == CardAction::Open ? actions.openProject : pending == CardAction::Remove ? actions.removeRecent : pending == CardAction::Reveal ? actions.revealProjectFolder : actions.relocateRecent;
				if (run)
				{
					run(root);
				}
			}
		}

		void PaintFooter(const Frame& f, ProjectLauncherWindowState& state, const ProjectLauncherWindowActions& actions)
		{
			const float textSize = f.dp(14.0f);
			const char* label = "Open last project on startup";
			// Without the shared input styling this box has no frame and no border against
			// the launcher's near-black ground: the label read as plain text and the only
			// persistent setting in the launcher had no visible on/off state at all.
			//
			// The styling changes FramePadding, so the width has to be measured inside it
			// or the control overhangs the right margin it was meant to sit against.
			PushInputStyles(f.dp);
			ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, f.dp(4.0f, 4.0f));
			const float controlWidth = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(label).x;
			ImGui::SetCursorScreenPos(ImVec2(f.contentMax.x - controlWidth, f.contentMax.y - textSize - f.dp(8.0f)));
			ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
			if (ImGui::Checkbox(label, &state.openLastProject) && actions.saveSettings)
			{
				actions.saveSettings();
			}
			ImGui::PopStyleVar();
			ImGui::PopStyleColor();
			PopInputStyles();
		}

		// Resolve the responsive layout for the current window size into a Frame.
		[[nodiscard]] Frame ResolveFrame(ImDrawList* drawList, const Px& dp, const ImVec2 windowMin, const ImVec2 windowMax)
		{
			Frame f;
			f.drawList = drawList;
			f.dp = dp;

			const float width = windowMax.x - windowMin.x;
			const float height = windowMax.y - windowMin.y;

			const float marginX = std::clamp(width * 0.05f, dp(20.0f), dp(84.0f));
			f.contentWidth = std::min(width - marginX * 2.0f, dp(1720.0f));
			f.contentX = windowMin.x + (width - f.contentWidth) * 0.5f;
			f.contentMin = ImVec2(f.contentX, windowMin.y + std::clamp(height * 0.06f, dp(18.0f), dp(64.0f)));
			f.contentMax = ImVec2(f.contentX + f.contentWidth, windowMax.y - std::clamp(height * 0.05f, dp(16.0f), dp(56.0f)));

			f.wordmarkSize = std::clamp(f.contentWidth * 0.032f, dp(28.0f), dp(42.0f));

			f.gridTop = f.contentMin.y + f.wordmarkSize + dp(62.0f);
			f.gridBottom = f.contentMax.y - dp(30.0f);
			return f;
		}
	} // namespace

	ProjectPreview ProjectPreviews::Get(ServiceContainer& services, const std::filesystem::path& root)
	{
		const std::string key = project::NormalizePath(root).string();
		if (const auto it = m_entries.find(key); it != m_entries.end())
		{
			return it->second.preview;
		}
		// One picture a frame, so a folder full of projects appears at once and fills in.
		if (m_lastLoadFrame == ImGui::GetFrameCount())
		{
			return {};
		}
		m_lastLoadFrame = ImGui::GetFrameCount();
		Entry entry;
		const std::filesystem::path file = project::PreviewImagePath(root);
		std::error_code ec;
		auto* assets = services.TryGet<AssetManager>();
		auto* imgui = services.TryGet<ImguiSubsystem>();
		if (assets != nullptr && imgui != nullptr && std::filesystem::exists(file, ec))
		{
			if (auto texture = assets->CreateTextureFromDisk(file); !texture)
			{
				AE_WARN(LogCategory::App, "Could not load project preview '{}': {}", DisplayPath(file), texture.error());
			}
			else if (const ImTextureID id = imgui->RegisterTexture(texture->GetView(), gpu::ImageLayout::ShaderReadOnly); id != ImTextureID_Invalid)
			{
				entry.texture = std::move(*texture);
				entry.preview.textureId = static_cast<std::uint64_t>(id);
				if (const gpu::Extent2D size = entry.texture.GetExtent(); size.width > 0 && size.height > 0)
				{
					entry.preview.aspect = static_cast<float>(size.width) / static_cast<float>(size.height);
				}
			}
		}
		return m_entries.emplace(key, std::move(entry)).first->second.preview;
	}

	void ProjectPreviews::Release(ServiceContainer& services)
	{
		auto* imgui = services.TryGet<ImguiSubsystem>();
		for (auto& [key, entry]: m_entries)
		{
			if (entry.preview.textureId != 0 && imgui != nullptr)
			{
				imgui->UnregisterTexture(static_cast<ImTextureID>(entry.preview.textureId));
			}
			entry.texture.Destroy();
		}
		m_entries.clear();
	}

	void ProjectLauncherWindow::Draw(ProjectLauncherWindowState& state, const ProjectLauncherWindowModel& model, const ProjectLauncherWindowActions& actions)
	{
		const ImGuiViewport* viewport = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(viewport->WorkPos, ImGuiCond_Always);
		ImGui::SetNextWindowSize(viewport->WorkSize, ImGuiCond_Always);

		const ImGuiWindowFlags flags =
		        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::Begin("AetherCoreProjectLauncher", nullptr, flags);
		ImGui::PopStyleVar(3);

		const ImVec2 windowMin = ImGui::GetWindowPos();
		const ImVec2 windowMax = Add(windowMin, ImGui::GetWindowSize());
		const Frame f = ResolveFrame(ImGui::GetWindowDrawList(), MakeScale(), windowMin, windowMax);

		PaintBackground(f, windowMin, windowMax);
		PaintHeader(f, model, state);
		if (!state.autoOpenName.empty() && actions.cancelAutoOpen && (ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsMouseClicked(ImGuiMouseButton_Left)))
		{
			actions.cancelAutoOpen();
		}

		ImGui::BeginDisabled(state.launching);
		PaintRecentsGrid(f, state, model, actions);
		PaintFooter(f, state, actions);
		ImGui::EndDisabled();
		DrawProjectDialog(state, actions, f);

		ImGui::End();
	}
} // namespace aether::app
