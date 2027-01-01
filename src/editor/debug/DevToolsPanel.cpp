#include "DevToolsPanel.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/EditorShortcuts.hpp"
#include "debug/InspectorWidgets.hpp"

#include <algorithm>
#include <optional>
#include <string>
#include "rendering/Renderer.hpp"
#include <imgui.h>

#include "Icons.hpp"
#include "PlayState.hpp"
#include "debug/DebugPanel.hpp"
#include "layers/AppLayer.hpp"
#include "physics/PhysicsDebugRenderer.hpp"
#include "rendering/RenderQueue.hpp"
#include "scripting/CSharpScriptingSubsystem.hpp"
#include "utils/Profiler.hpp"
#include "utils/TomlConfig.hpp"

namespace aether::editor
{
	namespace
	{
		// A switch that says underneath what turning it on does.
		bool ExplainedCheckbox(const char* label, const char* explanation, bool* value)
		{
			const float font = ImGui::GetFontSize();
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const float box = ImGui::GetFrameHeight();
			const float height = font * 2.1f + 4.0f;
			ImGui::PushID(label);
			ImGui::SetCursorScreenPos(ImVec2(pos.x, pos.y + (height - box) * 0.5f));
			app::NameNextWidget(label);
			bool changed = ImGui::Checkbox("##value", value);
			// The words are part of the switch, as they are on any other checkbox.
			ImGui::SetCursorScreenPos(ImVec2(pos.x + box, pos.y));
			if (ImGui::InvisibleButton("##words", ImVec2(std::max(1.0f, ImGui::GetContentRegionAvail().x), height)))
			{
				*value = !*value;
				changed = true;
			}
			ImGui::PopID();
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const float textX = pos.x + box + 8.0f;
			drawList->AddText(ImVec2(textX, pos.y + 1.0f), chrome::U32(chrome::kText), label);
			chrome::TextSized(drawList, font * 0.88f, ImVec2(textX, pos.y + 2.0f + font * 1.05f), chrome::kMuted, explanation);
			return changed;
		}

		// What is switched on that makes the picture, or its cost, not the game's own.
		std::string FaultSwitches(const RenderQueue& queue, const Renderer& renderer)
		{
			std::string on;
			int count = 0;
			const auto add = [&](const bool active, const char* name, const char* effect)
			{
				if (active)
				{
					on = ++count == 1 ? std::string(name) + " is on: " + effect : std::to_string(count) + " fault-finding switches are on";
				}
			};
			add(queue.IsDebugForceVisible(), "Force visible", "nothing is culled");
			add(queue.IsDebugBypassIndirect(), "Bypass indirect", "drawing is slower");
			add(queue.IsDebugDisableAnimation(), "Disable animation", "models hold still");
			add(renderer.GetCullMode().has_value(), "Cull mode", "materials are overruled");
			return on;
		}
	} // namespace

	void DevToolsPanel::OnUpdate(app::LayerContext& context)
	{
		AE_PROFILE_ZONE();

		// Resolved every frame rather than on the play transition, so it is correct however
		// play mode is entered - the toolbar button, a keybind, or the control server - and
		// there is no transition hook to forget to hook up.
		const auto* play = context.TryGet<app::PlayState>();
		const bool suppressForPlay = play != nullptr && play->IsPlaying() && !aether::AreEditorGizmosInPlayEnabled();
		aether::SetPhysicsDebugShapesEnabled(m_physicsShapesWanted && !suppressForPlay);

		// Queued here rather than from a window of its own: it is one more debug overlay,
		// and it already depended on the master switch above.
		DrawLightGizmos(context, m_lightGizmos);
	}

	void DevToolsPanel::DrawOverlays()
	{
		if (!ImGui::BeginTable("##overlays", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX))
		{
			return;
		}
		ImGui::TableNextColumn();
		bool overlay = aether::IsDebugRenderingEnabled();
		if (ImGui::Checkbox("Debug overlay", &overlay))
		{
			aether::SetDebugRenderingEnabled(overlay);
		}
		ImGui::SetItemTooltip("The switch for everything else in this section");

		// Everything below is drawn through the overlay, so without it none of them show.
		ImGui::BeginDisabled(!overlay);
		ImGui::TableNextColumn();
		// Bound to the wish, not to the live flag: while playing the live flag reads
		// false, and binding to it would make the checkbox appear to untick itself.
		if (ImGui::Checkbox("Physics shapes", &m_physicsShapesWanted))
		{
			aether::SetPhysicsDebugShapesEnabled(m_physicsShapesWanted);
		}
		ImGui::TableNextColumn();
		ImGui::Checkbox("Light icons", &m_lightGizmos.enabled);
		ImGui::BeginDisabled(!m_lightGizmos.enabled);
		ImGui::TableNextColumn();
		ImGui::Checkbox("Point light range", &m_lightGizmos.pointVolumes);
		ImGui::TableNextColumn();
		ImGui::Checkbox("Spot cones", &m_lightGizmos.spotCones);
		ImGui::TableNextColumn();
		ImGui::Checkbox("Sun direction", &m_lightGizmos.sunDirection);
		ImGui::TableNextColumn();
		ImGui::Checkbox("Shadow markers", &m_lightGizmos.shadowMarkers);
		ImGui::EndDisabled();
		ImGui::TableNextColumn();
		bool inPlay = aether::AreEditorGizmosInPlayEnabled();
		if (ImGui::Checkbox("Also while playing", &inPlay))
		{
			aether::SetEditorGizmosInPlayEnabled(inPlay);
		}
		ImGui::SetItemTooltip("Keep these on screen during play. Off, Play shows the game itself.");
		ImGui::EndDisabled();
		ImGui::EndTable();

		ImGui::BeginDisabled(!overlay || !m_lightGizmos.enabled);
		iw::PropFloat("Icon size", &m_lightGizmos.scale, 0.005f, 0.25f, 2.0f);
		ImGui::EndDisabled();
	}

	void DevToolsPanel::OnImGui(app::LayerContext& context)
	{
		AE_PROFILE_ZONE();

		// NOT "Debug": ImGui creates its own fallback window with that title, so this panel
		// shared a name with it - two tabs both reading "Debug", and anything looking the
		// window up by name found ImGui's rather than this one.
		BeginWindow();
		auto& renderer = context.Get<Renderer>();
		auto& renderQueue = context.Get<RenderQueue>();

		if (const std::string on = FaultSwitches(renderQueue, renderer); !on.empty())
		{
			const float font = ImGui::GetFontSize();
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const ImVec2 size(ImGui::GetContentRegionAvail().x, font + 14.0f);
			const ImVec2 max(pos.x + size.x, pos.y + size.y);
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			drawList->AddRectFilled(pos, max, chrome::U32(chrome::WithAlpha(chrome::kWarning, 0.10f)), 3.0f);
			drawList->AddRect(pos, max, chrome::U32(chrome::WithAlpha(chrome::kWarning, 0.55f)), 3.0f);
			const float reset = chrome::ButtonWidth("Reset");
			drawList->AddText(ImVec2(pos.x + 10.0f, pos.y + 7.0f), chrome::U32(chrome::kWarning), ICON_FA_TRIANGLE_EXCLAMATION);
			drawList->PushClipRect(pos, ImVec2(max.x - reset - 8.0f, max.y), true);
			drawList->AddText(ImVec2(pos.x + 10.0f + font * 1.6f, pos.y + 7.0f), chrome::U32(chrome::kText), on.c_str());
			drawList->PopClipRect();
			ImGui::SetCursorScreenPos(ImVec2(max.x - reset - 4.0f, pos.y + 2.0f));
			if (chrome::GhostButton("Reset", ImVec2(reset, size.y - 4.0f), chrome::kWarning))
			{
				renderQueue.SetDebugForceVisible(false);
				renderQueue.SetDebugBypassIndirect(false);
				renderQueue.SetDebugDisableAnimation(false);
				renderer.SetCullMode(std::nullopt);
			}
			ImGui::SetCursorScreenPos(pos);
			ImGui::Dummy(size);
		}

		if (iw::SectionHeader(ICON_FA_EYE "  Draw in the viewport", ImGuiTreeNodeFlags_DefaultOpen))
		{
			DrawOverlays();
		}

		if (iw::SectionHeader(ICON_FA_BOLT "  Find a rendering fault", ImGuiTreeNodeFlags_DefaultOpen))
		{
			bool forceVisible = renderQueue.IsDebugForceVisible();
			if (ExplainedCheckbox("Force visible", "Draw everything, even off screen", &forceVisible))
			{
				renderQueue.SetDebugForceVisible(forceVisible);
			}
			bool bypassIndirect = renderQueue.IsDebugBypassIndirect();
			if (ExplainedCheckbox("Bypass indirect", "Draw without GPU-built commands", &bypassIndirect))
			{
				renderQueue.SetDebugBypassIndirect(bypassIndirect);
			}
			bool disableAnimation = renderQueue.IsDebugDisableAnimation();
			if (ExplainedCheckbox("Disable animation", "Hold every skinned model still", &disableAnimation))
			{
				renderQueue.SetDebugDisableAnimation(disableAnimation);
			}

			// Entry 0 is no override at all, which is the default: a two-sided material has to
			// be able to turn its own culling off, and it cannot if this forces one on
			// everything.
			const std::optional<gpu::CullMode> currentCull = renderer.GetCullMode();
			int cullMode = currentCull ? static_cast<int>(*currentCull) + 1 : 0;
			const char* const cullModeNames[] = {"Per material", "None", "Front", "Back", "Front and back"};
			if (iw::PropCombo("Cull mode", &cullMode, cullModeNames, static_cast<int>(std::size(cullModeNames))))
			{
				renderer.SetCullMode(cullMode == 0 ? std::nullopt : std::optional<gpu::CullMode>(static_cast<aether::gpu::CullMode>(cullMode - 1)));
			}
		}

		ImGui::Dummy(ImVec2(0.0f, 4.0f));
		if (auto* scripting = context.TryGet<app::scripting::CSharpScriptingSubsystem>())
		{
			const std::string label = std::string(ICON_FA_ROTATE "  Reload Scripts   ") + shortcuts::kReloadScripts.display;
			if (chrome::OutlineButton(label.c_str(), ImVec2(-1.0f, 0.0f)))
			{
				scripting->RequestReload();
			}
		}
		ImGui::End();
	}

	void DevToolsPanel::LoadSettings(TomlConfig& config, app::LayerContext& context)
	{
		// Same key the old Post Processing panel used, so an override already saved by a
		// previous build still applies after the control moved here.
		constexpr int kMaxCullIndex = static_cast<int>(aether::gpu::CullMode::FrontAndBack) + 1;
		int cullMode = static_cast<int>(config.GetFloat("debug.scene_cull_override_index", 0.0f));
		cullMode = std::clamp(cullMode, 0, kMaxCullIndex);
		context.Get<Renderer>().SetCullMode(cullMode == 0 ? std::nullopt : std::optional<gpu::CullMode>(static_cast<aether::gpu::CullMode>(cullMode - 1)));
		const bool overlay = config.GetBool("debug.debugoverlay", aether::IsDebugRenderingEnabled());
		aether::SetDebugRenderingEnabled(overlay);
		m_physicsShapesWanted = config.GetBool("debug.physicsdebugrendering", aether::IsPhysicsDebugShapesEnabled());
		aether::SetPhysicsDebugShapesEnabled(m_physicsShapesWanted);
		aether::SetEditorGizmosInPlayEnabled(config.GetBool("debug.editorgizmosinplay", aether::AreEditorGizmosInPlayEnabled()));
		// Same keys the Lighting panel used, so toggles set before the merge still apply.
		m_lightGizmos.enabled = config.GetBool("debug.lightgizmos", m_lightGizmos.enabled);
		m_lightGizmos.pointVolumes = config.GetBool("debug.lightgizmopointvolumes", m_lightGizmos.pointVolumes);
		m_lightGizmos.spotCones = config.GetBool("debug.lightgizmospotcones", m_lightGizmos.spotCones);
		m_lightGizmos.sunDirection = config.GetBool("debug.lightgizmosundirection", m_lightGizmos.sunDirection);
		m_lightGizmos.shadowMarkers = config.GetBool("debug.lightgizmoshadowmarkers", m_lightGizmos.shadowMarkers);
		m_lightGizmos.scale = config.GetFloat("debug.lightgizmoscale", m_lightGizmos.scale);
	}

	void DevToolsPanel::SaveSettings(TomlConfig& config, app::LayerContext& context) const
	{
		const std::optional<gpu::CullMode> cull = context.Get<Renderer>().GetCullMode();
		config.Set("debug.scene_cull_override_index", static_cast<float>(cull ? static_cast<int>(*cull) + 1 : 0));
		config.Set("debug.debugoverlay", aether::IsDebugRenderingEnabled());
		// The wish, not the live flag - see the member's declaration.
		config.Set("debug.physicsdebugrendering", m_physicsShapesWanted);
		config.Set("debug.editorgizmosinplay", aether::AreEditorGizmosInPlayEnabled());
		config.Set("debug.lightgizmos", m_lightGizmos.enabled);
		config.Set("debug.lightgizmopointvolumes", m_lightGizmos.pointVolumes);
		config.Set("debug.lightgizmospotcones", m_lightGizmos.spotCones);
		config.Set("debug.lightgizmosundirection", m_lightGizmos.sunDirection);
		config.Set("debug.lightgizmoshadowmarkers", m_lightGizmos.shadowMarkers);
		config.Set("debug.lightgizmoscale", m_lightGizmos.scale);
	}
} // namespace aether::editor
