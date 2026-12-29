#pragma once

#include <array>
#include <string_view>

namespace aether::editor
{
	// The regions every built-in layout is cut from. Bottom sits under the centre only.
	enum class LayoutSlot
	{
		Left,
		LeftBottom,
		Right,
		RightBottom,
		Bottom,
		Center,
		Count,
	};

	using LayoutTabs = std::array<std::string_view, 3>;

	// One built-in dock layout. A panel is shown because it is listed in a slot, so a layout cannot
	// show a panel it has no place for. The first tab of a slot opens in front.
	struct WorkflowLayoutDef
	{
		const char* name;
		const char* tooltip;
		// Shares of the space being split, in LayoutSlot order; a slot with no tabs is not split off.
		std::array<float, 5> split;
		std::array<LayoutTabs, static_cast<std::size_t>(LayoutSlot::Count)> slots;

		[[nodiscard]] constexpr const LayoutTabs& Tabs(LayoutSlot slot) const
		{
			return slots[static_cast<std::size_t>(slot)];
		}

		[[nodiscard]] constexpr bool Has(LayoutSlot slot) const
		{
			return !Tabs(slot)[0].empty();
		}

		[[nodiscard]] constexpr float Split(LayoutSlot slot) const
		{
			return split[static_cast<std::size_t>(slot)];
		}

		[[nodiscard]] constexpr bool Shows(std::string_view panel) const
		{
			for (const LayoutTabs& tabs: slots)
			{
				for (const std::string_view tab: tabs)
				{
					if (!tab.empty() && tab == panel)
					{
						return true;
					}
				}
			}
			return false;
		}
	};

	// The first entry is what a new user and Reset Layout get. Bottom trays are sized so a 16:9
	// viewport fills its panel. Slots: left, left bottom, right, right bottom, bottom, centre.
	inline constexpr std::array kWorkflowLayouts = {
	        WorkflowLayoutDef{"Default", "Scene, project files, viewport, inspector and console.",
	                {0.19f, 0.42f, 0.24f, 0.0f, 0.27f},
	                {{{"Scene"}, {"File Explorer", "Project"}, {"Inspector"}, {}, {"Console", "Performance"}, {"Viewport"}}}},
	        WorkflowLayoutDef{"3D / Scene", "Building a 3D scene: project files and the model library in a tray under the viewport.",
	                {0.18f, 0.0f, 0.26f, 0.0f, 0.28f},
	                {{{"Scene"}, {}, {"Inspector", "Post Processing"}, {}, {"File Explorer", "Kenney Browser", "Console"}, {"Viewport"}}}},
	        WorkflowLayoutDef{"2D / Sprites", "Building a 2D level: tile palette beside the viewport, sprite tools under it.",
	                {0.18f, 0.42f, 0.26f, 0.55f, 0.27f},
	                {{{"Scene"}, {"File Explorer"}, {"Inspector"}, {"Tile Palette"}, {"Sprite Animation", "Sprite Slicer", "Console"}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Pixel Art / Animation", "Drawing and animating sprites, with the game beside the canvas.",
	                {0.18f, 0.0f, 0.36f, 0.50f, 0.34f},
	                {{{"File Explorer"}, {}, {"Viewport"}, {"Inspector", "Scene"}, {"Sprite Animation"}, {"Pixel Art", "Sprite Slicer"}}}},
	        WorkflowLayoutDef{"UI / HUD", "Laying out menus and HUDs on a large canvas.",
	                {0.18f, 0.45f, 0.24f, 0.0f, 0.0f},
	                {{{"Scene"}, {"File Explorer"}, {"Inspector"}, {}, {}, {"UI Canvas", "Viewport"}}}},
	        WorkflowLayoutDef{"Materials / Shading", "The material graph in the centre, with the scene and its settings beside it.",
	                {0.17f, 0.45f, 0.38f, 0.55f, 0.0f},
	                {{{"File Explorer"}, {"Textures"}, {"Viewport"}, {"Inspector", "Scene"}, {}, {"Material"}}}},
	        WorkflowLayoutDef{"Effects / Particles", "Tuning particles against the scene and its post-processing.",
	                {0.17f, 0.0f, 0.30f, 0.45f, 0.24f},
	                {{{"Scene"}, {}, {"Particles"}, {"Inspector", "Post Processing"}, {"File Explorer", "Textures"}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Rendering / Look-dev", "Post-processing, the render graph and its textures.",
	                {0.17f, 0.0f, 0.28f, 0.45f, 0.28f},
	                {{{"Scene"}, {}, {"Post Processing", "Render Graph"}, {"Inspector"}, {"Textures", "Performance"}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Assets / Import", "Browsing project files, with the selected file's settings beside them.",
	                {0.30f, 0.0f, 0.30f, 0.0f, 0.36f},
	                {{{"File Explorer", "Kenney Browser"}, {}, {"Inspector", "Material"}, {}, {"Textures", "Console"}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Scripting / Debug", "A tall console under the game, with the scene and script fields beside it.",
	                {0.18f, 0.40f, 0.24f, 0.35f, 0.32f},
	                {{{"Scene"}, {"File Explorer"}, {"Inspector"}, {"Dev Tools"}, {"Console", "Control Server"}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Performance / Profiling", "Frame timings, GPU passes and the settings that change them.",
	                {0.20f, 0.40f, 0.30f, 0.0f, 0.38f},
	                {{{"Settings"}, {"Dev Tools"}, {"Render Graph"}, {}, {"Performance", "Textures"}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Build / Publish", "Project setup, publishing and build output.",
	                {0.26f, 0.50f, 0.26f, 0.0f, 0.32f},
	                {{{"Build"}, {"Project"}, {"Settings"}, {}, {"Console"}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Minimal", "Scene, viewport and inspector.",
	                {0.18f, 0.0f, 0.22f, 0.0f, 0.0f},
	                {{{"Scene"}, {}, {"Inspector"}, {}, {}, {"Viewport"}}}},
	};
} // namespace aether::editor
