#include "debug/PostProcessingPanel.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/EditorCommand.hpp"
#include "debug/InspectorWidgets.hpp"
#include "editor/UndoStack.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <imgui.h>

#include "Color.hpp"
#include "Icons.hpp"
#include "layers/AppLayer.hpp"
#include "passes/TonemapDefs.hpp"
#include "rendering/RenderingSubsystem.hpp"
#include "rendering/Renderer.hpp"
#include "utils/SettingsService.hpp"

namespace aether::editor
{
	namespace
	{
		using Keys = std::initializer_list<std::string_view>;
		constexpr Keys kExposureKeys{"graphics.tonemap", "graphics.autoExposure", "graphics.exposure", "graphics.exposureKey", "graphics.exposureSpeed"};
		constexpr Keys kColourKeys{"graphics.gradeContrast", "graphics.gradeSaturation", "graphics.gradeTemperature", "graphics.gradeTint"};
		constexpr Keys kBloomKeys{"graphics.bloomStrength", "graphics.bloomRadius"};
		constexpr Keys kLensKeys{"graphics.vignetteIntensity", "graphics.vignetteRoundness", "graphics.chromaticAberration", "graphics.filmGrain", "graphics.sharpness"};

		constexpr std::array kAllKeys{kExposureKeys, kColourKeys, kBloomKeys, kLensKeys};

		// Every look setting as text, in the order of kAllKeys.
		std::vector<std::string> LookValues(const SettingsService& settings)
		{
			std::vector<std::string> values;
			for (const Keys keys: kAllKeys)
			{
				for (const std::string_view key: keys)
				{
					(void) GetSettingValueAsString(settings.Get(), key, values.emplace_back());
				}
			}
			return values;
		}

		// Calls `body(key, field, default)` for each of `keys` that is not at its default.
		template<typename Body>
		void ForEachChanged(SettingsService& settings, const Keys keys, Body&& body)
		{
			ForEachSettingField(settings.Values(),
			        [&](const std::string_view key, auto& field)
			        {
				        std::decay_t<decltype(field)> original{};
				        if (std::ranges::find(keys, key) != keys.end() && DefaultSettingValue(key, original) && field != original)
				        {
					        body(key, field, original);
				        }
			        });
		}

		int CountChanged(SettingsService& settings, const Keys keys)
		{
			int count = 0;
			ForEachChanged(settings, keys, [&](auto, auto&, const auto&) { ++count; });
			return count;
		}

		void ResetAll(SettingsService& settings, const Keys keys)
		{
			std::vector<std::string_view> reset;
			ForEachChanged(settings, keys,
			        [&](const std::string_view key, auto& field, const auto& original)
			        {
				        field = original;
				        reset.push_back(key);
			        });
			for (const std::string_view key: reset)
			{
				settings.ApplyField(key);
				settings.MarkDirty();
			}
		}

		// A section whose heading can put everything in it back, once something differs.
		bool LookSection(SettingsService& settings, const char* label, const Keys keys)
		{
			const bool open = iw::SectionHeader(label, ImGuiTreeNodeFlags_DefaultOpen);
			if (CountChanged(settings, keys) > 0)
			{
				const ImVec2 min = ImGui::GetItemRectMin();
				const ImVec2 max = ImGui::GetItemRectMax();
				const ImVec2 after = ImGui::GetCursorScreenPos();
				const float edge = ImGui::GetFrameHeight();
				ImGui::SetCursorScreenPos(ImVec2(max.x - edge - 2.0f, min.y + (max.y - min.y - edge) * 0.5f));
				ImGui::PushID(label);
				if (chrome::GhostIconButton(ICON_FA_ROTATE_LEFT, "##reset", ImVec2(edge, edge), chrome::kAccent))
				{
					ResetAll(settings, keys);
				}
				ImGui::SetItemTooltip("Reset these");
				ImGui::PopID();
				ImGui::SetCursorScreenPos(after);
			}
			return open;
		}

		// A value of the settings, applied and marked for saving as it moves. Written through the
		// settings because a resize rebuilds the picture from them.
		void Row(SettingsService& settings, const char* key, const char* label, float& value, float speed, float min, float max, const char* fmt, const char* tooltip)
		{
			if (iw::PropFloat(label, &value, speed, min, max, fmt, tooltip))
			{
				settings.ApplyField(key);
				settings.MarkDirty();
			}
		}

		float Reinhard(float x)
		{
			return x / (x + 1.0f);
		}

		// Stephen Hill's RRT+ODT fit, the same one AcesFilmic.slangh evaluates. Grey
		// survives the AP1 matrices untouched - their rows each sum to one - so on the
		// achromatic axis the whole transform reduces to this fit alone, which is exactly
		// what a one-dimensional curve plot and a grey probe need.
		float AcesFilmic(float x)
		{
			const float v = (std::max) (x, 0.0f);
			const float a = v * (v + 0.0245786f) - 0.000090537f;
			const float b = v * (0.983729f * v + 0.4329510f) + 0.238081f;
			return (std::min) ((std::max) (a / (std::max) (b, 1e-6f), 0.0f), 1.0f);
		}

		float Uncharted2Partial(float x)
		{
			const float A = 0.15f, B = 0.50f, C = 0.10f, D = 0.20f, E = 0.02f, F = 0.30f;
			return ((x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F)) - E / F;
		}

		float Uncharted2(float x)
		{
			const float curr = Uncharted2Partial(x * 2.0f);
			const float whiteScale = 1.0f / Uncharted2Partial(11.2f);
			const float v = curr * whiteScale;
			return (std::min) ((std::max) (v, 0.0f), 1.0f);
		}

		float HejlRichard(float x)
		{
			// Gamma is baked into this curve, so linearise it the way the shader does -
			// the pass re-applies the encode on the way to the screen.
			const float v = (std::max) (x - 0.004f, 0.0f);
			return std::pow((v * (6.2f * v + 0.5f)) / (v * (6.2f * v + 1.7f) + 0.06f), 2.2f);
		}

		float LinearClamp(float x)
		{
			return (std::min) ((std::max) (x, 0.0f), 1.0f);
		}

		float ExponentialShift(float x)
		{
			return 1.0f - std::exp(-x);
		}

		float FilmicDice(float x)
		{
			const float v = (std::max) (x, 0.0f);
			return std::pow((v * (6.2f * v + 0.5f)) / (v * (6.2f * v + 1.7f) + 0.06f), 2.2f);
		}

		float Lottes(float x)
		{
			return x * (1.47f * x + 0.12f) / (x * (1.47f * x + 1.46f) + 0.12f);
		}

		float RomBinDaHouse(float x)
		{
			const float v = x * (x * 0.26f + 0.68f) / (x * (x * 0.26f + 1.14f) + 0.14f);
			return (std::min) ((std::max) (v, 0.0f), 1.0f);
		}

		float Vanilla(float x)
		{
			return x;
		}

		// AgX on the achromatic axis. The inset and outset matrices are what give
		// AgX its hue behaviour, and both have rows summing to one, so on grey they
		// cancel and what is left is the log encoding and the sigmoid - which is
		// exactly the part a one-dimensional curve plot can show.
		float Agx(float x)
		{
			constexpr float kMinEv = -12.47393f;
			constexpr float kMaxEv = 4.026069f;

			float v = std::log2((std::max) (x, 1e-10f));
			v = (std::min) ((std::max) (v, kMinEv), kMaxEv);
			v = (v - kMinEv) / (kMaxEv - kMinEv);

			const float v2 = v * v;
			const float v4 = v2 * v2;
			float y = 15.5f * v4 * v2 - 40.14f * v4 * v + 31.96f * v4 - 6.868f * v2 * v + 0.4298f * v2 + 0.1191f * v - 0.00232f;
			y = (std::min) ((std::max) (y, 0.0f), 1.0f);

			// Matches the shader, which returns linear so the pass's own 1/2.2 can
			// re-apply AgX's 2.2 encoding.
			return std::pow(y, 2.2f);
		}

		float TonemapByIndex(std::size_t idx, float x)
		{
			switch (idx)
			{
				case 0u:
					return Reinhard(x);
				case 1u:
					return AcesFilmic(x);
				case 2u:
					return Uncharted2(x);
				case 3u:
					return HejlRichard(x);
				case 4u:
					return LinearClamp(x);
				case 5u:
					return ExponentialShift(x);
				case 6u:
					return FilmicDice(x);
				case 7u:
					return Lottes(x);
				case 8u:
					return RomBinDaHouse(x);
				case 9u:
					return Vanilla(x);
				case 10u:
					return Agx(x);
				default:
					return Reinhard(x);
			}
		}

		// The strips of the side-by-side view carry the same colours.
		constexpr std::array<ImU32, kTonemapCount> kCurveColors{
		        IM_COL32(200, 100, 100, 220),
		        IM_COL32(100, 200, 100, 220),
		        IM_COL32(100, 100, 200, 220),
		        IM_COL32(200, 200, 80, 220),
		        IM_COL32(120, 120, 120, 220),
		        IM_COL32(200, 120, 200, 220),
		        IM_COL32(80, 200, 200, 220),
		        IM_COL32(200, 150, 80, 220),
		        IM_COL32(80, 200, 150, 220),
		        IM_COL32(200, 200, 200, 220),
		        IM_COL32(150, 120, 200, 220),
		};

		// How much of the picture sits at each brightness, dark at the left.
		void Histogram(const char* id, const float* bins, std::uint32_t binCount, float height, const char* left, const char* right)
		{
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const ImVec2 size((std::max) (ImGui::GetContentRegionAvail().x, 1.0f), height);
			ImGui::InvisibleButton(id, size);
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const ImVec2 max(pos.x + size.x, pos.y + size.y);
			drawList->AddRectFilled(pos, max, chrome::U32(chrome::kBg), 2.0f);

			// Merged into bars wide enough to read, each as tall as the fullest level in it.
			const std::uint32_t bars = std::clamp(static_cast<std::uint32_t>(size.x / 7.0f), 1u, binCount);
			const float step = (size.x - 8.0f) / static_cast<float>(bars);
			for (std::uint32_t bar = 0; bar < bars; ++bar)
			{
				float level = 0.0f;
				for (std::uint32_t bin = bar * binCount / bars; bin < (bar + 1) * binCount / bars; ++bin)
				{
					level = (std::max) (level, bins[bin]);
				}
				const float tall = std::sqrt(std::clamp(level, 0.0f, 1.0f)) * (size.y - 8.0f);
				if (tall >= 0.5f)
				{
					const float x = pos.x + 4.0f + static_cast<float>(bar) * step;
					drawList->AddRectFilled(ImVec2(x, max.y - 4.0f - tall), ImVec2(x + (std::max) (1.0f, step - 1.5f), max.y - 4.0f), chrome::U32(chrome::kMuted));
				}
			}
			drawList->AddRect(pos, max, chrome::U32(chrome::kStroke), 2.0f);

			const float small = ImGui::GetFontSize() * 0.86f;
			const ImVec2 under = ImGui::GetCursorScreenPos();
			chrome::TextSized(drawList, small, under, chrome::kMuted, left);
			chrome::TextSized(drawList, small, ImVec2(max.x - chrome::MeasureSized(small, right).x, under.y), chrome::kMuted, right);
			ImGui::Dummy(ImVec2(size.x, small));
		}

		void CurvePlot()
		{
			// Measured from the widest name, so a new operator cannot end up cut off.
			float nameWidth = 0.0f;
			for (const TonemapDef& def: kTonemapDefs)
			{
				nameWidth = (std::max) (nameWidth, ImGui::CalcTextSize(def.name).x);
			}
			const float avail = ImGui::GetContentRegionAvail().x;
			const float rowHeight = ImGui::GetTextLineHeight() + 3.0f;
			const ImVec2 size((std::max) (avail - nameWidth - 26.0f, avail * 0.5f), rowHeight * static_cast<float>(kTonemapCount) + 4.0f);
			const ImVec2 min = ImGui::GetCursorScreenPos();
			const ImVec2 max(min.x + size.x, min.y + size.y);
			ImGui::Dummy(ImVec2(avail, size.y));

			constexpr std::size_t kSamples = 256;
			constexpr float kBrightest = 10.0f;
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			drawList->AddRectFilled(min, max, chrome::U32(chrome::kBg), 2.0f);
			for (int i = 1; i < 10; ++i)
			{
				const float along = static_cast<float>(i) / 10.0f;
				drawList->AddLine(ImVec2(min.x + along * size.x, min.y), ImVec2(min.x + along * size.x, max.y), chrome::U32(chrome::WithAlpha(chrome::kStroke, 0.5f)));
				drawList->AddLine(ImVec2(min.x, min.y + along * size.y), ImVec2(max.x, min.y + along * size.y), chrome::U32(chrome::WithAlpha(chrome::kStroke, 0.5f)));
			}

			// Clipped rather than clamped: a curve that leaves the top is one that exceeds 1.0,
			// which is what Vanilla does and worth being able to see.
			drawList->PushClipRect(min, max, true);
			for (std::size_t mode = 0; mode < kTonemapCount; ++mode)
			{
				std::array<ImVec2, kSamples> points;
				for (std::size_t s = 0; s < kSamples; ++s)
				{
					const float along = static_cast<float>(s) / static_cast<float>(kSamples - 1);
					const float output = std::clamp(TonemapByIndex(mode, along * kBrightest), -1.0f, 2.0f);
					points[s] = ImVec2(min.x + along * size.x, max.y - output * size.y);
				}
				drawList->AddPolyline(points.data(), static_cast<int>(kSamples), kCurveColors[mode], ImDrawFlags_None, 2.0f);
			}
			drawList->PopClipRect();
			drawList->AddRect(min, max, chrome::U32(chrome::kStroke), 2.0f);

			for (std::size_t mode = 0; mode < kTonemapCount; ++mode)
			{
				const float y = min.y + 2.0f + static_cast<float>(mode) * rowHeight;
				const float swatch = ImGui::GetFontSize() * 0.6f;
				const float middle = y + (ImGui::GetTextLineHeight() - swatch) * 0.5f;
				drawList->AddRectFilled(ImVec2(max.x + 8.0f, middle), ImVec2(max.x + 8.0f + swatch, middle + swatch), kCurveColors[mode], 1.0f);
				drawList->AddText(ImVec2(max.x + 14.0f + swatch, y), chrome::U32(chrome::kMuted), kTonemapDefs[mode].name);
			}
		}
	} // namespace

	void PostProcessingPanel::EndCompare(PostProcessStack& stack)
	{
		if (!m_before.has_value())
		{
			return;
		}
		stack.SetGrade(m_before->contrast, m_before->saturation, m_before->temperature, m_before->tint);
		stack.SetVignette(m_before->vignette, m_before->roundness);
		stack.SetChromaticAberration(m_before->fringing);
		stack.SetFilmGrain(m_before->grain);
		stack.SetSharpness(m_before->sharpness);
		stack.SetBloomStrength(m_before->bloom);
		m_before.reset();
	}

	void PostProcessingPanel::OnDetach(app::LayerContext& context)
	{
		if (auto* rendering = context.TryGet<RenderingSubsystem>())
		{
			EndCompare(rendering->GetPostProcessStack());
		}
	}

	void PostProcessingPanel::OnUpdate(app::LayerContext& context)
	{
		// Closed or behind another tab: nothing here needs the readback, and a held button is let go.
		if (m_drawnFrame >= 0 && ImGui::GetFrameCount() > m_drawnFrame + 1)
		{
			if (auto* rendering = context.TryGet<RenderingSubsystem>())
			{
				PostProcessStack& stack = rendering->GetPostProcessStack();
				EndCompare(stack);
				stack.SetHistogramCaptureEnabled(false);
			}
			m_drawnFrame = -1;
		}
	}

	void PostProcessingPanel::OnImGui(app::LayerContext& context)
	{
		if (!BeginWindow())
		{
			ImGui::End();
			return;
		}
		auto* settings = context.TryGet<SettingsService>();
		if (settings == nullptr)
		{
			chrome::EmptyState(ICON_FA_SUN, "Nothing to adjust", "The settings are not loaded.");
			ImGui::End();
			return;
		}
		m_drawnFrame = ImGui::GetFrameCount();
		PostProcessStack& stack = context.Get<RenderingSubsystem>().GetPostProcessStack();
		stack.SetHistogramCaptureEnabled(true);

		std::vector<std::string> drawnFrom = LookValues(*settings);
		DrawTop(stack, *settings);
		DrawSections(stack, *settings);
		RecordEdits(context, *settings, std::move(drawnFrom));
		if (iw::SectionHeader(ICON_FA_WAVE_SQUARE "  Tonemap curves and HDR probe"))
		{
			DrawAdvanced(stack);
		}
		ImGui::End();
	}

	void PostProcessingPanel::RecordEdits(app::LayerContext& context, SettingsService& settings, std::vector<std::string> drawnFrom)
	{
		const std::vector<std::string> now = LookValues(settings);
		if (m_editedFrom.empty() && now != drawnFrom)
		{
			m_editedFrom = std::move(drawnFrom);
		}
		if (m_editedFrom.empty() || ImGui::IsAnyItemActive())
		{
			return;
		}
		std::vector<SettingsCommand::Item> items;
		std::size_t i = 0;
		for (const Keys keys: kAllKeys)
		{
			for (const std::string_view key: keys)
			{
				if (m_editedFrom[i] != now[i])
				{
					items.push_back({std::string(key), m_editedFrom[i], now[i]});
				}
				++i;
			}
		}
		if (auto* undo = context.TryGet<UndoStack>(); undo != nullptr && !items.empty())
		{
			undo->Record(std::make_unique<SettingsCommand>(std::move(items)));
		}
		m_editedFrom.clear();
	}

	void PostProcessingPanel::DrawTop(PostProcessStack& stack, SettingsService& settings)
	{
		chrome::OutlineButton(ICON_FA_EYE "  Hold to see without");
		const bool held = ImGui::IsItemActive();
		ImGui::SetItemTooltip("Shows the picture without bloom, colour or lens effects.\nThe tonemap and exposure stay.");
		if (held)
		{
			if (!m_before.has_value())
			{
				m_before = Look{stack.GetGradeContrast(), stack.GetGradeSaturation(), stack.GetGradeTemperature(), stack.GetGradeTint(), stack.GetVignetteIntensity(), stack.GetVignetteRoundness(), stack.GetChromaticAberration(), stack.GetFilmGrain(), stack.GetSharpness(), stack.GetBloomStrength()};
			}
			stack.SetGrade(1.0f, 1.0f, 0.0f, 0.0f);
			stack.SetVignette(0.0f, 1.0f);
			stack.SetChromaticAberration(0.0f);
			stack.SetFilmGrain(0.0f);
			stack.SetSharpness(0.0f);
			stack.SetBloomStrength(0.0f);
		}
		else
		{
			EndCompare(stack);
		}

		const int changed = CountChanged(settings, kExposureKeys) + CountChanged(settings, kColourKeys) + CountChanged(settings, kBloomKeys) + CountChanged(settings, kLensKeys);
		if (changed > 0)
		{
			const std::string count = std::to_string(changed) + " changed";
			const char* reset = ICON_FA_ROTATE_LEFT "  Reset all";
			const float width = ImGui::CalcTextSize(count.c_str()).x + chrome::ButtonWidth(reset) + ImGui::GetStyle().ItemSpacing.x;
			chrome::SameLineOrWrap(width);
			ImGui::SetCursorPosX((std::max) (ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - width));
			ImGui::AlignTextToFramePadding();
			ImGui::TextDisabled("%s", count.c_str());
			ImGui::SameLine();
			if (chrome::GhostButton(reset))
			{
				for (const Keys keys: kAllKeys)
				{
					ResetAll(settings, keys);
				}
			}
		}

		const float height = ImGui::GetFontSize() * 4.4f;
		if (stack.IsHistogramValid())
		{
			Histogram("##brightness", stack.GetLdrHistogramBins(), PostProcessStack::GetHistogramBinCount(), height, "Dark", "Bright");
		}
		else
		{
			static constexpr std::array<float, 1> kNone{};
			Histogram("##brightness", kNone.data(), 1u, height, "Dark", "Bright");
		}
		ImGui::Dummy(ImVec2(0.0f, 1.0f));
	}

	void PostProcessingPanel::DrawSections(PostProcessStack& stack, SettingsService& settings)
	{
		auto& graphics = settings.Values().graphics;
		const auto row = [&](const char* key, const char* label, float& value, float speed, float min, float max, const char* fmt, const char* tooltip) { Row(settings, key, label, value, speed, min, max, fmt, tooltip); };

		if (LookSection(settings, ICON_FA_SUN "  Exposure", kExposureKeys))
		{
			iw::PropLabel("Tonemap");
			if (ImGui::BeginCombo("##operator", kTonemapDefs[static_cast<std::size_t>(stack.GetTonemapMode())].name))
			{
				for (const TonemapDef& def: kTonemapDefs)
				{
					const bool selected = stack.GetTonemapMode() == def.mode;
					if (ImGui::Selectable(def.name, selected))
					{
						graphics.tonemap = def.name;
						settings.ApplyField("graphics.tonemap");
						settings.MarkDirty();
					}
					if (selected)
					{
						ImGui::SetItemDefaultFocus();
					}
				}
				ImGui::EndCombo();
			}
			if (iw::PropCheckbox("Auto exposure", &graphics.autoExposure, "Follows the scene's brightness, as an eye does"))
			{
				settings.ApplyField("graphics.autoExposure");
				settings.MarkDirty();
			}
			row("graphics.exposure", graphics.autoExposure ? "Compensation" : "Exposure", graphics.exposure, 0.01f, 0.01f, 10.0f, "%.2f", "Higher is brighter");
			if (graphics.autoExposure)
			{
				row("graphics.exposureKey", "Target", graphics.exposureKey, 0.002f, 0.02f, 0.6f, "%.3f", "The average brightness it aims for. Higher is a brighter picture.");
				row("graphics.exposureSpeed", "Adaptation", graphics.exposureSpeed, 0.02f, 0.05f, 8.0f, "%.2f", "How quickly it adjusts. Low is slow and cinematic.");
				iw::PropText("Now", "%.2fx", static_cast<double>(stack.GetAutoExposureValue() * graphics.exposure));
			}
		}

		if (LookSection(settings, ICON_FA_PALETTE "  Colour", kColourKeys))
		{
			row("graphics.gradeContrast", "Contrast", graphics.gradeContrast, 0.005f, 0.25f, 2.5f, "%.2f", "1 leaves the picture as it is");
			row("graphics.gradeSaturation", "Saturation", graphics.gradeSaturation, 0.005f, 0.0f, 2.5f, "%.2f", "0 is greyscale, 1 leaves the picture as it is");
			row("graphics.gradeTemperature", "Temperature", graphics.gradeTemperature, 0.005f, -1.0f, 1.0f, "%.2f", "Below 0 is cooler, above 0 is warmer. Brightness stays the same.");
			row("graphics.gradeTint", "Tint", graphics.gradeTint, 0.005f, -1.0f, 1.0f, "%.2f", "Green one way, magenta the other");
		}

		if (LookSection(settings, ICON_FA_WAND_MAGIC_SPARKLES "  Bloom", kBloomKeys))
		{
			row("graphics.bloomStrength", "Strength", graphics.bloomStrength, 0.001f, 0.0f, 0.5f, "%.3f", "How much bright parts glow. 0 is off.");
			ImGui::BeginDisabled(graphics.bloomStrength <= 0.0f);
			row("graphics.bloomRadius", "Radius", graphics.bloomRadius, 0.01f, 0.5f, 4.0f, "%.2f", "How far the glow spreads, at no extra cost");
			ImGui::EndDisabled();
		}

		if (LookSection(settings, ICON_FA_VIDEO "  Lens", kLensKeys))
		{
			row("graphics.vignetteIntensity", "Vignette", graphics.vignetteIntensity, 0.004f, 0.0f, 1.0f, "%.2f", "Darkens towards the edges. 0 is off.");
			ImGui::BeginDisabled(graphics.vignetteIntensity <= 0.0f);
			row("graphics.vignetteRoundness", "Roundness", graphics.vignetteRoundness, 0.004f, 0.0f, 1.0f, "%.2f", "1 is a circle, 0 follows the shape of the screen");
			ImGui::EndDisabled();
			row("graphics.chromaticAberration", "Fringing", graphics.chromaticAberration, 0.03f, 0.0f, 16.0f, "%.2f px", "Splits red from blue towards the edges. 0 is off.");
			row("graphics.filmGrain", "Film grain", graphics.filmGrain, 0.004f, 0.0f, 1.0f, "%.2f", "Moving grain, strongest in the midtones. 0 is off.");
			row("graphics.sharpness", "Sharpness", graphics.sharpness, 0.004f, 0.0f, 1.0f, "%.2f", "Brings back detail that antialiasing softens. 0 is off.");
		}
	}

	void PostProcessingPanel::DrawAdvanced(PostProcessStack& stack)
	{
		ImGui::Dummy(ImVec2(0.0f, 1.0f));
		CurvePlot();

		bool sideBySide = stack.IsDebugCompareEnabled();
		if (iw::PropCheckbox("Side by side", &sideBySide, "Splits the view into strips, one tonemap each. The bar on top of a strip is its colour here."))
		{
			stack.SetDebugCompare(sideBySide);
			stack.SetDebugModeCount(sideBySide ? static_cast<std::uint32_t>(kTonemapCount) : 0u);
		}
		if (sideBySide)
		{
			int strips = static_cast<int>(stack.GetDebugModeCount());
			if (iw::PropInt("Strips", &strips, 0.1f, 1, static_cast<int>(kTonemapCount)))
			{
				stack.SetDebugModeCount(static_cast<std::uint32_t>(std::clamp(strips, 1, static_cast<int>(kTonemapCount))));
			}
		}

		iw::PropFloat("Light value", &m_probe, 0.02f, 0.0f, 100.0f, "%.3f", "What each tonemap makes of this much light");
		if (ImGui::BeginTable("##probeTable", 2, ImGuiTableFlags_RowBg))
		{
			for (std::size_t i = 0; i < kTonemapCount; ++i)
			{
				const float mapped = TonemapByIndex(i, m_probe);
				const bool clipped = mapped >= 0.999f || mapped <= 0.001f;
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::TextUnformatted(kTonemapDefs[i].name);
				ImGui::TableSetColumnIndex(1);
				ImGui::TextColored(clipped ? chrome::kWarning : chrome::kMuted, clipped ? "%.4f  clipped" : "%.4f", static_cast<double>(mapped));
			}
			ImGui::EndTable();
		}

		if (stack.IsHistogramValid())
		{
			ImGui::Dummy(ImVec2(0.0f, 1.0f));
			ImGui::TextDisabled("Light before the tonemap");
			Histogram("##light", stack.GetHdrHistogramBins(), PostProcessStack::GetHistogramBinCount(), ImGui::GetFontSize() * 4.0f, "0.001", "1000");
		}
		int period = static_cast<int>(stack.GetHistogramUpdatePeriod());
		if (iw::PropInt("Update every", &period, 0.1f, 1, 30, "Frames between two readings of the charts"))
		{
			stack.SetHistogramUpdatePeriod(static_cast<std::uint32_t>(std::clamp(period, 1, 30)));
		}
		int stride = static_cast<int>(stack.GetHistogramSampleStride());
		if (iw::PropInt("Sample step", &stride, 0.1f, 1, 16, "Higher reads fewer pixels"))
		{
			stack.SetHistogramSampleStride(static_cast<std::uint32_t>(std::clamp(stride, 1, 16)));
		}
	}

} // namespace aether::editor
