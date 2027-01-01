#include "debug/InspectorPanel.hpp"

#include <algorithm>
#include <memory>
#include <string>

#include <imgui.h>

#include "Color.hpp"
#include "Icons.hpp"
#include "PlayState.hpp"
#include "debug/AddToScene.hpp"
#include "debug/ComponentDrawers.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/EditorCommand.hpp"
#include "debug/EditorWindowActions.hpp"
#include "debug/InspectorWidgets.hpp"
#include "debug/ReflectedComponentDrawer.hpp"
#include "debug/ViewportWidgets.hpp"
#include "editor/UndoStack.hpp"
#include "layers/AppLayer.hpp"
#include "rendering/Renderer.hpp"
#include "scene/Components.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/LightComponents.hpp"
#include "scene/SceneSubsystem.hpp"
#include "scene/World.hpp"

// The Inspector with nothing selected: what belongs to the scene itself.
namespace aether::editor
{
	namespace
	{
		SunSettings ReadSun(const Renderer& renderer)
		{
			return {renderer.GetSunColor(), renderer.GetDirectionalLightDirection(), renderer.GetDirectionalLightIntensity()};
		}

		void ApplySun(Renderer& renderer, const SunSettings& sun)
		{
			renderer.SetDirectionalLight(sun.direction, sun.intensity);
			renderer.SetSunColor(sun.color);
		}

		class SunCommand final : public IEditorCommand
		{
		public:
			SunCommand(const SunSettings& before, const SunSettings& after)
			    : m_before(before), m_after(after)
			{
			}

			void Undo(World&, ServiceContainer& services) override
			{
				ApplySun(services.Get<Renderer>(), m_before);
			}

			void Redo(World&, ServiceContainer& services) override
			{
				ApplySun(services.Get<Renderer>(), m_after);
			}

			[[nodiscard]] std::string_view Label() const override
			{
				return "Sun";
			}

		private:
			SunSettings m_before;
			SunSettings m_after;
		};

		template<typename Component>
		Entity FirstEnabled(World& world)
		{
			for (const auto handle: world.GetRegistry().view<Component>())
			{
				if (!ecs::HasDisabledAncestor(world, World::FromEntt(handle)))
				{
					return World::FromEntt(handle);
				}
			}
			return {};
		}

		bool AddTile(const char* icon, const char* label, const ImVec4& color, float width)
		{
			const bool pressed = ImGui::Button((std::string("##add") + label).c_str(), ImVec2(width, ImGui::GetFrameHeight()));
			const ImVec2 min = ImGui::GetItemRectMin();
			const float y = min.y + ImGui::GetStyle().FramePadding.y;
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			drawList->PushClipRect(min, ImGui::GetItemRectMax(), true);
			drawList->AddText(ImVec2(min.x + 9.0f, y), ImGui::GetColorU32(color), icon);
			drawList->AddText(ImVec2(min.x + 32.0f, y), ImGui::GetColorU32(chrome::kText), label);
			drawList->PopClipRect();
			return pressed;
		}

		// A closed section that lives in a window of its own.
		bool OpenWindowRow(const char* label)
		{
			ImGui::SetNextItemOpen(false);
			iw::SectionHeader(label);
			return ImGui::IsItemClicked();
		}
	} // namespace

	void InspectorPanel::FlushSunEdit(app::LayerContext& context)
	{
		if (!m_sunBefore || ImGui::IsAnyItemActive())
		{
			return;
		}
		const SunSettings before = *m_sunBefore;
		m_sunBefore.reset();
		// Stop puts back whatever was changed while playing, so there is nothing to undo.
		const auto* play = context.TryGet<app::PlayState>();
		const auto* renderer = context.TryGet<Renderer>();
		auto* undo = context.TryGet<UndoStack>();
		if (renderer != nullptr && undo != nullptr && (play == nullptr || !play->IsPlaying()) && !(ReadSun(*renderer) == before))
		{
			undo->Record(std::make_unique<SunCommand>(before, ReadSun(*renderer)));
		}
	}

	void InspectorPanel::DrawScene(app::LayerContext& context)
	{
		World& world = context.Get<World>();
		const bool flat = world.GetSceneKind() == SceneKind::Scene2D;
		const auto* scenes = context.TryGet<SceneSubsystem>();
		const std::string name = scenes != nullptr && !scenes->GetCurrentScene().empty() ? scenes->GetCurrentScene() : "Untitled";

		ImGui::PushFont(nullptr, 18.0f);
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(chrome::kAccent, ICON_FA_CUBE);
		ImGui::SameLine();
		ImGui::TextUnformatted(name.c_str());
		ImGui::PopFont();
		const char* kind = flat ? "2D scene" : world.GetSceneKind() == SceneKind::Mixed ? "Mixed scene" : "3D scene";
		ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(kind).x);
		ImGui::TextDisabled("%s", kind);

		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 6.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 4.0f));

		const float gap = 6.0f;
		const float width = (ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f;
		const ImVec4 yellow = iw::ToImVec4(colors::Yellow);
		const bool model = AddTile(ICON_FA_CUBES, "Model", kMeshKindColor, width);
		const bool modelOpen = viewportui::BeginMenu("AddModel", model);
		if (modelOpen)
		{
			DrawModelRows(context);
		}
		viewportui::EndMenu(modelOpen);
		const auto tile = [&](const char* icon, const char* label, const ImVec4& color, const char* item, bool sameLine)
		{
			if (sameLine)
			{
				ImGui::SameLine(0.0f, gap);
			}
			if (AddTile(icon, label, color, width))
			{
				AddToScene(context, item);
			}
		};
		tile(ICON_FA_LIGHTBULB, "Light", yellow, "Point Light", true);
		tile(ICON_FA_VIDEO, "Camera", chrome::kAccent, flat ? "2D Camera" : "Camera", true);
		tile(ICON_FA_WAND_MAGIC_SPARKLES, "Particles", kEffectKindColor, "Particles", false);
		tile(ICON_FA_IMAGE, "Sprite", chrome::kSuccess, "Sprite", true);
		tile(ICON_FA_PLUS, "Empty", chrome::kMuted, "Empty Entity", true);
		ImGui::Dummy(ImVec2(0.0f, 2.0f));

		auto* renderer = context.TryGet<Renderer>();
		if (!flat && renderer != nullptr)
		{
			// A Day/Night cycle sets the sun and sky every frame, so nothing typed here would stay.
			const bool driven = FirstEnabled<DayNightComponent>(world).IsValid();
			if (iw::SectionHeader(ICON_FA_SUN "  Sun", ImGuiTreeNodeFlags_DefaultOpen))
			{
				ImGui::BeginDisabled(driven);
				SunSettings sun = ReadSun(*renderer);
				const SunSettings before = sun;
				bool changed = iw::PropColor3("Color", &sun.color.x);
				changed |= iw::PropFloat("Intensity", &sun.intensity, 0.05f, 0.0f, 100.0f);
				changed |= iw::Vec3Row("Direction", sun.direction, 0.0f, 0.005f);
				ImGui::EndDisabled();
				if (driven)
				{
					ImGui::TextDisabled("Set by this scene's day and night cycle");
				}
				if (changed && glm::dot(sun.direction, sun.direction) > 1e-6f)
				{
					if (!m_sunBefore)
					{
						m_sunBefore = before;
					}
					sun.intensity = std::max(sun.intensity, 0.0f);
					ApplySun(*renderer, sun);
				}
			}

			if (const Entity entity = FirstEnabled<SkyComponent>(world); entity.IsValid())
			{
				auto& sky = world.Get<SkyComponent>(entity);
				auto* undo = context.TryGet<UndoStack>();
				const ImGuiIO& io = ImGui::GetIO();
				const bool watch = undo != nullptr && (ImGui::IsAnyItemActive() || io.MouseDown[0] || io.MouseReleased[0]);
				std::vector<ReflectedComponentFields> fields;
				if (watch)
				{
					undo->ClearEditClaims();
					fields = CaptureReflectedFields(world, entity, context.services);
				}
				if (iw::SectionHeader(ICON_FA_CLOUD_SUN "  Sky", ImGuiTreeNodeFlags_DefaultOpen))
				{
					ImGui::BeginDisabled(driven);
					iw::PropColor3("Zenith", &sky.zenithColor.x, "The colour straight up");
					iw::PropColor3("Horizon", &sky.horizonColor.x);
					iw::PropColor3("Ground", &sky.groundColor.x, "The colour below the horizon");
					iw::PropColor3("Ambient", &sky.ambientColor.x, "Light that reaches everything, shadows included");
					ImGui::EndDisabled();
				}
				if (iw::SectionHeader(ICON_FA_SMOG "  Fog", ImGuiTreeNodeFlags_DefaultOpen))
				{
					ImGui::BeginDisabled(driven);
					iw::PropFloat("Density", &sky.fogDensity, 0.0002f, 0.0f, 0.5f);
					iw::PropFloat("Height falloff", &sky.fogHeightFalloff, 0.002f, 0.0f, 1.0f, nullptr, "How fast the fog thins with height");
					iw::PropFloat("Max opacity", &sky.fogMaxOpacity, 0.005f, 0.0f, 1.0f);
					iw::PropFloat("Sun scatter", &sky.fogSunScatter, 0.005f, 0.0f, 1.0f, nullptr, "How much the fog glows toward the sun");
					ImGui::EndDisabled();
				}
				if (watch)
				{
					RecordReflectedFieldEdits(*undo, world, entity, context.services, fields);
				}
			}
			else if (iw::SectionHeader(ICON_FA_CLOUD_SUN "  Sky and fog", ImGuiTreeNodeFlags_DefaultOpen))
			{
				if (chrome::OutlineButton(ICON_FA_PLUS "  Add a Sky", ImVec2(-FLT_MIN, 0.0f)))
				{
					AddToScene(context, "Sky");
				}
			}
		}

		if (const auto* windows = context.TryGet<EditorWindowActions>(); windows != nullptr && windows->focusWindow)
		{
			if (OpenWindowRow(ICON_FA_PALETTE "  Post processing"))
			{
				windows->focusWindow("Post Processing");
			}
			if (OpenWindowRow(ICON_FA_GEAR "  Project settings"))
			{
				windows->focusWindow("Project");
			}
		}
		ImGui::PopStyleVar(2);
	}
} // namespace aether::editor
