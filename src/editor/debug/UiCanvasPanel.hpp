#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>
#include <imgui.h>

#include "debug/DebugPanel.hpp"
#include "debug/EditorCommand.hpp"
#include "gpu/GpuTypes.hpp"
#include "scene/Entity.hpp"

namespace aether
{
	class World;
}

namespace aether::editor
{
	enum class UiRectResizeHandle : std::uint8_t
	{
		Left,
		Right,
		Top,
		Bottom,
		TopLeft,
		TopRight,
		BottomLeft,
		BottomRight
	};

	enum class UiAnchorHandle : std::uint8_t
	{
		Point,
		TopLeft,
		TopRight,
		BottomLeft,
		BottomRight
	};

	// Lays out the game's UI over the game's own picture of it, at whatever screen size is picked.
	class UiCanvasPanel final : public DebugPanel
	{
	public:
		std::string_view GetName() const override
		{
			return "UI Canvas";
		}

		void OnDetach(app::LayerContext& context) override;
		void OnUpdate(app::LayerContext& context) override;
		void OnImGui(app::LayerContext& context) override;
		void OnRenderTargetsInvalidated(app::LayerContext& context) override;

	private:
		enum class DragKind : std::uint8_t
		{
			None,
			Move,
			Resize,
			Anchor,
			Marquee
		};

		struct DragOrigin
		{
			Entity entity{};
			UiRectLayout layout;
		};

		struct DragState
		{
			DragKind kind = DragKind::None;
			Entity entity{};
			UiRectResizeHandle resize = UiRectResizeHandle::BottomRight;
			UiAnchorHandle anchor = UiAnchorHandle::Point;
			glm::vec2 startMouse{0.0f};
			// Everything the gesture changes, the grabbed element first.
			std::vector<DragOrigin> origins;
		};

		void DrawToolbar(app::LayerContext& context, Entity canvas);
		void DrawElementList(app::LayerContext& context, std::span<const Entity> canvases);
		void DrawElementRows(app::LayerContext& context, Entity entity, int depth, bool hidden);
		void DrawElementMenu(app::LayerContext& context);
		void DrawSurface(app::LayerContext& context, Entity canvas);
		void EndDrag(app::LayerContext& context, bool keep);
		[[nodiscard]] ImTextureID Picture(app::LayerContext& context, glm::uvec2 resolution);
		void SetPicture(app::LayerContext& context, gpu::ImageView view);

		// The canvas last worked on, so clicking nothing does not switch to another.
		Entity m_canvas{};
		// Zero follows the canvas's reference resolution.
		glm::uvec2 m_resolution{0u};
		glm::uvec2 m_pictureResolution{0u};
		gpu::ImageView m_pictureView = nullptr;
		ImTextureID m_picture = ImTextureID_Invalid;

		bool m_fit = true;
		bool m_frameSelection = false;
		// Screen pixels per game pixel.
		float m_zoom = 1.0f;
		ImVec2 m_pan{0.0f, 0.0f};
		bool m_snap = true;
		bool m_showHidden = false;

		DragState m_drag;
		ImVec2 m_marqueeStart{0.0f, 0.0f};
		// A background under the pointer: dragging over it draws a box, clicking it selects it.
		Entity m_backdrop{};
		Entity m_hovered{};
		bool m_menuOnElement = false;
		Entity m_listScrolledTo{};
	};
} // namespace aether::editor
