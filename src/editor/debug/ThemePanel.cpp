#include "debug/ThemePanel.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>

#include <imgui.h>

#include "debug/InspectorWidgets.hpp"
#include "Icons.hpp"
#include "io/PlatformPaths.hpp"
#include "layers/AppLayer.hpp"
#include "utils/Profiler.hpp"
#include "utils/TomlConfig.hpp"

namespace aether::editor
{
	namespace
	{
		using chrome::EditorTheme;

		std::filesystem::path ThemePath()
		{
			return io::PlatformPaths::GetUserConfigDir() / "EditorTheme.toml";
		}

		std::string ToHex(const ImVec4& c)
		{
			const auto ch = [](float v)
			{
				return static_cast<int>(std::lround(v * 255.0f)) & 0xFF;
			};
			char buf[10];
			std::snprintf(buf, sizeof(buf), "#%02X%02X%02X%02X", ch(c.x), ch(c.y), ch(c.z), ch(c.w));
			return buf;
		}

		ImVec4 FromHex(const std::string& hex, const ImVec4& fallback)
		{
			if ((hex.size() != 7 && hex.size() != 9) || hex[0] != '#')
			{
				return fallback;
			}
			const auto nib = [](char c) -> int
			{
				if (c >= '0' && c <= '9')
				{
					return c - '0';
				}
				if (c >= 'a' && c <= 'f')
				{
					return c - 'a' + 10;
				}
				if (c >= 'A' && c <= 'F')
				{
					return c - 'A' + 10;
				}
				return -1;
			};
			const auto byteAt = [&](std::size_t i) -> int
			{
				const int hi = nib(hex[i]);
				const int lo = nib(hex[i + 1]);
				return (hi < 0 || lo < 0) ? -1 : (hi * 16 + lo);
			};
			const int r = byteAt(1), g = byteAt(3), b = byteAt(5);
			const int a = hex.size() == 9 ? byteAt(7) : 255;
			if (r < 0 || g < 0 || b < 0 || a < 0)
			{
				return fallback;
			}
			return ImVec4(static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f, static_cast<float>(b) / 255.0f, static_cast<float>(a) / 255.0f);
		}

		EditorTheme AccentPreset(const ImVec4& accent, const ImVec4& hover, const ImVec4& active, const ImVec4& onAccent)
		{
			EditorTheme t = chrome::NightAmberTheme();
			t.accent = accent;
			t.accentHover = hover;
			t.accentActive = active;
			t.onAccent = onAccent;
			return t;
		}

		EditorTheme GraphitePreset()
		{
			EditorTheme t;
			t.background = ImVec4(0.055f, 0.058f, 0.066f, 1.0f);
			t.surface = ImVec4(0.086f, 0.090f, 0.102f, 1.0f);
			t.surfaceElevated = ImVec4(0.114f, 0.120f, 0.133f, 1.0f);
			t.border = ImVec4(0.188f, 0.196f, 0.216f, 1.0f);
			t.accent = ImVec4(0.36f, 0.60f, 0.92f, 1.0f);
			t.accentHover = ImVec4(0.47f, 0.70f, 1.00f, 1.0f);
			t.accentActive = ImVec4(0.26f, 0.46f, 0.74f, 1.0f);
			t.onAccent = ImVec4(0.05f, 0.07f, 0.10f, 1.0f);
			t.textPrimary = ImVec4(0.90f, 0.92f, 0.95f, 1.0f);
			t.textSecondary = ImVec4(0.58f, 0.62f, 0.69f, 1.0f);
			t.textFaint = ImVec4(0.38f, 0.41f, 0.47f, 1.0f);
			t.success = ImVec4(0.42f, 0.80f, 0.52f, 1.0f);
			t.warning = ImVec4(0.95f, 0.76f, 0.35f, 1.0f);
			t.error = ImVec4(0.92f, 0.42f, 0.42f, 1.0f);
			return t;
		}

		struct Preset
		{
			const char* name;
			EditorTheme theme;
		};

		std::array<Preset, 6> Presets()
		{
			return {{
			        {"Night Amber", chrome::NightAmberTheme()},
			        {"Steel Blue", AccentPreset(ImVec4(0.36f, 0.60f, 0.92f, 1.0f), ImVec4(0.50f, 0.72f, 1.0f, 1.0f), ImVec4(0.26f, 0.46f, 0.74f, 1.0f), ImVec4(0.05f, 0.07f, 0.10f, 1.0f))},
			        {"Emerald", AccentPreset(ImVec4(0.30f, 0.78f, 0.53f, 1.0f), ImVec4(0.42f, 0.90f, 0.64f, 1.0f), ImVec4(0.20f, 0.60f, 0.40f, 1.0f), ImVec4(0.04f, 0.10f, 0.07f, 1.0f))},
			        {"Crimson", AccentPreset(ImVec4(0.90f, 0.36f, 0.42f, 1.0f), ImVec4(1.0f, 0.48f, 0.53f, 1.0f), ImVec4(0.72f, 0.26f, 0.32f, 1.0f), ImVec4(0.12f, 0.05f, 0.06f, 1.0f))},
			        {"Violet", AccentPreset(ImVec4(0.64f, 0.48f, 0.95f, 1.0f), ImVec4(0.74f, 0.60f, 1.0f, 1.0f), ImVec4(0.50f, 0.36f, 0.78f, 1.0f), ImVec4(0.08f, 0.06f, 0.12f, 1.0f))},
			        {"Graphite", GraphitePreset()},
			}};
		}

		// Compared as they are saved, so a preset is still the chosen one after a restart.
		bool SameColors(const EditorTheme& a, const EditorTheme& b)
		{
			constexpr ImVec4 EditorTheme::* kColors[] = {&EditorTheme::background, &EditorTheme::surface, &EditorTheme::surfaceElevated, &EditorTheme::border, &EditorTheme::accent, &EditorTheme::accentHover, &EditorTheme::accentActive, &EditorTheme::onAccent, &EditorTheme::textPrimary, &EditorTheme::textSecondary, &EditorTheme::textFaint, &EditorTheme::success, &EditorTheme::warning, &EditorTheme::error};
			return std::ranges::all_of(kColors, [&](const auto color) { return ToHex(a.*color) == ToHex(b.*color); });
		}

		// A theme drawn in its own colours, with its name under them.
		bool PresetCard(const char* name, const EditorTheme& theme, const bool chosen, const float width)
		{
			const float font = ImGui::GetFontSize();
			const float strip = font * 1.8f;
			const ImVec2 size(width, strip + font + 12.0f);
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const bool pressed = ImGui::InvisibleButton(name, size);
			const bool hovered = ImGui::IsItemHovered();
			const ImVec2 max(pos.x + size.x, pos.y + size.y);
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			drawList->AddRectFilled(pos, max, chrome::U32(theme.background), 3.0f);
			const std::array bands{theme.surfaceElevated, theme.accent, theme.textPrimary};
			const float band = std::floor(width * 0.18f);
			float x = max.x - band * static_cast<float>(bands.size());
			for (const ImVec4& color: bands)
			{
				drawList->AddRectFilled(ImVec2(x, pos.y), ImVec2(x + band, pos.y + strip), chrome::U32(color));
				x += band;
			}
			const float textY = pos.y + strip + 5.0f;
			drawList->PushClipRect(pos, max, true);
			drawList->AddText(ImVec2(pos.x + 8.0f, textY), chrome::U32(theme.textPrimary), name);
			if (chosen)
			{
				drawList->AddText(ImVec2(max.x - 8.0f - ImGui::CalcTextSize(ICON_FA_CHECK).x, textY), chrome::U32(theme.accent), ICON_FA_CHECK);
			}
			drawList->PopClipRect();
			drawList->AddRect(pos, max, chrome::U32(chosen ? chrome::kAccent : hovered ? chrome::WithAlpha(chrome::kAccent, 0.6f) : chrome::kStroke), 3.0f);
			return pressed;
		}

		// The pieces every window is made of, so a colour can be judged where it is used.
		void DrawPreview()
		{
			const float font = ImGui::GetFontSize();
			const float row = font + 8.0f;
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 0.0f));
			ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.0f);
			ImGui::BeginChild("##preview", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY, ImGuiWindowFlags_NoScrollbar);
			ImGui::PopStyleVar(2);
			ImDrawList* drawList = ImGui::GetWindowDrawList();
			const ImVec2 frame = ImGui::GetWindowPos();
			const float width = ImGui::GetWindowWidth();

			// Tabs, the first of them open.
			const float tab = ImGui::CalcTextSize(ICON_FA_CUBE "  Panel").x + 20.0f;
			drawList->AddRectFilled(ImVec2(frame.x + 1.0f, frame.y + 1.0f), ImVec2(frame.x + width - 1.0f, frame.y + row), chrome::U32(chrome::kPanelHi));
			drawList->AddRectFilled(ImVec2(frame.x + 1.0f, frame.y + 1.0f), ImVec2(frame.x + tab, frame.y + row), chrome::U32(chrome::kBg));
			drawList->AddText(ImVec2(frame.x + 10.0f, frame.y + 4.0f), chrome::U32(chrome::kText), ICON_FA_CUBE "  Panel");
			drawList->AddText(ImVec2(frame.x + tab + 12.0f, frame.y + 4.0f), chrome::U32(chrome::kMuted), ICON_FA_ELLIPSIS "  Other");
			ImGui::Dummy(ImVec2(0.0f, row));

			const ImVec2 selected = ImGui::GetCursorScreenPos();
			drawList->AddRectFilled(ImVec2(frame.x + 1.0f, selected.y), ImVec2(frame.x + width - 1.0f, selected.y + row), chrome::U32(chrome::kSelectionBg));
			drawList->AddRectFilled(ImVec2(frame.x + 1.0f, selected.y), ImVec2(frame.x + 4.0f, selected.y + row), chrome::U32(chrome::kSelectionBar));
			drawList->AddText(ImVec2(selected.x, selected.y + 4.0f), chrome::U32(chrome::kAccentHi), ICON_FA_LIGHTBULB);
			drawList->AddText(ImVec2(selected.x + font * 1.6f, selected.y + 4.0f), chrome::U32(chrome::kText), "Selected row");
			ImGui::Dummy(ImVec2(0.0f, row - ImGui::GetStyle().ItemSpacing.y));

			const ImVec2 normal = ImGui::GetCursorScreenPos();
			drawList->AddText(ImVec2(normal.x, normal.y + 4.0f), chrome::U32(chrome::kMuted), ICON_FA_CUBE);
			drawList->AddText(ImVec2(normal.x + font * 1.6f, normal.y + 4.0f), chrome::U32(chrome::kText), "Normal row");
			drawList->AddText(ImVec2(normal.x + font * 2.3f + ImGui::CalcTextSize("Normal row").x, normal.y + 4.0f), chrome::U32(chrome::kFaint), "faint detail");
			ImGui::Dummy(ImVec2(0.0f, row - 2.0f));

			static float amount = 0.4f;
			iw::PropFloat("Slider", &amount, 0.005f, 0.0f, 1.0f);
			chrome::PrimaryButton(ICON_FA_CHECK "  Primary");
			ImGui::SameLine();
			chrome::OutlineButton("Outline");
			const float icon = font * 1.5f;
			ImGui::SameLine(ImGui::GetContentRegionMax().x - icon * 3.0f);
			ImGui::AlignTextToFramePadding();
			const ImVec2 state = ImGui::GetCursorScreenPos();
			const float y = state.y + ImGui::GetStyle().FramePadding.y;
			drawList->AddText(ImVec2(state.x, y), chrome::U32(chrome::kSuccess), ICON_FA_CIRCLE_CHECK);
			drawList->AddText(ImVec2(state.x + icon, y), chrome::U32(chrome::kWarning), ICON_FA_TRIANGLE_EXCLAMATION);
			drawList->AddText(ImVec2(state.x + icon * 2.0f, y), chrome::U32(chrome::kError), ICON_FA_CIRCLE_EXCLAMATION);
			ImGui::Dummy(ImVec2(icon * 2.9f, ImGui::GetFrameHeight()));
			ImGui::Dummy(ImVec2(0.0f, 2.0f));
			ImGui::EndChild();
		}
	} // namespace

	void ThemePanel::OnAttach(app::LayerContext& /*context*/)
	{
		LoadPersistedEditorTheme(m_theme);
		Apply();
	}

	bool LoadPersistedEditorTheme(chrome::EditorTheme& out)
	{
		std::error_code ec;
		if (!std::filesystem::exists(ThemePath(), ec))
		{
			return false;
		}
		TomlConfig cfg;
		if (!cfg.LoadFromPath(ThemePath()))
		{
			return false;
		}
		const EditorTheme def = chrome::NightAmberTheme();
		const auto read = [&](const char* key, const ImVec4& fallback)
		{
			return FromHex(cfg.GetString(key, ToHex(fallback)), fallback);
		};
		out.background = read("theme.background", def.background);
		out.surface = read("theme.surface", def.surface);
		out.surfaceElevated = read("theme.surface_elevated", def.surfaceElevated);
		out.border = read("theme.border", def.border);
		out.accent = read("theme.accent", def.accent);
		out.accentHover = read("theme.accent_hover", def.accentHover);
		out.accentActive = read("theme.accent_active", def.accentActive);
		out.onAccent = read("theme.on_accent", def.onAccent);
		out.textPrimary = read("theme.text_primary", def.textPrimary);
		out.textSecondary = read("theme.text_secondary", def.textSecondary);
		out.textFaint = read("theme.text_faint", def.textFaint);
		out.success = read("theme.success", def.success);
		out.warning = read("theme.warning", def.warning);
		out.error = read("theme.error", def.error);
		return true;
	}

	void ThemePanel::Persist() const
	{
		TomlConfig cfg;
		cfg.Set("theme.background", ToHex(m_theme.background));
		cfg.Set("theme.surface", ToHex(m_theme.surface));
		cfg.Set("theme.surface_elevated", ToHex(m_theme.surfaceElevated));
		cfg.Set("theme.border", ToHex(m_theme.border));
		cfg.Set("theme.accent", ToHex(m_theme.accent));
		cfg.Set("theme.accent_hover", ToHex(m_theme.accentHover));
		cfg.Set("theme.accent_active", ToHex(m_theme.accentActive));
		cfg.Set("theme.on_accent", ToHex(m_theme.onAccent));
		cfg.Set("theme.text_primary", ToHex(m_theme.textPrimary));
		cfg.Set("theme.text_secondary", ToHex(m_theme.textSecondary));
		cfg.Set("theme.text_faint", ToHex(m_theme.textFaint));
		cfg.Set("theme.success", ToHex(m_theme.success));
		cfg.Set("theme.warning", ToHex(m_theme.warning));
		cfg.Set("theme.error", ToHex(m_theme.error));
		(void) cfg.SaveToPath(ThemePath(), "AetherCore editor theme (edit via the Theme panel).");
	}

	void ThemePanel::Apply()
	{
		chrome::ApplyTheme(m_theme);
	}

	void ThemePanel::OnImGui(app::LayerContext& /*context*/)
	{
		AE_PROFILE_ZONE();
		BeginWindow();

		const auto presets = Presets();
		constexpr int kPerRow = 3;
		constexpr float kGap = 6.0f;
		const float cardWidth = std::floor((ImGui::GetContentRegionAvail().x - kGap * (kPerRow - 1)) / kPerRow);
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(kGap, kGap));
		for (std::size_t i = 0; i < presets.size(); ++i)
		{
			if (i % kPerRow != 0)
			{
				ImGui::SameLine();
			}
			if (PresetCard(presets[i].name, presets[i].theme, SameColors(presets[i].theme, m_theme), cardWidth))
			{
				m_theme = presets[i].theme;
				Apply();
				Persist();
			}
		}
		ImGui::PopStyleVar();

		if (iw::SectionHeader(ICON_FA_EYE "  Preview", ImGuiTreeNodeFlags_DefaultOpen))
		{
			DrawPreview();
		}

		const bool open = iw::SectionHeader(ICON_FA_PALETTE "  Colours", ImGuiTreeNodeFlags_DefaultOpen);
		if (!SameColors(m_theme, chrome::NightAmberTheme()))
		{
			if (iw::SectionButton(ICON_FA_ROTATE_LEFT "  Reset"))
			{
				m_theme = chrome::NightAmberTheme();
				Apply();
				std::error_code ec;
				std::filesystem::remove(ThemePath(), ec);
			}
			ImGui::SetItemTooltip("Back to Night Amber");
		}

		// Saved when a pick is finished, never on every frame of a drag.
		bool changed = false;
		bool commit = false;
		const auto swatch = [&](const char* label, ImVec4& color)
		{
			ImGui::TableNextColumn();
			changed |= ImGui::ColorEdit3(label, &color.x, ImGuiColorEditFlags_NoInputs);
			commit |= ImGui::IsItemDeactivatedAfterEdit();
		};
		if (open && ImGui::BeginTable("##colours", 2, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_NoPadOuterX))
		{
			swatch("Accent", m_theme.accent);
			swatch("Background", m_theme.background);
			swatch("Accent hover", m_theme.accentHover);
			swatch("Panels", m_theme.surface);
			swatch("Accent pressed", m_theme.accentActive);
			swatch("Raised", m_theme.surfaceElevated);
			swatch("Text on accent", m_theme.onAccent);
			swatch("Borders", m_theme.border);
			swatch("Text", m_theme.textPrimary);
			swatch("Success", m_theme.success);
			swatch("Secondary text", m_theme.textSecondary);
			swatch("Warning", m_theme.warning);
			swatch("Faint text", m_theme.textFaint);
			swatch("Error", m_theme.error);
			ImGui::EndTable();
		}
		if (changed)
		{
			Apply();
		}
		if (commit)
		{
			Persist();
		}

		ImGui::End();
	}
} // namespace aether::editor
