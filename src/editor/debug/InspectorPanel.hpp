#pragma once

#include <optional>
#include <string_view>

#include <glm/glm.hpp>

#include "debug/DebugPanel.hpp"
#include "scene/Entity.hpp"

namespace aether
{
	class World;
}

namespace aether::editor
{
	// The scene's directional light, which belongs to the scene and not to an entity.
	struct SunSettings
	{
		glm::vec3 color{1.0f};
		glm::vec3 direction{0.0f, 1.0f, 0.0f}; // towards the sun
		float intensity = 1.0f;

		bool operator==(const SunSettings&) const = default;
	};

	class InspectorPanel final : public DebugPanel
	{
	public:
		std::string_view GetName() const override
		{
			return "Inspector";
		}

		// Part of the default layout: what the selected thing is.
		[[nodiscard]] bool DefaultVisible() const override
		{
			return true;
		}

		void OnImGui(app::LayerContext& context) override;

	private:
		static bool IsAlive(const World& world, Entity entity);

		// What is shown with nothing selected, in InspectorScene.cpp: the scene's sun, sky and fog.
		void DrawScene(app::LayerContext& context);
		// Records a finished edit of the sun. Runs every frame, as a click may have selected something.
		void FlushSunEdit(app::LayerContext& context);
		std::optional<SunSettings> m_sunBefore;

		char m_addFilter[48] = {};
		bool m_addFocusPending = false;
		char m_addTagBuf[48] = {};

	};
} // namespace aether::editor
