#include "UiCanvasPanel.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <memory>
#include <ranges>
#include <string>
#include <utility>

#include <glm/common.hpp>
#include <glm/glm.hpp>

#include "Color.hpp"
#include "Icons.hpp"
#include "SceneSelection.hpp"
#include "camera/Camera.hpp"
#include "camera/CameraManager.hpp"
#include "debug/AddToScene.hpp"
#include "debug/ComponentDrawers.hpp"
#include "debug/EditorChrome.hpp"
#include "debug/EditorShortcuts.hpp"
#include "debug/NotificationCards.hpp"
#include "debug/ViewportWidgets.hpp"
#include "editor/UndoStack.hpp"
#include "imgui/ImguiSubsystem.hpp"
#include "layers/AppLayer.hpp"
#include "rendering/RenderingSubsystem.hpp"
#include "scene/CameraSystem.hpp"
#include "scene/Components.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/World.hpp"
#include "ui/UiComponents.hpp"
#include "ui/UiLayoutSystem.hpp"
#include "utils/Profiler.hpp"

namespace aether::editor
{
	namespace
	{
		constexpr float kMinZoom = 0.05f;
		constexpr float kMaxZoom = 8.0f;
		constexpr float kHandleSize = 8.0f;
		constexpr float kGridStep = 64.0f;
		constexpr float kSnapStep = 8.0f;
		constexpr float kSnapScreenDistance = 6.0f;

		// Where the canvas sits on screen. `unit` is screen pixels per authored unit.
		struct CanvasView
		{
			ImVec2 origin;
			float unit = 1.0f;

			[[nodiscard]] ImVec2 ToScreen(glm::vec2 point) const
			{
				return {origin.x + point.x * unit, origin.y + point.y * unit};
			}

			[[nodiscard]] glm::vec2 ToCanvas(ImVec2 point) const
			{
				return {(point.x - origin.x) / unit, (point.y - origin.y) / unit};
			}
		};

		struct UiElement
		{
			Entity entity{};
			glm::vec4 rect{0.0f};
			glm::vec4 parentRect{0.0f};
			bool hidden = false;
			ImVec2 min;
			ImVec2 max;
		};

		struct Guides
		{
			struct Line
			{
				bool vertical = true;
				float position = 0.0f;
			};

			struct Gap
			{
				bool horizontal = true;
				float from = 0.0f;
				float to = 0.0f;
				float cross = 0.0f;
			};

			std::vector<Line> lines;
			std::vector<Gap> gaps;
		};

		[[nodiscard]] bool IsAlive(const World& world, Entity entity)
		{
			return entity.IsValid() && world.GetRegistry().valid(World::ToEntt(entity));
		}

		[[nodiscard]] ImVec2 Add(ImVec2 a, ImVec2 b)
		{
			return {a.x + b.x, a.y + b.y};
		}

		[[nodiscard]] ImVec2 Sub(ImVec2 a, ImVec2 b)
		{
			return {a.x - b.x, a.y - b.y};
		}

		[[nodiscard]] bool Contains(ImVec2 p, ImVec2 min, ImVec2 max)
		{
			return p.x >= min.x && p.x <= max.x && p.y >= min.y && p.y <= max.y;
		}

		[[nodiscard]] bool Near(ImVec2 p, ImVec2 center)
		{
			return std::abs(p.x - center.x) <= kHandleSize * 0.5f + 1.0f && std::abs(p.y - center.y) <= kHandleSize * 0.5f + 1.0f;
		}

		[[nodiscard]] bool IsInSubtree(const World& world, Entity entity, Entity root)
		{
			while (IsAlive(world, entity))
			{
				if (entity == root)
				{
					return true;
				}
				const auto* link = world.TryGet<HierarchyComponent>(entity);
				entity = link != nullptr ? link->parent : Entity{};
			}
			return false;
		}

		[[nodiscard]] std::vector<Entity> ChildrenOf(const World& world, Entity entity)
		{
			const auto* link = world.TryGet<HierarchyComponent>(entity);
			return link != nullptr ? std::vector<Entity>(link->children.begin(), link->children.end()) : std::vector<Entity>{};
		}

		void CollectCanvases(const World& world, Entity entity, std::vector<Entity>& canvases)
		{
			if (world.Has<ui::UICanvas>(entity))
			{
				canvases.push_back(entity);
			}
			for (const Entity child: ChildrenOf(world, entity))
			{
				CollectCanvases(world, child, canvases);
			}
		}

		// Parents first, which is also the order they are drawn in.
		// shortcut: outlines ignore UIRect::rotation, turn them when rotated UI is laid out by hand.
		void CollectElements(const World& world, Entity entity, glm::vec4 parentRect, bool hidden, const CanvasView& view, std::vector<UiElement>& elements)
		{
			for (const Entity child: ChildrenOf(world, entity))
			{
				// A canvas inside another lays out on its own.
				if (!IsAlive(world, child) || world.Has<ui::UICanvas>(child))
				{
					continue;
				}
				const bool childHidden = hidden || world.Has<DisabledComponent>(child);
				glm::vec4 rect = parentRect;
				if (const auto* uiRect = world.TryGet<ui::UIRect>(child))
				{
					rect = ui::ResolveRect(parentRect, *uiRect);
					elements.push_back({child, rect, parentRect, childHidden, view.ToScreen({rect.x, rect.y}), view.ToScreen({rect.x + rect.z, rect.y + rect.w})});
				}
				CollectElements(world, child, rect, childHidden, view, elements);
			}
		}

		// What a move or a nudge acts on: each selected element once, not again through its parent.
		[[nodiscard]] std::vector<Entity> MovableSelection(const World& world, const SceneSelection& selection)
		{
			std::vector<Entity> movable;
			for (const Entity entity: selection.All())
			{
				if (IsAlive(world, entity) && world.Has<ui::UIRect>(entity) && !world.Has<ui::UICanvas>(entity) && !HasSelectedAncestor(world, entity, selection))
				{
					movable.push_back(entity);
				}
			}
			return movable;
		}

		[[nodiscard]] bool MovesLeft(UiRectResizeHandle handle)
		{
			return handle == UiRectResizeHandle::Left || handle == UiRectResizeHandle::TopLeft || handle == UiRectResizeHandle::BottomLeft;
		}

		[[nodiscard]] bool MovesRight(UiRectResizeHandle handle)
		{
			return handle == UiRectResizeHandle::Right || handle == UiRectResizeHandle::TopRight || handle == UiRectResizeHandle::BottomRight;
		}

		[[nodiscard]] bool MovesTop(UiRectResizeHandle handle)
		{
			return handle == UiRectResizeHandle::Top || handle == UiRectResizeHandle::TopLeft || handle == UiRectResizeHandle::TopRight;
		}

		[[nodiscard]] bool MovesBottom(UiRectResizeHandle handle)
		{
			return handle == UiRectResizeHandle::Bottom || handle == UiRectResizeHandle::BottomLeft || handle == UiRectResizeHandle::BottomRight;
		}

		struct ResizeHit
		{
			UiRectResizeHandle handle;
			ImVec2 center;
		};

		// The corners, and the middle of each side long enough to tell them apart.
		[[nodiscard]] std::vector<ResizeHit> ResizeHandles(ImVec2 min, ImVec2 max)
		{
			std::vector<ResizeHit> handles{{UiRectResizeHandle::TopLeft, min}, {UiRectResizeHandle::TopRight, {max.x, min.y}}, {UiRectResizeHandle::BottomRight, max}, {UiRectResizeHandle::BottomLeft, {min.x, max.y}}};
			constexpr float kLongSide = 80.0f;
			if (max.x - min.x >= kLongSide)
			{
				const float mid = (min.x + max.x) * 0.5f;
				handles.push_back({UiRectResizeHandle::Top, {mid, min.y}});
				handles.push_back({UiRectResizeHandle::Bottom, {mid, max.y}});
			}
			if (max.y - min.y >= kLongSide)
			{
				const float mid = (min.y + max.y) * 0.5f;
				handles.push_back({UiRectResizeHandle::Left, {min.x, mid}});
				handles.push_back({UiRectResizeHandle::Right, {max.x, mid}});
			}
			return handles;
		}

		[[nodiscard]] ImGuiMouseCursor CursorFor(UiRectResizeHandle handle)
		{
			switch (handle)
			{
				case UiRectResizeHandle::Left:
				case UiRectResizeHandle::Right:
					return ImGuiMouseCursor_ResizeEW;
				case UiRectResizeHandle::Top:
				case UiRectResizeHandle::Bottom:
					return ImGuiMouseCursor_ResizeNS;
				case UiRectResizeHandle::TopLeft:
				case UiRectResizeHandle::BottomRight:
					return ImGuiMouseCursor_ResizeNWSE;
				case UiRectResizeHandle::TopRight:
				case UiRectResizeHandle::BottomLeft:
					return ImGuiMouseCursor_ResizeNESW;
			}
			return ImGuiMouseCursor_Arrow;
		}

		struct AnchorHit
		{
			UiAnchorHandle handle;
			ImVec2 center;
		};

		[[nodiscard]] std::vector<AnchorHit> AnchorHandles(const ui::UIRect& rect, const glm::vec4& parentRect, const CanvasView& view)
		{
			const auto at = [&](float x, float y) { return view.ToScreen({parentRect.x + x * parentRect.z, parentRect.y + y * parentRect.w}); };
			if (rect.anchorMin == rect.anchorMax)
			{
				return {{UiAnchorHandle::Point, at(rect.anchorMin.x, rect.anchorMin.y)}};
			}
			return {{UiAnchorHandle::TopLeft, at(rect.anchorMin.x, rect.anchorMin.y)}, {UiAnchorHandle::TopRight, at(rect.anchorMax.x, rect.anchorMin.y)}, {UiAnchorHandle::BottomLeft, at(rect.anchorMin.x, rect.anchorMax.y)}, {UiAnchorHandle::BottomRight, at(rect.anchorMax.x, rect.anchorMax.y)}};
		}

		// Moves the anchor and leaves the element where it is.
		void MoveAnchor(ui::UIRect& rect, UiAnchorHandle handle, glm::vec2 point, const glm::vec4& parentRect, bool snap)
		{
			const glm::vec4 visual = ui::ResolveRect(parentRect, rect);
			const glm::vec2 parentMin{parentRect.x, parentRect.y};
			const glm::vec2 parentSize = glm::max(glm::vec2{parentRect.z, parentRect.w}, glm::vec2(1.0f));
			glm::vec2 anchor = glm::clamp((point - parentMin) / parentSize, glm::vec2(0.0f), glm::vec2(1.0f));
			if (snap)
			{
				anchor = glm::round(anchor * 2.0f) * 0.5f;
			}
			glm::vec2 lo = rect.anchorMin;
			glm::vec2 hi = rect.anchorMax;
			switch (handle)
			{
				case UiAnchorHandle::Point:
					lo = hi = anchor;
					break;
				case UiAnchorHandle::TopLeft:
					lo = anchor;
					break;
				case UiAnchorHandle::TopRight:
					hi.x = anchor.x;
					lo.y = anchor.y;
					break;
				case UiAnchorHandle::BottomLeft:
					lo.x = anchor.x;
					hi.y = anchor.y;
					break;
				case UiAnchorHandle::BottomRight:
					hi = anchor;
					break;
			}
			rect.anchorMin = glm::min(lo, hi);
			rect.anchorMax = glm::max(lo, hi);
			rect.offsetMin = glm::vec2{visual.x, visual.y} - (parentMin + rect.anchorMin * parentSize);
			rect.offsetMax = glm::vec2{visual.x + visual.z, visual.y + visual.w} - (parentMin + rect.anchorMax * parentSize);
		}

		// The edges and middles of everything the dragged element can line up with, along one axis.
		[[nodiscard]] std::vector<float> SnapTargets(const World& world, Entity active, const std::vector<UiElement>& elements, glm::vec2 extent, const glm::vec4& parentRect, int axis)
		{
			std::vector<float> targets;
			const auto add = [&](const glm::vec4& rect)
			{
				targets.insert(targets.end(), {rect[axis], rect[axis] + rect[axis + 2] * 0.5f, rect[axis] + rect[axis + 2]});
			};
			add({0.0f, 0.0f, extent.x, extent.y});
			add(parentRect);
			for (const UiElement& element: elements)
			{
				if (!element.hidden && !IsInSubtree(world, element.entity, active))
				{
					add(element.rect);
				}
			}
			return targets;
		}

		// How far to shift so one of `edges` meets a target, or the first lands on the 8 px grid.
		[[nodiscard]] float SnapShift(std::initializer_list<float> edges, const std::vector<float>& targets, float threshold, int axis, Guides& guides)
		{
			float best = threshold;
			float shift = 0.0f;
			float position = 0.0f;
			bool found = false;
			for (const float edge: edges)
			{
				for (const float target: targets)
				{
					if (const float distance = std::abs(target - edge); distance <= best)
					{
						best = distance;
						shift = target - edge;
						position = target;
						found = true;
					}
				}
			}
			if (found)
			{
				guides.lines.push_back({axis == 0, position});
				return shift;
			}
			const float first = *edges.begin();
			return std::round(first / kSnapStep) * kSnapStep - first;
		}

		void ResizeTo(ui::UIRect& rect, const UiRectLayout& start, UiRectResizeHandle handle, glm::vec2 delta, const glm::vec4& parentRect)
		{
			start.ApplyTo(rect);
			const glm::vec2 span = (start.anchorMax - start.anchorMin) * glm::vec2{parentRect.z, parentRect.w};
			const std::array lowMoves{MovesLeft(handle), MovesTop(handle)};
			const std::array highMoves{MovesRight(handle), MovesBottom(handle)};
			for (int axis = 0; axis < 2; ++axis)
			{
				// Never thinner than a pixel, so a handle cannot be dragged through the far side.
				if (lowMoves[axis])
				{
					rect.offsetMin[axis] = std::min(start.offsetMin[axis] + delta[axis], start.offsetMax[axis] + span[axis] - 1.0f);
				}
				if (highMoves[axis])
				{
					rect.offsetMax[axis] = std::max(start.offsetMax[axis] + delta[axis], start.offsetMin[axis] - span[axis] + 1.0f);
				}
			}
		}

		// The clear space on each side of the dragged element, up to its neighbour or its parent's edge.
		void MeasureGaps(const World& world, const glm::vec4& rect, Entity active, const std::vector<UiElement>& elements, const glm::vec4& bounds, Guides& guides)
		{
			for (int axis = 0; axis < 2; ++axis)
			{
				const int other = 1 - axis;
				const float low = rect[axis];
				const float high = rect[axis] + rect[axis + 2];
				float before = bounds[axis];
				float after = bounds[axis] + bounds[axis + 2];
				for (const UiElement& element: elements)
				{
					const glm::vec4& o = element.rect;
					const bool beside = std::max(rect[other], o[other]) <= std::min(rect[other] + rect[other + 2], o[other] + o[other + 2]);
					if (element.hidden || !beside || IsInSubtree(world, element.entity, active))
					{
						continue;
					}
					if (const float end = o[axis] + o[axis + 2]; end <= low)
					{
						before = std::max(before, end);
					}
					if (o[axis] >= high)
					{
						after = std::min(after, o[axis]);
					}
				}
				const float cross = rect[other] + rect[other + 2] * 0.5f;
				if (low - before >= 1.0f)
				{
					guides.gaps.push_back({axis == 0, before, low, cross});
				}
				if (after - high >= 1.0f)
				{
					guides.gaps.push_back({axis == 0, high, after, cross});
				}
			}
		}

		void DrawPlate(ImDrawList* drawList, ImVec2 min, const char* text, const ImVec4& back, const ImVec4& color)
		{
			const ImVec2 max = Add(min, Add(ImGui::CalcTextSize(text), ImVec2{10.0f, 4.0f}));
			drawList->AddRectFilled(min, max, chrome::U32(back), 3.0f);
			drawList->AddText(Add(min, ImVec2{5.0f, 2.0f}), chrome::U32(color), text);
		}

		void DrawGuides(ImDrawList* drawList, const Guides& guides, const CanvasView& view, glm::vec2 extent)
		{
			const ImU32 lineColor = ToU32(glm::vec4(glm::vec3(colors::Info), 0.8f));
			for (const Guides::Line& line: guides.lines)
			{
				drawList->AddLine(view.ToScreen(line.vertical ? glm::vec2{line.position, 0.0f} : glm::vec2{0.0f, line.position}), view.ToScreen(line.vertical ? glm::vec2{line.position, extent.y} : glm::vec2{extent.x, line.position}), lineColor, 1.5f);
			}
			const ImU32 gapColor = chrome::U32(chrome::WithAlpha(chrome::kText, 0.74f));
			for (const Guides::Gap& gap: guides.gaps)
			{
				const ImVec2 a = view.ToScreen(gap.horizontal ? glm::vec2{gap.from, gap.cross} : glm::vec2{gap.cross, gap.from});
				const ImVec2 b = view.ToScreen(gap.horizontal ? glm::vec2{gap.to, gap.cross} : glm::vec2{gap.cross, gap.to});
				if (std::max(b.x - a.x, b.y - a.y) < 6.0f)
				{
					continue;
				}
				const ImVec2 cap = gap.horizontal ? ImVec2{0.0f, 4.0f} : ImVec2{4.0f, 0.0f};
				drawList->AddLine(a, b, gapColor);
				drawList->AddLine(Sub(a, cap), Add(a, cap), gapColor);
				drawList->AddLine(Sub(b, cap), Add(b, cap), gapColor);
				const std::string label = std::format("{:.0f} px", gap.to - gap.from);
				const ImVec2 size = ImGui::CalcTextSize(label.c_str());
				DrawPlate(drawList, {(a.x + b.x - size.x) * 0.5f - 5.0f, (a.y + b.y - size.y) * 0.5f - 2.0f}, label.c_str(), chrome::WithAlpha(chrome::kBg, 0.86f), chrome::kText);
			}
		}

		void DrawGrid(ImDrawList* drawList, const CanvasView& view, glm::vec2 extent)
		{
			if (kGridStep * view.unit < 8.0f)
			{
				return;
			}
			const ImU32 color = chrome::U32(chrome::WithAlpha(chrome::kText, 0.09f));
			for (float x = kGridStep; x < extent.x; x += kGridStep)
			{
				drawList->AddLine(view.ToScreen({x, 0.0f}), view.ToScreen({x, extent.y}), color);
			}
			for (float y = kGridStep; y < extent.y; y += kGridStep)
			{
				drawList->AddLine(view.ToScreen({0.0f, y}), view.ToScreen({extent.x, y}), color);
			}
		}

		void DrawAddRows(app::LayerContext& context)
		{
			for (const AddItem& item: AddItems())
			{
				if (item.group == AddGroup::Ui && viewportui::MenuRow(item.icon, item.label.c_str()))
				{
					AddToScene(context, item);
				}
			}
		}

		[[nodiscard]] glm::uvec2 ReferenceResolution(const ui::UICanvas& canvas)
		{
			const glm::vec2 size = canvas.referenceResolution;
			if (!(size.x >= 1.0f && size.y >= 1.0f))
			{
				return {1920u, 1080u};
			}
			return glm::uvec2(glm::clamp(size, glm::vec2(16.0f), glm::vec2(8192.0f)));
		}

		[[nodiscard]] const Camera* GameCamera(app::LayerContext& context)
		{
			auto* cameras = context.TryGet<CameraManager>();
			if (cameras == nullptr)
			{
				return nullptr;
			}
			if (const auto* system = context.TryGet<CameraSystem>())
			{
				if (const Camera* game = cameras->TryGet(system->GetMainCameraBacking()))
				{
					return game;
				}
			}
			return cameras->TryGetMainCamera();
		}
	} // namespace

	void UiCanvasPanel::OnDetach(app::LayerContext& context)
	{
		SetPicture(context, nullptr);
		context.Get<aether::RenderingSubsystem>().GetUiCanvasView().SetRequest({});
	}

	void UiCanvasPanel::OnRenderTargetsInvalidated(app::LayerContext& context)
	{
		SetPicture(context, nullptr);
	}

	void UiCanvasPanel::OnUpdate(app::LayerContext& context)
	{
		// Asked for again by the window while it is on screen, so a hidden one costs nothing.
		context.Get<aether::RenderingSubsystem>().GetUiCanvasView().SetRequest({});
	}

	void UiCanvasPanel::SetPicture(app::LayerContext& context, gpu::ImageView view)
	{
		auto* imgui = context.TryGet<aether::ImguiSubsystem>();
		if (view == m_pictureView || imgui == nullptr)
		{
			return;
		}
		if (m_picture != ImTextureID_Invalid)
		{
			imgui->UnregisterTexture(m_picture);
		}
		m_picture = view != nullptr ? imgui->RegisterTexture(view, gpu::ImageLayout::ShaderReadOnly) : ImTextureID_Invalid;
		m_pictureView = m_picture != ImTextureID_Invalid ? view : nullptr;
	}

	ImTextureID UiCanvasPanel::Picture(app::LayerContext& context, glm::uvec2 resolution)
	{
		// Each new size rebuilds the render targets, so a field being dragged waits for its release.
		if (m_pictureResolution.x == 0 || !ImGui::IsMouseDown(ImGuiMouseButton_Left))
		{
			m_pictureResolution = resolution;
		}
		const Camera* camera = GameCamera(context);
		if (camera == nullptr)
		{
			return ImTextureID_Invalid;
		}
		CameraPreviewService& service = context.Get<aether::RenderingSubsystem>().GetUiCanvasView();
		service.SetRequest({.enabled = true,
		        .view = camera->GetViewMatrix(),
		        .proj = camera->GetProjectionMatrix(static_cast<float>(m_pictureResolution.x) / static_cast<float>(m_pictureResolution.y)),
		        .cameraPos = camera->GetPosition(),
		        .nearPlane = camera->GetNearPlane(),
		        .extent = {m_pictureResolution.x, m_pictureResolution.y},
		        .disabledUi = m_showHidden});
		SetPicture(context, service.GetColorView());
		return m_picture;
	}

	void UiCanvasPanel::DrawToolbar(app::LayerContext& context, Entity canvas)
	{
		const bool add = chrome::OutlineButton(ICON_FA_PLUS "  Add Element");
		const bool open = viewportui::BeginMenu("##add-element", add);
		if (open)
		{
			DrawAddRows(context);
		}
		viewportui::EndMenu(open);

		const auto* component = IsAlive(context.Get<World>(), canvas) ? context.Get<World>().TryGet<ui::UICanvas>(canvas) : nullptr;
		if (component == nullptr)
		{
			return;
		}

		const float font = ImGui::GetFontSize();
		chrome::SameLineOrWrap(font * 11.0f, 14.0f);
		int zoom = m_fit ? 0 : (m_zoom == 1.0f ? 1 : (m_zoom == 2.0f ? 2 : -1));
		if (viewportui::Segments("##zoom", {"Fit", "100%", "200%"}, zoom))
		{
			m_fit = zoom == 0;
			m_zoom = static_cast<float>(std::max(zoom, 1));
			m_pan = {0.0f, 0.0f};
		}

		const glm::uvec2 reference = ReferenceResolution(*component);
		const glm::uvec2 current = m_resolution.x == 0 ? reference : m_resolution;
		const auto name = [](glm::uvec2 size) { return std::format("{} x {}", size.x, size.y); };
		chrome::SameLineOrWrap(font * 9.0f);
		ImGui::SetNextItemWidth(font * 9.0f);
		if (ImGui::BeginCombo("##resolution", name(current).c_str()))
		{
			if (ImGui::Selectable(std::format("{}  (canvas size)", name(reference)).c_str(), m_resolution.x == 0))
			{
				m_resolution = {0u, 0u};
			}
			for (const glm::uvec2 size: {glm::uvec2{1280u, 720u}, {1920u, 1080u}, {2560u, 1440u}, {3840u, 2160u}, {2560u, 1080u}, {1280u, 800u}, {1080u, 1920u}})
			{
				if (size != reference && ImGui::Selectable(name(size).c_str(), size == m_resolution))
				{
					m_resolution = size;
				}
			}
			ImGui::EndCombo();
		}
		ImGui::SetItemTooltip("The screen size to try the layout at. The canvas is not changed.");

		const auto toggle = [](const char* id, const char* icon, const char* label, bool& on)
		{
			if (viewportui::BarButton(id, icon, label, {.icon = on ? chrome::kAccentHi : chrome::kMuted, .text = on ? chrome::kAccentHi : chrome::kMuted, .caret = false}))
			{
				on = !on;
			}
		};
		chrome::SameLineOrWrap(font * 6.0f);
		toggle("##snap", ICON_FA_MAGNET, "Snap 8 px", m_snap);
		ImGui::SetItemTooltip("Lines up with other elements and the 8 px grid. Hold Shift for the opposite.");

		const char* hidden = m_showHidden ? "Hidden elements: on" : "Hidden elements: off";
		const float hiddenWidth = ImGui::CalcTextSize(hidden).x + ImGui::CalcTextSize(ICON_FA_EYE).x + 19.0f;
		chrome::SameLineOrWrap(hiddenWidth);
		ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - hiddenWidth));
		toggle("##hidden", m_showHidden ? ICON_FA_EYE : ICON_FA_EYE_SLASH, hidden, m_showHidden);
		ImGui::SetItemTooltip("Draw disabled elements too, such as a dialog the game opens later.");
	}

	void UiCanvasPanel::DrawElementMenu(app::LayerContext& context)
	{
		World& world = context.Get<World>();
		auto& selection = context.Get<SceneSelection>();
		auto* undo = context.TryGet<UndoStack>();
		const Entity entity = selection.Primary();
		if (!IsAlive(world, entity))
		{
			return;
		}
		if (viewportui::MenuRow(ICON_FA_EXPAND, "Zoom to this", {.enabled = !world.Has<ui::UICanvas>(entity), .shortcut = shortcuts::kCanvasFrame.display}))
		{
			m_frameSelection = true;
		}
		const bool disabled = world.Has<DisabledComponent>(entity);
		if (viewportui::MenuRow(disabled ? ICON_FA_EYE : ICON_FA_EYE_SLASH, disabled ? "Show" : "Hide"))
		{
			if (undo != nullptr)
			{
				undo->Record(std::make_unique<SetEnabledCommand>(entity.id, disabled));
			}
			if (disabled)
			{
				world.Remove<DisabledComponent>(entity);
			}
			else
			{
				world.EmplaceOrReplace<DisabledComponent>(entity);
			}
		}
		viewportui::MenuDivider();
		viewportui::MenuCaption("Add inside");
		DrawAddRows(context);
		viewportui::MenuDivider();
		if (viewportui::MenuRow(ICON_FA_TRASH, "Delete", {.shortcut = "Del", .danger = true}))
		{
			std::vector<Entity> doomed;
			for (const Entity selected: selection.All())
			{
				if (IsAlive(world, selected) && !HasSelectedAncestor(world, selected, selection))
				{
					doomed.push_back(selected);
				}
			}
			if (undo != nullptr)
			{
				if (auto command = SubtreeLifetimeCommand::Capture(world, context.services, doomed, /*createdByThisEdit=*/false, "Delete UI element"))
				{
					const std::size_t count = command->EntityCount();
					undo->Record(std::move(command));
					NotifyDeleted(context, count);
				}
			}
			selection.Clear();
			for (const Entity gone: doomed)
			{
				ecs::DestroyHierarchy(world, gone);
			}
		}
	}

	void UiCanvasPanel::DrawElementRows(app::LayerContext& context, Entity entity, int depth, bool hidden)
	{
		World& world = context.Get<World>();
		if (!IsAlive(world, entity))
		{
			return;
		}
		auto& selection = context.Get<SceneSelection>();
		hidden = hidden || world.Has<DisabledComponent>(entity);
		// Taken now: the row's menu can add to or delete what is being walked.
		const std::vector<Entity> children = ChildrenOf(world, entity);
		const bool isElement = world.Has<ui::UIRect>(entity) || world.Has<ui::UICanvas>(entity);
		if (isElement)
		{
			const float font = ImGui::GetFontSize();
			const ImVec2 pos = ImGui::GetCursorScreenPos();
			const ImVec2 size(std::max(ImGui::GetContentRegionAvail().x, 1.0f), font + 6.0f);
			const std::string name = EntityDisplayName(world, entity);
			ImGui::PushID(static_cast<int>(entity.id));
			if (ImGui::InvisibleButton(name.c_str(), size))
			{
				if (ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift)
				{
					selection.ToggleSelection(entity);
				}
				else
				{
					selection.Select(entity);
				}
				m_listScrolledTo = selection.Primary();
			}
			const bool hovered = ImGui::IsItemHovered();
			if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && !selection.Contains(entity))
			{
				selection.Select(entity);
				m_listScrolledTo = entity;
			}
			if (selection.Primary() == entity && m_listScrolledTo != entity)
			{
				m_listScrolledTo = entity;
				if (!ImGui::IsItemVisible())
				{
					ImGui::SetScrollHereY();
				}
			}
			if (ImGui::IsItemVisible())
			{
				ImDrawList* drawList = ImGui::GetWindowDrawList();
				const ImVec2 max = Add(pos, size);
				const bool selected = selection.Contains(entity);
				if (selected || hovered)
				{
					drawList->AddRectFilled(pos, max, chrome::U32(selected ? chrome::kSelectionBg : chrome::kHoverBg));
				}
				if (selected)
				{
					drawList->AddRectFilled(pos, {pos.x + 3.0f, max.y}, chrome::U32(chrome::kSelectionBar));
				}
				const float x = pos.x + 9.0f + static_cast<float>(depth) * font * 0.9f;
				const ImVec4 text = hidden ? chrome::kFaint : chrome::kText;
				drawList->AddText({x, pos.y + 3.0f}, chrome::U32(selected ? chrome::kAccentHi : (hidden ? chrome::kFaint : chrome::kMuted)), hidden ? ICON_FA_EYE_SLASH : EntityKindBadge(world, entity).icon);
				drawList->AddText({x + font * 1.5f, pos.y + 3.0f}, chrome::U32(text), (hidden ? name + ", hidden" : name).c_str());
			}
			const bool open = viewportui::BeginContextMenu("##row-menu");
			if (open)
			{
				DrawElementMenu(context);
			}
			viewportui::EndMenu(open);
			ImGui::PopID();
		}
		if (hidden && !m_showHidden)
		{
			return;
		}
		for (const Entity child: children)
		{
			DrawElementRows(context, child, depth + (isElement ? 1 : 0), hidden);
		}
	}

	void UiCanvasPanel::DrawElementList(app::LayerContext& context, std::span<const Entity> canvases)
	{
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
		viewportui::MenuCaption("Elements");
		for (const Entity canvas: canvases)
		{
			DrawElementRows(context, canvas, 0, false);
		}
		ImGui::PopStyleVar();
	}

	void UiCanvasPanel::EndDrag(app::LayerContext& context, bool keep)
	{
		World& world = context.Get<World>();
		std::vector<UiRectCommand::Item> items;
		for (const DragOrigin& origin: m_drag.origins)
		{
			auto* rect = IsAlive(world, origin.entity) ? world.TryGet<ui::UIRect>(origin.entity) : nullptr;
			if (rect == nullptr)
			{
				continue;
			}
			if (!keep)
			{
				origin.layout.ApplyTo(*rect);
			}
			else if (const UiRectLayout now = UiRectLayout::Of(*rect); now != origin.layout)
			{
				items.push_back({origin.entity.id, origin.layout, now});
			}
		}
		if (auto* undo = context.TryGet<UndoStack>(); undo != nullptr && !items.empty())
		{
			undo->Record(std::make_unique<UiRectCommand>(std::move(items)));
		}
		m_drag = {};
	}

	void UiCanvasPanel::DrawSurface(app::LayerContext& context, Entity canvas)
	{
		const ImVec2 areaMin = ImGui::GetCursorScreenPos();
		const ImVec2 area{std::max(ImGui::GetContentRegionAvail().x, 1.0f), std::max(ImGui::GetContentRegionAvail().y, 1.0f)};
		const ImVec2 areaMax = Add(areaMin, area);
		ImGui::InvisibleButton("##ui-canvas-surface", area, ImGuiButtonFlags_MouseButtonMiddle | ImGuiButtonFlags_MouseButtonLeft);
		const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
		const bool menuOpen = viewportui::BeginContextMenu("##surface-menu");
		if (menuOpen)
		{
			if (m_menuOnElement)
			{
				DrawElementMenu(context);
			}
			else
			{
				DrawAddRows(context);
			}
		}
		viewportui::EndMenu(menuOpen);

		World& world = context.Get<World>();
		const auto* component = IsAlive(world, canvas) ? world.TryGet<ui::UICanvas>(canvas) : nullptr;
		if (component == nullptr)
		{
			return;
		}
		auto& selection = context.Get<SceneSelection>();
		const ImGuiIO& io = ImGui::GetIO();
		const ImVec2 mouse = io.MousePos;

		const glm::uvec2 pixels = m_resolution.x == 0 ? ReferenceResolution(*component) : m_resolution;
		const glm::vec2 resolution{pixels};
		const float canvasScale = ui::ResolveCanvasScale(*component, resolution);
		const glm::vec2 extent = resolution / canvasScale;
		const auto viewAt = [&](float zoom, ImVec2 pan) { return CanvasView{{areaMin.x + (area.x - resolution.x * zoom) * 0.5f + pan.x, areaMin.y + (area.y - resolution.y * zoom) * 0.5f + pan.y}, zoom * canvasScale}; };
		if (m_fit)
		{
			constexpr float kMargin = 48.0f;
			m_zoom = std::clamp(std::min((area.x - kMargin) / resolution.x, (area.y - kMargin) / resolution.y), kMinZoom, kMaxZoom);
			m_pan = {0.0f, 0.0f};
		}
		if (hovered && m_drag.kind == DragKind::None)
		{
			if (io.MouseWheel != 0.0f)
			{
				const glm::vec2 under = viewAt(m_zoom, m_pan).ToCanvas(mouse);
				m_fit = false;
				m_zoom = std::clamp(m_zoom * std::pow(1.12f, io.MouseWheel), kMinZoom, kMaxZoom);
				m_pan = Sub(mouse, viewAt(m_zoom, {0.0f, 0.0f}).ToScreen(under));
			}
			if (ImGui::IsMouseDown(ImGuiMouseButton_Middle))
			{
				ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
				if (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f)
				{
					m_fit = false;
					m_pan = Add(m_pan, io.MouseDelta);
				}
			}
		}
		const CanvasView view = viewAt(m_zoom, m_pan);
		const ImVec2 canvasMin = view.ToScreen({0.0f, 0.0f});
		const ImVec2 canvasMax = view.ToScreen(extent);

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->PushClipRect(areaMin, areaMax, true);
		if (const ImTextureID picture = Picture(context, pixels); picture != ImTextureID_Invalid)
		{
			drawList->AddImage(ImTextureRef(picture), canvasMin, canvasMax);
		}
		else
		{
			drawList->AddRectFilled(canvasMin, canvasMax, chrome::U32(chrome::kPanel));
		}
		DrawGrid(drawList, view, extent);
		drawList->AddRect(canvasMin, canvasMax, chrome::U32(chrome::kStroke));

		const glm::vec4 canvasRect{0.0f, 0.0f, extent.x, extent.y};
		std::vector<UiElement> elements;
		CollectElements(world, canvas, canvasRect, false, view, elements);
		const auto find = [&](Entity entity) -> const UiElement*
		{
			const auto it = std::ranges::find(elements, entity, &UiElement::entity);
			return it != elements.end() ? &*it : nullptr;
		};
		const auto pickable = [&](const UiElement& element) { return !element.hidden || m_showHidden; };
		const auto isBackdrop = [&](const UiElement& element) { return element.rect.x <= 0.5f && element.rect.y <= 0.5f && element.rect.x + element.rect.z >= extent.x - 0.5f && element.rect.y + element.rect.w >= extent.y - 0.5f; };

		if (m_drag.kind == DragKind::None)
		{
			m_hovered = {};
			if (hovered)
			{
				// The topmost one, and a full-canvas background only where there is nothing else.
				for (const UiElement& element: elements | std::views::reverse)
				{
					if (!pickable(element) || !Contains(mouse, element.min, element.max))
					{
						continue;
					}
					if (!isBackdrop(element))
					{
						m_hovered = element.entity;
						break;
					}
					if (!m_hovered.IsValid())
					{
						m_hovered = element.entity;
					}
				}
			}
		}

		const Entity primary = selection.Primary();
		const UiElement* selected = find(primary);
		const ui::UIRect* selectedRect = selected != nullptr ? world.TryGet<ui::UIRect>(primary) : nullptr;
		const std::vector<ResizeHit> resizeHandles = selected != nullptr ? ResizeHandles(selected->min, selected->max) : std::vector<ResizeHit>{};
		const std::vector<AnchorHit> anchorHandles = selectedRect != nullptr ? AnchorHandles(*selectedRect, selected->parentRect, view) : std::vector<AnchorHit>{};
		const auto resizeHit = std::ranges::find_if(resizeHandles, [&](const ResizeHit& hit) { return hovered && Near(mouse, hit.center); });
		const auto anchorHit = std::ranges::find_if(anchorHandles,
		        [&](const AnchorHit& hit)
		        {
			        // One in the middle of a small element would leave nothing to move it by.
			        const bool inside = Contains(hit.center, selected->min, selected->max);
			        const bool small = std::min(selected->max.x - selected->min.x, selected->max.y - selected->min.y) < 48.0f;
			        return hovered && Near(mouse, hit.center) && !(inside && small);
		        });

		// Only while this panel has the keyboard: a selected element outlives the panel's focus, and
		// arrowing down the hierarchy would nudge it.
		if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !io.WantTextInput && m_drag.kind == DragKind::None)
		{
			const auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key) ? 1.0f : 0.0f; };
			const glm::vec2 nudge = glm::vec2{pressed(ImGuiKey_RightArrow) - pressed(shortcuts::kCanvasNudge.key), pressed(ImGuiKey_DownArrow) - pressed(ImGuiKey_UpArrow)} * (io.KeyShift ? 10.0f : 1.0f);
			if (selected != nullptr && nudge != glm::vec2(0.0f))
			{
				for (const Entity entity: MovableSelection(world, selection))
				{
					auto* rect = world.TryGet<ui::UIRect>(entity);
					m_drag.origins.push_back({entity, UiRectLayout::Of(*rect)});
					rect->offsetMin += nudge;
					rect->offsetMax += nudge;
				}
				EndDrag(context, /*keep=*/true);
			}
			m_frameSelection |= ImGui::IsKeyPressed(shortcuts::kCanvasFrame.key) && !io.KeyCtrl;
		}
		if (std::exchange(m_frameSelection, false) && selected != nullptr)
		{
			m_fit = false;
			m_zoom = std::clamp(std::min(area.x * 0.8f / std::max(selected->rect.z * canvasScale, 1.0f), area.y * 0.8f / std::max(selected->rect.w * canvasScale, 1.0f)), kMinZoom, kMaxZoom);
			const glm::vec2 center{selected->rect.x + selected->rect.z * 0.5f, selected->rect.y + selected->rect.w * 0.5f};
			m_pan = Sub(Add(areaMin, {area.x * 0.5f, area.y * 0.5f}), viewAt(m_zoom, {0.0f, 0.0f}).ToScreen(center));
		}

		if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && m_drag.kind == DragKind::None)
		{
			m_menuOnElement = m_hovered.IsValid();
			if (m_menuOnElement && !selection.Contains(m_hovered))
			{
				selection.Select(m_hovered);
			}
		}

		if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		{
			m_drag = {.startMouse = view.ToCanvas(mouse)};
			if (resizeHit != resizeHandles.end())
			{
				m_drag.kind = DragKind::Resize;
				m_drag.entity = primary;
				m_drag.resize = resizeHit->handle;
				m_drag.origins.push_back({primary, UiRectLayout::Of(*selectedRect)});
			}
			else if (anchorHit != anchorHandles.end())
			{
				m_drag.kind = DragKind::Anchor;
				m_drag.entity = primary;
				m_drag.anchor = anchorHit->handle;
				m_drag.origins.push_back({primary, UiRectLayout::Of(*selectedRect)});
			}
			else if (const UiElement* under = find(m_hovered); under != nullptr && !isBackdrop(*under))
			{
				if (!selection.Contains(m_hovered))
				{
					if (io.KeyShift || io.KeyCtrl)
					{
						selection.AddToSelection(m_hovered);
					}
					else
					{
						selection.Select(m_hovered);
					}
				}
				m_drag.kind = DragKind::Move;
				const std::vector<Entity> movable = MovableSelection(world, selection);
				const auto grabbed = std::ranges::find_if(movable, [&](Entity entity) { return IsInSubtree(world, m_hovered, entity); });
				m_drag.entity = grabbed != movable.end() ? *grabbed : m_hovered;
				m_drag.origins.push_back({m_drag.entity, UiRectLayout::Of(*world.TryGet<ui::UIRect>(m_drag.entity))});
				for (const Entity entity: movable)
				{
					if (entity != m_drag.entity)
					{
						m_drag.origins.push_back({entity, UiRectLayout::Of(*world.TryGet<ui::UIRect>(entity))});
					}
				}
			}
			else
			{
				m_drag.kind = DragKind::Marquee;
				m_marqueeStart = mouse;
				m_backdrop = m_hovered;
			}
		}

		Guides guides;
		// A click that only selects must not move anything, least of all onto the grid.
		const bool moved = ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left);
		auto* dragged = IsAlive(world, m_drag.entity) ? world.TryGet<ui::UIRect>(m_drag.entity) : nullptr;
		const UiElement* draggedElement = find(m_drag.entity);
		if (m_drag.kind == DragKind::Marquee)
		{
			const ImVec2 lo{std::min(m_marqueeStart.x, mouse.x), std::min(m_marqueeStart.y, mouse.y)};
			const ImVec2 hi{std::max(m_marqueeStart.x, mouse.x), std::max(m_marqueeStart.y, mouse.y)};
			if (moved)
			{
				drawList->AddRectFilled(lo, hi, chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.12f)));
				drawList->AddRect(lo, hi, chrome::U32(chrome::kAccent));
			}
			if (ImGui::IsKeyPressed(ImGuiKey_Escape))
			{
				m_drag = {};
			}
			else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
			{
				const bool box = std::max(hi.x - lo.x, hi.y - lo.y) > io.MouseDragThreshold;
				if (!io.KeyShift && !io.KeyCtrl)
				{
					selection.Clear();
				}
				if (box)
				{
					for (const UiElement& element: elements)
					{
						if (pickable(element) && !isBackdrop(element) && element.min.x < hi.x && element.max.x > lo.x && element.min.y < hi.y && element.max.y > lo.y)
						{
							selection.AddToSelection(element.entity);
						}
					}
				}
				else if (IsAlive(world, m_backdrop))
				{
					selection.AddToSelection(m_backdrop);
				}
				m_drag = {};
			}
		}
		else if (m_drag.kind != DragKind::None)
		{
			if (dragged == nullptr || draggedElement == nullptr || ImGui::IsKeyPressed(ImGuiKey_Escape))
			{
				EndDrag(context, /*keep=*/false);
			}
			else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
			{
				EndDrag(context, /*keep=*/true);
			}
			else if (moved)
			{
				const glm::vec4 parentRect = draggedElement->parentRect;
				const glm::vec2 point = view.ToCanvas(mouse);
				const glm::vec2 delta = point - m_drag.startMouse;
				const bool snap = m_snap != io.KeyShift;
				const float threshold = kSnapScreenDistance / view.unit;
				const UiRectLayout& start = m_drag.origins.front().layout;
				std::string note;
				if (m_drag.kind == DragKind::Anchor)
				{
					start.ApplyTo(*dragged);
					MoveAnchor(*dragged, m_drag.anchor, point, parentRect, snap);
					note = std::format("Anchor {:.2f}, {:.2f} to {:.2f}, {:.2f}", dragged->anchorMin.x, dragged->anchorMin.y, dragged->anchorMax.x, dragged->anchorMax.y);
				}
				else if (m_drag.kind == DragKind::Move)
				{
					glm::vec2 shift = delta;
					if (snap)
					{
						dragged->offsetMin = start.offsetMin + delta;
						dragged->offsetMax = start.offsetMax + delta;
						const glm::vec4 rect = ui::ResolveRect(parentRect, *dragged);
						for (int axis = 0; axis < 2; ++axis)
						{
							shift[axis] += SnapShift({rect[axis], rect[axis] + rect[axis + 2] * 0.5f, rect[axis] + rect[axis + 2]}, SnapTargets(world, m_drag.entity, elements, extent, parentRect, axis), threshold, axis, guides);
						}
					}
					for (const DragOrigin& origin: m_drag.origins)
					{
						if (auto* rect = IsAlive(world, origin.entity) ? world.TryGet<ui::UIRect>(origin.entity) : nullptr)
						{
							rect->offsetMin = origin.layout.offsetMin + shift;
							rect->offsetMax = origin.layout.offsetMax + shift;
						}
					}
					const glm::vec4 rect = ui::ResolveRect(parentRect, *dragged);
					MeasureGaps(world, rect, m_drag.entity, elements, parentRect, guides);
					note = std::format("{:.0f}, {:.0f}", rect.x, rect.y);
				}
				else
				{
					ResizeTo(*dragged, start, m_drag.resize, delta, parentRect);
					if (snap)
					{
						const glm::vec4 rect = ui::ResolveRect(parentRect, *dragged);
						glm::vec2 snapped = delta;
						const std::array low{MovesLeft(m_drag.resize), MovesTop(m_drag.resize)};
						const std::array high{MovesRight(m_drag.resize), MovesBottom(m_drag.resize)};
						for (int axis = 0; axis < 2; ++axis)
						{
							if (low[axis] || high[axis])
							{
								snapped[axis] += SnapShift({low[axis] ? rect[axis] : rect[axis] + rect[axis + 2]}, SnapTargets(world, m_drag.entity, elements, extent, parentRect, axis), threshold, axis, guides);
							}
						}
						ResizeTo(*dragged, start, m_drag.resize, snapped, parentRect);
					}
					const glm::vec4 rect = ui::ResolveRect(parentRect, *dragged);
					MeasureGaps(world, rect, m_drag.entity, elements, parentRect, guides);
					note = std::format("{:.0f} x {:.0f}", rect.z, rect.w);
				}
				DrawGuides(drawList, guides, view, extent);
				DrawPlate(drawList, Add(mouse, ImVec2{15.0f, 15.0f}), note.c_str(), chrome::WithAlpha(chrome::kBg, 0.9f), chrome::kText);
			}
		}

		// Drawn from the layout as it is now, so the outline never trails the pointer.
		elements.clear();
		CollectElements(world, canvas, canvasRect, false, view, elements);
		for (const UiElement& element: elements)
		{
			const bool isSelected = selection.Contains(element.entity);
			if (isSelected)
			{
				drawList->AddRect(element.min, element.max, chrome::U32(chrome::kAccent), 0.0f, 0, 2.0f);
			}
			else if (element.entity == m_hovered && m_drag.kind == DragKind::None && !isBackdrop(element))
			{
				drawList->AddRect(element.min, element.max, chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.6f)));
			}
		}
		selected = find(selection.Primary());
		const auto* shownRect = selected != nullptr ? world.TryGet<ui::UIRect>(selected->entity) : nullptr;
		if (shownRect != nullptr)
		{
			const ImU32 anchorColor = ToU32(colors::Info);
			const bool anchorActive = m_drag.kind == DragKind::Anchor || anchorHit != anchorHandles.end();
			for (const AnchorHit& hit: AnchorHandles(*shownRect, selected->parentRect, view))
			{
				if (anchorActive)
				{
					drawList->AddLine(hit.center, {(selected->min.x + selected->max.x) * 0.5f, (selected->min.y + selected->max.y) * 0.5f}, chrome::U32(chrome::WithAlpha(chrome::C(colors::Info), 0.4f)));
				}
				drawList->AddCircleFilled(hit.center, 3.0f, anchorColor);
				drawList->AddCircle(hit.center, 5.0f, anchorColor);
			}
			const ImVec2 half{kHandleSize * 0.5f, kHandleSize * 0.5f};
			for (const ResizeHit& hit: ResizeHandles(selected->min, selected->max))
			{
				drawList->AddRectFilled(Sub(hit.center, half), Add(hit.center, half), IM_COL32_WHITE);
				drawList->AddRect(Sub(hit.center, half), Add(hit.center, half), chrome::U32(chrome::kBg));
			}
			// Kept inside the window when the element reaches past its top or left.
			const char* name = EntityDisplayName(world, selected->entity);
			const ImVec2 tag{std::max(selected->min.x, areaMin.x), std::max(selected->min.y - ImGui::GetFontSize() - 10.0f, areaMin.y)};
			DrawPlate(drawList, tag, name, chrome::kAccent, chrome::kOnAccent);
		}

		if (m_drag.kind == DragKind::Resize)
		{
			ImGui::SetMouseCursor(CursorFor(m_drag.resize));
		}
		else if (m_drag.kind == DragKind::Move && moved)
		{
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
		}
		else if (m_drag.kind == DragKind::None && resizeHit != resizeHandles.end())
		{
			ImGui::SetMouseCursor(CursorFor(resizeHit->handle));
		}
		else if (m_drag.kind == DragKind::None && anchorHit != anchorHandles.end())
		{
			ImGui::SetTooltip("Anchor: what the element keeps its distance from when the screen size changes");
		}
		drawList->PopClipRect();
	}

	void UiCanvasPanel::OnImGui(app::LayerContext& context)
	{
		AE_PROFILE_ZONE();

		if (!BeginWindow())
		{
			ImGui::End();
			return;
		}

		World& world = context.Get<World>();
		std::vector<Entity> canvases;
		for (const Entity root: world.Roots())
		{
			CollectCanvases(world, root, canvases);
		}
		if (const Entity owner = ui::FindOwningCanvas(world, context.Get<SceneSelection>().Primary()); owner.IsValid())
		{
			m_canvas = owner;
		}
		else if (!std::ranges::contains(canvases, m_canvas))
		{
			const auto shown = std::ranges::find_if(canvases, [&](Entity canvas) { return !ecs::HasDisabledAncestor(world, canvas); });
			m_canvas = shown != canvases.end() ? *shown : (canvases.empty() ? Entity{} : canvases.front());
		}

		DrawToolbar(context, m_canvas);
		const ImVec2 line = ImGui::GetCursorScreenPos();
		ImGui::GetWindowDrawList()->AddLine(line, {line.x + ImGui::GetContentRegionAvail().x, line.y}, chrome::U32(chrome::kStroke));
		ImGui::Dummy({0.0f, 1.0f});

		if (canvases.empty())
		{
			chrome::EmptyState(ICON_FA_WINDOW_MAXIMIZE, "No UI in this scene", "Add Element creates a canvas and puts the first element on it.");
			ImGui::End();
			return;
		}

		const float font = ImGui::GetFontSize();
		if (ImGui::GetContentRegionAvail().x > font * 32.0f)
		{
			if (ImGui::BeginChild("##elements", {font * 13.0f, 0.0f}, ImGuiChildFlags_ResizeX))
			{
				DrawElementList(context, canvases);
			}
			ImGui::EndChild();
			const float x = ImGui::GetItemRectMax().x;
			ImGui::GetWindowDrawList()->AddLine({x, ImGui::GetItemRectMin().y}, {x, ImGui::GetItemRectMax().y}, chrome::U32(chrome::kStroke));
			ImGui::SameLine(0.0f, 2.0f);
		}
		DrawSurface(context, m_canvas);
		ImGui::End();
	}
} // namespace aether::editor
