#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <imgui.h>

#include "assets/AssetDatabase.hpp"
#include "editor/EditorProjectContext.hpp"
#include "io/PlatformPaths.hpp"
#include "debug/EditorChrome.hpp"
#include "EditorDragDrop.hpp"
#include "Icons.hpp"
#include "SceneSelection.hpp"
#include "layers/AppLayer.hpp"

namespace aether::editor::spriteui
{
	enum class AssetRole
	{
		Texture,
		Atlas,
		Animation,
		AnimationGraph,
		Timeline,
		AsepriteJson,
	};

	struct AssetSlotChange
	{
		bool changed = false;
		std::string path;
	};

	[[nodiscard]] inline std::string Lower(std::string_view value)
	{
		std::string result(value);
		std::ranges::transform(result, result.begin(), [](const unsigned char character) { return static_cast<char>(std::tolower(character)); });
		return result;
	}

	[[nodiscard]] inline bool EndsWith(std::string_view value, std::string_view suffix)
	{
		const std::string lowerValue = Lower(value);
		const std::string lowerSuffix = Lower(suffix);
		return lowerValue.size() >= lowerSuffix.size() && lowerValue.ends_with(lowerSuffix);
	}

	[[nodiscard]] inline bool MatchesRole(AssetRole role, std::string_view path, dragdrop::FileKind kind = dragdrop::FileKind::Unknown)
	{
		switch (role)
		{
			case AssetRole::Texture:
				return kind == dragdrop::FileKind::Texture || EndsWith(path, ".png") || EndsWith(path, ".jpg") || EndsWith(path, ".jpeg") || EndsWith(path, ".bmp") || EndsWith(path, ".tga") || EndsWith(path, ".hdr") || EndsWith(path, ".exr");
			case AssetRole::Atlas:
				return EndsWith(path, ".spriteatlas.toml");
			case AssetRole::Animation:
				return EndsWith(path, ".spriteanim.toml");
			case AssetRole::AnimationGraph:
				return EndsWith(path, ".animgraph.toml");
			case AssetRole::Timeline:
				return EndsWith(path, ".timeline.toml");
			case AssetRole::AsepriteJson:
				return EndsWith(path, ".json");
		}
		return false;
	}

	[[nodiscard]] inline std::string DisplayName(std::string_view path)
	{
		if (path.empty())
		{
			return {};
		}
		const std::string filename = std::filesystem::path(path).filename().string();
		return filename.empty() ? std::string(path) : filename;
	}

	[[nodiscard]] inline std::string CompanionPath(std::string_view source, std::string_view suffix)
	{
		std::string result(source);
		for (const std::string_view compoundSuffix: {std::string_view(".spriteatlas.toml"), std::string_view(".spriteanim.toml")})
		{
			if (EndsWith(result, compoundSuffix))
			{
				result.resize(result.size() - compoundSuffix.size());
				result.append(suffix);
				return result;
			}
		}
		const std::size_t slash = result.find_last_of("/\\");
		const std::size_t dot = result.find_last_of('.');
		if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
		{
			result.resize(dot);
		}
		result.append(suffix);
		return result;
	}

	// The asset database only knows files a scene has used, so the folder itself is read.
	[[nodiscard]] inline std::vector<std::string> ProjectFiles(app::LayerContext& context, const auto& matches)
	{
		std::vector<std::string> files;
		const auto* project = context.TryGet<app::EditorProjectContext>();
		if (project == nullptr || !project->IsLoaded())
		{
			return files;
		}
		std::error_code error;
		for (std::filesystem::recursive_directory_iterator it(project->root, std::filesystem::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error))
		{
			const std::string name = io::PlatformPaths::PathToUtf8(it->path().filename());
			std::error_code typeError;
			if (it->is_directory(typeError))
			{
				if (name.starts_with('.') || name == "bin" || name == "obj" || name == "Builds")
				{
					it.disable_recursion_pending();
				}
				continue;
			}
			std::string path = "project://" + io::PlatformPaths::PathToUtf8(it->path().lexically_relative(project->root));
			std::ranges::replace(path, '\\', '/');
			if (matches(path))
			{
				files.push_back(std::move(path));
			}
		}
		std::ranges::sort(files, {}, [](const std::string& path) { return Lower(DisplayName(path)); });
		return files;
	}

	// The popup under a file button: the selected file when it fits, then every match in the project.
	inline void FilePopup(app::LayerContext& context, const char* id, const auto& matches, AssetSlotChange& result)
	{
		static char search[96] = {};
		static std::vector<std::string> files;
		if (!ImGui::BeginPopup(id))
		{
			return;
		}
		const float font = ImGui::GetFontSize();
		const auto pick = [&](const std::string& path)
		{
			result = {true, path};
			ImGui::CloseCurrentPopup();
		};
		if (const auto* selection = context.TryGet<SceneSelection>(); selection != nullptr && selection->HasAsset() && matches(selection->SelectedAsset().path))
		{
			const std::string path = selection->SelectedAsset().path;
			if (ImGui::Selectable((std::string(ICON_FA_FILE "  Selected: ") + DisplayName(path)).c_str()))
			{
				pick(path);
			}
			ImGui::Separator();
		}
		if (ImGui::IsWindowAppearing())
		{
			search[0] = '\0';
			files = ProjectFiles(context, matches);
			ImGui::SetKeyboardFocusHere();
		}
		ImGui::SetNextItemWidth(font * 20.0f);
		ImGui::InputTextWithHint("##search", "Search files", search, sizeof(search));
		ImGui::BeginChild("##files", ImVec2(font * 20.0f, font * 18.0f));
		const std::string wanted = Lower(search);
		bool any = false;
		for (const std::string& path: files)
		{
			if (!Lower(path).contains(wanted))
			{
				continue;
			}
			any = true;
			ImGui::PushID(path.c_str());
			if (ImGui::Selectable(DisplayName(path).c_str()))
			{
				pick(path);
			}
			ImGui::SetItemTooltip("%s", path.c_str());
			ImGui::PopID();
		}
		if (!any)
		{
			ImGui::TextDisabled("%s", wanted.empty() ? "Nothing of this kind in the project yet." : "No file matches.");
		}
		ImGui::EndChild();
		ImGui::EndPopup();
	}

	inline AssetSlotChange DrawAssetSlot(app::LayerContext& context, const char* id, const char* icon, const char* title, std::string_view currentPath, AssetRole role, const char* emptyHint, bool allowClear = false)
	{
		AssetSlotChange result;
		ImGui::PushID(id);

		auto* selection = context.TryGet<SceneSelection>();
		const bool selectedMatches = selection != nullptr && selection->HasAsset() && MatchesRole(role, selection->SelectedAsset().path);
		const bool hasCurrent = !currentPath.empty();

		const float rowStart = ImGui::GetCursorPosX();
		ImGui::AlignTextToFramePadding();
		ImGui::TextColored(chrome::kMuted, "%s", icon);
		ImGui::SameLine(rowStart + ImGui::GetFontSize() * 1.6f);
		ImGui::TextDisabled("%s", title);
		ImGui::SameLine(rowStart + 128.0f);

		const float clearWidth = allowClear && hasCurrent ? 28.0f + ImGui::GetStyle().ItemSpacing.x : 0.0f;
		const float selectedWidth = 112.0f;
		const float fieldWidth = std::max(160.0f, ImGui::GetContentRegionAvail().x - selectedWidth - clearWidth - ImGui::GetStyle().ItemSpacing.x);
		const std::string fieldLabel = std::string(hasCurrent ? DisplayName(currentPath) : emptyHint) + "##assetField";
		ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
		if (ImGui::Button(fieldLabel.c_str(), ImVec2(fieldWidth, 0.0f)))
		{
			ImGui::OpenPopup("##assetPicker");
		}
		ImGui::PopStyleVar();
		if (ImGui::IsItemHovered())
		{
			if (hasCurrent)
			{
				ImGui::SetTooltip("%s\nDrop a compatible asset to replace it.", std::string(currentPath).c_str());
			}
			else
			{
				ImGui::SetTooltip("Click to browse or drop a compatible asset here.");
			}
		}

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const ImVec2 fieldMin = ImGui::GetItemRectMin();
		const ImVec2 fieldMax = ImGui::GetItemRectMax();
		if (const ImGuiPayload* active = ImGui::GetDragDropPayload(); active != nullptr && active->IsDataType(dragdrop::kFilePayload) && active->DataSize == sizeof(dragdrop::FilePayload))
		{
			const auto* file = static_cast<const dragdrop::FilePayload*>(active->Data);
			if (MatchesRole(role, file->path, file->kind))
			{
				drawList->AddRect(fieldMin, fieldMax, chrome::U32(chrome::kDropTarget), ImGui::GetStyle().FrameRounding, 0, 2.0f);
			}
		}
		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(dragdrop::kFilePayload, ImGuiDragDropFlags_AcceptNoDrawDefaultRect); payload != nullptr && payload->DataSize == sizeof(dragdrop::FilePayload))
			{
				const auto* file = static_cast<const dragdrop::FilePayload*>(payload->Data);
				if (MatchesRole(role, file->path, file->kind))
				{
					result.changed = true;
					result.path = file->path;
				}
			}
			ImGui::EndDragDropTarget();
		}

		ImGui::SameLine();
		ImGui::BeginDisabled(!selectedMatches);
		if (chrome::OutlineButton("Use Selected", ImVec2(selectedWidth, 0.0f)))
		{
			result.changed = true;
			result.path = selection->SelectedAsset().path;
		}
		ImGui::EndDisabled();
		if (allowClear && hasCurrent)
		{
			ImGui::SameLine();
			if (chrome::GhostIconButton(ICON_FA_XMARK, "##clearAsset", ImVec2(28.0f, 0.0f)))
			{
				result.changed = true;
				result.path.clear();
			}
		}

		FilePopup(context, "##assetPicker", [role](std::string_view path) { return MatchesRole(role, path); }, result);
		ImGui::PopID();
		return result;
	}

	// A button that lists the project's files of these kinds. A file can be dropped on it too.
	inline AssetSlotChange OpenAssetButton(app::LayerContext& context, const char* label, std::initializer_list<AssetRole> roles, const bool quiet = false)
	{
		AssetSlotChange result;
		const auto matches = [&](std::string_view path, dragdrop::FileKind kind = dragdrop::FileKind::Unknown) { return std::ranges::any_of(roles, [&](AssetRole role) { return MatchesRole(role, path, kind); }); };
		ImGui::PushID(label);
		if (quiet ? chrome::GhostButton(label) : chrome::OutlineButton(label))
		{
			ImGui::OpenPopup("##open");
		}
		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(dragdrop::kFilePayload); payload != nullptr && payload->DataSize == sizeof(dragdrop::FilePayload))
			{
				const auto* file = static_cast<const dragdrop::FilePayload*>(payload->Data);
				if (matches(file->path, file->kind))
				{
					result = {true, file->path};
				}
			}
			ImGui::EndDragDropTarget();
		}

		FilePopup(context, "##open", matches, result);
		ImGui::PopID();
		return result;
	}

	// Light enough for dark art to show, and dark enough for light art.
	inline constexpr ImVec4 kArtBacking{0.545f, 0.573f, 0.620f, 1.0f};

	// Pictures drawn while this lives keep square pixels however far they are blown up.
	class CrispPixels
	{
	public:
		explicit CrispPixels(ImDrawList* drawList) : m_drawList(drawList)
		{
			Use(ImGui::GetPlatformIO().DrawCallback_SetSamplerNearest);
		}
		~CrispPixels()
		{
			Use(ImGui::GetPlatformIO().DrawCallback_SetSamplerLinear);
		}
		CrispPixels(const CrispPixels&) = delete;
		CrispPixels& operator=(const CrispPixels&) = delete;

	private:
		void Use(ImDrawCallback callback) const
		{
			if (callback != nullptr)
			{
				m_drawList->AddCallback(callback, nullptr);
			}
		}

		ImDrawList* m_drawList;
	};

	// One sprite of an atlas, as large as it fits with its own proportions.
	inline void AddSprite(ImDrawList* drawList, std::uint64_t textureId, glm::vec4 uv, glm::vec2 pixels, ImVec2 min, ImVec2 max)
	{
		const float scale = std::min((max.x - min.x) / std::max(pixels.x, 1.0f), (max.y - min.y) / std::max(pixels.y, 1.0f));
		const ImVec2 half(pixels.x * scale * 0.5f, pixels.y * scale * 0.5f);
		const ImVec2 middle((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
		drawList->AddImage(ImTextureRef(static_cast<ImTextureID>(textureId)), ImVec2(middle.x - half.x, middle.y - half.y), ImVec2(middle.x + half.x, middle.y + half.y), ImVec2(uv.x, uv.y), ImVec2(uv.z, uv.w));
	}

	struct ArtView
	{
		float zoom = 1.0f;
		ImVec2 pan{};
		bool fit = true;
	};

	// Room to look round a picture in: the wheel zooms at the mouse and a middle drag moves it.
	// Leaves the whole area as the last item and returns where the picture's corner is.
	inline ImVec2 ArtCanvas(const char* id, ArtView& view, const ImVec2 size, const ImVec2 pixels)
	{
		const ImVec2 min = ImGui::GetCursorScreenPos();
		ImGui::SetNextItemAllowOverlap();
		ImGui::InvisibleButton(id, size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
		ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
		ImGui::GetWindowDrawList()->AddRectFilled(min, ImVec2(min.x + size.x, min.y + size.y), chrome::U32(kArtBacking), 3.0f);

		const auto corner = [&] { return ImVec2(std::floor(min.x + (size.x - pixels.x * view.zoom) * 0.5f + view.pan.x), std::floor(min.y + (size.y - pixels.y * view.zoom) * 0.5f + view.pan.y)); };
		const ImGuiIO& io = ImGui::GetIO();
		if (ImGui::IsItemHovered() && io.MouseWheel != 0.0f)
		{
			const ImVec2 before = corner();
			const ImVec2 under((io.MousePos.x - before.x) / view.zoom, (io.MousePos.y - before.y) / view.zoom);
			view.zoom = std::clamp(view.zoom * std::pow(1.2f, io.MouseWheel), 0.02f, 64.0f);
			view.fit = false;
			const ImVec2 after = corner();
			view.pan.x += io.MousePos.x - (after.x + under.x * view.zoom);
			view.pan.y += io.MousePos.y - (after.y + under.y * view.zoom);
		}
		if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f))
		{
			view.pan.x += io.MouseDelta.x;
			view.pan.y += io.MouseDelta.y;
			view.fit = false;
		}
		if (view.fit)
		{
			view.zoom = std::clamp(std::min(size.x / std::max(pixels.x, 1.0f), size.y / std::max(pixels.y, 1.0f)), 0.02f, 64.0f);
			view.pan = {};
		}
		// Some of it always stays in sight.
		const ImVec2 reach(std::max(0.0f, (pixels.x * view.zoom + size.x) * 0.5f - 24.0f), std::max(0.0f, (pixels.y * view.zoom + size.y) * 0.5f - 24.0f));
		view.pan.x = std::clamp(view.pan.x, -reach.x, reach.x);
		view.pan.y = std::clamp(view.pan.y, -reach.y, reach.y);
		return corner();
	}

	// Dark bar for controls that lie over a picture.
	inline void OverlayBar(ImDrawList* drawList, ImVec2 min, ImVec2 max)
	{
		drawList->AddRectFilled(min, max, chrome::U32(chrome::WithAlpha(chrome::kBg, 0.88f)), 3.0f);
	}

	inline void OverlayFit(ArtView& view, ImVec2 canvasMin, ImVec2 canvasSize)
	{
		if (view.fit)
		{
			return;
		}
		const ImVec2 after = ImGui::GetCursorScreenPos();
		const ImVec2 size(ImGui::GetFontSize() * 3.0f, ImGui::GetFrameHeight());
		const ImVec2 at(canvasMin.x + canvasSize.x - size.x - 8.0f, canvasMin.y + canvasSize.y - size.y - 8.0f);
		OverlayBar(ImGui::GetWindowDrawList(), at, ImVec2(at.x + size.x, at.y + size.y));
		ImGui::SetCursorScreenPos(at);
		if (chrome::GhostButton("Fit", size, chrome::kText))
		{
			view.fit = true;
		}
		ImGui::SetCursorScreenPos(after);
	}

	// A tool as its icon over its name, its key beside that. Filled while it is the one in use.
	inline bool ToolTile(const char* icon, const char* name, const char* key, const bool active, const float width)
	{
		const float font = ImGui::GetFontSize();
		const ImVec2 size(width, std::floor(font * 2.9f));
		const ImVec2 min = ImGui::GetCursorScreenPos();
		const bool pressed = ImGui::InvisibleButton(name, size);
		const ImVec4 back = active ? (ImGui::IsItemHovered() ? chrome::kAccentHi : chrome::kAccent) : ImGui::IsItemHovered() ? chrome::kSelectionBg : chrome::kPanelHi;
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddRectFilled(min, ImVec2(min.x + size.x, min.y + size.y), chrome::U32(back), 3.0f);
		drawList->AddText(ImVec2(min.x + (width - ImGui::CalcTextSize(icon).x) * 0.5f, min.y + font * 0.32f), chrome::U32(active ? chrome::kOnAccent : chrome::kMuted), icon);
		const float small = font * 0.9f;
		const float nameWidth = chrome::MeasureSized(small, name).x;
		const float keyWidth = key != nullptr ? chrome::MeasureSized(small, key).x + font * 0.3f : 0.0f;
		const ImVec2 at(min.x + (width - nameWidth - keyWidth) * 0.5f, min.y + font * 1.62f);
		chrome::TextSized(drawList, small, at, active ? chrome::kOnAccent : chrome::kText, name);
		if (key != nullptr)
		{
			chrome::TextSized(drawList, small, ImVec2(at.x + nameWidth + font * 0.3f, at.y), active ? chrome::WithAlpha(chrome::kOnAccent, 0.7f) : chrome::kMuted, key);
		}
		return pressed;
	}

	inline void DrawStatus(std::string_view message, bool error)
	{
		if (message.empty())
		{
			return;
		}
		const ImVec4 tint = error ? chrome::kError : chrome::kSuccess;
		ImGui::PushStyleColor(ImGuiCol_Text, tint);
		ImGui::TextWrapped("%s  %s", error ? ICON_FA_TRIANGLE_EXCLAMATION : ICON_FA_CHECK, std::string(message).c_str());
		ImGui::PopStyleColor();
	}
} // namespace aether::editor::spriteui
