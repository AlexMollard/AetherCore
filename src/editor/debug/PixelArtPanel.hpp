#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include "debug/DebugPanel.hpp"
#include "debug/SpriteAuthoringUi.hpp"

namespace aether::editor
{
	class PixelArtDocument;

	// Pixel-art canvas editor: pencil/eraser/fill/line/rect/ellipse/eyedropper,
	// a colour palette + picker, undo/redo, PNG new/open/save, zoom + grid. Edits
	// a PixelArtDocument shared (as a service) with the control server, so canvases
	// can also be authored over MCP.
	class PixelArtPanel final : public DebugPanel
	{
	public:
		std::string_view GetName() const override
		{
			return "Pixel Art";
		}

		[[nodiscard]] bool DefaultVisible() const override
		{
			return false;
		}

		void OnImGui(app::LayerContext& context) override;

		[[nodiscard]] bool OwnsEditingKeys() const override
		{
			return m_focused && IsVisible();
		}

	public:
		[[nodiscard]] bool HasUnsavedWork(app::LayerContext& context) const override;
		bool SaveUnsavedWork(app::LayerContext& context) override;

		// The canvas is its own document with its own history, so Ctrl+Z has to reach it
		// while it has focus. Without this the key fell through to the scene and undid an
		// unrelated edit behind the artist's back - the canvas has toolbar buttons, so the
		// stroke stayed put and only the scene moved.
		bool UndoIfFocused(app::LayerContext& context);
		bool RedoIfFocused(app::LayerContext& context);

		// Same reason: Ctrl+S over a focused canvas saved the SCENE and left the artwork
		// dirty, so the one thing the artist meant to save was the one thing that did not
		// get saved. Writes to the path the panel already shows, which is what its own
		// Save button does.
		bool SaveIfFocusedAndDirty(app::LayerContext& context);

	private:
		// What is waiting to replace unsaved artwork: a file to open, or an empty picture to start.
		struct Replacement
		{
			std::string path;
			int width = 0;
			int height = 0;
			bool fresh = false;
		};
		std::optional<Replacement> m_pending;
		void Replace(app::LayerContext& context, PixelArtDocument& doc, const Replacement& next, bool agreed = false);
		bool Save(app::LayerContext& context, PixelArtDocument& doc);
		// Takes on the file the document was opened from. It can be opened without this panel
		// (the pixel.open control method), and Save must not write that art over another file.
		void FollowDocumentPath(app::LayerContext& context, const PixelArtDocument& doc);
		void DrawUnsavedCanvasPrompt(app::LayerContext& context, PixelArtDocument& doc);

		enum class Tool
		{
			Pencil,
			Eraser,
			Fill,
			Line,
			Rectangle,
			Ellipse,
			Eyedropper,
		};

		void DrawHeader(app::LayerContext& context, PixelArtDocument& doc);
		void DrawNewPopup(app::LayerContext& context, PixelArtDocument& doc);
		void DrawTools();
		void DrawCanvas(PixelArtDocument& doc, ImVec2 size);
		void DrawOverlay(PixelArtDocument& doc, ImVec2 min, ImVec2 size);
		void DrawColours(PixelArtDocument& doc);
		// The colours this picture uses most, dark to light.
		const std::vector<std::uint32_t>& ColoursInImage(const PixelArtDocument& doc);

		Tool m_tool = Tool::Pencil;
		spriteui::ArtView m_view;
		std::vector<std::uint32_t> m_imageColours;
		std::size_t m_imageColoursOf = 0;
		bool m_showGrid = true;
		bool m_filledShape = false;

		// In-progress shape (line/rect/ellipse): committed on mouse release.
		bool m_shaping = false;
		int m_shapeX0 = 0;
		int m_shapeY0 = 0;
		int m_shapeX1 = 0;
		int m_shapeY1 = 0;
		// Pencil/eraser drag continuity.
		bool m_painting = false;
		int m_lastX = 0;
		int m_lastY = 0;

		bool m_focused = false;
		std::string m_savePath = "project://assets/textures/new_sprite.png";
		std::filesystem::path m_followedPath;
		std::string m_error;
		std::string m_newName = "new_sprite";
		int m_newSize[2] = {32, 32};
	};
} // namespace aether::editor
