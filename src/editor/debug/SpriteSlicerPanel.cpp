#include "debug/SpriteSlicerPanel.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <format>
#include <optional>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include "assets/AssetDatabase.hpp"
#include "assets/AssetManager.hpp"
#include "assets/SpriteAssetStore.hpp"
#include "debug/EditorChrome.hpp"
#include "Icons.hpp"
#include "debug/InspectorWidgets.hpp"
#include "debug/SpriteAuthoringUi.hpp"
#include "debug/ViewportWidgets.hpp"
#include "editor/AsepriteSpriteImporter.hpp"
#include "gpu/ResourceRegistry.hpp"
#include "imgui/ImguiSubsystem.hpp"
#include "io/FileSystem.hpp"
#include "layers/AppLayer.hpp"
#include "material/TextureRegistry.hpp"

namespace aether::editor
{
	namespace
	{
		// Every pixel of a large texture as its own sprite would stall the editor.
		constexpr std::int64_t kMostSprites = 16384;

		[[nodiscard]] std::string FilenameSafe(std::string_view value)
		{
			std::string result(value);
			for (char& character: result)
			{
				const unsigned char code = static_cast<unsigned char>(character);
				if (!std::isalnum(code) && character != '-' && character != '_')
				{
					character = '_';
				}
			}
			return result.empty() ? "animation" : result;
		}

		// How many cells SliceGrid makes of these settings.
		[[nodiscard]] glm::ivec2 GridCells(const SpriteSliceSettings& grid, std::int32_t width, std::int32_t height)
		{
			const auto count = [](std::int32_t fixed, std::int32_t room, std::int32_t padding, std::int32_t spacing, std::int32_t cell) { return fixed > 0 ? fixed : std::max(room - padding * 2 + spacing, 0) / std::max(std::max(cell, 1) + spacing, 1); };
			return {count(grid.columns, width, grid.paddingX, grid.spacingX, grid.cellWidth), count(grid.rows, height, grid.paddingY, grid.spacingY, grid.cellHeight)};
		}

		[[nodiscard]] int PresetOf(const SpriteSliceSettings& grid)
		{
			return grid.cellWidth != grid.cellHeight ? 3 : grid.cellWidth == 16 ? 0 : grid.cellWidth == 32 ? 1 : grid.cellWidth == 64 ? 2 : 3;
		}

		bool PropPair(const char* label, std::int32_t* values, std::int32_t min, const char* tooltip)
		{
			iw::PropLabel(label);
			ImGui::PushID(label);
			const bool changed = ImGui::DragInt2("##pair", values, 0.2f, min, 8192, "%d", ImGuiSliderFlags_AlwaysClamp);
			ImGui::PopID();
			ImGui::SetItemTooltip("%s", tooltip);
			return changed;
		}

		struct PivotChoice
		{
			const char* name;
			glm::vec2 at;
		};
		constexpr std::array<PivotChoice, 9> kPivots{{
		        {"Centre", {0.5f, 0.5f}},
		        {"Bottom", {0.5f, 1.0f}},
		        {"Top", {0.5f, 0.0f}},
		        {"Left", {0.0f, 0.5f}},
		        {"Right", {1.0f, 0.5f}},
		        {"Top left", {0.0f, 0.0f}},
		        {"Top right", {1.0f, 0.0f}},
		        {"Bottom left", {0.0f, 1.0f}},
		        {"Bottom right", {1.0f, 1.0f}},
		}};
	} // namespace

	void SpriteSlicerPanel::OnDetach(app::LayerContext& context)
	{
		ReleasePreview(context);
	}

	void SpriteSlicerPanel::OnImGui(app::LayerContext& context)
	{
		ImGui::SetNextWindowSize(ImVec2(520.0f, 860.0f), ImGuiCond_FirstUseEver);
		if (!BeginWindow(UnsavedMark(AtlasDirty())))
		{
			ImGui::End();
			return;
		}
		DrawUnsavedAtlasPrompt(context);

		if (m_texturePath.empty())
		{
			chrome::EmptyState(ICON_FA_IMAGE, "Choose a picture to cut up", "Sprites are cut from one picture, and saved as an atlas beside it.");
			const char* label = ICON_FA_FOLDER_OPEN "  Open a picture";
			ImGui::SetCursorPosX(std::max(0.0f, (ImGui::GetWindowWidth() - chrome::ButtonWidth(label)) * 0.5f));
			if (const auto opened = spriteui::OpenAssetButton(context, label, {spriteui::AssetRole::Texture, spriteui::AssetRole::Atlas}); opened.changed)
			{
				Open(context, opened.path);
			}
			spriteui::DrawStatus(m_error, true);
			ImGui::End();
			return;
		}

		DrawHeader(context);
		const float footer = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y * 2.0f + 6.0f;
		ImGui::BeginChild("##slicer", ImVec2(0.0f, std::max(80.0f, ImGui::GetContentRegionAvail().y - footer)));
		DrawPreview(ImGui::GetContentRegionAvail().y * 0.5f);
		DrawGridSections();
		DrawSelectedSprite();
		DrawFileSections(context);
		ImGui::EndChild();

		ImGui::Separator();
		ImGui::Dummy(ImVec2(0.0f, 1.0f));
		DrawFooter(context);
		ImGui::End();
	}

	void SpriteSlicerPanel::DrawHeader(app::LayerContext& context)
	{
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(chrome::kSuccess, ICON_FA_IMAGE);
		ImGui::SameLine();
		ImGui::TextUnformatted(spriteui::DisplayName(m_texturePath).c_str());
		ImGui::SetItemTooltip("%s\nAtlas: %s", m_texturePath.c_str(), m_atlasPath.c_str());
		ImGui::SameLine();
		ImGui::TextDisabled("%d x %d", m_textureWidth, m_textureHeight);
		const char* change = ICON_FA_FOLDER_OPEN "  Change";
		chrome::SameLineOrWrap(chrome::ButtonWidth(change));
		ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - chrome::ButtonWidth(change)));
		if (const auto opened = spriteui::OpenAssetButton(context, change, {spriteui::AssetRole::Texture, spriteui::AssetRole::Atlas}); opened.changed)
		{
			Open(context, opened.path);
		}
	}

	void SpriteSlicerPanel::DrawPreview(const float mostHeight)
	{
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
		const ImVec2 size(width, std::clamp(width * static_cast<float>(m_textureHeight) / static_cast<float>(std::max(m_textureWidth, 1)), ImGui::GetFontSize() * 8.0f, std::max(ImGui::GetFontSize() * 8.0f, mostHeight)));
		const ImVec2 max(min.x + size.x, min.y + size.y);
		const ImVec2 origin = spriteui::ArtCanvas("##art", m_view, size, ImVec2(static_cast<float>(m_textureWidth), static_cast<float>(m_textureHeight)));
		const bool hovered = ImGui::IsItemHovered();
		const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
		const bool held = ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
		const float zoom = m_view.zoom;

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->PushClipRect(min, max, true);
		if (m_previewTextureId != 0)
		{
			const spriteui::CrispPixels crisp(drawList);
			drawList->AddImage(ImTextureRef(static_cast<ImTextureID>(m_previewTextureId)), origin, ImVec2(origin.x + static_cast<float>(m_textureWidth) * zoom, origin.y + static_cast<float>(m_textureHeight) * zoom));
		}
		const auto corners = [&](const SpritePixelRect& rect) { return std::pair(ImVec2(origin.x + static_cast<float>(rect.x) * zoom, origin.y + static_cast<float>(rect.y) * zoom), ImVec2(origin.x + static_cast<float>(rect.x + rect.width) * zoom, origin.y + static_cast<float>(rect.y + rect.height) * zoom)); };
		for (const SpriteRegion& region: m_atlas.sprites)
		{
			const auto [from, to] = corners(region.pixelRect);
			if (to.x - from.x >= 4.0f && to.x >= min.x && to.y >= min.y && from.x <= max.x && from.y <= max.y)
			{
				drawList->AddRect(from, ImVec2(to.x + 1.0f, to.y + 1.0f), chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.75f)));
			}
		}

		const ImVec2 mouse = ImGui::GetIO().MousePos;
		const glm::vec2 pixel{(mouse.x - origin.x) / zoom, (mouse.y - origin.y) / zoom};
		if (clicked && !ImGui::GetIO().KeyAlt)
		{
			const auto under = std::ranges::find_last_if(m_atlas.sprites, [&](const SpriteRegion& region) { return pixel.x >= region.pixelRect.x && pixel.y >= region.pixelRect.y && pixel.x < region.pixelRect.x + region.pixelRect.width && pixel.y < region.pixelRect.y + region.pixelRect.height; });
			m_selectedRegion = under.empty() ? -1 : static_cast<std::int32_t>(under.begin() - m_atlas.sprites.begin());
		}
		if (m_selectedRegion >= 0 && m_selectedRegion < static_cast<std::int32_t>(m_atlas.sprites.size()))
		{
			SpriteRegion& region = m_atlas.sprites[static_cast<std::size_t>(m_selectedRegion)];
			if (held && ImGui::GetIO().KeyAlt && region.pixelRect.width > 0 && region.pixelRect.height > 0)
			{
				region.pivot = glm::clamp((pixel - glm::vec2(region.pixelRect.x, region.pixelRect.y)) / glm::vec2(region.pixelRect.width, region.pixelRect.height), glm::vec2(0.0f), glm::vec2(1.0f));
			}
			const auto [from, to] = corners(region.pixelRect);
			drawList->AddRect(ImVec2(from.x - 1.0f, from.y - 1.0f), ImVec2(to.x + 2.0f, to.y + 2.0f), chrome::U32(chrome::WithAlpha(chrome::kBg, 0.8f)), 0.0f, 0, 4.0f);
			drawList->AddRect(from, ImVec2(to.x + 1.0f, to.y + 1.0f), chrome::U32(chrome::kText), 0.0f, 0, 2.0f);
			const ImVec2 pivot(from.x + region.pivot.x * (to.x - from.x), from.y + region.pivot.y * (to.y - from.y));
			drawList->AddCircleFilled(pivot, 4.5f, chrome::U32(chrome::kBg));
			drawList->AddCircleFilled(pivot, 3.0f, chrome::U32(chrome::kAccentHi));
		}
		drawList->PopClipRect();
		if (hovered && !held)
		{
			ImGui::SetItemTooltip("Click a sprite to edit it. Alt-drag sets its pivot.\nThe wheel zooms, a middle drag moves the picture.");
		}
		spriteui::OverlayFit(m_view, min, size);
	}

	void SpriteSlicerPanel::DrawGridSections()
	{
		SpriteSliceSettings grid = m_atlas.sliceSettings;
		bool changed = false;
		if (iw::SectionHeader(ICON_FA_OBJECT_GROUP "  Cut into a grid", ImGuiTreeNodeFlags_DefaultOpen))
		{
			iw::PropLabel("Cell size");
			if (viewportui::Segments("##cell", {"16", "32", "64", "Custom"}, m_preset) && m_preset < 3)
			{
				grid.cellWidth = grid.cellHeight = 16 << m_preset;
				grid.columns = grid.rows = 0;
				changed = true;
			}
			ImGui::SameLine();
			ImGui::AlignTextToFramePadding();
			ImGui::TextDisabled("pixels");
			if (m_preset == 3)
			{
				changed |= PropPair("Width, height", &grid.cellWidth, 1, "The size of one cell");
			}

			const glm::ivec2 cells = GridCells(m_atlas.sliceSettings, m_textureWidth, m_textureHeight);
			const std::size_t count = m_atlas.sprites.size();
			iw::PropLabel("Result");
			if (static_cast<std::size_t>(cells.x) * static_cast<std::size_t>(cells.y) == count)
			{
				ImGui::Text("%d across, %d down", cells.x, cells.y);
				ImGui::SameLine();
			}
			ImGui::TextDisabled("%zu %s", count, count == 1 ? "sprite" : "sprites");
			if (m_uncut.has_value() && AtlasSignature() == m_cutSignature && m_uncut->sprites.size() > 0)
			{
				const char* undo = ICON_FA_ROTATE_LEFT "  Put back";
				chrome::SameLineOrWrap(chrome::ButtonWidth(undo));
				if (chrome::GhostButton(undo, ImVec2(0.0f, 0.0f), chrome::kAccentHi))
				{
					UseAtlas(*m_uncut);
					m_uncut.reset();
					return;
				}
				ImGui::SetItemTooltip("Back to the %zu sprites from before the grid was changed", m_uncut->sprites.size());
			}

			iw::PropLabel("Trim edges");
			changed |= ImGui::Checkbox("##trim", &grid.trimAlpha);
			ImGui::SameLine();
			ImGui::TextDisabled("Drop empty pixels round each sprite");
			if (grid.trimAlpha)
			{
				int threshold = grid.alphaThreshold;
				if (iw::PropInt("Empty below", &threshold, 0.5f, 0, 255, "Pixels with less alpha than this count as empty"))
				{
					grid.alphaThreshold = static_cast<std::uint8_t>(std::clamp(threshold, 0, 255));
					changed = true;
				}
			}
		}

		if (iw::SectionHeader(ICON_FA_SLIDERS "  Padding, spacing and origin"))
		{
			changed |= PropPair("Padding", &grid.paddingX, 0, "Empty pixels round the edge of the picture");
			changed |= PropPair("Spacing", &grid.spacingX, 0, "Empty pixels between cells");
			changed |= PropPair("Columns, rows", &grid.columns, 0, "0 takes as many as fit");
			int origin = static_cast<int>(grid.origin);
			constexpr const char* kOrigins[] = {"Top left", "Bottom left"};
			if (iw::PropCombo("Counts from", &origin, kOrigins, 2))
			{
				grid.origin = static_cast<SpriteSliceOrigin>(origin);
				changed = true;
			}
			iw::PropFloat("Pixels per unit", &m_atlas.pixelsPerUnit, 1.0f, 0.001f, 10000.0f, "%.0f", "How many pixels make one unit of the world");
		}
		if (changed)
		{
			Recut(grid);
		}
	}

	void SpriteSlicerPanel::Recut(const SpriteSliceSettings& settings)
	{
		const glm::ivec2 cells = GridCells(settings, m_textureWidth, m_textureHeight);
		if (static_cast<std::int64_t>(cells.x) * cells.y > kMostSprites)
		{
			m_error = std::format("Cells that small make {} x {} sprites. The most is {}.", cells.x, cells.y, kMostSprites);
			return;
		}
		// Every cut in a row starts from the same atlas, so trying 64 and going back to 16 keeps
		// the names and pivots the 16 pixel sprites had.
		if (!m_uncut.has_value() || AtlasSignature() != m_cutSignature)
		{
			m_uncut = m_atlas;
		}
		SpriteAtlasAsset cut = SpriteAtlasAsset::SliceGrid(m_texturePath, m_textureWidth, m_textureHeight, settings, &*m_uncut, m_rgbaPixels);
		cut.pixelsPerUnit = m_atlas.pixelsPerUnit;
		cut.importPreset = settings.cellWidth == settings.cellHeight && m_preset < 3 ? std::format("grid-{}", settings.cellWidth) : "custom";
		cut.importProvenance = m_atlas.importProvenance;
		m_atlas = std::move(cut);
		m_selectedRegion = m_atlas.sprites.empty() ? -1 : std::clamp(m_selectedRegion, 0, static_cast<std::int32_t>(m_atlas.sprites.size()) - 1);
		m_cutSignature = AtlasSignature();
		m_error.clear();
	}

	void SpriteSlicerPanel::UseAtlas(SpriteAtlasAsset atlas)
	{
		m_atlas = std::move(atlas);
		m_selectedRegion = m_atlas.sprites.empty() ? -1 : 0;
		m_preset = PresetOf(m_atlas.sliceSettings);
	}

	void SpriteSlicerPanel::DrawSelectedSprite()
	{
		const bool open = iw::SectionHeader(ICON_FA_IMAGE "  Selected sprite", ImGuiTreeNodeFlags_DefaultOpen);
		const ImVec2 headerMin = ImGui::GetItemRectMin();
		const ImVec2 headerMax = ImGui::GetItemRectMax();
		const ImVec2 after = ImGui::GetCursorScreenPos();
		const bool any = m_selectedRegion >= 0 && m_selectedRegion < static_cast<std::int32_t>(m_atlas.sprites.size());

		const float edge = ImGui::GetFrameHeight();
		ImGui::SetCursorScreenPos(ImVec2(headerMax.x - edge * 3.0f - 8.0f, headerMin.y + (headerMax.y - headerMin.y - edge) * 0.5f));
		const auto added = [this]
		{
			m_atlas.RecalculateUvs(m_textureWidth, m_textureHeight);
			m_selectedRegion = static_cast<std::int32_t>(m_atlas.sprites.size() - 1);
		};
		if (chrome::GhostIconButton(ICON_FA_PLUS, "##add", ImVec2(edge, edge)))
		{
			(void) m_atlas.AddManualRegion({0, 0, std::min(32, m_textureWidth), std::min(32, m_textureHeight)}, "Sprite");
			added();
		}
		ImGui::SetItemTooltip("Add a sprite by hand");
		ImGui::SameLine(0.0f, 2.0f);
		ImGui::BeginDisabled(!any);
		if (chrome::GhostIconButton(ICON_FA_COPY, "##copy", ImVec2(edge, edge)))
		{
			const SpriteRegion source = m_atlas.sprites[static_cast<std::size_t>(m_selectedRegion)];
			SpriteRegion& copy = m_atlas.AddManualRegion(source.pixelRect, source.name + " Copy");
			copy.pivot = source.pivot;
			copy.border = source.border;
			copy.collisionOutline = source.collisionOutline;
			added();
		}
		ImGui::SetItemTooltip("Duplicate");
		ImGui::SameLine(0.0f, 2.0f);
		const bool remove = chrome::GhostIconButton(ICON_FA_TRASH, "##delete", ImVec2(edge, edge), chrome::kError);
		ImGui::SetItemTooltip("Delete");
		ImGui::EndDisabled();
		ImGui::SetCursorScreenPos(after);
		if (remove)
		{
			m_atlas.Remove(m_atlas.sprites[static_cast<std::size_t>(m_selectedRegion)].id);
			m_selectedRegion = std::min(m_selectedRegion, static_cast<std::int32_t>(m_atlas.sprites.size()) - 1);
			return;
		}
		if (!open)
		{
			return;
		}
		if (m_selectedRegion < 0 || m_selectedRegion >= static_cast<std::int32_t>(m_atlas.sprites.size()))
		{
			ImGui::TextDisabled("Click a sprite in the picture to edit it.");
			return;
		}

		SpriteRegion& region = m_atlas.sprites[static_cast<std::size_t>(m_selectedRegion)];
		const float side = ImGui::GetFrameHeightWithSpacing() * 3.0f - ImGui::GetStyle().ItemSpacing.y;
		const ImVec2 thumb = ImGui::GetCursorScreenPos();
		const ImVec2 thumbMax(thumb.x + side, thumb.y + side);
		ImGui::Dummy(ImVec2(side, side));
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(thumb, thumbMax, chrome::U32(spriteui::kArtBacking), 2.0f);
		if (m_previewTextureId != 0)
		{
			const spriteui::CrispPixels crisp(drawList);
			spriteui::AddSprite(drawList, m_previewTextureId, region.uvRect, region.pixelSize, thumb, thumbMax);
		}

		ImGui::SameLine(0.0f, 12.0f);
		if (ImGui::BeginTable("##sprite", 2, ImGuiTableFlags_NoSavedSettings))
		{
			ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("Custom").x + 10.0f);
			ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch);
			const auto field = [](const char* label)
			{
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				ImGui::AlignTextToFramePadding();
				ImGui::TextDisabled("%s", label);
				ImGui::TableNextColumn();
				ImGui::SetNextItemWidth(-1.0f);
			};
			field("Name");
			ImGui::InputText("##name", &region.name);

			field("Pivot");
			const auto at = std::ranges::find_if(kPivots, [&](const PivotChoice& choice) { return choice.at == region.pivot; });
			if (ImGui::BeginCombo("##pivot", at != kPivots.end() ? at->name : "Custom"))
			{
				for (const PivotChoice& choice: kPivots)
				{
					if (ImGui::Selectable(choice.name, choice.at == region.pivot))
					{
						region.pivot = choice.at;
					}
				}
				ImGui::EndCombo();
			}
			ImGui::SetItemTooltip("The point that sits on the entity's position.\nAlt-drag in the picture to place it freely.");
			if (at == kPivots.end())
			{
				field("");
				ImGui::DragFloat2("##pivotAt", &region.pivot.x, 0.005f, 0.0f, 1.0f, "%.2f");
			}

			field("Area");
			std::int32_t rect[4] = {region.pixelRect.x, region.pixelRect.y, region.pixelRect.width, region.pixelRect.height};
			if (ImGui::DragInt4("##area", rect, 0.2f, 0, 16384))
			{
				region.pixelRect = {std::clamp(rect[0], 0, m_textureWidth - 1), std::clamp(rect[1], 0, m_textureHeight - 1), std::max(rect[2], 1), std::max(rect[3], 1)};
				region.pixelRect.width = std::min(region.pixelRect.width, m_textureWidth - region.pixelRect.x);
				region.pixelRect.height = std::min(region.pixelRect.height, m_textureHeight - region.pixelRect.y);
				m_atlas.RecalculateUvs(m_textureWidth, m_textureHeight);
			}
			ImGui::SetItemTooltip("Left, top, width and height, in pixels");
			ImGui::EndTable();
		}

		if (ImGui::TreeNode("Stretching and collision"))
		{
			iw::PropLabel("Fixed edges");
			ImGui::DragFloat4("##border", &region.border.x, 0.2f, 0.0f, 4096.0f, "%.0f");
			ImGui::SetItemTooltip("Left, top, right and bottom pixels that keep their size when the sprite is stretched");
			iw::PropText("Outline", region.collisionOutline.empty() ? "None" : "%zu points", region.collisionOutline.size());
			ImGui::SameLine();
			if (chrome::GhostButton(region.collisionOutline.empty() ? "Use a box" : "Clear", ImVec2(0.0f, 0.0f), chrome::kAccentHi))
			{
				if (region.collisionOutline.empty())
				{
					region.collisionOutline = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
				}
				else
				{
					region.collisionOutline.clear();
				}
			}
			ImGui::TreePop();
		}
	}

	void SpriteSlicerPanel::DrawFileSections(app::LayerContext& context)
	{
		if (iw::SectionHeader(ICON_FA_FOLDER_OPEN "  Import from Aseprite"))
		{
			if (const spriteui::AssetSlotChange aseprite = spriteui::DrawAssetSlot(context, "asepriteJson", ICON_FA_FILE, "Aseprite JSON", m_asepritePath, spriteui::AssetRole::AsepriteJson, "Select or drop exported JSON", true); aseprite.changed)
			{
				m_asepritePath = aseprite.path;
				if (!m_asepritePath.empty())
				{
					ImportAseprite(context, m_asepritePath);
				}
			}
			ImGui::TextDisabled("Takes its slices as sprites and its tags as animations.");
		}
		if (iw::SectionHeader(ICON_FA_FILE "  Where it is saved"))
		{
			iw::PropInputText("Atlas file", m_atlasPath);
		}
	}

	void SpriteSlicerPanel::DrawFooter(app::LayerContext& context)
	{
		if (const std::uint64_t now = AtlasSignature(); now != m_diagnosedSignature)
		{
			m_diagnostics = CompareSpriteAtlasReimport(m_saved, m_atlas);
			m_diagnosedSignature = now;
		}
		const char* save = ICON_FA_FLOPPY_DISK "  Save Atlas";
		const bool risk = m_diagnostics.HasReferenceRisk();
		const bool warn = risk || !m_error.empty();
		const std::size_t count = m_atlas.sprites.size();
		const std::string note = !m_error.empty()     ? m_error
		                         : m_saved.sprites.empty() ? std::format("New atlas, {} sprites", count)
		                         : risk                    ? std::format("Removes {} sprites the game may use", m_diagnostics.removed)
		                         : m_diagnostics.added > 0 ? std::format("Keeps all {} sprites, adds {}", m_diagnostics.preserved, m_diagnostics.added)
		                                                   : std::format("Keeps all {} sprites the game already uses", m_diagnostics.preserved);
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(!m_error.empty() ? chrome::kError : risk ? chrome::kWarning : chrome::kSuccess, warn ? ICON_FA_TRIANGLE_EXCLAMATION : ICON_FA_CIRCLE_CHECK);
		ImGui::SameLine();
		const ImVec2 at = ImGui::GetCursorScreenPos();
		const float room = ImGui::GetContentRegionAvail().x - chrome::ButtonWidth(save) - 10.0f;
		ImGui::PushClipRect(at, ImVec2(at.x + room, at.y + ImGui::GetFrameHeight()), true);
		ImGui::TextDisabled("%s", note.c_str());
		ImGui::PopClipRect();
		ImGui::SetItemTooltip("%s", note.c_str());
		ImGui::SameLine(std::max(0.0f, ImGui::GetContentRegionMax().x - chrome::ButtonWidth(save)));
		ImGui::BeginDisabled(m_atlasPath.empty());
		if (chrome::PrimaryButton(save))
		{
			SaveAtlas(context);
		}
		ImGui::EndDisabled();
	}

	void SpriteSlicerPanel::Open(app::LayerContext& context, std::string path)
	{
		if (path.empty())
		{
			return;
		}
		// Slicing an atlas is a lot of manual work and there is no undo for the file, so a
		// switch never discards it silently.
		if (AtlasDirty())
		{
			m_pendingPath = std::move(path);
			return;
		}
		m_error.clear();
		m_view = {};
		if (spriteui::MatchesRole(spriteui::AssetRole::Atlas, path))
		{
			LoadAtlas(context, std::move(path));
			return;
		}
		// The atlas this texture already has. Starting a new one here would save over it.
		const std::string companion = spriteui::CompanionPath(path, ".spriteatlas.toml");
		if (io::FileSystem::Exists(companion))
		{
			LoadAtlas(context, companion);
			return;
		}
		m_atlasPath = companion;
		m_uncut.reset();
		m_saved = {};
		UseAtlas({});
		SetSource(context, std::move(path));
		if (!m_rgbaPixels.empty())
		{
			Recut(m_atlas.sliceSettings);
			m_uncut.reset();
		}
		// Only looked at so far: nothing to lose yet.
		m_savedSignature = AtlasSignature();
		m_diagnosedSignature = 0;
	}

	void SpriteSlicerPanel::SetSource(app::LayerContext& context, std::string path)
	{
		ReleasePreview(context);
		m_texturePath = std::move(path);
		m_rgbaPixels.clear();
		const auto decoded = DecodeSpriteSourceImage(m_texturePath);
		if (!decoded.has_value())
		{
			m_error = decoded.error().ToString();
			return;
		}
		m_textureWidth = decoded->width;
		m_textureHeight = decoded->height;
		m_rgbaPixels = decoded->rgbaPixels;

		auto& textures = context.Get<AssetManager>().GetTextureRegistry();
		m_previewTexture = textures.Acquire(m_texturePath);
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
					m_textureWidth = static_cast<std::int32_t>(info.extent.width);
					m_textureHeight = static_cast<std::int32_t>(info.extent.height);
				}
				break;
			}
		}
		m_atlas.texturePath = m_texturePath;
		m_atlas.textureWidth = m_textureWidth;
		m_atlas.textureHeight = m_textureHeight;
		context.Get<AssetDatabase>().Register(MakeTextureSource(m_texturePath), spriteui::DisplayName(m_texturePath));
	}

	std::uint64_t SpriteSlicerPanel::AtlasSignature() const
	{
		// Everything an author can change and would hate to lose.
		editor::DocumentHash hash;
		hash.Add(m_atlas.texturePath);
		hash.Add(m_atlas.pixelsPerUnit);
		const SpriteSliceSettings& grid = m_atlas.sliceSettings;
		for (const int value: {grid.cellWidth, grid.cellHeight, grid.columns, grid.rows, grid.paddingX, grid.paddingY, grid.spacingX, grid.spacingY, static_cast<int>(grid.origin), static_cast<int>(grid.trimAlpha), static_cast<int>(grid.alphaThreshold)})
		{
			hash.Add(static_cast<std::int64_t>(value));
		}
		hash.Add(static_cast<std::int64_t>(m_atlas.sprites.size()));
		for (const SpriteRegion& region: m_atlas.sprites)
		{
			hash.Add(region.name);
			hash.Add(static_cast<std::int64_t>(region.pixelRect.x));
			hash.Add(static_cast<std::int64_t>(region.pixelRect.y));
			hash.Add(static_cast<std::int64_t>(region.pixelRect.width));
			hash.Add(static_cast<std::int64_t>(region.pixelRect.height));
			hash.Add(region.pivot.x);
			hash.Add(region.pivot.y);
			hash.Add(region.border.x);
			hash.Add(region.border.y);
			hash.Add(region.border.z);
			hash.Add(region.border.w);
			hash.Add(static_cast<std::int64_t>(region.collisionOutline.size()));
		}
		return hash.Value();
	}

	bool SpriteSlicerPanel::AtlasDirty() const
	{
		return !m_texturePath.empty() && !m_atlasPath.empty() && AtlasSignature() != m_savedSignature;
	}

	void SpriteSlicerPanel::DrawUnsavedAtlasPrompt(app::LayerContext& context)
	{
		if (m_pendingPath.empty())
		{
			return;
		}
		ImGui::OpenPopup("Unsaved atlas##sliceSwitch");
		if (ImGui::BeginPopupModal("Unsaved atlas##sliceSwitch", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			ImGui::Text("%s has unsaved sprites.", spriteui::DisplayName(m_atlasPath).c_str());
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

			const std::string next = std::exchange(m_pendingPath, {});
			if (save)
			{
				SaveAtlas(context);
			}
			if (discard)
			{
				m_savedSignature = AtlasSignature();
			}
			// A save that failed leaves the work where it is, with the reason in the footer.
			if (!keep && !AtlasDirty())
			{
				Open(context, next);
			}
		}
	}

	void SpriteSlicerPanel::LoadAtlas(app::LayerContext& context, std::string path)
	{
		const auto loaded = context.Get<SpriteAssetStore>().LoadAtlas(path);
		if (!loaded.has_value())
		{
			m_error = loaded.error().ToString();
			return;
		}
		m_atlasPath = std::move(path);
		m_uncut.reset();
		UseAtlas(**loaded);
		m_textureWidth = m_atlas.textureWidth;
		m_textureHeight = m_atlas.textureHeight;
		SetSource(context, m_atlas.texturePath);
		context.Get<AssetDatabase>().Register(MakeSpriteAtlasSource(m_atlasPath), spriteui::DisplayName(m_atlasPath));
		m_saved = m_atlas;
		m_savedSignature = AtlasSignature();
		m_diagnosedSignature = 0;
	}

	void SpriteSlicerPanel::ImportAseprite(app::LayerContext& context, std::string path)
	{
		m_asepritePath = std::move(path);
		auto imported = ImportAsepriteSpriteMetadata(m_asepritePath, m_texturePath, &m_atlas);
		if (!imported.has_value())
		{
			m_error = imported.error().ToString();
			return;
		}

		m_error.clear();
		m_uncut.reset();
		UseAtlas(std::move(imported->atlas));
		const std::filesystem::path atlasPath(m_atlasPath);
		for (SpriteAnimationAsset& animation: imported->animations)
		{
			animation.atlasPath = m_atlasPath;
			const std::filesystem::path animationPath = atlasPath.parent_path() / (atlasPath.stem().string() + "-" + FilenameSafe(animation.name) + ".spriteanim.toml");
			const auto saved = context.Get<SpriteAssetStore>().SaveAnimation(animationPath.string(), std::move(animation));
			if (saved.has_value())
			{
				context.Get<AssetDatabase>().Register(MakeSpriteAnimationSource(animationPath.string()), animationPath.stem().string());
			}
			else if (m_error.empty())
			{
				m_error = saved.error().ToString();
			}
		}
	}

	void SpriteSlicerPanel::SaveAtlas(app::LayerContext& context)
	{
		m_atlas.texturePath = m_texturePath;
		m_atlas.textureWidth = m_textureWidth;
		m_atlas.textureHeight = m_textureHeight;
		m_atlas.RecalculateUvs(m_textureWidth, m_textureHeight);
		const auto saved = context.Get<SpriteAssetStore>().SaveAtlas(m_atlasPath, m_atlas);
		if (!saved.has_value())
		{
			m_error = saved.error().ToString();
			return;
		}
		context.Get<AssetDatabase>().Register(MakeSpriteAtlasSource(m_atlasPath), spriteui::DisplayName(m_atlasPath));
		m_saved = m_atlas;
		m_savedSignature = AtlasSignature();
		m_diagnosedSignature = 0;
		m_error.clear();
	}

	void SpriteSlicerPanel::ReleasePreview(app::LayerContext& context)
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

	bool SpriteSlicerPanel::HasUnsavedWork(app::LayerContext& /*context*/) const
	{
		return AtlasDirty();
	}

	bool SpriteSlicerPanel::SaveUnsavedWork(app::LayerContext& context)
	{
		SaveAtlas(context);
		return !AtlasDirty();
	}
} // namespace aether::editor
