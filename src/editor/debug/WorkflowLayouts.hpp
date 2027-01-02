#pragma once

#include <array>
#include <string_view>

#include "Icons.hpp"

namespace aether::editor
{
	// The regions every built-in layout is cut from. Bottom sits under the centre only, and
	// BottomRight is cut from its right end.
	enum class LayoutSlot
	{
		Left,
		LeftBottom,
		Right,
		RightBottom,
		Bottom,
		BottomRight,
		Center,
		Count,
	};

	// The work a layout is for, which is how the Layouts menu sorts them.
	enum class LayoutJob
	{
		Build,
		Look,
		Project,
	};

	using LayoutTabs = std::array<std::string_view, 3>;

	// One built-in dock layout. A panel is shown because it is listed in a slot, so a layout cannot
	// show a panel it has no place for. The first tab of a slot opens in front.
	struct WorkflowLayoutDef
	{
		const char* name;
		const char* icon;
		LayoutJob job;
		const char* tooltip;
		// Shares of the space being split, in LayoutSlot order; a slot with no tabs is not split off.
		std::array<float, 6> split;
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
	// viewport fills its panel. Slots: left, left bottom, right, right bottom, bottom, bottom right,
	// centre.
	inline constexpr std::array kWorkflowLayouts = {
	        WorkflowLayoutDef{"Default", ICON_FA_TABLE_COLUMNS, LayoutJob::Build, "Scene, viewport and inspector, with files and the console under the viewport.",
	                {0.17f, 0.0f, 0.22f, 0.0f, 0.27f, 0.41f},
	                {{{"Scene"}, {}, {"Inspector"}, {}, {"File Explorer", "Project"}, {"Console", "Performance"}, {"Viewport"}}}},
	        WorkflowLayoutDef{"3D / Scene", ICON_FA_TABLE_CELLS_LARGE, LayoutJob::Build, "Building a 3D scene: project files and the model library in a tray under the viewport.",
	                {0.18f, 0.0f, 0.26f, 0.0f, 0.28f, 0.0f},
	                {{{"Scene"}, {}, {"Inspector", "Post Processing"}, {}, {"File Explorer", "Kenney Browser", "Console"}, {}, {"Viewport"}}}},
	        WorkflowLayoutDef{"2D / Sprites", ICON_FA_TABLE_CELLS, LayoutJob::Build, "Building a 2D level: tile palette beside the viewport, sprite tools under it.",
	                {0.18f, 0.42f, 0.26f, 0.55f, 0.27f, 0.0f},
	                {{{"Scene"}, {"File Explorer"}, {"Inspector"}, {"Tile Palette"}, {"Sprite Animation", "Sprite Slicer", "Console"}, {}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Pixel Art / Animation", ICON_FA_PEN, LayoutJob::Build, "Drawing and animating sprites, with the game beside the canvas.",
	                {0.18f, 0.0f, 0.36f, 0.50f, 0.34f, 0.0f},
	                {{{"File Explorer"}, {}, {"Viewport"}, {"Inspector", "Scene"}, {"Sprite Animation"}, {}, {"Pixel Art", "Sprite Slicer"}}}},
	        WorkflowLayoutDef{"UI / HUD", ICON_FA_IMAGE, LayoutJob::Build, "Laying out menus and HUDs on a large canvas.",
	                {0.18f, 0.45f, 0.24f, 0.0f, 0.0f, 0.0f},
	                {{{"Scene"}, {"File Explorer"}, {"Inspector"}, {}, {}, {}, {"UI Canvas", "Viewport"}}}},
	        WorkflowLayoutDef{"Materials / Shading", ICON_FA_PALETTE, LayoutJob::Look, "The material graph in the centre, with the scene and its settings beside it.",
	                {0.17f, 0.45f, 0.38f, 0.55f, 0.0f, 0.0f},
	                {{{"File Explorer"}, {"Textures"}, {"Viewport"}, {"Inspector", "Scene"}, {}, {}, {"Material"}}}},
	        WorkflowLayoutDef{"Animation / Characters", ICON_FA_DIAGRAM_PROJECT, LayoutJob::Look, "Timelines and a character's animation graph under the viewport.",
	                {0.17f, 0.45f, 0.22f, 0.0f, 0.50f, 0.0f},
	                {{{"Scene"}, {"File Explorer"}, {"Inspector"}, {}, {"Animation Graph", "Timeline", "Console"}, {}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Effects / Particles", ICON_FA_WAND_MAGIC_SPARKLES, LayoutJob::Look, "Tuning particles against the scene and its post-processing.",
	                {0.17f, 0.0f, 0.30f, 0.45f, 0.24f, 0.0f},
	                {{{"Scene"}, {}, {"Particles"}, {"Inspector", "Post Processing"}, {"File Explorer", "Textures"}, {}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Rendering / Look-dev", ICON_FA_SUN, LayoutJob::Look, "Post-processing, the render graph and its textures.",
	                {0.17f, 0.0f, 0.28f, 0.45f, 0.28f, 0.0f},
	                {{{"Scene"}, {}, {"Post Processing", "Render Graph"}, {"Inspector"}, {"Textures", "Performance"}, {}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Assets / Import", ICON_FA_FOLDER, LayoutJob::Project, "Browsing project files, with the selected file's settings beside them.",
	                {0.30f, 0.0f, 0.30f, 0.0f, 0.36f, 0.0f},
	                {{{"File Explorer", "Kenney Browser"}, {}, {"Inspector", "Material"}, {}, {"Textures", "Console"}, {}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Scripting / Debug", ICON_FA_CODE, LayoutJob::Project, "A tall console under the game, with the scene and script fields beside it.",
	                {0.18f, 0.40f, 0.24f, 0.35f, 0.32f, 0.0f},
	                {{{"Scene"}, {"File Explorer"}, {"Inspector"}, {"Dev Tools"}, {"Console", "Control Server"}, {}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Performance / Profiling", ICON_FA_GAUGE_HIGH, LayoutJob::Project, "Frame timings, GPU passes and the settings that change them.",
	                {0.20f, 0.40f, 0.30f, 0.0f, 0.38f, 0.0f},
	                {{{"Settings"}, {"Dev Tools"}, {"Render Graph"}, {}, {"Performance", "Textures"}, {}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Build / Publish", ICON_FA_ARROW_RIGHT, LayoutJob::Project, "Project setup, publishing and build output.",
	                {0.26f, 0.50f, 0.26f, 0.0f, 0.32f, 0.0f},
	                {{{"Build"}, {"Project"}, {"Settings"}, {}, {"Console"}, {}, {"Viewport"}}}},
	        WorkflowLayoutDef{"Minimal", ICON_FA_WINDOW_MAXIMIZE, LayoutJob::Project, "Scene, viewport and inspector.",
	                {0.18f, 0.0f, 0.22f, 0.0f, 0.0f, 0.0f},
	                {{{"Scene"}, {}, {"Inspector"}, {}, {}, {}, {"Viewport"}}}},
	};

	// Below this width a split column or tray leaves both halves too small to use.
	inline constexpr float kNarrowLayoutWidth = 1600.0f;

	// The same layout for a narrow window: one left column, holding the halves it would split off.
	[[nodiscard]] constexpr WorkflowLayoutDef NarrowLayout(WorkflowLayoutDef layout)
	{
		const auto slot = [&layout](LayoutSlot which) -> LayoutTabs& { return layout.slots[static_cast<std::size_t>(which)]; };
		const auto joinLeft = [&slot](LayoutSlot from)
		{
			std::size_t next = 0;
			for (std::string_view& tab: slot(from))
			{
				while (next < slot(LayoutSlot::Left).size() && !slot(LayoutSlot::Left)[next].empty())
				{
					++next;
				}
				if (!tab.empty() && next < slot(LayoutSlot::Left).size())
				{
					slot(LayoutSlot::Left)[next] = tab;
					tab = {};
				}
			}
		};
		joinLeft(LayoutSlot::LeftBottom);
		if (layout.Has(LayoutSlot::BottomRight))
		{
			joinLeft(LayoutSlot::Bottom);
			slot(LayoutSlot::Bottom) = slot(LayoutSlot::BottomRight);
			slot(LayoutSlot::BottomRight) = {};
		}
		if (float& right = layout.split[static_cast<std::size_t>(LayoutSlot::Right)]; right < 0.26f)
		{
			right = 0.26f; // A position row needs this much to show its three numbers.
		}
		return layout;
	}
} // namespace aether::editor
