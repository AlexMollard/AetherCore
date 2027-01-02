#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include "camera/CameraManager.hpp"
#include "debug/DebugPanel.hpp"
#include "debug/TilePaintingState.hpp"
#include "debug/ViewportLayout.hpp"
#include "editor/BonePosing.hpp"
#include "gpu/GpuTypes.hpp"
#include "rendering/FrameConstants.hpp"
#include "scene/Entity.hpp"

namespace aether
{
	class World;
}

namespace aether::editor
{
	// The scene, in one to four views. Each view has its own camera, draw mode and overlays. One
	// of them shows the main renderer's picture, with every effect and the game UI; the others
	// are RenderingSubsystem's extra scene views.
	class ViewportPanel final : public DebugPanel
	{
	public:
		// Deliberately NOT SaveSettings: that runs every frame, and the camera changes
		// every frame while you fly it, so it would dirty the config continuously and
		// rewrite EditorState.toml - with a log line - on every single frame. The camera
		// only has to survive to the next session, so it is written once on the way out.
		void PersistCamera(TomlConfig& config, app::LayerContext& context) const;

		// Keeps the last project's view for next time and goes to the new project's own.
		void ChangeProject(TomlConfig& config, app::LayerContext& context);

		std::string_view GetName() const override
		{
			return "Viewport";
		}

		// Part of the default layout: the scene itself.
		[[nodiscard]] bool DefaultVisible() const override
		{
			return true;
		}

		void OnAttach(app::LayerContext& context) override;
		void OnDetach(app::LayerContext& context) override;
		void OnUpdate(app::LayerContext& context) override;
		void OnImGui(app::LayerContext& context) override;
		void OnRenderTargetsInvalidated(app::LayerContext& context) override;
		void LoadSettings(TomlConfig& config, app::LayerContext& context) override;
		void SaveSettings(TomlConfig& config, app::LayerContext& context) const override;

		// The rows of the top bar's View menu. They act on the view last clicked.
		void DrawViewMenu(app::LayerContext& context);

		// Moves a view to show the selection: the active one, or another if the game owns its camera.
		void RequestFrameSelection(const World& world);
		[[nodiscard]] bool CanFrameSelection(const World& world) const
		{
			return FramingPane(world) != kNoPane;
		}

		// Whether the game's view fills the panel while it runs.
		[[nodiscard]] bool FillsOnPlay() const
		{
			return m_fillOnPlay;
		}
		void SetFillOnPlay(bool fill)
		{
			m_fillOnPlay = fill;
		}
		// Puts the game's own camera where the view last clicked looks from.
		void StandGameAtView(app::LayerContext& context);
		[[nodiscard]] bool CanStandGameAtView(const World& world) const;

	private:
		[[nodiscard]] int FramingPane(const World& world) const;

		// What a pane draws on top of, or leaves out of, the picture. Saved as numbers, so
		// append only.
		enum ShowFlags : std::uint32_t
		{
			kShowHandles = 1u << 0,
			kShowGrid = 1u << 1,
			kShowCameras = 1u << 2,
			kShowLights = 1u << 3,
			kShowColliders = 1u << 4,
			kShowGameUi = 1u << 5,
			kShowEffects = 1u << 6,
			kShowFog = 1u << 7,
			kShowStats = 1u << 8,
			kShowDebugLines = 1u << 9,
			kShowMousePosition = 1u << 10,
		};

		static constexpr std::uint32_t kEditorShow = kShowHandles | kShowGrid | kShowCameras | kShowLights | kShowEffects | kShowFog | kShowDebugLines;
		static constexpr std::uint32_t kGameShow = kShowGameUi | kShowEffects | kShowFog;

		struct Pane
		{
			PaneView view = PaneView::Editor;
			SceneViewMode mode = SceneViewMode::Lit;
			std::uint32_t show = kEditorShow;
			// For PaneView::SceneCamera. While flying, the free camera steers this entity.
			Entity sceneCamera{};
			bool flying = false;

			CameraHandle freeCamera{};
			CameraHandle flatCamera{};
			glm::vec3 flatCenter{0.0f};
			float flatHeight = 14.0f;

			// The size asked of the extra view. It follows the pane once the mouse lets go,
			// because every change rebuilds the render targets.
			gpu::Extent2D extent{};

			[[nodiscard]] bool Shows(ShowFlags flag) const
			{
				return (show & flag) != 0;
			}
		};

		// An ImGui texture for a renderer image, remade when the image is.
		struct ViewTexture
		{
			std::uint64_t id = 0;
			gpu::ImageView view = nullptr;
		};

		// Something in the scene without a surface of its own, drawn as an icon you can click.
		struct SceneIcon
		{
			Entity entity{};
			glm::vec2 pos{0.0f};
		};

		// Panes and cameras
		[[nodiscard]] static PaneView ViewOf(const Pane& pane, const World& world);
		[[nodiscard]] std::vector<std::size_t> VisiblePanes() const;
		[[nodiscard]] bool IsToolCamera(CameraHandle camera) const;
		[[nodiscard]] CameraHandle GameCamera(app::LayerContext& context) const;
		[[nodiscard]] CameraHandle CameraOf(app::LayerContext& context, const Pane& pane) const;
		void EnsurePaneCameras(app::LayerContext& context, bool scene2D);
		void ApplyDebugToggles(const World& world);
		void ArrangeForPlay();
		void RestoreAfterPlay();
		static void SetPaneView(Pane& pane, PaneView view, Entity sceneCamera = {});
		void StartFlying(app::LayerContext& context, Pane& pane, Entity camera);
		void StopFlying(app::LayerContext& context, Pane& pane);
		void MoveCameraToView(app::LayerContext& context, const Pane& pane, Entity camera);
		void ToggleFill(std::size_t pane);
		void SetFlatView(Pane& source, glm::vec3 center, float height);
		static void PoseFlatCamera(app::LayerContext& context, Pane& pane);

		// Drawing
		void DrawToolbar(app::LayerContext& context);
		void DrawLayoutMenu();
		void DrawDividers(const ViewRect& area);
		void DrawPane(app::LayerContext& context, std::size_t index, const ViewRect& rect, bool alone);
		void DrawPaneHeader(app::LayerContext& context, std::size_t index, const ViewRect& rect, bool alone);
		void DrawCameraMenu(app::LayerContext& context, Pane& pane);
		static void DrawModeMenu(Pane& pane);
		void DrawShowMenu(app::LayerContext& context, Pane& pane, bool isMain);
		static void ShowRow(Pane& pane, const char* icon, const char* label, ShowFlags bit, const char* unavailable = nullptr);
		void DrawDiagnosticRows(app::LayerContext& context, Pane& pane);
		void DrawGameSizeMenu();
		void DrawPaneNotes(app::LayerContext& context, std::size_t index, const ViewRect& rect, const ViewRect& picture, gpu::Extent2D extent);
		void DrawOrientation(const ViewRect& rect, std::size_t index);
		void DrawCameraThumbnail(app::LayerContext& context, const ViewRect& rect);
		[[nodiscard]] std::uint64_t TextureFor(app::LayerContext& context, std::size_t slot, gpu::ImageView view);
		void ReleaseTextures(app::LayerContext& context);
		static void DisableExtraViews(app::LayerContext& context);

		// Everything below draws into, or reads the mouse over, the pane being drawn: m_viewCamera
		// is its camera, and the image rectangle and aspect are its picture's.

		// Click-to-select. Must be called while the pane's InvisibleButton is current.
		void HandleViewportPicking(app::LayerContext& context, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect);
		// Returns whether a gizmo was submitted so callers do not use stale ImGuizmo state.
		bool DrawTransformGizmo(app::LayerContext& context, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect);
		// The bones a recording timeline offers. Sets which one the mouse is on.
		void DrawBones(const BonePosing& posing, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect, bool hovered);
		// Record a just-released gizmo drag as one TransformCommand. No-op when nothing moved.
		void FinishGizmoDrag(app::LayerContext& context);
		void DrawFlatGrid(glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect) const;
		void NavigateFlat(Pane& pane, bool flat, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect);
		void NavigateFree(std::size_t index);
		void FrameSelection(app::LayerContext& context, Pane& pane, bool flat);
		void AcceptTextureDrop(app::LayerContext& context, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect);
		void DrawCameraGizmos(app::LayerContext& context, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect);
		void DrawLightIcons(app::LayerContext& context, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect);
		void DrawSpriteOutlines(app::LayerContext& context, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect);

		// The two below live in ViewportTools2D.cpp.

		// Interactive Collider 2D editing for the selected entity in 2D edit mode:
		// box/circle/capsule size handles, offset handle, and polygon point
		// drag/insert (ctrl+click edge)/remove (right-click point).
		void DrawCollider2DHandles(app::LayerContext& context, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect);
		// Tile painting for the selected Tile Map entity (tool state lives in the
		// TilePaintingState service; strokes record chunk-local diffs for undo).
		void HandleTilePainting(app::LayerContext& context, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect);

		ViewportLayout m_layout = ViewportLayout::SideBySide;
		glm::vec2 m_split{0.5f};
		std::array<Pane, kMaxViewportPanes> m_panes{
		        Pane{},
		        Pane{.view = PaneView::Game, .show = kGameShow},
		        Pane{.view = PaneView::Top},
		        Pane{.view = PaneView::Front},
		};
		std::size_t m_activePane = 0;
		int m_fillPane = kNoPane;
		// The pane the View menu asked to frame the selection in.
		int m_framePane = kNoPane;
		// The pane showing the main renderer's picture this frame.
		int m_mainPane = kNoPane;
		bool m_linkFlatViews = true;

		GameSize m_gameSize = GameSize::Fill;
		glm::ivec2 m_customGameSize{1280, 720};
		bool m_wholePixels = false;
		bool m_fillOnPlay = false;
		float m_gameAspect = 16.0f / 9.0f;

		bool m_wasPlaying = false;
		// The arrangement Play changed, to put back on Stop.
		int m_fillBeforePlay = kNoPane;
		std::size_t m_activeBeforePlay = 0;
		int m_borrowedPane = kNoPane;
		Pane m_borrowedState;

		// The camera the engine or a script made main, before this panel put an editor one there.
		std::uint32_t m_gameCameraId = 0;
		std::uint32_t m_appliedMainId = 0;
		gpu::Extent2D m_appliedMainExtent{};

		bool m_debugRenderingSeen = true;
		bool m_debugRenderingForColliders = false;

		// 0 is the main renderer's picture; the rest follow RenderingSubsystem::GetSceneViews().
		std::array<ViewTexture, 6> m_textures{};

		Camera* m_viewCamera = nullptr;
		std::vector<SceneIcon> m_sceneIcons;
		std::string m_hoveredBone;
		bool m_mouseOverGame = false;
		bool m_showMore = false;
		float m_cameraSpeed = 4.0f;

		// Turning to an axis picked on the orientation ball.
		int m_turningPane = kNoPane;
		glm::vec2 m_turnTarget{0.0f};

		// The flown camera before the flight, and the view it was flown from.
		glm::mat4 m_flightStart{1.0f};
		glm::vec3 m_viewBeforeFlight{0.0f};
		glm::vec2 m_lookBeforeFlight{0.0f};

		int m_gizmoOp = 0;
		bool m_gizmoLocal = false;
		std::array<bool, 3> m_snapOn{true, true, false}; // move, rotate, scale
		std::array<float, 3> m_snapStep{0.5f, 15.0f, 0.1f};
		float m_rightControlsWidth = 0.0f;

		// Gizmo drag -> exactly one TransformCommand per drag. While the gizmo is
		// idle the affected entities' world matrices are re-snapshotted every frame,
		// so the frame a drag starts already holds its pre-drag state; the command is
		// recorded when the drag releases (a multi-frame drag stays one undo step).
		struct GizmoDragEntry
		{
			std::uint32_t id = 0;
			glm::mat4 before{1.0f};
		};

		bool m_gizmoDragging = false;
		std::vector<GizmoDragEntry> m_gizmoDragBefore;

		// Collider 2D handle interaction (edit mode). Capture suppresses viewport
		// picking while a handle is hovered or dragged.
		int m_collider2DActiveHandle = -1;
		bool m_collider2DMouseCapture = false;
		// Set once a gesture has snapshotted the collider; m_collider2DBefore then holds
		// the pre-edit fields so the whole gesture records as one SetComponentCommand.
		bool m_collider2DUndoPushed = false;
		nlohmann::json m_collider2DBefore;
		bool m_collider2DBeforeReflected = false;

		// Tile painting gesture state (tool selection lives in TilePaintingState).
		bool m_tilePaintCapture = false;
		bool m_tileStrokeActive = false;
		bool m_tileStrokeErasing = false; // this drag was started with RMB (erase)
		bool m_tileRectDragging = false;
		bool m_tileRectErasing = false; // this rect drag was started with RMB (erase)
		glm::ivec2 m_tileRectAnchor{0};
		std::vector<glm::ivec2> m_tileStrokeCells;
		std::vector<editor::TilePaintEdit> m_tileStrokeEdits;

		// Edit-mode camera carried across sessions. Owned here because this panel is
		// what seeds the editor camera when it first creates one; persisting from
		// anywhere else gets overwritten by that seed on the next project open.
		void LoadCamera(const TomlConfig& config, app::LayerContext& context);

		std::string m_cameraKey; // where this project's view is kept in the editor state
		bool m_reseedCameras = false;
		bool m_hasPersistedCamera = false;
		glm::vec3 m_persistedCamPosition{0.0f};
		float m_persistedCamYaw = 0.0f;
		float m_persistedCamPitch = 0.0f;
	};
} // namespace aether::editor
