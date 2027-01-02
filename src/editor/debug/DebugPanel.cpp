#include "debug/DebugPanel.hpp"

#include <array>

#include <imgui_internal.h>

#include "Icons.hpp"

namespace aether::editor
{
	const char* PanelIcon(const std::string_view name)
	{
		struct Entry
		{
			std::string_view name;
			const char* icon;
		};
		static constexpr std::array kIcons{
		        Entry{"Scene", ICON_FA_CUBES},
		        Entry{"Inspector", ICON_FA_SLIDERS},
		        Entry{"Viewport", ICON_FA_VIDEO},
		        Entry{"UI Canvas", ICON_FA_TABLE_CELLS_LARGE},
		        Entry{"File Explorer", ICON_FA_FOLDER},
		        Entry{"Project", ICON_FA_CUBE},
		        Entry{"Kenney Browser", ICON_FA_CLOUD_SUN},
		        Entry{"Build", ICON_FA_ARROW_RIGHT},
		        Entry{"Material", ICON_FA_PALETTE},
		        Entry{"Textures", ICON_FA_IMAGE},
		        Entry{"Particles", ICON_FA_WAND_MAGIC_SPARKLES},
		        Entry{"Post Processing", ICON_FA_SUN},
		        Entry{"Animation Graph", ICON_FA_DIAGRAM_PROJECT},
		        Entry{"Timeline", ICON_FA_TIMELINE},
		        Entry{"Sprite Slicer", ICON_FA_OBJECT_GROUP},
		        Entry{"Sprite Animation", ICON_FA_FILM},
		        Entry{"Tile Palette", ICON_FA_LAYER_GROUP},
		        Entry{"Pixel Art", ICON_FA_PEN},
		        Entry{"Console", ICON_FA_CODE},
		        Entry{"Performance", ICON_FA_GAUGE_HIGH},
		        Entry{"Render Graph", ICON_FA_LINK},
		        Entry{"Dev Tools", ICON_FA_BOLT},
		        Entry{"Settings", ICON_FA_GEAR},
		        Entry{"Theme", ICON_FA_PALETTE},
		        Entry{"Control Server", ICON_FA_GLOBE},
		        Entry{"Reference Images", ICON_FA_IMAGE},
		        Entry{"Level Convert", ICON_FA_CUBES},
		};
		for (const Entry& entry: kIcons)
		{
			if (entry.name == name)
			{
				return entry.icon;
			}
		}
		return ICON_FA_WINDOW_MAXIMIZE;
	}

	std::string_view PanelLabel(const std::string_view name)
	{
		return name == "File Explorer" ? std::string_view{"Files"} : name;
	}

	std::string PanelWindowTitle(const std::string_view name, const std::string_view suffix)
	{
		// A project window may bring its own "label###id".
		const std::size_t split = name.find("###");
		const std::string_view label = name.substr(0, split);
		const std::string_view id = split == std::string_view::npos ? name : name.substr(split + 3);

		std::string title = PanelIcon(label);
		title += "  ";
		title += PanelLabel(label);
		title += suffix;
		title += "###";
		title += id;
		return title;
	}

	bool BeginPanelWindow(const std::string_view name, bool* open, const std::string_view suffix, const ImGuiWindowFlags flags)
	{
		const std::string title = PanelWindowTitle(name, suffix);

		// The tab in use is brightest and the ones behind others are dim. ImGui has no colours for
		// that, but it copies the text colour for the tab at Begin.
		ImVec4 text = chrome::kText;
		const ImGuiWindow* window = ImGui::FindWindowByName(title.c_str());
		if (window != nullptr && window->DockIsActive && (window->DC.DockTabItemStatusFlags & ImGuiItemStatusFlags_HoveredRect) == 0)
		{
			const ImGuiWindow* focused = ImGui::GetCurrentContext()->NavWindow;
			if (!window->DockTabIsVisible)
			{
				text = chrome::kMuted;
			}
			else if (focused == nullptr || focused->RootWindow != window)
			{
				text = ImLerp(chrome::kMuted, chrome::kText, 0.6f);
			}
		}
		ImGui::PushStyleColor(ImGuiCol_Text, text);
		const bool shown = ImGui::Begin(title.c_str(), open, flags);
		ImGui::PopStyleColor();
		return shown;
	}
} // namespace aether::editor
