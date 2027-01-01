#pragma once

#include <optional>
#include <string>
#include <vector>

#include "debug/DebugPanel.hpp"

namespace aether
{
	class PostProcessStack;
	class SettingsService;
}

namespace aether::editor
{

	class PostProcessingPanel final : public DebugPanel
	{
	public:
		std::string_view GetName() const override
		{
			return "Post Processing";
		}

		void OnDetach(app::LayerContext& context) override;
		void OnUpdate(app::LayerContext& context) override;
		void OnImGui(app::LayerContext& context) override;

	private:
		// The look as it was before the compare button was held.
		struct Look
		{
			float contrast, saturation, temperature, tint;
			float vignette, roundness, fringing, grain, sharpness, bloom;
		};

		void DrawTop(PostProcessStack& stack, SettingsService& settings);
		void DrawSections(PostProcessStack& stack, SettingsService& settings);
		void DrawAdvanced(PostProcessStack& stack);
		void EndCompare(PostProcessStack& stack);

		// Turns what this frame's controls changed into one undo step per drag, click or reset.
		void RecordEdits(app::LayerContext& context, SettingsService& settings, std::vector<std::string> drawnFrom);

		std::vector<std::string> m_editedFrom;
		std::optional<Look> m_before;
		int m_drawnFrame = -1;
		float m_probe = 1.0f;
	};

} // namespace aether::editor
