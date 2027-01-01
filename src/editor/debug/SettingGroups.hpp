#pragma once

#include <array>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>

#include "Icons.hpp"
#include "debug/SettingLabel.hpp"

namespace aether::editor
{
	struct SettingGroup
	{
		const char* name;
		const char* icon;
	};

	inline constexpr std::array kSettingGroups{
	        SettingGroup{"Window", ICON_FA_WINDOW_MAXIMIZE},
	        SettingGroup{"Frame rate", ICON_FA_GAUGE_HIGH},
	        SettingGroup{"Quality", ICON_FA_IMAGE},
	        SettingGroup{"Exposure", ICON_FA_SUN},
	        SettingGroup{"Colour", ICON_FA_PALETTE},
	        SettingGroup{"Bloom and fog", ICON_FA_WAND_MAGIC_SPARKLES},
	        SettingGroup{"Reflections", ICON_FA_EYE},
	        SettingGroup{"Shadows", ICON_FA_CLOUD},
	        SettingGroup{"Motion", ICON_FA_PERSON_RUNNING},
	        SettingGroup{"Sound", ICON_FA_VOLUME_HIGH},
	        SettingGroup{"Project", ICON_FA_CUBE},
	        SettingGroup{"Cursor", ICON_FA_ARROW_POINTER},
	        SettingGroup{"Physics", ICON_FA_WEIGHT_HANGING},
	        SettingGroup{"Streaming", ICON_FA_DOWNLOAD},
	        SettingGroup{"Network", ICON_FA_NETWORK_WIRED},
	        SettingGroup{"Other", ICON_FA_GEAR},
	};

	// Which group a key such as "graphics.exposureKey" is listed under. The first rule that
	// starts it wins, and one that no rule knows still appears, under Other.
	[[nodiscard]] constexpr std::size_t SettingGroupOf(const std::string_view key)
	{
		struct Rule
		{
			std::string_view prefix;
			std::string_view group;
		};
		constexpr Rule kRules[] = {
		        {"window.", "Window"},
		        {"graphics.imguiViewports", "Window"},
		        {"graphics.uiScale", "Window"},
		        {"graphics.vsync", "Frame rate"},
		        {"graphics.framesInFlight", "Frame rate"},
		        {"graphics.syncSlack", "Frame rate"},
		        {"graphics.lowLatency", "Frame rate"},
		        {"graphics.latency", "Frame rate"},
		        {"graphics.asyncCompute", "Frame rate"},
		        {"app.targetFps", "Frame rate"},
		        {"app.idle", "Frame rate"},
		        {"graphics.tonemap", "Exposure"},
		        {"graphics.autoExposure", "Exposure"},
		        {"graphics.exposure", "Exposure"},
		        {"graphics.grade", "Colour"},
		        {"graphics.vignette", "Colour"},
		        {"graphics.chromatic", "Colour"},
		        {"graphics.filmGrain", "Colour"},
		        {"graphics.bloom", "Bloom and fog"},
		        {"graphics.volumetric", "Bloom and fog"},
		        {"graphics.reflection", "Reflections"},
		        {"graphics.gtao", "Shadows"},
		        {"graphics.contactShadow", "Shadows"},
		        {"graphics.shadow", "Shadows"},
		        {"graphics.motionBlur", "Motion"},
		        {"graphics.", "Quality"},
		        {"audio.", "Sound"},
		        {"app.", "Project"},
		        {"scripting.", "Project"},
		        {"cursor.", "Cursor"},
		        {"physics.", "Physics"},
		        {"streaming.", "Streaming"},
		        {"network.", "Network"},
		};
		std::string_view group = "Other";
		for (const Rule& rule: kRules)
		{
			if (key.starts_with(rule.prefix))
			{
				group = rule.group;
				break;
			}
		}
		std::size_t index = 0;
		while (group != kSettingGroups[index].name)
		{
			++index;
		}
		return index;
	}

	// The label of a setting under its group's own heading: "Exposure key" is just "Key".
	[[nodiscard]] inline std::string SettingLabelInGroup(const std::string_view key)
	{
		std::string label = SettingLabel(key.substr(key.rfind('.') + 1));
		for (const std::string_view said: {"Exposure ", "Grade ", "Bloom ", "Reflection ", "Cursor "})
		{
			if (label.size() > said.size() && label.starts_with(said))
			{
				label.erase(0, said.size());
				label[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(label[0])));
			}
		}
		return label;
	}
} // namespace aether::editor
