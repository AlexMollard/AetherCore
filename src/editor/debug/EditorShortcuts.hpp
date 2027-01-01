#pragma once

#include <span>

#include <imgui.h>

namespace aether::editor::shortcuts
{
	// The editor's key bindings, in one place.
	//
	// Both the code that HANDLES a shortcut and the F1 reference that DOCUMENTS it read from
	// here, so the two cannot disagree. They previously could: the bindings live in three
	// different panels and the reference was a separate hand-written list, which is a
	// documentation drift waiting to happen.
	//
	// This deliberately carries only the key. Each call site keeps its own guards - whether
	// the panel is focused, whether the game has the keyboard, whether the pointer is over
	// the viewport - because those differ per site and are not a property of the binding.
	enum class Context
	{
		Global,
		Scene,
		Viewport,
		TilePalette,
		Assets,
		UiCanvas,
		MaterialGraph,
	};

	struct Binding
	{
		ImGuiKey key;
		// How it is written down for the user, including modifiers the call site tests.
		const char* display;
		const char* description;
		Context context;
	};

	inline constexpr Binding kCommandPalette{ImGuiKey_P, "Ctrl+P", "Command palette", Context::Global};
	inline constexpr Binding kSave{ImGuiKey_S, "Ctrl+S", "Save the scene, or a focused material / pixel canvas", Context::Global};
	inline constexpr Binding kSaveAs{ImGuiKey_S, "Ctrl+Shift+S", "Save the scene under a new name", Context::Global};
	inline constexpr Binding kUndo{ImGuiKey_Z, "Ctrl+Z", "Undo, in the focused document or the scene", Context::Global};
	inline constexpr Binding kRedo{ImGuiKey_Y, "Ctrl+Y  /  Ctrl+Shift+Z", "Redo", Context::Global};
	// One per tab, so the call site counts up from here.
	inline constexpr Binding kLayoutTab{ImGuiKey_1, "Ctrl+1 to 9", "Switch to a layout on the top bar", Context::Global};
	inline constexpr Binding kShortcuts{ImGuiKey_F1, "F1", "This list", Context::Global};
	inline constexpr Binding kReloadScripts{ImGuiKey_F5, "F5", "Reload C# scripts", Context::Global};
	inline constexpr Binding kPausePlay{ImGuiKey_F6, "F6", "Pause / resume play", Context::Global};
	inline constexpr Binding kStepFrame{ImGuiKey_F7, "F7", "Step one frame", Context::Global};

	inline constexpr Binding kCopy{ImGuiKey_C, "Ctrl+C", "Copy the selection", Context::Scene};
	inline constexpr Binding kCut{ImGuiKey_X, "Ctrl+X", "Cut the selection", Context::Scene};
	inline constexpr Binding kPaste{ImGuiKey_V, "Ctrl+V", "Paste", Context::Scene};
	inline constexpr Binding kDuplicate{ImGuiKey_D, "Ctrl+D", "Duplicate", Context::Scene};
	inline constexpr Binding kGroup{ImGuiKey_G, "Ctrl+G", "Group the selection under a new parent", Context::Scene};
	inline constexpr Binding kRename{ImGuiKey_F2, "F2", "Rename", Context::Scene};
	inline constexpr Binding kDelete{ImGuiKey_Delete, "Delete", "Delete the selection", Context::Scene};

	inline constexpr Binding kGizmoMove{ImGuiKey_W, "W", "Move gizmo", Context::Viewport};
	inline constexpr Binding kGizmoRotate{ImGuiKey_E, "E", "Rotate gizmo", Context::Viewport};
	inline constexpr Binding kGizmoScale{ImGuiKey_R, "R", "Scale gizmo", Context::Viewport};
	inline constexpr Binding kFrameSelection{ImGuiKey_F, "F", "Frame the selection", Context::Viewport};
	inline constexpr Binding kFillView{ImGuiKey_Space, "Shift+Space", "Fill the panel with one view, or go back", Context::Viewport};

	// The tile tools follow image-editor convention, so they are the letters a painter
	// already knows. They only apply while the Tile Palette is open, which is why plain
	// R and E can mean something else in the viewport.
	inline constexpr Binding kTilePencil{ImGuiKey_B, "B", "Pencil", Context::TilePalette};
	inline constexpr Binding kTileRectangle{ImGuiKey_R, "R", "Rectangle", Context::TilePalette};
	inline constexpr Binding kTileFill{ImGuiKey_G, "G", "Fill", Context::TilePalette};
	inline constexpr Binding kTileErase{ImGuiKey_E, "E", "Erase", Context::TilePalette};
	inline constexpr Binding kTilePicker{ImGuiKey_I, "I", "Pick the tile under the cursor", Context::TilePalette};
	inline constexpr Binding kTileFlipX{ImGuiKey_X, "X", "Flip the stamp horizontally", Context::TilePalette};
	inline constexpr Binding kTileFlipY{ImGuiKey_Y, "Shift+Y", "Flip the stamp vertically", Context::TilePalette};

	inline constexpr Binding kAssetsSelectAll{ImGuiKey_A, "Ctrl+A", "Select everything the folder is showing", Context::Assets};
	inline constexpr Binding kAssetsDuplicate{ImGuiKey_D, "Ctrl+D", "Duplicate the selected files", Context::Assets};
	inline constexpr Binding kAssetsRename{ImGuiKey_F2, "F2", "Rename", Context::Assets};
	inline constexpr Binding kAssetsDelete{ImGuiKey_Delete, "Delete", "Delete, after the usual confirmation", Context::Assets};
	inline constexpr Binding kAssetsOpen{ImGuiKey_Enter, "Enter", "Open the file, or enter the folder", Context::Assets};
	inline constexpr Binding kAssetsUp{ImGuiKey_Backspace, "Backspace", "Go up to the parent folder", Context::Assets};

	// The arrow entries name a direction set rather than a single key, so the call site
	// tests all four. The display string is what the user needs; the key is the one the
	// binding is filed under.
	inline constexpr Binding kCanvasNudge{ImGuiKey_LeftArrow, "Arrows", "Nudge the selected rect by a pixel, Shift for ten", Context::UiCanvas};
	inline constexpr Binding kCanvasFrame{ImGuiKey_F, "F", "Zoom to fit the selection", Context::UiCanvas};

	inline constexpr Binding kGraphAddNode{ImGuiKey_Space, "Space", "Add a node at the cursor", Context::MaterialGraph};
	inline constexpr Binding kGraphDelete{ImGuiKey_Delete, "Delete  /  X", "Delete the selected nodes and links", Context::MaterialGraph};

	// Everything above, for the reference to render. A binding missing from here is a binding
	// nobody can discover, so add to this when you add one.
	inline constexpr Binding kAll[] = {
	        kCommandPalette, kSave, kSaveAs, kUndo, kRedo, kLayoutTab, kShortcuts, kReloadScripts, kPausePlay, kStepFrame,
	        kCopy, kCut, kPaste, kDuplicate, kGroup, kRename, kDelete,
	        kGizmoMove, kGizmoRotate, kGizmoScale, kFrameSelection, kFillView,
	        kTilePencil, kTileRectangle, kTileFill, kTileErase, kTilePicker, kTileFlipX, kTileFlipY,
	        kAssetsSelectAll, kAssetsDuplicate, kAssetsRename, kAssetsDelete, kAssetsOpen, kAssetsUp,
	        kCanvasNudge, kCanvasFrame,
	        kGraphAddNode, kGraphDelete};

	[[nodiscard]] inline std::span<const Binding> All()
	{
		return {kAll, sizeof(kAll) / sizeof(kAll[0])};
	}
} // namespace aether::editor::shortcuts
