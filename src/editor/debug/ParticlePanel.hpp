#pragma once

#include <string_view>

#include "debug/DebugPanel.hpp"
#include "particles/ParticleComponents.hpp"
#include "scene/Entity.hpp"

namespace aether
{
	class World;
}

namespace aether::editor
{
	// Makes particle emitters: a live preview with its own simulation, presets and settings,
	// then a new entity or the selected one. Nothing touches the scene before that.
	class ParticlePanel final : public DebugPanel
	{
	public:
		ParticlePanel();

		std::string_view GetName() const override
		{
			return "Particles";
		}

		[[nodiscard]] bool DefaultVisible() const override
		{
			return false;
		}

		void OnImGui(app::LayerContext& context) override;

	private:
		void SyncPreview();
		void RestartPreview();
		void DrawPreview();
		void DrawPresets();
		void DrawSettings();
		void DrawCommit(app::LayerContext& context, World& world);

		ParticleEmitterComponent m_config;  // the authored config
		ParticleEmitterComponent m_preview; // running preview sim (owns its particles)
		int m_preset = 0;
		bool m_playing = true;
		float m_emptyFor = 0.0f;
		Entity m_appliedTo;
		double m_appliedUntil = 0.0;
	};
} // namespace aether::editor
