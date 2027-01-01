#include "AetherCore.hpp"
#include "debug/ParticlePanel.hpp"
#include "editor/UndoStack.hpp"
#include "debug/EditorCommand.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <utility>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>

#include "debug/EditorChrome.hpp"
#include "Icons.hpp"
#include "debug/InspectorWidgets.hpp"
#include "SceneSelection.hpp"
#include "layers/AppLayer.hpp"
#include "particles/ParticleComponents.hpp"
#include "particles/ParticleSystem.hpp"
#include "scene/CameraComponents.hpp"
#include "scene/Components.hpp"
#include "scene/World.hpp"

namespace aether::editor
{
	using iw::PropCheckbox;
	using iw::PropComboStr;
	using iw::PropFloat;
	using iw::PropInt;
	using iw::PropLabel;
	using iw::SectionHeader;

	namespace
	{
		constexpr const char* kDot = "project://assets/textures/particles/dot_soft.png";
		constexpr const char* kSpark = "project://assets/textures/particles/spark.png";

		struct PresetLook
		{
			const char* name;
			const char* icon;
		};
		constexpr std::array<PresetLook, 7> kPresets{{
		        {"Fountain", ICON_FA_CARET_UP},
		        {"Explosion", ICON_FA_BOLT},
		        {"Fire", ICON_FA_FIRE},
		        {"Smoke", ICON_FA_SMOG},
		        {"Sparkle", ICON_FA_WAND_MAGIC_SPARKLES},
		        {"Rain", ICON_FA_CARET_DOWN},
		        {"Confetti", ICON_FA_OBJECT_GROUP},
		}};

		ParticleEmitterComponent Preset(std::string_view name)
		{
			ParticleEmitterComponent e;
			if (name == "Fountain")
			{
				e.texturePath = kDot;
				e.rate = 90.0f;
				e.lifetimeMin = 0.8f;
				e.lifetimeMax = 1.2f;
				e.speedMin = 5.0f;
				e.speedMax = 7.0f;
				e.directionDeg = 90.0f;
				e.spreadDeg = 18.0f;
				e.gravity = {0.0f, -9.0f};
				e.startSize = 0.22f;
				e.endSize = 0.05f;
				e.startColor = {0.55f, 0.8f, 1.0f, 1.0f};
				e.endColor = {0.3f, 0.5f, 0.9f, 0.0f};
				e.blendMode = SpriteBlendMode::Alpha;
			}
			else if (name == "Explosion")
			{
				e.texturePath = kSpark;
				e.burstCount = 40;
				e.emitOnStart = true;
				e.lifetimeMin = 0.3f;
				e.lifetimeMax = 0.7f;
				e.speedMin = 4.0f;
				e.speedMax = 10.0f;
				e.spreadDeg = 180.0f;
				e.gravity = {0.0f, -5.0f};
				e.startSize = 0.5f;
				e.endSize = 0.0f;
				e.startColor = {1.0f, 0.85f, 0.35f, 1.0f};
				e.endColor = {1.0f, 0.25f, 0.05f, 0.0f};
				e.blendMode = SpriteBlendMode::Additive;
			}
			else if (name == "Fire")
			{
				e.texturePath = kDot;
				e.rate = 60.0f;
				e.lifetimeMin = 0.5f;
				e.lifetimeMax = 0.9f;
				e.speedMin = 1.5f;
				e.speedMax = 3.0f;
				e.directionDeg = 90.0f;
				e.spreadDeg = 22.0f;
				e.gravity = {0.0f, 1.5f};
				e.startSize = 0.5f;
				e.endSize = 0.05f;
				e.startColor = {1.0f, 0.8f, 0.3f, 1.0f};
				e.endColor = {0.9f, 0.1f, 0.0f, 0.0f};
				e.blendMode = SpriteBlendMode::Additive;
			}
			else if (name == "Smoke")
			{
				e.texturePath = kDot;
				e.rate = 24.0f;
				e.lifetimeMin = 1.4f;
				e.lifetimeMax = 2.2f;
				e.speedMin = 0.6f;
				e.speedMax = 1.4f;
				e.directionDeg = 90.0f;
				e.spreadDeg = 30.0f;
				e.gravity = {0.2f, 0.6f};
				e.startSize = 0.4f;
				e.endSize = 1.1f;
				e.startColor = {0.5f, 0.5f, 0.5f, 0.6f};
				e.endColor = {0.3f, 0.3f, 0.3f, 0.0f};
				e.blendMode = SpriteBlendMode::Alpha;
			}
			else if (name == "Sparkle")
			{
				e.texturePath = kSpark;
				e.burstCount = 14;
				e.emitOnStart = true;
				e.lifetimeMin = 0.3f;
				e.lifetimeMax = 0.55f;
				e.speedMin = 1.5f;
				e.speedMax = 4.5f;
				e.spreadDeg = 180.0f;
				e.gravity = {0.0f, -3.0f};
				e.startSize = 0.35f;
				e.endSize = 0.0f;
				e.startColor = {1.0f, 0.95f, 0.5f, 1.0f};
				e.endColor = {1.0f, 0.7f, 0.2f, 0.0f};
				e.blendMode = SpriteBlendMode::Additive;
			}
			else if (name == "Rain")
			{
				e.texturePath = kDot;
				e.rate = 120.0f;
				e.lifetimeMin = 3.0f;
				e.lifetimeMax = 3.5f;
				e.speedMin = 0.5f;
				e.speedMax = 1.5f;
				e.directionDeg = 270.0f;
				e.spreadDeg = 12.0f;
				e.gravity = {0.0f, -12.0f};
				e.startSize = 0.14f;
				e.endSize = 0.14f;
				e.startColor = {0.55f, 0.75f, 1.0f, 0.9f};
				e.endColor = {0.55f, 0.75f, 1.0f, 0.9f};
				e.blendMode = SpriteBlendMode::Alpha;
				e.collideWorld = true;
				e.collideParticles = true;
				e.bounce = 0.15f;
				e.collisionDamping = 0.4f;
				e.collisionRadius = 0.12f;
			}
			else if (name == "Confetti")
			{
				e.texturePath = kDot;
				e.burstCount = 60;
				e.emitOnStart = true;
				e.lifetimeMin = 1.2f;
				e.lifetimeMax = 2.0f;
				e.speedMin = 4.0f;
				e.speedMax = 8.0f;
				e.spreadDeg = 70.0f;
				e.gravity = {0.0f, -8.0f};
				e.startSize = 0.2f;
				e.endSize = 0.2f;
				e.startColor = {1.0f, 0.4f, 0.5f, 1.0f};
				e.endColor = {0.4f, 0.7f, 1.0f, 0.0f};
				e.blendMode = SpriteBlendMode::Alpha;
				e.collideWorld = true;
				e.bounce = 0.4f;
				e.collisionDamping = 0.3f;
				e.collisionRadius = 0.1f;
			}
			return e;
		}

		glm::vec2 CameraFocus(World& world)
		{
			if (const Entity cam = ecs::GetMainCameraEntity(world); cam.IsValid())
			{
				if (const auto* tc = world.TryGet<TransformComponent>(cam))
				{
					return glm::vec2(tc->localToWorld[3]);
				}
			}
			return {0.0f, 3.0f};
		}

		bool PresetButton(const PresetLook& look, bool chosen)
		{
			ImGui::PushStyleColor(ImGuiCol_Button, chosen ? chrome::WithAlpha(chrome::kAccent, 0.16f) : chrome::kPanelHi);
			ImGui::PushStyleColor(ImGuiCol_ButtonHovered, chrome::WithAlpha(chrome::kAccent, 0.22f));
			ImGui::PushStyleColor(ImGuiCol_ButtonActive, chrome::WithAlpha(chrome::kAccent, 0.34f));
			ImGui::PushStyleColor(ImGuiCol_Border, chosen ? chrome::kAccent : chrome::kStroke);
			ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
			ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);
			const std::string label = std::string(look.icon) + "  " + look.name;
			const bool pressed = ImGui::Button(label.c_str());
			// The icon again on top, in its own colour.
			const ImVec2 min = ImGui::GetItemRectMin();
			const ImVec2 padding = ImGui::GetStyle().FramePadding;
			ImGui::GetWindowDrawList()->AddText(ImVec2(min.x + padding.x, min.y + padding.y), chrome::U32(chosen ? chrome::kAccentHi : chrome::kMuted), look.icon);
			ImGui::PopStyleVar(2);
			ImGui::PopStyleColor(4);
			return pressed;
		}

		// Two values of one thing: "0.50 s to 0.90 s". `ordered` keeps the first at or below the second.
		void PairRow(const char* label, float* first, float* second, float speed, float min, float max, const char* fmt, bool ordered, const char* tooltip)
		{
			ImGui::PushID(label);
			iw::LabelColumn(label);
			const float gap = 5.0f;
			const float word = ImGui::CalcTextSize("to").x;
			const float width = std::max(1.0f, (ImGui::GetContentRegionAvail().x - word - gap * 2.0f) * 0.5f);
			ImGui::SetNextItemWidth(width);
			if (ImGui::DragFloat("##first", first, speed, min, max, fmt, ImGuiSliderFlags_AlwaysClamp) && ordered)
			{
				*second = std::max(*first, *second);
			}
			ImGui::SetItemTooltip("%s", tooltip);
			ImGui::SameLine(0.0f, gap);
			ImGui::TextDisabled("to");
			ImGui::SameLine(0.0f, gap);
			ImGui::SetNextItemWidth(width);
			if (ImGui::DragFloat("##second", second, speed, min, max, fmt, ImGuiSliderFlags_AlwaysClamp) && ordered)
			{
				*first = std::min(*first, *second);
			}
			ImGui::SetItemTooltip("%s", tooltip);
			ImGui::PopID();
		}

		bool CountRow(const char* label, std::uint32_t& value, float speed, float min, const char* tooltip)
		{
			float shown = static_cast<float>(value);
			if (!PropFloat(label, &shown, speed, min, 2000.0f, "%.0f", tooltip))
			{
				return false;
			}
			value = static_cast<std::uint32_t>(std::clamp(shown, min, 100000.0f));
			return true;
		}

		// The colour over a particle's life. Each half opens the colour at its end.
		void ColorRamp(const char* label, glm::vec4& start, glm::vec4& end)
		{
			ImGui::PushID(label);
			iw::LabelColumn(label);
			const ImVec2 min = ImGui::GetCursorScreenPos();
			const ImVec2 size(std::max(2.0f, ImGui::GetContentRegionAvail().x), ImGui::GetFrameHeight());
			const ImVec2 max(min.x + size.x, min.y + size.y);
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			drawList->AddRectFilled(min, max, chrome::U32(chrome::kBg));
			const ImU32 from = ToU32(start);
			const ImU32 to = ToU32(end);
			drawList->AddRectFilledMultiColor(min, max, from, to, to, from);
			drawList->AddRect(min, max, chrome::U32(chrome::kStroke), 2.0f);

			const auto half = [&](const char* id, const char* name, glm::vec4& color, float x)
			{
				ImGui::SetCursorScreenPos(ImVec2(x, min.y));
				ImGui::PushID(id);
				if (ImGui::InvisibleButton("##half", ImVec2(size.x * 0.5f, size.y)))
				{
					ImGui::OpenPopup("##pick");
				}
				if (ImGui::IsItemHovered())
				{
					drawList->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), chrome::U32(chrome::kAccent), 2.0f);
				}
				ImGui::SetItemTooltip("%s", name);
				if (ImGui::BeginPopup("##pick"))
				{
					ImGui::TextDisabled("%s", name);
					ImGui::SetNextItemWidth(ImGui::GetFrameHeight() * 12.0f);
					ImGui::ColorPicker4("##color", &color.x, ImGuiColorEditFlags_NoLabel | ImGuiColorEditFlags_Float | ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf);
					ImGui::EndPopup();
				}
				ImGui::PopID();
			};
			half("start", "Color when it appears", start, min.x);
			half("end", "Color when it fades", end, min.x + size.x * 0.5f);
			ImGui::SetCursorScreenPos(min);
			ImGui::Dummy(size);
			ImGui::PopID();
		}

		void TextureRow(std::string& path)
		{
			struct Choice
			{
				const char* name;
				const char* path;
			};
			constexpr std::array<Choice, 3> kChoices{{{"Soft dot", kDot}, {"Spark", kSpark}, {"Plain dot", ""}}};
			const auto chosen = std::ranges::find_if(kChoices, [&](const Choice& choice) { return path == choice.path; });
			const std::string preview = chosen != kChoices.end() ? chosen->name : path.substr(path.find_last_of("/\\") + 1);
			PropLabel("Texture");
			if (!ImGui::BeginCombo("##texture", preview.c_str()))
			{
				return;
			}
			for (const Choice& choice: kChoices)
			{
				if (ImGui::Selectable(choice.name, path == choice.path))
				{
					path = choice.path;
				}
			}
			ImGui::Separator();
			ImGui::TextDisabled("Another picture");
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::InputTextWithHint("##path", "project://assets/...", &path);
			ImGui::EndCombo();
		}

		struct Framing
		{
			glm::vec2 min{0.0f};
			glm::vec2 max{0.0f};
		};

		// How far the fastest particles of this emitter reach, in world units around it.
		Framing Reach(const ParticleEmitterComponent& emitter)
		{
			Framing reach;
			for (int ray = -4; ray <= 4; ++ray)
			{
				const float angle = glm::radians(emitter.directionDeg + emitter.spreadDeg * static_cast<float>(ray) / 4.0f);
				const glm::vec2 velocity = glm::vec2(std::cos(angle), std::sin(angle)) * emitter.speedMax;
				for (int step = 1; step <= 8; ++step)
				{
					const float time = emitter.lifetimeMax * static_cast<float>(step) / 8.0f;
					const glm::vec2 at = velocity * time + emitter.gravity * (0.5f * time * time);
					reach.min = glm::min(reach.min, at);
					reach.max = glm::max(reach.max, at);
				}
			}
			const float margin = std::max(emitter.startSize, emitter.endSize) * 0.5f;
			reach.min -= margin;
			reach.max += margin;
			return reach;
		}

		// Returns whether a drag in it aimed the emitter.
		bool DrawPreviewCanvas(const ParticleEmitterComponent& sim, float& directionDeg, const ImVec2 size)
		{
			const ImVec2 p0 = ImGui::GetCursorScreenPos();
			const ImVec2 p1{p0.x + size.x, p0.y + size.y};
			ImGui::SetNextItemAllowOverlap();
			ImGui::InvisibleButton("##preview", size);
			ImDrawList* dl = ImGui::GetWindowDrawList();
			// Multiply darkens what is behind it, so on black there would be nothing to see.
			const bool light = sim.blendMode == SpriteBlendMode::Multiply;
			dl->AddRectFilled(p0, p1, light ? chrome::U32(chrome::kPictureBacking) : chrome::U32(chrome::kBg), 3.0f);
			dl->PushClipRect(p0, p1, true);

			// Sized so the whole effect fits, within reason: rain falls a very long way.
			const Framing reach = Reach(sim);
			const glm::vec2 extent = glm::max(reach.max - reach.min, glm::vec2(0.1f));
			const float pad = 14.0f;
			const float scale = std::clamp(std::min((size.x - pad * 2.0f) / extent.x, (size.y - pad * 2.0f) / extent.y), 14.0f, 90.0f);
			const float centerX = (reach.min.x + reach.max.x) * 0.5f;
			const ImVec2 origin{
			        std::clamp((p0.x + p1.x) * 0.5f - centerX * scale, p0.x + pad, p1.x - pad),
			        std::clamp(p0.y + pad + reach.max.y * scale + std::max(0.0f, size.y - pad * 2.0f - extent.y * scale) * 0.5f, p0.y + pad, p1.y - pad)};

			bool aimed = false;
			if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
			{
				const ImVec2 mouse = ImGui::GetIO().MousePos;
				const float degrees = glm::degrees(std::atan2(origin.y - mouse.y, mouse.x - origin.x));
				directionDeg = degrees < 0.0f ? degrees + 360.0f : degrees;
				dl->AddLine(origin, mouse, chrome::U32(chrome::kAccent), 1.5f);
				aimed = true;
			}
			ImGui::SetItemTooltip("Drag to aim");

			for (const Particle& pt: sim.particles)
			{
				const float t = std::clamp(pt.age / pt.lifetime, 0.0f, 1.0f);
				const float edge = std::max(0.0f, glm::mix(sim.startSize, sim.endSize, t)) * pt.sizeJitter;
				const glm::vec4 col = glm::mix(sim.startColor, sim.endColor, t);
				const ImVec2 sp{origin.x + pt.position.x * scale, origin.y - pt.position.y * scale};
				const float pr = std::max(1.0f, edge * scale * 0.5f);
				if (sp.x < p0.x - pr || sp.x > p1.x + pr || sp.y < p0.y - pr || sp.y > p1.y + pr)
				{
					continue;
				}
				if (sim.blendMode == SpriteBlendMode::Additive)
				{
					dl->AddCircleFilled(sp, pr * 1.7f, ToU32(glm::vec4(col.r, col.g, col.b, col.a * 0.28f)), 12);
				}
				dl->AddCircleFilled(sp, pr, ToU32(col), 12);
			}
			dl->PopClipRect();
			dl->AddRect(p0, p1, chrome::U32(chrome::kStroke), 3.0f);

			char meta[64];
			std::snprintf(meta, sizeof(meta), "%zu of %u particles", sim.particles.size(), sim.maxParticles);
			const float small = ImGui::GetFontSize() * 0.88f;
			const ImVec2 text = chrome::MeasureSized(small, meta);
			chrome::TextSized(dl, small, ImVec2(p1.x - text.x - 10.0f, p1.y - text.y - 9.0f), chrome::kMuted, meta);
			return aimed;
		}
	} // namespace

	// Opens on something that moves rather than on an empty box.
	ParticlePanel::ParticlePanel()
	    : m_config(Preset(kPresets[0].name))
	{
	}

	void ParticlePanel::SyncPreview()
	{
		// Carry authored fields onto the running sim, preserving its live state.
		std::vector<Particle> buf = std::move(m_preview.particles);
		const float acc = m_preview.spawnAccumulator;
		const std::uint32_t rng = m_preview.rngState;
		const bool started = m_preview.started;
		const std::uint32_t pending = m_preview.pendingBurst;
		m_preview = m_config;
		m_preview.autoDestroyWhenDone = false;
		m_preview.particles = std::move(buf);
		m_preview.spawnAccumulator = acc;
		m_preview.rngState = rng;
		m_preview.started = started;
		m_preview.pendingBurst = pending;
	}

	void ParticlePanel::RestartPreview()
	{
		m_preview.particles.clear();
		m_preview.spawnAccumulator = 0.0f;
		m_preview.started = false;
		m_preview.pendingBurst = 0;
		m_emptyFor = 0.0f;
	}

	void ParticlePanel::OnImGui(app::LayerContext& context)
	{
		World& world = context.Get<World>();

		// The preview simulates on its own clock while the window is open.
		SyncPreview();
		if (m_playing)
		{
			// A live preview is work: throttled to 10 fps the simulation looks broken rather
			// than idle, and emission rates read wrong because each step covers 100 ms. Only
			// while someone is here to see it, though - left ungated this kept the editor at
			// full frame rate after alt-tabbing away, animating a preview nobody was watching.
			if (auto* engine = context.TryGet<AetherCore>(); engine != nullptr && engine->IsWindowFocused())
			{
				engine->RequestActivity();
			}
			ParticleSystem::StepStandalone(m_preview, ImGui::GetIO().DeltaTime, glm::vec2(0.0f));

			// A burst is over in a moment, so here it goes off again.
			m_emptyFor = m_preview.particles.empty() ? m_emptyFor + ImGui::GetIO().DeltaTime : 0.0f;
			if (m_emptyFor > 0.5f && m_config.rate <= 0.0f && m_config.burstCount > 0)
			{
				ParticleSystem::QueueBurst(m_preview, m_config.burstCount);
				m_emptyFor = 0.0f;
			}
		}

		if (BeginWindow())
		{
			DrawPreview();
			DrawPresets();
			ImGui::Dummy(ImVec2(0.0f, 1.0f));

			const float footer = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y * 2.0f + 6.0f;
			ImGui::BeginChild("##settings", ImVec2(0.0f, std::max(80.0f, ImGui::GetContentRegionAvail().y - footer)));
			DrawSettings();
			ImGui::EndChild();

			ImGui::Separator();
			ImGui::Dummy(ImVec2(0.0f, 1.0f));
			DrawCommit(context, world);
		}
		ImGui::End();
	}

	void ParticlePanel::DrawPreview()
	{
		const ImVec2 top = ImGui::GetCursorScreenPos();
		const ImVec2 size(std::max(1.0f, ImGui::GetContentRegionAvail().x), std::max(150.0f, ImGui::GetFontSize() * 11.5f));
		if (DrawPreviewCanvas(m_preview, m_config.directionDeg, size))
		{
			m_playing = true;
		}
		const ImVec2 after = ImGui::GetCursorScreenPos();

		const ImVec2 button(ImGui::GetFrameHeight() + 4.0f, ImGui::GetFrameHeight());
		ImGui::SetCursorScreenPos(ImVec2(top.x + 8.0f, top.y + size.y - button.y - 7.0f));
		if (chrome::GhostIconButton(m_playing ? ICON_FA_PAUSE : ICON_FA_PLAY, "##play", button))
		{
			m_playing = !m_playing;
		}
		ImGui::SetItemTooltip("%s", m_playing ? "Pause" : "Play");
		ImGui::SameLine(0.0f, 2.0f);
		if (chrome::GhostIconButton(ICON_FA_ROTATE, "##restart", button))
		{
			RestartPreview();
			m_playing = true;
		}
		ImGui::SetItemTooltip("Start again");
		ImGui::SameLine(0.0f, 2.0f);
		if (chrome::GhostIconButton(ICON_FA_BURST, "##burst", button))
		{
			ParticleSystem::QueueBurst(m_preview, m_config.burstCount > 0 ? m_config.burstCount : 20u);
			m_playing = true;
		}
		ImGui::SetItemTooltip("Fire one burst");
		ImGui::SetCursorScreenPos(after);
		ImGui::Dummy(ImVec2(0.0f, 0.0f));
	}

	void ParticlePanel::DrawPresets()
	{
		for (std::size_t i = 0; i < kPresets.size(); ++i)
		{
			if (i > 0)
			{
				const std::string label = std::string(kPresets[i].icon) + "  " + kPresets[i].name;
				chrome::SameLineOrWrap(chrome::ButtonWidth(label.c_str()), 6.0f);
			}
			if (PresetButton(kPresets[i], m_preset == static_cast<int>(i)))
			{
				m_preset = static_cast<int>(i);
				m_config = Preset(kPresets[i].name);
				RestartPreview();
				m_playing = true;
			}
		}
	}

	void ParticlePanel::DrawSettings()
	{
		if (SectionHeader(ICON_FA_BOLT "  Emission", ImGuiTreeNodeFlags_DefaultOpen))
		{
			PropFloat("Per second", &m_config.rate, 0.5f, 0.0f, 2000.0f, "%.0f", "A steady stream. 0 leaves only the burst.");
			CountRow("Burst", m_config.burstCount, 1.0f, 0.0f, "How many come out at once, at the start or when a script asks");
			CountRow("At most", m_config.maxParticles, 4.0f, 1.0f, "No more than this many at a time");

			const float column = ImGui::GetCursorPosX() + iw::LabelWidth();
			iw::LabelColumn("On start");
			ImGui::Checkbox("##onStart", &m_config.emitOnStart);
			ImGui::SetItemTooltip("Fire the burst when the emitter appears");
			const char* remove = "Remove when done";
			iw::SameLineOrWrap(ImGui::CalcTextSize(remove).x + ImGui::GetFrameHeight() + 20.0f, column);
			ImGui::AlignTextToFramePadding();
			ImGui::TextDisabled("%s", remove);
			ImGui::SameLine();
			ImGui::Checkbox("##removeWhenDone", &m_config.autoDestroyWhenDone);
			ImGui::SetItemTooltip("Delete the entity once its last particle is gone");
		}

		if (SectionHeader(ICON_FA_UP_DOWN_LEFT_RIGHT "  Motion", ImGuiTreeNodeFlags_DefaultOpen))
		{
			PropFloat("Direction", &m_config.directionDeg, 1.0f, 0.0f, 360.0f, "%.0f\xc2\xb0", "90 is straight up. Dragging in the preview aims it too.");
			PropFloat("Spread", &m_config.spreadDeg, 0.5f, 0.0f, 180.0f, "%.0f\xc2\xb0", "How far either side of the direction");
			PairRow("Lifetime", &m_config.lifetimeMin, &m_config.lifetimeMax, 0.02f, 0.01f, 60.0f, "%.2f s", true, "Each particle lasts somewhere between these");
			PairRow("Speed", &m_config.speedMin, &m_config.speedMax, 0.1f, 0.0f, 100.0f, "%.2f", true, "Each particle starts somewhere between these");
			PropFloat("Gravity", &m_config.gravity.y, 0.1f, -20.0f, 20.0f, "%.1f", "Below 0 pulls down, above 0 lifts");
			PropFloat("Wind", &m_config.gravity.x, 0.1f, -20.0f, 20.0f, "%.1f", "Below 0 pushes left, above 0 pushes right");
		}

		if (SectionHeader(ICON_FA_PALETTE "  Look", ImGuiTreeNodeFlags_DefaultOpen))
		{
			ColorRamp("Color", m_config.startColor, m_config.endColor);
			PairRow("Size", &m_config.startSize, &m_config.endSize, 0.02f, 0.0f, 20.0f, "%.2f", false, "From when it appears to when it fades");
			TextureRow(m_config.texturePath);
			int blend = static_cast<int>(m_config.blendMode);
			if (PropComboStr("Blend", &blend, "Alpha\0Additive\0Multiply\0Opaque\0"))
			{
				m_config.blendMode = static_cast<SpriteBlendMode>(std::clamp(blend, 0, 3));
			}
		}

		if (SectionHeader(ICON_FA_WEIGHT_HANGING "  Collision and sorting"))
		{
			PropCheckbox("Hit the world", &m_config.collideWorld, "Bounce off colliders. Only in the scene, not in this preview.");
			PropCheckbox("Hit each other", &m_config.collideParticles, "Particles bounce off one another");
			ImGui::BeginDisabled(!m_config.collideWorld && !m_config.collideParticles);
			PropFloat("Bounce", &m_config.bounce, 0.02f, 0.0f, 1.0f, "%.2f");
			PropFloat("Damping", &m_config.collisionDamping, 0.02f, 0.0f, 1.0f, "%.2f", "Sliding speed lost on a hit");
			PropFloat("Radius", &m_config.collisionRadius, 0.01f, 0.0f, 10.0f, "%.2f", "0 follows the particle's size");
			ImGui::EndDisabled();
			PropInt("Sorting layer", &m_config.sortingLayer, 1.0f, -100000, 100000, "Higher draws in front");
		}
	}

	void ParticlePanel::DrawCommit(app::LayerContext& context, World& world)
	{
		const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
		if (chrome::PrimaryButton(ICON_FA_PLUS "  Add to scene", ImVec2(half, 0.0f)))
		{
			const glm::vec2 focus = CameraFocus(world);
			const Entity e = world.Create();
			world.Emplace<NameComponent>(e, NameComponent{.name = "Particle Emitter"});
			TransformComponent tc;
			tc.localToWorld = glm::translate(glm::mat4(1.0f), glm::vec3(focus.x, focus.y, 0.0f));
			world.Emplace<TransformComponent>(e, tc);
			world.Emplace<ParticleEmitterComponent>(e, m_config);
			context.Get<SceneSelection>().Select(e);
			// An entity appearing in the scene is an edit like any other; without this the
			// next Ctrl+Z reached past it.
			if (auto* undo = context.services.TryGet<UndoStack>())
			{
				if (auto command = SubtreeLifetimeCommand::Capture(world, context.services, {e}, /*createdByThisEdit=*/true, "Create Emitter"))
				{
					undo->Record(std::move(command));
				}
			}
		}
		ImGui::SameLine();
		const Entity selected = context.Get<SceneSelection>().Primary();
		const bool hasSelection = selected.IsValid() && world.GetRegistry().valid(World::ToEntt(selected));
		if (selected != m_appliedTo)
		{
			m_appliedTo = {};
		}
		const bool applied = m_appliedTo.IsValid() && ImGui::GetTime() < m_appliedUntil;
		ImGui::BeginDisabled(!hasSelection);
		if (chrome::OutlineButton(applied ? ICON_FA_CHECK "  Applied###apply" : ICON_FA_LINK "  Apply to selected###apply", ImVec2(half, 0.0f)) && hasSelection)
		{
			// Overwrites whatever the entity's emitter held, so the previous config has to
			// be recoverable - as an add when there was no emitter, or a before/after pair
			// when there was.
			auto* applyUndo = context.services.TryGet<UndoStack>();
			const bool hadEmitter = world.Has<ParticleEmitterComponent>(selected);
			nlohmann::json emitterBefore;
			bool emitterReflected = false;
			if (hadEmitter && applyUndo != nullptr)
			{
				CaptureComponentFields(world, selected, "Particle Emitter", context.services, emitterBefore, emitterReflected);
			}
			world.EmplaceOrReplace<ParticleEmitterComponent>(selected, m_config);
			if (applyUndo != nullptr)
			{
				if (!hadEmitter)
				{
					applyUndo->Record(std::make_unique<AddComponentCommand>(selected.id, "Particle Emitter"));
				}
				else
				{
					nlohmann::json emitterAfter;
					bool afterReflected = false;
					if (CaptureComponentFields(world, selected, "Particle Emitter", context.services, emitterAfter, afterReflected) && emitterAfter != emitterBefore)
					{
						applyUndo->Record(std::make_unique<SetComponentCommand>(selected.id, "Particle Emitter", std::move(emitterBefore), std::move(emitterAfter), afterReflected));
					}
				}
			}
			m_appliedTo = selected;
			m_appliedUntil = ImGui::GetTime() + 1.5;
		}
		ImGui::EndDisabled();
		if (!hasSelection && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
		{
			ImGui::SetTooltip("Select something in the scene first");
		}
	}
} // namespace aether::editor
