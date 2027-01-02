#pragma once

#include <imgui.h>
#include <imnodes.h>

#include "debug/EditorChrome.hpp"

namespace aether::editor
{
	// Puts the current ImNodes context in the editor's colours and shapes. Called every frame, so
	// switching the editor theme takes the graph with it.
	inline void ApplyGraphTheme()
	{
		ImNodesStyle& style = ImNodes::GetStyle();
		const auto set = [&](ImNodesCol slot, const ImVec4& colour) { style.Colors[slot] = ImGui::ColorConvertFloat4ToU32(colour); };

		set(ImNodesCol_GridBackground, chrome::kBg);
		set(ImNodesCol_GridLine, chrome::WithAlpha(chrome::kStroke, 0.35f));
		set(ImNodesCol_GridLinePrimary, chrome::WithAlpha(chrome::kStroke, 0.65f));

		set(ImNodesCol_NodeBackground, chrome::kPanel);
		set(ImNodesCol_NodeBackgroundHovered, chrome::kPanelHi);
		set(ImNodesCol_NodeBackgroundSelected, chrome::kPanelHi);
		set(ImNodesCol_NodeOutline, chrome::kStroke);

		// The title bar is where the accent belongs: it marks which node is selected
		// without repainting the whole node.
		set(ImNodesCol_TitleBar, chrome::kPanelHi);
		set(ImNodesCol_TitleBarHovered, chrome::kAccentDim);
		set(ImNodesCol_TitleBarSelected, chrome::kAccent);

		// Panels may push their own colours per link and pin over these.
		set(ImNodesCol_Link, chrome::kMuted);
		set(ImNodesCol_LinkHovered, chrome::kAccentHi);
		set(ImNodesCol_LinkSelected, chrome::kAccent);
		set(ImNodesCol_Pin, chrome::kMuted);
		set(ImNodesCol_PinHovered, chrome::kAccentHi);

		set(ImNodesCol_BoxSelector, chrome::WithAlpha(chrome::kAccent, 0.20f));
		set(ImNodesCol_BoxSelectorOutline, chrome::kAccent);

		set(ImNodesCol_MiniMapBackground, chrome::WithAlpha(chrome::kBg, 0.75f));
		set(ImNodesCol_MiniMapBackgroundHovered, chrome::WithAlpha(chrome::kBg, 0.90f));
		set(ImNodesCol_MiniMapOutline, chrome::kStroke);
		set(ImNodesCol_MiniMapOutlineHovered, chrome::kAccent);
		set(ImNodesCol_MiniMapNodeBackground, chrome::kPanelHi);
		set(ImNodesCol_MiniMapNodeBackgroundHovered, chrome::kAccentDim);
		set(ImNodesCol_MiniMapNodeBackgroundSelected, chrome::kAccent);
		set(ImNodesCol_MiniMapNodeOutline, chrome::kStroke);
		set(ImNodesCol_MiniMapLink, chrome::kMuted);
		set(ImNodesCol_MiniMapLinkSelected, chrome::kAccent);
		set(ImNodesCol_MiniMapCanvas, chrome::WithAlpha(chrome::kAccent, 0.08f));
		set(ImNodesCol_MiniMapCanvasOutline, chrome::WithAlpha(chrome::kAccent, 0.45f));

		// Geometry taken from the editor's own style, so nodes are rounded and padded
		// like every other surface rather than to ImNodes' defaults.
		style.NodeCornerRounding = ImGui::GetStyle().FrameRounding + 2.0f;
		style.NodeBorderThickness = 1.0f;
		style.NodePadding = ImVec2(10.0f, 8.0f);
		style.LinkThickness = 2.6f;
		style.PinCircleRadius = 4.5f;
	}
} // namespace aether::editor
