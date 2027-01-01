#include "AetherCore.hpp"
#include "debug/SpriteAnimationPanel.hpp"
#include "debug/EditorCommand.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <utility>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include "assets/AssetDatabase.hpp"
#include "assets/AssetManager.hpp"
#include "assets/SpriteAssetStore.hpp"
#include "debug/EditorChrome.hpp"
#include "EditorDragDrop.hpp"
#include "Icons.hpp"
#include "debug/InspectorWidgets.hpp"
#include "SceneSelection.hpp"
#include "editor/UndoStack.hpp"
#include "debug/SpriteAuthoringUi.hpp"
#include "debug/ViewportWidgets.hpp"
#include "gpu/ResourceRegistry.hpp"
#include "imgui/ImguiSubsystem.hpp"
#include "io/FileSystem.hpp"
#include "layers/AppLayer.hpp"
#include "material/TextureRegistry.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"

namespace aether::editor
{
	namespace
	{
		inline constexpr const char* kSpriteRegionPayload = "AETHER_SPRITE_REGION";
		inline constexpr const char* kSpriteFramePayload = "AETHER_SPRITE_FRAME";

		bool AnimationsEqual(const SpriteAnimationAsset& a, const SpriteAnimationAsset& b)
		{
			const auto sameFrame = [](const SpriteAnimationFrame& x, const SpriteAnimationFrame& y) { return x.spriteId == y.spriteId && x.durationSeconds == y.durationSeconds; };
			const auto sameEvent = [](const SpriteAnimationEvent& x, const SpriteAnimationEvent& y) { return x.frameIndex == y.frameIndex && x.name == y.name && x.payload == y.payload; };
			return a.name == b.name && a.loopMode == b.loopMode && a.atlasPath == b.atlasPath && std::ranges::equal(a.frames, b.frames, sameFrame) && std::ranges::equal(a.events, b.events, sameEvent);
		}

		// How many cells at least this wide fit across, and how wide that makes them.
		std::pair<int, float> GridColumns(const float least, const float gap)
		{
			const float room = ImGui::GetContentRegionAvail().x;
			const int count = std::max(1, static_cast<int>((room + gap) / (least + gap)));
			return {count, std::floor((room - gap * static_cast<float>(count - 1)) / static_cast<float>(count))};
		}
	} // namespace

	void SpriteAnimationPanel::OnDetach(app::LayerContext& context)
	{
		ReleasePreviewTexture(context);
	}

	void SpriteAnimationPanel::OnImGui(app::LayerContext& context)
	{
		if (!m_visible)
		{
			return;
		}
		ImGui::SetNextWindowSize(ImVec2(520.0f, 960.0f), ImGuiCond_FirstUseEver);
		if (!BeginWindow(UnsavedMark(AnimationDirty())))
		{
			ImGui::End();
			return;
		}
		DrawUnsavedAnimationPrompt(context);

		// Snapshot the clip when an interaction starts in this window; the matching
		// commit runs at the end of the frame (records onto the global undo stack).
		if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		{
			CaptureAnimationBaseline();
		}

		if (m_atlas.sprites.empty())
		{
			chrome::EmptyState(ICON_FA_FILM, "Open an animation", "Or pick a sprite atlas, to make a new one from its sprites.");
			const char* label = ICON_FA_FOLDER_OPEN "  Open";
			ImGui::SetCursorPosX(std::max(0.0f, (ImGui::GetWindowWidth() - chrome::ButtonWidth(label)) * 0.5f));
			if (const auto opened = spriteui::OpenAssetButton(context, label, {spriteui::AssetRole::Animation, spriteui::AssetRole::Atlas}); opened.changed)
			{
				Open(context, opened.path);
			}
			if (m_statusError)
			{
				spriteui::DrawStatus(m_status, true);
			}
		}
		else
		{
			DrawHeader(context);
			const float footer = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y * 2.0f + 6.0f;
			ImGui::BeginChild("##clip", ImVec2(0.0f, std::max(80.0f, ImGui::GetContentRegionAvail().y - footer)));
			DrawPreview(context, std::max(ImGui::GetFontSize() * 9.0f, ImGui::GetContentRegionAvail().y * 0.3f));
			DrawFrames();
			DrawAtlasSprites();
			DrawEvents();
			if (iw::SectionHeader(ICON_FA_FILE "  Where it is saved"))
			{
				iw::PropInputText("Clip file", m_animationPath);
				if (const auto atlas = spriteui::DrawAssetSlot(context, "animationAtlas", ICON_FA_BOX_OPEN, "Sprite Atlas", m_atlasPath, spriteui::AssetRole::Atlas, "Select or drop a saved sprite atlas"); atlas.changed && !atlas.path.empty())
				{
					LoadAtlas(context, atlas.path);
				}
			}
			ImGui::EndChild();
			ImGui::Separator();
			ImGui::Dummy(ImVec2(0.0f, 1.0f));
			DrawFooter(context);
		}

		// Finalize an in-flight clip edit once the mouse is released.
		CommitAnimationEdit(context);
		ImGui::End();
	}

	void SpriteAnimationPanel::DrawHeader(app::LayerContext& context)
	{
		const char* open = ICON_FA_FOLDER_OPEN "  Open";
		const float spacing = ImGui::GetStyle().ItemSpacing.x;
		const float comboWidth = ImGui::GetFontSize() * 7.0f;
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(chrome::kAccentHi, ICON_FA_FILM);
		ImGui::SameLine();
		ImGui::SetNextItemWidth(std::max(ImGui::GetFontSize() * 5.0f, std::min(ImGui::GetFontSize() * 13.0f, ImGui::GetContentRegionAvail().x - chrome::ButtonWidth(open) - comboWidth - spacing * 2.0f)));
		ImGui::InputText("##clipName", &m_animation.name);
		ImGui::SetItemTooltip("%s", m_animationPath.c_str());

		ImGui::SameLine();
		ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - chrome::ButtonWidth(open) - comboWidth - spacing));
		ImGui::SetNextItemWidth(comboWidth);
		int loopMode = static_cast<int>(m_animation.loopMode);
		constexpr const char* kLoops[] = {"Loop", "Once", "Ping pong", "Hold last"};
		if (ImGui::Combo("##loopMode", &loopMode, kLoops, static_cast<int>(std::size(kLoops))))
		{
			m_animation.loopMode = static_cast<SpriteAnimationLoopMode>(loopMode);
		}
		ImGui::SetItemTooltip("What happens after the last frame");
		ImGui::SameLine();
		if (const auto opened = spriteui::OpenAssetButton(context, open, {spriteui::AssetRole::Animation, spriteui::AssetRole::Atlas}); opened.changed)
		{
			Open(context, opened.path);
		}
	}

	void SpriteAnimationPanel::DrawPreview(app::LayerContext& context, const float height)
	{
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const ImVec2 size(std::max(1.0f, ImGui::GetContentRegionAvail().x), height);
		const ImVec2 max(min.x + size.x, min.y + size.y);
		ImGui::Dummy(size);
		const ImVec2 after = ImGui::GetCursorScreenPos();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, max, chrome::U32(spriteui::kArtBacking), 3.0f);

		if (m_previewPlaying)
		{
			// A clip playing is work, even with nobody touching the keyboard: without this the
			// idle throttle steps it at 10 fps. Only while someone is looking.
			if (auto* engine = context.TryGet<AetherCore>(); engine != nullptr && engine->IsWindowFocused())
			{
				engine->RequestActivity();
			}
			AdvancePreview(ImGui::GetIO().DeltaTime);
		}

		const std::size_t count = m_animation.frames.size();
		if (count == 0)
		{
			const char* hint = "Double-click a sprite below to add it";
			const ImVec2 extent = ImGui::CalcTextSize(hint);
			drawList->AddText(ImVec2(min.x + (size.x - extent.x) * 0.5f, min.y + (size.y - extent.y) * 0.5f), chrome::U32(chrome::kBg), hint);
			return;
		}
		m_previewFrame = std::min(m_previewFrame, static_cast<std::uint32_t>(count - 1));

		// Room for every frame round its pivot, so nothing jumps when they differ in size.
		glm::vec2 low{0.0f};
		glm::vec2 high{0.0f};
		for (const SpriteAnimationFrame& frame: m_animation.frames)
		{
			if (const SpriteRegion* region = m_atlas.Find(frame.spriteId))
			{
				low = glm::min(low, -region->pivot * region->pixelSize);
				high = glm::max(high, (glm::vec2(1.0f) - region->pivot) * region->pixelSize);
			}
		}
		const glm::vec2 extent = glm::max(high - low, glm::vec2(1.0f));
		const float scale = std::min(size.x / extent.x, size.y / extent.y) * 0.92f;
		if (const SpriteRegion* region = m_atlas.Find(m_animation.frames[m_previewFrame].spriteId); region != nullptr && m_previewTextureId != 0)
		{
			const glm::vec2 corner = glm::vec2(min.x + size.x * 0.5f, min.y + size.y * 0.5f) + (-region->pivot * region->pixelSize - (low + high) * 0.5f) * scale;
			const glm::vec2 opposite = corner + region->pixelSize * scale;
			const spriteui::CrispPixels crisp(drawList);
			drawList->AddImage(ImTextureRef(static_cast<ImTextureID>(m_previewTextureId)), ImVec2(corner.x, corner.y), ImVec2(opposite.x, opposite.y), ImVec2(region->uvRect.x, region->uvRect.y), ImVec2(region->uvRect.z, region->uvRect.w));
		}
		else
		{
			const char* missing = "This frame's sprite is not in the atlas";
			drawList->AddText(ImVec2(min.x + (size.x - ImGui::CalcTextSize(missing).x) * 0.5f, min.y + size.y * 0.45f), chrome::U32(chrome::kBg), missing);
		}

		const float edge = ImGui::GetFrameHeight();
		const ImVec2 bar(min.x + 8.0f, max.y - edge - 8.0f);
		spriteui::OverlayBar(drawList, bar, ImVec2(bar.x + edge * 3.0f + 4.0f, bar.y + edge));
		ImGui::SetCursorScreenPos(bar);
		if (chrome::GhostIconButton(ICON_FA_BACKWARD_STEP, "##back", ImVec2(edge, edge)))
		{
			StepPreview(-1);
		}
		ImGui::SetItemTooltip("Frame before");
		ImGui::SameLine(0.0f, 2.0f);
		if (chrome::GhostIconButton(m_previewPlaying ? ICON_FA_PAUSE : ICON_FA_PLAY, "##play", ImVec2(edge, edge), chrome::kAccentHi))
		{
			m_previewPlaying = !m_previewPlaying;
			m_selectedFrame = m_previewPlaying ? -1 : m_selectedFrame;
			if (m_previewPlaying && m_previewFrame + 1 == count && m_animation.loopMode != SpriteAnimationLoopMode::PingPong)
			{
				m_previewFrame = 0;
				m_previewFrameTime = 0.0f;
			}
		}
		ImGui::SetItemTooltip("%s", m_previewPlaying ? "Pause" : "Play");
		ImGui::SameLine(0.0f, 2.0f);
		if (chrome::GhostIconButton(ICON_FA_FORWARD_STEP, "##next", ImVec2(edge, edge)))
		{
			StepPreview(1);
		}
		ImGui::SetItemTooltip("Next frame");

		const std::string place = std::format("Frame {} of {}", m_previewFrame + 1, count);
		const float width = ImGui::CalcTextSize(place.c_str()).x + 16.0f;
		const ImVec2 label(max.x - width - 8.0f, bar.y);
		spriteui::OverlayBar(drawList, label, ImVec2(label.x + width, label.y + edge));
		drawList->AddText(ImVec2(label.x + 8.0f, label.y + (edge - ImGui::GetFontSize()) * 0.5f), chrome::U32(chrome::kText), place.c_str());
		ImGui::SetCursorScreenPos(after);
	}

	void SpriteAnimationPanel::DrawFrames()
	{
		const bool open = iw::SectionHeader(ICON_FA_FILM "  Frames", ImGuiTreeNodeFlags_DefaultOpen);
		iw::SectionNote(std::format("{:.2f} s in total", m_animation.DurationSeconds()).c_str());
		if (!open)
		{
			return;
		}

		const float font = ImGui::GetFontSize();
		constexpr float kGap = 6.0f;
		const auto [columns, width] = GridColumns(font * 5.0f, kGap);
		const ImVec2 size(width, width - 6.0f + font * 1.5f);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		std::optional<std::pair<std::size_t, std::size_t>> move;
		std::optional<std::size_t> remove;
		ImGui::BeginGroup();
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(kGap, kGap));
		for (std::size_t index = 0; index < m_animation.frames.size(); ++index)
		{
			if (index % static_cast<std::size_t>(columns) != 0)
			{
				ImGui::SameLine();
			}
			const SpriteAnimationFrame& frame = m_animation.frames[index];
			ImGui::PushID(static_cast<int>(index));
			if (ImGui::InvisibleButton("##frame", size))
			{
				m_selectedFrame = m_selectedFrame == static_cast<std::int32_t>(index) ? -1 : static_cast<std::int32_t>(index);
				m_previewFrame = static_cast<std::uint32_t>(index);
				m_previewFrameTime = 0.0f;
				m_previewPlaying = false;
			}
			const ImVec2 min = ImGui::GetItemRectMin();
			const ImVec2 max = ImGui::GetItemRectMax();
			const bool lit = m_selectedFrame < 0 ? m_previewFrame == index : m_selectedFrame == static_cast<std::int32_t>(index);
			if (ImGui::BeginDragDropSource())
			{
				ImGui::SetDragDropPayload(kSpriteFramePayload, &index, sizeof(index));
				ImGui::Text("Frame %zu", index + 1);
				ImGui::EndDragDropSource();
			}
			if (ImGui::BeginDragDropTarget())
			{
				if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kSpriteFramePayload); payload != nullptr && payload->DataSize == sizeof(std::size_t))
				{
					move = {*static_cast<const std::size_t*>(payload->Data), index};
				}
				ImGui::EndDragDropTarget();
			}
			const bool menu = viewportui::BeginContextMenu("##frameMenu");
			if (menu)
			{
				if (viewportui::MenuRow(ICON_FA_ARROW_LEFT, "Move earlier", {.enabled = index > 0}))
				{
					move = {index, index - 1};
				}
				if (viewportui::MenuRow(ICON_FA_ARROW_RIGHT, "Move later", {.enabled = index + 1 < m_animation.frames.size()}))
				{
					move = {index, index + 1};
				}
				viewportui::MenuDivider();
				if (viewportui::MenuRow(ICON_FA_TRASH, "Delete", {.danger = true}))
				{
					remove = index;
				}
			}
			viewportui::EndMenu(menu);

			drawList->AddRectFilled(min, max, chrome::U32(lit ? chrome::kAccent : ImGui::IsMouseHoveringRect(min, max) ? chrome::kSelectionBg : chrome::kPanel), 3.0f);
			const ImVec2 artMin(min.x + 3.0f, min.y + 3.0f);
			const ImVec2 artMax(max.x - 3.0f, min.y + width - 3.0f);
			drawList->AddRectFilled(artMin, artMax, chrome::U32(spriteui::kArtBacking), 2.0f);
			if (const SpriteRegion* region = m_atlas.Find(frame.spriteId); region != nullptr && m_previewTextureId != 0)
			{
				const spriteui::CrispPixels crisp(drawList);
				spriteui::AddSprite(drawList, m_previewTextureId, region->uvRect, region->pixelSize, artMin, artMax);
			}
			const float small = font * 0.88f;
			const ImVec4 words = lit ? chrome::kOnAccent : chrome::kMuted;
			const float line = artMax.y + (max.y - artMax.y - small) * 0.5f;
			chrome::TextSized(drawList, small, ImVec2(min.x + 6.0f, line), words, std::format("{}", index + 1).c_str());
			const std::string time = std::format("{:.0f} ms", frame.durationSeconds * 1000.0f);
			chrome::TextSized(drawList, small, ImVec2(max.x - 6.0f - chrome::MeasureSized(small, time.c_str()).x, line), words, time.c_str());
			ImGui::PopID();
		}
		ImGui::PopStyleVar();
		if (m_animation.frames.empty())
		{
			ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, font * 2.0f));
			drawList->AddText(ImGui::GetItemRectMin(), chrome::U32(chrome::kMuted), "No frames yet.");
		}
		ImGui::EndGroup();
		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kSpriteRegionPayload); payload != nullptr && payload->DataSize == sizeof(std::uint32_t))
			{
				if (const std::uint32_t region = *static_cast<const std::uint32_t*>(payload->Data); region < m_atlas.sprites.size())
				{
					AddFrame(m_atlas.sprites[region].id);
				}
			}
			ImGui::EndDragDropTarget();
		}
		if (m_animation.frames.empty())
		{
			return;
		}

		if (m_selectedFrame >= 0 && m_selectedFrame < static_cast<std::int32_t>(m_animation.frames.size()))
		{
			const std::size_t index = static_cast<std::size_t>(m_selectedFrame);
			iw::PropLabel(std::format("Frame {}", index + 1).c_str());
			const float edge = ImGui::GetFrameHeight();
			ImGui::SetNextItemWidth(std::max(font * 4.0f, ImGui::GetContentRegionAvail().x - (edge + 2.0f) * 3.0f));
			float milliseconds = m_animation.frames[index].durationSeconds * 1000.0f;
			if (ImGui::DragFloat("##milliseconds", &milliseconds, 1.0f, 1.0f, 60000.0f, "%.0f ms", ImGuiSliderFlags_AlwaysClamp))
			{
				m_animation.frames[index].durationSeconds = milliseconds / 1000.0f;
			}
			ImGui::SetItemTooltip("How long this frame is shown");
			ImGui::SameLine(0.0f, 2.0f);
			ImGui::BeginDisabled(index == 0);
			if (chrome::GhostIconButton(ICON_FA_ARROW_LEFT, "##earlier", ImVec2(edge, edge)))
			{
				move = {index, index - 1};
			}
			ImGui::SetItemTooltip("Move earlier");
			ImGui::EndDisabled();
			ImGui::SameLine(0.0f, 2.0f);
			ImGui::BeginDisabled(index + 1 >= m_animation.frames.size());
			if (chrome::GhostIconButton(ICON_FA_ARROW_RIGHT, "##later", ImVec2(edge, edge)))
			{
				move = {index, index + 1};
			}
			ImGui::SetItemTooltip("Move later");
			ImGui::EndDisabled();
			ImGui::SameLine(0.0f, 2.0f);
			if (chrome::GhostIconButton(ICON_FA_TRASH, "##delete", ImVec2(edge, edge), chrome::kError))
			{
				remove = index;
			}
			ImGui::SetItemTooltip("Delete this frame");
		}

		const float first = m_animation.frames.front().durationSeconds;
		const bool even = std::ranges::all_of(m_animation.frames, [first](const SpriteAnimationFrame& frame) { return std::abs(frame.durationSeconds - first) < 0.0005f; });
		float speed = static_cast<float>(m_animation.frames.size()) / std::max(m_animation.DurationSeconds(), 0.001f);
		if (iw::PropSlider("Speed", &speed, 1.0f, 60.0f, "%.0f FPS", "Ctrl-click to type a number") && speed > 0.0f)
		{
			for (SpriteAnimationFrame& frame: m_animation.frames)
			{
				frame.durationSeconds = 1.0f / speed;
			}
		}
		iw::PropLabel("");
		ImGui::TextDisabled("%s", even ? "Sets every frame. Pick one to change it alone." : "Frames differ. This makes them all the same.");

		if (move.has_value())
		{
			MoveFrame(move->first, move->second);
		}
		else if (remove.has_value())
		{
			DeleteFrame(*remove);
		}
	}

	void SpriteAnimationPanel::DrawAtlasSprites()
	{
		const bool open = iw::SectionHeader(std::format("{}  Add frames from {}###addFrames", ICON_FA_IMAGE, spriteui::CompanionPath(spriteui::DisplayName(m_atlasPath), "")).c_str(), ImGuiTreeNodeFlags_DefaultOpen);
		iw::SectionNote("Double-click adds");
		if (!open)
		{
			return;
		}

		const std::string filter = spriteui::Lower(m_regionFilter);
		const auto shown = [&](const SpriteRegion& region) { return filter.empty() || spriteui::Lower(region.name).contains(filter); };
		const auto tools = [&]
		{
			const char* all = ICON_FA_PLUS "  Add all";
			viewportui::SearchInput("##regionFilter", "Search sprites", m_regionFilter, sizeof(m_regionFilter), ImGui::GetContentRegionAvail().x - chrome::ButtonWidth(all) - ImGui::GetStyle().ItemSpacing.x);
			ImGui::SameLine();
			if (chrome::GhostButton(all, ImVec2(0.0f, 0.0f), chrome::kAccentHi))
			{
				for (const SpriteRegion& region: m_atlas.sprites)
				{
					if (shown(region))
					{
						AddFrame(region.id);
					}
				}
			}
			ImGui::SetItemTooltip("Adds every sprite shown, in this order");
		};
		// Above a long list, where it can be reached; below a short one, out of the way.
		const bool many = m_atlas.sprites.size() > 60;
		if (many)
		{
			tools();
		}

		constexpr float kGap = 3.0f;
		const auto [columns, width] = GridColumns(ImGui::GetFontSize() * 2.8f, kGap);
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		int column = 0;
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(kGap, kGap));
		for (std::size_t index = 0; index < m_atlas.sprites.size(); ++index)
		{
			const SpriteRegion& region = m_atlas.sprites[index];
			if (!shown(region))
			{
				continue;
			}
			if (column != 0)
			{
				ImGui::SameLine();
			}
			column = (column + 1) % columns;
			ImGui::PushID(static_cast<int>(index));
			ImGui::InvisibleButton("##sprite", ImVec2(width, width));
			if (ImGui::IsItemVisible())
			{
				const ImVec2 min = ImGui::GetItemRectMin();
				const ImVec2 max = ImGui::GetItemRectMax();
				const bool hovered = ImGui::IsItemHovered();
				if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
				{
					AddFrame(region.id);
				}
				drawList->AddRectFilled(min, max, chrome::U32(spriteui::kArtBacking), 2.0f);
				if (m_previewTextureId != 0)
				{
					const spriteui::CrispPixels crisp(drawList);
					spriteui::AddSprite(drawList, m_previewTextureId, region.uvRect, region.pixelSize, min, max);
				}
				if (hovered)
				{
					drawList->AddRect(min, max, chrome::U32(chrome::kAccentHi), 2.0f, 0, 2.0f);
				}
				ImGui::SetItemTooltip("%s\n%d x %d", region.name.c_str(), region.pixelRect.width, region.pixelRect.height);
			}
			if (ImGui::BeginDragDropSource())
			{
				const auto payload = static_cast<std::uint32_t>(index);
				ImGui::SetDragDropPayload(kSpriteRegionPayload, &payload, sizeof(payload));
				ImGui::Text("%s  %s", ICON_FA_IMAGE, region.name.c_str());
				ImGui::EndDragDropSource();
			}
			ImGui::PopID();
		}
		ImGui::PopStyleVar();
		if (!many)
		{
			tools();
		}
	}

	void SpriteAnimationPanel::DrawEvents()
	{
		const bool open = iw::SectionHeader(ICON_FA_BOLT "  Events");
		iw::SectionNote(m_animation.events.empty() ? "None" : std::format("{}", m_animation.events.size()).c_str());
		if (!open)
		{
			return;
		}
		ImGui::TextDisabled("Scripts hear about these when their frame is reached.");
		for (std::size_t index = 0; index < m_animation.events.size(); ++index)
		{
			ImGui::PushID(static_cast<int>(index));
			if (ImGui::Selectable(std::format("Frame {}   {}###event", m_animation.events[index].frameIndex + 1, m_animation.events[index].name).c_str(), m_selectedEvent == static_cast<std::int32_t>(index)))
			{
				m_selectedEvent = static_cast<std::int32_t>(index);
			}
			ImGui::PopID();
		}
		if (m_selectedEvent >= 0 && m_selectedEvent < static_cast<std::int32_t>(m_animation.events.size()))
		{
			auto& event = m_animation.events[static_cast<std::size_t>(m_selectedEvent)];
			int frame = static_cast<int>(event.frameIndex) + 1;
			if (iw::PropInt("Frame", &frame, 0.1f, 1, std::max(1, static_cast<int>(m_animation.frames.size()))))
			{
				event.frameIndex = static_cast<std::uint32_t>(std::clamp(frame, 1, std::max(1, static_cast<int>(m_animation.frames.size()))) - 1);
			}
			iw::PropInputText("Name", event.name);
			iw::PropInputText("Value", event.payload);
		}
		if (chrome::GhostButton(ICON_FA_PLUS "  Add event", ImVec2(0.0f, 0.0f), chrome::kAccentHi))
		{
			m_animation.events.push_back({m_selectedFrame >= 0 ? static_cast<std::uint32_t>(m_selectedFrame) : 0u, "Event", {}});
			m_selectedEvent = static_cast<std::int32_t>(m_animation.events.size() - 1);
		}
		if (m_selectedEvent >= 0)
		{
			ImGui::SameLine();
			if (chrome::GhostButton(ICON_FA_TRASH "  Delete", ImVec2(0.0f, 0.0f), chrome::kError))
			{
				m_animation.events.erase(m_animation.events.begin() + m_selectedEvent);
				m_selectedEvent = -1;
			}
		}
	}

	void SpriteAnimationPanel::DrawFooter(app::LayerContext& context)
	{
		ImGui::BeginDisabled(m_animationPath.empty());
		if (chrome::PrimaryButton(ICON_FA_FLOPPY_DISK "  Save"))
		{
			SaveAnimation(context);
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		const auto* selection = context.TryGet<SceneSelection>();
		ImGui::BeginDisabled(selection == nullptr || !selection->LastEntityPrimary().IsValid() || m_animationPath.empty());
		if (chrome::OutlineButton(ICON_FA_LINK "  Assign to selected entity"))
		{
			AssignToEntity(context);
		}
		ImGui::SetItemTooltip("Plays this clip on the entity. Adds what it needs to show a sprite.");
		ImGui::EndDisabled();
		if (!m_status.empty())
		{
			ImGui::SameLine();
			ImGui::AlignTextToFramePadding();
			ImGui::TextColored(m_statusError ? chrome::kError : chrome::kMuted, "%s", m_status.c_str());
			ImGui::SetItemTooltip("%s", m_status.c_str());
		}
	}

	void SpriteAnimationPanel::AssignToEntity(app::LayerContext& context)
	{
		const Entity target = context.Get<SceneSelection>().LastEntityPrimary();
		World& world = context.Get<World>();
		// Assigning adds up to three components and rewrites the sprite renderer's
		// fields. All of it is scene data, so it belongs in history as ONE entry -
		// otherwise Ctrl+Z after an accidental assign undoes an unrelated edit.
		auto* assignUndo = context.services.TryGet<UndoStack>();
		UndoStack::ScopedGroup assignGroup(assignUndo, "Assign Animation");
		const auto recordAdd = [&](bool alreadyPresent, const char* componentName)
		{
			if (!alreadyPresent && assignUndo != nullptr)
			{
				assignUndo->Record(std::make_unique<AddComponentCommand>(target.id, componentName));
			}
		};
		// Components that were already there are rewritten rather than added, so the add command
		// does not cover them: a before and after pair does.
		const auto capture = [&](const char* componentName, nlohmann::json& fields, bool& reflected) { return assignUndo != nullptr && CaptureComponentFields(world, target, componentName, context.services, fields, reflected); };
		const auto recordChange = [&](const char* componentName, nlohmann::json before)
		{
			nlohmann::json after;
			bool reflected = false;
			if (capture(componentName, after, reflected) && after != before)
			{
				assignUndo->Record(std::make_unique<SetComponentCommand>(target.id, componentName, std::move(before), std::move(after), reflected));
			}
		};
		nlohmann::json rendererBefore;
		nlohmann::json animatorBefore;
		bool reflected = false;
		const bool hadRenderer = world.Has<SpriteRendererComponent>(target);
		const bool hadAnimator = world.Has<SpriteAnimatorComponent>(target);
		if (hadRenderer)
		{
			(void) capture("Sprite Renderer", rendererBefore, reflected);
		}
		if (hadAnimator)
		{
			(void) capture("Sprite Animator", animatorBefore, reflected);
		}

		recordAdd(world.Has<TransformComponent>(target), "Transform");
		if (!world.Has<TransformComponent>(target))
		{
			world.Emplace<TransformComponent>(target);
		}
		recordAdd(hadRenderer, "Sprite Renderer");
		if (!hadRenderer)
		{
			world.Emplace<SpriteRendererComponent>(target);
		}
		recordAdd(hadAnimator, "Sprite Animator");
		auto& renderer = world.Get<SpriteRendererComponent>(target);
		if (!m_animation.frames.empty())
		{
			if (const SpriteRegion* region = m_atlas.Find(m_animation.frames.front().spriteId); region != nullptr)
			{
				renderer.texturePath = m_atlas.texturePath;
				renderer.atlasPath = m_atlasPath;
				renderer.spriteId = region->id;
				renderer.uvRect = region->uvRect;
				renderer.pixelSize = region->pixelSize;
				renderer.pivot = region->pivot;
				renderer.pixelsPerUnit = m_atlas.pixelsPerUnit;
				renderer.visible = true;
			}
		}
		world.EmplaceOrReplace<SpriteAnimatorComponent>(target, SpriteAnimatorComponent{.animationPath = m_animationPath});
		if (hadRenderer)
		{
			recordChange("Sprite Renderer", std::move(rendererBefore));
		}
		if (hadAnimator)
		{
			recordChange("Sprite Animator", std::move(animatorBefore));
		}
		m_status = "Assigned";
		m_statusError = false;
	}

	std::uint64_t SpriteAnimationPanel::AnimationSignature() const
	{
		editor::DocumentHash hash;
		hash.Add(m_animation.name);
		hash.Add(m_animation.atlasPath);
		hash.Add(static_cast<std::int64_t>(m_animation.loopMode));
		hash.Add(static_cast<std::int64_t>(m_animation.frames.size()));
		for (const SpriteAnimationFrame& frame: m_animation.frames)
		{
			hash.Add(static_cast<std::int64_t>(frame.spriteId.value));
			hash.Add(frame.durationSeconds);
		}
		for (const SpriteAnimationEvent& event: m_animation.events)
		{
			hash.Add(static_cast<std::int64_t>(event.frameIndex));
			hash.Add(event.name);
			hash.Add(event.payload);
		}
		return hash.Value();
	}

	bool SpriteAnimationPanel::AnimationDirty() const
	{
		return !m_animationPath.empty() && AnimationSignature() != m_savedAnimationSignature;
	}

	void SpriteAnimationPanel::AddFrame(const AssetObjectId sprite)
	{
		m_animation.frames.push_back({sprite, m_animation.frames.empty() ? 0.1f : m_animation.frames.back().durationSeconds});
	}

	void SpriteAnimationPanel::MoveFrame(const std::size_t from, const std::size_t to)
	{
		if (from == to || from >= m_animation.frames.size() || to >= m_animation.frames.size())
		{
			return;
		}
		const auto at = m_animation.frames.begin();
		if (from < to)
		{
			std::rotate(at + static_cast<std::ptrdiff_t>(from), at + static_cast<std::ptrdiff_t>(from) + 1, at + static_cast<std::ptrdiff_t>(to) + 1);
		}
		else
		{
			std::rotate(at + static_cast<std::ptrdiff_t>(to), at + static_cast<std::ptrdiff_t>(from), at + static_cast<std::ptrdiff_t>(from) + 1);
		}
		for (SpriteAnimationEvent& event: m_animation.events)
		{
			const std::size_t index = event.frameIndex;
			if (index == from)
			{
				event.frameIndex = static_cast<std::uint32_t>(to);
			}
			else if (from < to && index > from && index <= to)
			{
				--event.frameIndex;
			}
			else if (to < from && index >= to && index < from)
			{
				++event.frameIndex;
			}
		}
		m_selectedFrame = m_selectedFrame >= 0 ? static_cast<std::int32_t>(to) : -1;
		m_previewFrame = static_cast<std::uint32_t>(to);
	}

	void SpriteAnimationPanel::DeleteFrame(const std::size_t index)
	{
		m_animation.frames.erase(m_animation.frames.begin() + static_cast<std::ptrdiff_t>(index));
		std::erase_if(m_animation.events, [index](const SpriteAnimationEvent& event) { return event.frameIndex == index; });
		for (SpriteAnimationEvent& event: m_animation.events)
		{
			if (event.frameIndex > index)
			{
				--event.frameIndex;
			}
		}
		m_selectedEvent = -1;
		m_selectedFrame = std::min(m_selectedFrame, static_cast<std::int32_t>(m_animation.frames.size()) - 1);
		m_previewFrame = m_animation.frames.empty() ? 0u : std::min(m_previewFrame, static_cast<std::uint32_t>(m_animation.frames.size() - 1));
	}

	void SpriteAnimationPanel::DrawUnsavedAnimationPrompt(app::LayerContext& context)
	{
		if (m_pendingAnimationPath.empty())
		{
			return;
		}
		ImGui::OpenPopup("Unsaved animation##animSwitch");
		if (ImGui::BeginPopupModal("Unsaved animation##animSwitch", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			ImGui::Text("%s has unsaved changes.", spriteui::DisplayName(m_animationPath).c_str());
			ImGui::TextDisabled("Opening another file will lose them.");
			ImGui::Spacing();
			const bool save = chrome::PrimaryButton(ICON_FA_FLOPPY_DISK "  Save and open", ImVec2(150.0f, 0.0f));
			ImGui::SameLine();
			const bool discard = chrome::GhostButton("Discard", ImVec2(110.0f, 0.0f));
			ImGui::SameLine();
			const bool keep = chrome::GhostButton("Keep editing", ImVec2(130.0f, 0.0f));
			if (save || discard || keep)
			{
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
			if (!save && !discard && !keep)
			{
				return;
			}

			const std::string next = std::exchange(m_pendingAnimationPath, {});
			if (save)
			{
				SaveAnimation(context);
			}
			if (discard)
			{
				m_savedAnimationSignature = AnimationSignature();
			}
			// A save that failed leaves the work where it is, with the reason in the footer.
			if (!keep && !AnimationDirty())
			{
				Open(context, next);
			}
		}
	}

	void SpriteAnimationPanel::Open(app::LayerContext& context, std::string path)
	{
		if (path.empty())
		{
			return;
		}
		// Timing a clip frame by frame is slow work with no undo for the file.
		if (AnimationDirty())
		{
			m_pendingAnimationPath = std::move(path);
			return;
		}
		// An edit in flight belongs to the clip that is being left.
		m_animUndoActive = false;
		m_previewPlaying = false;
		if (!spriteui::MatchesRole(spriteui::AssetRole::Atlas, path))
		{
			LoadAnimation(context, std::move(path));
			return;
		}

		// A new clip, under a name no other clip has.
		m_animation = {};
		m_animationPath = spriteui::CompanionPath(path, ".spriteanim.toml");
		for (int number = 2; io::FileSystem::Exists(m_animationPath); ++number)
		{
			m_animationPath = spriteui::CompanionPath(path, std::format("-{}.spriteanim.toml", number));
		}
		m_animation.name = spriteui::DisplayName(path).substr(0, spriteui::DisplayName(path).find('.'));
		m_selectedFrame = -1;
		m_selectedEvent = -1;
		m_previewFrame = 0;
		LoadAtlas(context, std::move(path));
		m_savedAnimationSignature = AnimationSignature();
	}

	void SpriteAnimationPanel::LoadAnimation(app::LayerContext& context, std::string path)
	{
		const auto loaded = context.Get<SpriteAssetStore>().LoadAnimation(path);
		if (!loaded.has_value())
		{
			m_status = loaded.error().ToString();
			m_statusError = true;
			return;
		}
		m_status.clear();
		m_statusError = false;
		m_animationPath = std::move(path);
		m_animation = **loaded;
		m_savedAnimationSignature = AnimationSignature();
		m_selectedFrame = -1;
		m_selectedEvent = -1;
		m_previewFrame = 0;
		m_previewFrameTime = 0.0f;
		if (!m_animation.atlasPath.empty())
		{
			LoadAtlas(context, m_animation.atlasPath);
		}
		context.Get<AssetDatabase>().Register(MakeSpriteAnimationSource(m_animationPath), spriteui::DisplayName(m_animationPath));
	}

	void SpriteAnimationPanel::LoadAtlas(app::LayerContext& context, std::string path)
	{
		const auto atlas = context.Get<SpriteAssetStore>().LoadAtlas(path);
		if (!atlas.has_value())
		{
			m_status = atlas.error().ToString();
			m_statusError = true;
			return;
		}
		m_status.clear();
		m_statusError = false;
		m_atlasPath = std::move(path);
		m_atlas = **atlas;
		m_animation.atlasPath = m_atlasPath;
		LoadPreviewTexture(context);
		context.Get<AssetDatabase>().Register(MakeSpriteAtlasSource(m_atlasPath), spriteui::DisplayName(m_atlasPath));
	}

	void SpriteAnimationPanel::LoadPreviewTexture(app::LayerContext& context)
	{
		ReleasePreviewTexture(context);
		if (m_atlas.texturePath.empty())
		{
			return;
		}
		auto& textures = context.Get<AssetManager>().GetTextureRegistry();
		m_previewTexture = textures.Acquire(m_atlas.texturePath);
		const std::uint32_t slot = textures.ResolveSlot(m_previewTexture);
		if (auto* imgui = context.TryGet<ImguiSubsystem>())
		{
			for (const gpu::DebugTextureInfo& info: gpu::ResourceRegistry::ListDebugTextures())
			{
				if (!info.hasBindlessSampled || info.bindlessSampledSlot != slot || info.view == nullptr)
				{
					continue;
				}
				const ImTextureID id = imgui->RegisterTexture(info.view, gpu::ImageLayout::ShaderReadOnly);
				if (id != ImTextureID_Invalid)
				{
					m_previewTextureId = static_cast<std::uint64_t>(id);
				}
				break;
			}
		}
	}

	void SpriteAnimationPanel::ReleasePreviewTexture(app::LayerContext& context)
	{
		if (m_previewTextureId != 0)
		{
			if (auto* imgui = context.TryGet<ImguiSubsystem>())
			{
				imgui->UnregisterTexture(static_cast<ImTextureID>(m_previewTextureId));
			}
			m_previewTextureId = 0;
		}
		if (m_previewTexture.IsValid())
		{
			context.Get<AssetManager>().GetTextureRegistry().Release(m_previewTexture);
			m_previewTexture = {};
		}
	}

	void SpriteAnimationPanel::SaveAnimation(app::LayerContext& context)
	{
		m_animation.atlasPath = m_atlasPath;
		const auto saved = context.Get<SpriteAssetStore>().SaveAnimation(m_animationPath, m_animation);
		m_statusError = !saved.has_value();
		if (m_statusError)
		{
			m_status = saved.error().ToString();
			return;
		}
		context.Get<AssetDatabase>().Register(MakeSpriteAnimationSource(m_animationPath), spriteui::DisplayName(m_animationPath));
		m_savedAnimationSignature = AnimationSignature();
		m_status = "Saved";
	}

	void SpriteAnimationPanel::StepPreview(const int by)
	{
		const int count = static_cast<int>(m_animation.frames.size());
		m_previewPlaying = false;
		m_selectedFrame = -1;
		m_previewFrameTime = 0.0f;
		m_previewFrame = static_cast<std::uint32_t>((static_cast<int>(m_previewFrame) + by + count) % count);
	}

	void SpriteAnimationPanel::AdvancePreview(float dt)
	{
		if (m_animation.frames.empty() || dt <= 0.0f)
		{
			return;
		}
		m_previewFrame = std::min<std::uint32_t>(m_previewFrame, static_cast<std::uint32_t>(m_animation.frames.size() - 1));
		m_previewFrameTime += dt;
		for (std::uint32_t transitions = 0; transitions < 128; ++transitions)
		{
			const float duration = std::max(m_animation.frames[m_previewFrame].durationSeconds, 0.001f);
			if (m_previewFrameTime < duration)
			{
				break;
			}
			m_previewFrameTime -= duration;
			if (m_animation.loopMode == SpriteAnimationLoopMode::Loop)
			{
				m_previewFrame = (m_previewFrame + 1u) % static_cast<std::uint32_t>(m_animation.frames.size());
			}
			else if (m_animation.loopMode == SpriteAnimationLoopMode::PingPong && m_animation.frames.size() > 1)
			{
				std::int32_t next = static_cast<std::int32_t>(m_previewFrame) + m_previewDirection;
				if (next >= static_cast<std::int32_t>(m_animation.frames.size()))
				{
					m_previewDirection = -1;
					next = static_cast<std::int32_t>(m_animation.frames.size()) - 2;
				}
				else if (next < 0)
				{
					m_previewDirection = 1;
					next = 1;
				}
				m_previewFrame = static_cast<std::uint32_t>(next);
			}
			else if (m_previewFrame + 1u < m_animation.frames.size())
			{
				++m_previewFrame;
			}
			else
			{
				m_previewPlaying = false;
				m_previewFrameTime = m_animation.loopMode == SpriteAnimationLoopMode::Hold ? duration : 0.0f;
				break;
			}
		}
	}

	void SpriteAnimationPanel::CaptureAnimationBaseline()
	{
		if (!m_animUndoActive)
		{
			m_animUndoBaseline = m_animation;
			m_animUndoActive = true;
		}
	}

	void SpriteAnimationPanel::CommitAnimationEdit(app::LayerContext& context)
	{
		if (!m_animUndoActive || ImGui::IsMouseDown(ImGuiMouseButton_Left))
		{
			return; // wait for the interaction to finish
		}
		if (!AnimationsEqual(m_animation, m_animUndoBaseline))
		{
			if (auto* undo = context.services.TryGet<UndoStack>())
			{
				// The history outlives the clip: an edit of another one must not land in this one.
				undo->Record(std::make_unique<SpriteAnimationEditCommand>(m_animUndoBaseline,
				        m_animation,
				        [this, path = m_animationPath](const SpriteAnimationAsset& animation)
				        {
					        if (path == m_animationPath)
					        {
						        ApplyUndoneAnimation(animation);
					        }
				        }));
			}
		}
		m_animUndoActive = false;
	}

	void SpriteAnimationPanel::ApplyUndoneAnimation(const SpriteAnimationAsset& animation)
	{
		m_animation = animation;
		if (m_animation.frames.empty())
		{
			m_selectedFrame = -1;
			m_previewFrame = 0;
		}
		else
		{
			m_selectedFrame = std::min(m_selectedFrame, static_cast<std::int32_t>(m_animation.frames.size()) - 1);
			m_previewFrame = std::min<std::uint32_t>(m_previewFrame, static_cast<std::uint32_t>(m_animation.frames.size() - 1));
		}
		if (m_selectedEvent >= static_cast<std::int32_t>(m_animation.events.size()))
		{
			m_selectedEvent = -1;
		}
		m_previewFrameTime = 0.0f;
	}

	bool SpriteAnimationPanel::HasUnsavedWork(app::LayerContext& /*context*/) const
	{
		return AnimationDirty();
	}

	bool SpriteAnimationPanel::SaveUnsavedWork(app::LayerContext& context)
	{
		SaveAnimation(context);
		return !AnimationDirty();
	}
} // namespace aether::editor
