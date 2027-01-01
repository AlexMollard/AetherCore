#include "debug/PixelArtPanel.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <string_view>
#include <unordered_map>
#include <utility>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include "debug/EditorChrome.hpp"
#include "Icons.hpp"
#include "debug/InspectorWidgets.hpp"
#include "debug/PixelArtDocument.hpp"
#include "debug/SpriteAuthoringUi.hpp"
#include "debug/ViewportWidgets.hpp"
#include "editor/EditorProjectContext.hpp"
#include "io/FileSystem.hpp"
#include "layers/AppLayer.hpp"

namespace aether::editor
{
	namespace
	{
		ImVec4 ToVec4(std::uint32_t rgba)
		{
			return ImVec4(static_cast<float>(rgba & 0xFFu) / 255.0f, static_cast<float>((rgba >> 8) & 0xFFu) / 255.0f, static_cast<float>((rgba >> 16) & 0xFFu) / 255.0f, static_cast<float>((rgba >> 24) & 0xFFu) / 255.0f);
		}

		std::uint32_t FromVec4(const ImVec4& c)
		{
			const auto ch = [](float v) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
			return ch(c.w) << 24 | ch(c.z) << 16 | ch(c.y) << 8 | ch(c.x);
		}

		std::uint32_t Brightness(std::uint32_t rgba)
		{
			return (rgba & 0xFFu) * 3 + ((rgba >> 8) & 0xFFu) * 6 + ((rgba >> 16) & 0xFFu);
		}
	} // namespace

	void PixelArtPanel::Replace(app::LayerContext& context, PixelArtDocument& doc, const Replacement& next, const bool agreed)
	{
		// Freehand pixels are not recoverable once replaced.
		if (doc.Dirty() && !agreed)
		{
			m_pending = next;
			return;
		}
		m_error.clear();
		m_view = {};
		if (next.fresh)
		{
			doc.New(next.width, next.height);
			m_followedPath.clear();
			m_savePath = next.path;
		}
		else if (!doc.Load(app::ResolveProjectPath(context.TryGet<app::EditorProjectContext>(), next.path)))
		{
			m_error = std::format("Could not open {}. It takes PNG files up to {} pixels across.", std::filesystem::path(next.path).filename().generic_string(), PixelArtDocument::kMaxSize);
		}
	}

	bool PixelArtPanel::Save(app::LayerContext& context, PixelArtDocument& doc)
	{
		const bool saved = !m_savePath.empty() && doc.Save(app::ResolveProjectPath(context.TryGet<app::EditorProjectContext>(), m_savePath));
		m_error = saved ? std::string{} : "Could not save " + m_savePath;
		return saved;
	}

	void PixelArtPanel::DrawUnsavedCanvasPrompt(app::LayerContext& context, PixelArtDocument& doc)
	{
		if (!m_pending.has_value())
		{
			return;
		}
		ImGui::OpenPopup("Unsaved picture##pixelOpen");
		if (ImGui::BeginPopupModal("Unsaved picture##pixelOpen", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			ImGui::TextUnformatted("This picture has unsaved changes.");
			ImGui::TextDisabled("%s will lose them.", m_pending->fresh ? "Starting a new one" : "Opening another");
			ImGui::Spacing();
			const bool save = chrome::PrimaryButton(ICON_FA_FLOPPY_DISK "  Save first", ImVec2(150.0f, 0.0f));
			ImGui::SameLine();
			const bool discard = chrome::GhostButton("Discard", ImVec2(110.0f, 0.0f));
			ImGui::SameLine();
			const bool keep = chrome::GhostButton("Keep editing", ImVec2(130.0f, 0.0f));
			if (save || discard || keep)
			{
				ImGui::CloseCurrentPopup();
				const Replacement next = *std::exchange(m_pending, std::nullopt);
				// Failing to write is not a reason to lose the pixels.
				if (discard || (save && Save(context, doc)))
				{
					Replace(context, doc, next, true);
				}
			}
			ImGui::EndPopup();
		}
	}

	void PixelArtPanel::FollowDocumentPath(app::LayerContext& context, const PixelArtDocument& doc)
	{
		if (doc.Path() == m_followedPath)
		{
			return;
		}
		m_followedPath = doc.Path();
		m_view = {};
		const auto* project = context.TryGet<app::EditorProjectContext>();
		if (m_followedPath.empty() || project == nullptr)
		{
			return;
		}
		const std::filesystem::path relative = m_followedPath.lexically_relative(project->root);
		const bool inside = !relative.empty() && *relative.begin() != "..";
		m_savePath = inside ? "project://" + relative.generic_string() : m_followedPath.generic_string();
	}

	void PixelArtPanel::OnImGui(app::LayerContext& context)
	{
		// Fetched before Begin so the title can carry the unsaved marker.
		auto* doc = context.TryGet<PixelArtDocument>();
		ImGui::SetNextWindowSize(ImVec2(500.0f, 900.0f), ImGuiCond_FirstUseEver);
		BeginWindow(UnsavedMark(doc != nullptr && doc->Dirty()));
		m_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);

		if (doc == nullptr)
		{
			ImGui::TextDisabled("Pixel-art document unavailable.");
			ImGui::End();
			return;
		}

		FollowDocumentPath(context, *doc);
		DrawHeader(context, *doc);
		DrawUnsavedCanvasPrompt(context, *doc);
		DrawTools();

		const float font = ImGui::GetFontSize();
		const ImVec2 room = ImGui::GetContentRegionAvail();
		const float colours = std::min(font * 13.5f, room.y * 0.45f);
		DrawCanvas(*doc, ImVec2(std::max(room.x, 1.0f), std::max(room.y - colours - ImGui::GetStyle().ItemSpacing.y, font * 6.0f)));
		ImGui::BeginChild("##colours");
		DrawColours(*doc);
		ImGui::EndChild();
		ImGui::End();
	}

	void PixelArtPanel::DrawHeader(app::LayerContext& context, PixelArtDocument& doc)
	{
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(chrome::kSuccess, ICON_FA_IMAGE);
		ImGui::SameLine();
		ImGui::TextUnformatted(std::filesystem::path(m_savePath).filename().generic_string().c_str());
		if (ImGui::IsItemClicked())
		{
			ImGui::OpenPopup("##where");
		}
		ImGui::SetItemTooltip("%s\nClick to save it somewhere else", m_savePath.c_str());
		if (ImGui::BeginPopup("##where"))
		{
			ImGui::TextDisabled("Save this picture as");
			ImGui::SetNextItemWidth(ImGui::GetFontSize() * 24.0f);
			ImGui::InputText("##path", &m_savePath);
			ImGui::EndPopup();
		}
		ImGui::SameLine();
		ImGui::TextDisabled("%d x %d", doc.Width(), doc.Height());

		const char* open = ICON_FA_FOLDER_OPEN "  Open";
		const char* fresh = ICON_FA_PLUS "  New";
		const char* save = ICON_FA_FLOPPY_DISK "  Save";
		const float buttons = chrome::ButtonWidth(open) + chrome::ButtonWidth(fresh) + chrome::ButtonWidth(save) + ImGui::GetStyle().ItemSpacing.x * 2.0f;
		chrome::SameLineOrWrap(buttons);
		ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - buttons));
		if (const auto opened = spriteui::OpenAssetButton(context, open, {spriteui::AssetRole::Texture}, true); opened.changed)
		{
			Replace(context, doc, {.path = opened.path});
		}
		ImGui::SameLine();
		if (chrome::GhostButton(fresh))
		{
			ImGui::OpenPopup("##new");
		}
		DrawNewPopup(context, doc);
		ImGui::SameLine();
		if (chrome::PrimaryButton(save))
		{
			(void) Save(context, doc);
		}
		if (!m_error.empty())
		{
			spriteui::DrawStatus(m_error, true);
		}
	}

	void PixelArtPanel::DrawNewPopup(app::LayerContext& context, PixelArtDocument& doc)
	{
		if (!ImGui::BeginPopup("##new"))
		{
			return;
		}
		ImGui::Dummy(ImVec2(ImGui::GetFontSize() * 20.0f, 0.0f));
		iw::PropInputText("Name", m_newName);
		int preset = m_newSize[0] != m_newSize[1] ? -1 : m_newSize[0] == 16 ? 0 : m_newSize[0] == 32 ? 1 : m_newSize[0] == 64 ? 2 : m_newSize[0] == 128 ? 3 : -1;
		iw::PropLabel("Size");
		if (viewportui::Segments("##size", {"16", "32", "64", "128"}, preset))
		{
			m_newSize[0] = m_newSize[1] = 16 << preset;
		}
		iw::PropLabel("Width, height");
		ImGui::DragInt2("##pixels", m_newSize, 0.3f, 1, PixelArtDocument::kMaxSize, "%d", ImGuiSliderFlags_AlwaysClamp);

		const std::string path = "project://assets/textures/" + m_newName + ".png";
		const bool taken = io::FileSystem::Exists(path);
		if (taken)
		{
			ImGui::TextColored(chrome::kWarning, "%s.png already exists.", m_newName.c_str());
		}
		ImGui::BeginDisabled(taken || m_newName.empty());
		if (chrome::PrimaryButton("Create", ImVec2(-1.0f, 0.0f)))
		{
			Replace(context, doc, {.path = path, .width = m_newSize[0], .height = m_newSize[1], .fresh = true});
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndDisabled();
		ImGui::EndPopup();
	}

	void PixelArtPanel::DrawTools()
	{
		struct Entry
		{
			Tool tool;
			const char* icon;
			const char* name;
			const char* tip;
		};
		constexpr Entry kTools[] = {
		        {Tool::Pencil, ICON_FA_PEN, "Pencil", "Draw single pixels"},
		        {Tool::Eraser, ICON_FA_ERASER, "Erase", "Make pixels see-through"},
		        {Tool::Fill, ICON_FA_FILL_DRIP, "Fill", "Fill an area of one colour"},
		        {Tool::Line, ICON_FA_SLASH, "Line", "Drag out a straight line"},
		        {Tool::Rectangle, ICON_FA_SQUARE, "Box", "Drag out a box"},
		        {Tool::Ellipse, ICON_FA_CIRCLE, "Oval", "Drag out an oval"},
		        {Tool::Eyedropper, ICON_FA_EYE_DROPPER, "Pick", "Take a colour from the picture"},
		};
		constexpr float kGap = 4.0f;
		const float count = static_cast<float>(std::size(kTools));
		const float width = std::floor((ImGui::GetContentRegionAvail().x - kGap * (count - 1.0f)) / count);
		for (const Entry& entry: kTools)
		{
			if (&entry != kTools)
			{
				ImGui::SameLine(0.0f, kGap);
			}
			if (spriteui::ToolTile(entry.icon, entry.name, nullptr, m_tool == entry.tool, width))
			{
				m_tool = entry.tool;
			}
			ImGui::SetItemTooltip("%s", entry.tip);
		}
	}

	const std::vector<std::uint32_t>& PixelArtPanel::ColoursInImage(const PixelArtDocument& doc)
	{
		const auto& pixels = doc.Pixels();
		const std::size_t now = std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char*>(pixels.data()), pixels.size() * sizeof(std::uint32_t)));
		// Held still while drawing, so the swatches do not shuffle under the mouse.
		if (now == m_imageColoursOf || m_painting)
		{
			return m_imageColours;
		}
		m_imageColoursOf = now;
		std::unordered_map<std::uint32_t, std::uint32_t> uses;
		for (const std::uint32_t pixel: pixels)
		{
			if ((pixel >> 24) != 0)
			{
				++uses[pixel];
			}
		}
		std::vector<std::pair<std::uint32_t, std::uint32_t>> ranked(uses.begin(), uses.end());
		constexpr std::size_t kMost = 16;
		const std::size_t kept = std::min(kMost, ranked.size());
		std::ranges::partial_sort(ranked, ranked.begin() + static_cast<std::ptrdiff_t>(kept), [](const auto& a, const auto& b) { return std::pair(b.second, a.first) < std::pair(a.second, b.first); });
		m_imageColours.clear();
		for (std::size_t i = 0; i < kept; ++i)
		{
			m_imageColours.push_back(ranked[i].first);
		}
		std::ranges::sort(m_imageColours, {}, [](std::uint32_t colour) { return std::pair(Brightness(colour), colour); });
		return m_imageColours;
	}

	void PixelArtPanel::DrawColours(PixelArtDocument& doc)
	{
		const float font = ImGui::GetFontSize();
		const float side = std::floor(font * 4.6f);
		ImVec4 colour = ToVec4(doc.Color());
		ImGui::BeginGroup();
		if (ImGui::ColorButton("##colour", colour, ImGuiColorEditFlags_AlphaPreview | ImGuiColorEditFlags_NoTooltip, ImVec2(side, side)))
		{
			ImGui::OpenPopup("##picker");
		}
		ImGui::SetItemTooltip("Click to mix a colour");
		if (ImGui::BeginPopup("##picker"))
		{
			ImGui::SetNextItemWidth(font * 16.0f);
			if (ImGui::ColorPicker4("##mix", &colour.x, ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_NoSidePreview | ImGuiColorEditFlags_NoSmallPreview))
			{
				doc.SetColor(FromVec4(colour));
			}
			ImGui::EndPopup();
		}
		const std::uint32_t rgba = doc.Color();
		const std::string hex = std::format("{:02X}{:02X}{:02X}", rgba & 0xFFu, (rgba >> 8) & 0xFFu, (rgba >> 16) & 0xFFu);
		const ImVec2 at = ImGui::GetCursorScreenPos();
		chrome::TextSized(ImGui::GetWindowDrawList(), font * 0.92f, ImVec2(at.x + (side - chrome::MeasureSized(font * 0.92f, hex.c_str()).x) * 0.5f, at.y), chrome::kMuted, hex.c_str());
		ImGui::Dummy(ImVec2(side, font));
		ImGui::EndGroup();

		ImGui::SameLine(0.0f, 14.0f);
		ImGui::BeginGroup();
		const float swatch = std::floor(font * 1.9f);
		const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
		// One colour to pick. Returns whether another fits beside it.
		const auto swatches = [&](const char* id, const std::vector<std::uint32_t>& colours)
		{
			ImGui::PushID(id);
			for (std::size_t i = 0; i < colours.size(); ++i)
			{
				if (i > 0 && ImGui::GetItemRectMax().x + 7.0f + swatch <= right)
				{
					ImGui::SameLine(0.0f, 7.0f);
				}
				ImGui::PushID(static_cast<int>(i));
				if (ImGui::ColorButton("##swatch", ToVec4(colours[i]), ImGuiColorEditFlags_AlphaPreview, ImVec2(swatch, swatch)))
				{
					doc.SetColor(colours[i]);
				}
				if (colours[i] == doc.Color())
				{
					const ImVec2 min = ImGui::GetItemRectMin();
					const ImVec2 max = ImGui::GetItemRectMax();
					ImGui::GetWindowDrawList()->AddRect(ImVec2(min.x - 2.0f, min.y - 2.0f), ImVec2(max.x + 2.0f, max.y + 2.0f), chrome::U32(chrome::kAccentHi), 4.0f, 0, 2.5f);
				}
				ImGui::PopID();
			}
			ImGui::PopID();
		};
		if (const auto& used = ColoursInImage(doc); !used.empty())
		{
			ImGui::TextDisabled("In this image");
			swatches("image", used);
			ImGui::Dummy(ImVec2(0.0f, 2.0f));
		}
		ImGui::TextDisabled("Palette");
		swatches("palette", doc.Palette());
		if (ImGui::GetItemRectMax().x + 7.0f + swatch <= right && !doc.Palette().empty())
		{
			ImGui::SameLine(0.0f, 7.0f);
		}
		if (chrome::GhostIconButton(ICON_FA_PLUS, "##add", ImVec2(swatch, swatch)))
		{
			doc.Palette().push_back(doc.Color());
		}
		ImGui::SetItemTooltip("Keep this colour in the palette");
		ImGui::EndGroup();
	}

	void PixelArtPanel::DrawOverlay(PixelArtDocument& doc, const ImVec2 min, const ImVec2 size)
	{
		const ImVec2 after = ImGui::GetCursorScreenPos();
		const float edge = ImGui::GetFrameHeight();
		const float fit = ImGui::CalcTextSize("Fit").x + 16.0f;
		const float width = edge * 3.0f + fit;
		const ImVec2 at(min.x + size.x - width - 8.0f, min.y + size.y - edge - 8.0f);
		spriteui::OverlayBar(ImGui::GetWindowDrawList(), at, ImVec2(at.x + width, at.y + edge));
		ImGui::SetCursorScreenPos(at);
		ImGui::BeginDisabled(!doc.CanUndo());
		if (chrome::GhostIconButton(ICON_FA_ROTATE_LEFT, "##undo", ImVec2(edge, edge), chrome::kText))
		{
			doc.Undo();
		}
		ImGui::EndDisabled();
		ImGui::SetItemTooltip("Undo (Ctrl+Z)");
		ImGui::SameLine(0.0f, 0.0f);
		ImGui::BeginDisabled(!doc.CanRedo());
		if (chrome::GhostIconButton(ICON_FA_ROTATE_RIGHT, "##redo", ImVec2(edge, edge), chrome::kText))
		{
			doc.Redo();
		}
		ImGui::EndDisabled();
		ImGui::SetItemTooltip("Redo (Ctrl+Y)");
		ImGui::SameLine(0.0f, 0.0f);
		if (chrome::GhostIconButton(ICON_FA_TABLE_CELLS_LARGE, "##grid", ImVec2(edge, edge), m_showGrid ? chrome::kAccentHi : chrome::kMuted))
		{
			m_showGrid = !m_showGrid;
		}
		ImGui::SetItemTooltip("%s", m_showGrid ? "Hide the grid" : "Show the grid");
		ImGui::SameLine(0.0f, 0.0f);
		if (chrome::GhostButton("Fit", ImVec2(fit, edge), m_view.fit ? chrome::kMuted : chrome::kText))
		{
			m_view.fit = true;
		}
		ImGui::SetItemTooltip("Show the whole picture. The wheel zooms, a middle drag moves it.");

		if (m_tool == Tool::Rectangle || m_tool == Tool::Ellipse)
		{
			ImGui::SetCursorScreenPos(ImVec2(min.x + 8.0f, at.y));
			int style = m_filledShape ? 1 : 0;
			const float styles = ImGui::CalcTextSize("OutlineFilled").x + 44.0f;
			spriteui::OverlayBar(ImGui::GetWindowDrawList(), ImVec2(min.x + 8.0f, at.y), ImVec2(min.x + 8.0f + styles, at.y + edge));
			if (viewportui::Segments("##style", {"Outline", "Filled"}, style))
			{
				m_filledShape = style == 1;
			}
		}
		ImGui::SetCursorScreenPos(after);
	}

	void PixelArtPanel::DrawCanvas(PixelArtDocument& doc, const ImVec2 size)
	{
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const ImVec2 max(min.x + size.x, min.y + size.y);
		const ImVec2 origin = spriteui::ArtCanvas("##canvas", m_view, size, ImVec2(static_cast<float>(doc.Width()), static_cast<float>(doc.Height())));
		const bool hovered = ImGui::IsItemHovered();
		const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
		const float zoom = m_view.zoom;
		ImDrawList* draw = ImGui::GetWindowDrawList();
		draw->PushClipRect(min, max, true);

		// The pixels in sight, each run of one colour as a single box.
		const int fromX = std::clamp(static_cast<int>((min.x - origin.x) / zoom), 0, doc.Width());
		const int toX = std::clamp(static_cast<int>((max.x - origin.x) / zoom) + 1, 0, doc.Width());
		const int fromY = std::clamp(static_cast<int>((min.y - origin.y) / zoom), 0, doc.Height());
		const int toY = std::clamp(static_cast<int>((max.y - origin.y) / zoom) + 1, 0, doc.Height());
		for (int y = fromY; y < toY; ++y)
		{
			for (int x = fromX; x < toX;)
			{
				const std::uint32_t pixel = doc.GetPixel(x, y);
				int end = x + 1;
				while (end < toX && doc.GetPixel(end, y) == pixel)
				{
					++end;
				}
				if ((pixel >> 24) != 0)
				{
					draw->AddRectFilled(ImVec2(origin.x + static_cast<float>(x) * zoom, origin.y + static_cast<float>(y) * zoom), ImVec2(origin.x + static_cast<float>(end) * zoom, origin.y + static_cast<float>(y + 1) * zoom), pixel);
				}
				x = end;
			}
		}

		const ImVec2 corner(origin.x + static_cast<float>(doc.Width()) * zoom, origin.y + static_cast<float>(doc.Height()) * zoom);
		const auto lines = [&](int step, ImU32 colour)
		{
			for (int x = step; x < doc.Width(); x += step)
			{
				draw->AddLine(ImVec2(origin.x + static_cast<float>(x) * zoom, origin.y), ImVec2(origin.x + static_cast<float>(x) * zoom, corner.y), colour);
			}
			for (int y = step; y < doc.Height(); y += step)
			{
				draw->AddLine(ImVec2(origin.x, origin.y + static_cast<float>(y) * zoom), ImVec2(corner.x, origin.y + static_cast<float>(y) * zoom), colour);
			}
		};
		if (m_showGrid)
		{
			if (zoom >= 8.0f)
			{
				lines(1, IM_COL32(0, 0, 0, 34));
			}
			// Sprite sheets are laid out in squares: 32 pixels, or 16 in a picture smaller than that.
			const int cell = std::min(doc.Width(), doc.Height()) >= 64 || (doc.Width() % 32 == 0 && doc.Height() % 32 == 0) ? 32 : 16;
			if (static_cast<float>(cell) * zoom >= 12.0f)
			{
				lines(cell, IM_COL32(255, 255, 255, 110));
			}
		}
		draw->AddRect(ImVec2(origin.x - 1.0f, origin.y - 1.0f), ImVec2(corner.x + 1.0f, corner.y + 1.0f), IM_COL32(0, 0, 0, 130));

		const ImVec2 mouse = ImGui::GetIO().MousePos;
		const int cx = static_cast<int>(std::floor((mouse.x - origin.x) / zoom));
		const int cy = static_cast<int>(std::floor((mouse.y - origin.y) / zoom));
		const std::uint32_t paintColor = m_tool == Tool::Eraser ? 0u : doc.Color();

		if (hovered && doc.InBounds(cx, cy))
		{
			// Hover cell highlight.
			const ImVec2 a(origin.x + cx * zoom, origin.y + cy * zoom);
			draw->AddRect(a, ImVec2(a.x + zoom, a.y + zoom), IM_COL32(255, 255, 255, 180));

			if (clicked)
			{
				switch (m_tool)
				{
					case Tool::Pencil:
					case Tool::Eraser:
						doc.Snapshot();
						doc.SetPixel(cx, cy, paintColor);
						m_painting = true;
						m_lastX = cx;
						m_lastY = cy;
						break;
					case Tool::Fill:
						doc.Snapshot();
						doc.FloodFill(cx, cy, doc.Color());
						break;
					case Tool::Eyedropper:
						doc.SetColor(doc.GetPixel(cx, cy));
						break;
					case Tool::Line:
					case Tool::Rectangle:
					case Tool::Ellipse:
						m_shaping = true;
						m_shapeX0 = cx;
						m_shapeY0 = cy;
						m_shapeX1 = cx;
						m_shapeY1 = cy;
						break;
				}
			}
		}

		// Pencil/eraser drag: interpolate to avoid gaps at speed.
		if (m_painting && ImGui::IsMouseDown(ImGuiMouseButton_Left))
		{
			if (cx != m_lastX || cy != m_lastY)
			{
				doc.DrawLine(m_lastX, m_lastY, cx, cy, paintColor);
				m_lastX = cx;
				m_lastY = cy;
			}
		}
		else
		{
			m_painting = false;
		}

		// Shape tools: live preview, commit on release.
		if (m_shaping)
		{
			m_shapeX1 = cx;
			m_shapeY1 = cy;
			const ImU32 preview = doc.Color() | 0xFF000000u; // preview always visible
			// Live outline preview; the real per-pixel op runs on mouse release.
			const int lx = std::min(m_shapeX0, m_shapeX1);
			const int hx = std::max(m_shapeX0, m_shapeX1);
			const int ly = std::min(m_shapeY0, m_shapeY1);
			const int hy = std::max(m_shapeY0, m_shapeY1);
			if (m_tool == Tool::Line)
			{
				const ImVec2 a(origin.x + (m_shapeX0 + 0.5f) * zoom, origin.y + (m_shapeY0 + 0.5f) * zoom);
				const ImVec2 b(origin.x + (m_shapeX1 + 0.5f) * zoom, origin.y + (m_shapeY1 + 0.5f) * zoom);
				draw->AddLine(a, b, preview, std::max(1.0f, zoom * 0.5f));
			}
			else
			{
				const ImVec2 a(origin.x + lx * zoom, origin.y + ly * zoom);
				const ImVec2 b(origin.x + (hx + 1) * zoom, origin.y + (hy + 1) * zoom);
				if (m_tool == Tool::Ellipse)
				{
					draw->AddEllipse(ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), ImVec2((b.x - a.x) * 0.5f, (b.y - a.y) * 0.5f), preview);
				}
				else
				{
					draw->AddRect(a, b, preview);
				}
			}

			if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
			{
				doc.Snapshot();
				switch (m_tool)
				{
					case Tool::Line:
						doc.DrawLine(m_shapeX0, m_shapeY0, m_shapeX1, m_shapeY1, doc.Color());
						break;
					case Tool::Rectangle:
						doc.DrawRect(m_shapeX0, m_shapeY0, m_shapeX1, m_shapeY1, doc.Color(), m_filledShape);
						break;
					case Tool::Ellipse:
						doc.DrawEllipse(m_shapeX0, m_shapeY0, m_shapeX1, m_shapeY1, doc.Color(), m_filledShape);
						break;
					// Not drag-to-shape tools: they act per pixel as the mouse moves, so a release
					// has nothing left to commit.
					case Tool::Pencil:
					case Tool::Eraser:
					case Tool::Fill:
					case Tool::Eyedropper:
						break;
				}
				m_shaping = false;
			}
		}
		draw->PopClipRect();
		DrawOverlay(doc, min, size);
	}

	bool PixelArtPanel::UndoIfFocused(app::LayerContext& context)
	{
		// IsVisible as well as focus: a hidden panel never draws, so m_focused would
		// keep whatever it held when the panel was last closed and swallow the key.
		auto* doc = context.TryGet<PixelArtDocument>();
		if (!m_focused || !IsVisible() || doc == nullptr || !doc->CanUndo())
		{
			return false;
		}
		doc->Undo();
		return true;
	}

	bool PixelArtPanel::RedoIfFocused(app::LayerContext& context)
	{
		auto* doc = context.TryGet<PixelArtDocument>();
		if (!m_focused || !IsVisible() || doc == nullptr || !doc->CanRedo())
		{
			return false;
		}
		doc->Redo();
		return true;
	}

	bool PixelArtPanel::SaveIfFocusedAndDirty(app::LayerContext& context)
	{
		auto* doc = context.TryGet<PixelArtDocument>();
		if (!m_focused || !IsVisible() || doc == nullptr || !doc->Dirty() || m_savePath.empty())
		{
			return false;
		}
		// Handled either way. Reporting a failed save as unhandled would fall through and
		// write the scene instead, which is the surprise this exists to remove - the status
		// line already says the write did not happen.
		(void) Save(context, *doc);
		return true;
	}

	bool PixelArtPanel::HasUnsavedWork(app::LayerContext& context) const
	{
		// The canvas is a service, not panel state, so it stays dirty even while this window
		// is closed - which is exactly when it would otherwise be lost without a word.
		const auto* doc = context.TryGet<PixelArtDocument>();
		return doc != nullptr && doc->Dirty();
	}

	bool PixelArtPanel::SaveUnsavedWork(app::LayerContext& context)
	{
		auto* doc = context.TryGet<PixelArtDocument>();
		if (doc == nullptr)
		{
			return true;
		}
		FollowDocumentPath(context, *doc);
		return Save(context, *doc) && !doc->Dirty();
	}
} // namespace aether::editor
