#include "ViewportPanel.hpp"
#include "ui/CursorService.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include "utils/TomlConfig.hpp"

#include <glm/glm.hpp>
#include <imgui.h>
#include <imgui_internal.h>

#include <ImGuizmo.h>

#include "AetherCore.hpp"
#include "PlayState.hpp"
#include "camera/CameraManager.hpp"
#include "debug/ComponentDrawers.hpp"
#include "debug/DebugPanel.hpp"
#include "debug/EditorChrome.hpp"
#include "EditorDragDrop.hpp"
#include "Icons.hpp"
#include "debug/EditorShortcuts.hpp"
#include "debug/ViewportWidgets.hpp"
#include "SceneSelection.hpp"
#include "debug/SelectionBounds.hpp"
#include "debug/ScenePicker.hpp"
#include "editor/EditorProjectContext.hpp"
#include "editor/TimelineEditing.hpp"
#include "editor/UndoStack.hpp"
#include "animation/SpriteAnimationSystem.hpp"
#include "assets/AssetDatabase.hpp"
#include "imgui/ImguiSubsystem.hpp"
#include "io/PlatformPaths.hpp"
#include "layers/AppLayer.hpp"
#include "passes/PostProcessStack.hpp"
#include "physics/PhysicsDebugShared.hpp"
#include "physics/PhysicsSystem.hpp"
#include "platform/Input.hpp"
#include "rendering/CameraPreviewService.hpp"
#include "rendering/Renderer.hpp"
#include "rendering/RenderingSubsystem.hpp"
#include "scene/CameraComponents.hpp"
#include "scene/CameraSystem.hpp"
#include "scene/Components.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/LightComponents.hpp"
#include "scene/TransformUtils.hpp"
#include "scene/World.hpp"
#include "utils/Hash.hpp"
#include "utils/Profiler.hpp"
#include "utils/Ray.hpp"
#include "vulkan/Swapchain.hpp"

namespace aether::editor
{
	namespace ui = viewportui;

	namespace
	{
		constexpr float kEditorFov = 60.0f;
		constexpr float kEditorNear = 0.1f;
		constexpr float kEditorFar = 1000.0f;
		// A flat view's camera stands this far back from what it is centred on.
		constexpr float kFlatDistance = 500.0f;
		constexpr float kPaneGap = 4.0f;
		constexpr float kToolbarPad = 3.0f;

		constexpr std::array<float, 7> kCameraSpeeds{1.0f, 2.0f, 4.0f, 8.0f, 15.0f, 30.0f, 60.0f};

		// The first texture slots are the main picture and the camera thumbnail.
		constexpr std::size_t kThumbnailSlot = 1;
		constexpr std::size_t kFirstPaneSlot = 2;

		[[nodiscard]] ImVec2 Im(glm::vec2 v)
		{
			return {v.x, v.y};
		}

		[[nodiscard]] glm::vec2 MousePos()
		{
			const ImVec2 pos = ImGui::GetIO().MousePos;
			return {pos.x, pos.y};
		}

		[[nodiscard]] bool Playing(app::LayerContext& context)
		{
			const auto* playState = context.TryGet<app::PlayState>();
			return playState != nullptr && playState->IsPlaying();
		}

		[[nodiscard]] bool IsAlive(const World& world, Entity entity)
		{
			return entity.IsValid() && world.GetRegistry().valid(World::ToEntt(entity));
		}

		[[nodiscard]] bool IsSceneCamera(const World& world, Entity entity)
		{
			const auto* camera = IsAlive(world, entity) ? world.TryGet<CameraComponent>(entity) : nullptr;
			return camera != nullptr && camera->backingCamera != 0;
		}

		[[nodiscard]] std::string NameOf(const World& world, Entity entity)
		{
			const auto* name = IsAlive(world, entity) ? world.TryGet<NameComponent>(entity) : nullptr;
			return name != nullptr && !name->name.empty() ? name->name : std::string("Camera");
		}

		[[nodiscard]] glm::vec2 YawPitchOf(glm::vec3 forward)
		{
			return {glm::degrees(std::atan2(-forward.x, -forward.z)), glm::degrees(std::asin(glm::clamp(forward.y, -1.0f, 1.0f)))};
		}

		// Where a scene camera has to stand to see what `camera` sees, keeping its own scale.
		// In a 2D scene it only moves in the plane.
		[[nodiscard]] glm::mat4 StandAt(const Camera& camera, const glm::mat4& current, bool scene2D)
		{
			glm::mat4 result = current;
			if (!scene2D)
			{
				const glm::mat4 pose = glm::inverse(camera.GetViewMatrix());
				const glm::vec3 scale = ExtractScale(current);
				for (int axis = 0; axis < 3; ++axis)
				{
					result[axis] = glm::vec4(glm::normalize(glm::vec3(pose[axis])) * scale[axis], 0.0f);
				}
			}
			const glm::vec3 position = camera.GetPosition();
			result[3] = glm::vec4(position.x, position.y, scene2D ? current[3].z : position.z, 1.0f);
			return result;
		}

		// The camera's projection as ImGui and ImGuizmo want it, y up.
		[[nodiscard]] glm::mat4 ScreenProjection(const Camera& camera, float aspect)
		{
			glm::mat4 projection = camera.GetProjectionMatrix(aspect);
			projection[1][1] *= -1.0f;
			return projection;
		}

		[[nodiscard]] bool ProjectPoint(const glm::mat4& viewProj, glm::vec2 imageMin, glm::vec2 imageSize, const glm::vec3& point, ImVec2& out)
		{
			const glm::vec4 clip = viewProj * glm::vec4(point, 1.0f);
			if (clip.w <= 1e-4f)
			{
				return false;
			}
			const glm::vec2 ndc = glm::vec2(clip) / clip.w;
			out = ImVec2(imageMin.x + (ndc.x * 0.5f + 0.5f) * imageSize.x, imageMin.y + (0.5f - ndc.y * 0.5f) * imageSize.y);
			return true;
		}

		[[nodiscard]] const char* ViewName(PaneView view)
		{
			switch (view)
			{
				case PaneView::Game:
					return "Game camera";
				case PaneView::Top:
					return "Top";
				case PaneView::Front:
					return "Front";
				case PaneView::Side:
					return "Side";
				default:
					return "Editor camera";
			}
		}

		[[nodiscard]] const char* ModeName(SceneViewMode mode)
		{
			switch (mode)
			{
				case SceneViewMode::Unlit:
					return "Unlit";
				case SceneViewMode::Wireframe:
					return "Wireframe";
				case SceneViewMode::Depth:
					return "Depth";
				case SceneViewMode::Normals:
					return "Normals";
				case SceneViewMode::AmbientOcclusion:
					return "Ambient occlusion";
				case SceneViewMode::Shadows:
					return "Shadows";
				default:
					return "Lit";
			}
		}

		[[nodiscard]] const char* GameSizeName(GameSize size)
		{
			switch (size)
			{
				case GameSize::Wide16x9:
					return "16:9";
				case GameSize::Tall4x3:
					return "4:3";
				case GameSize::Phone9x16:
					return "9:16 phone";
				case GameSize::Full1080:
					return "1920 x 1080";
				case GameSize::Hd720:
					return "1280 x 720";
				case GameSize::Custom:
					return "Custom size";
				default:
					return "Fill pane";
			}
		}
	} // namespace

	// ── Panes and cameras ────────────────────────────────────────────────────

	PaneView ViewportPanel::ViewOf(const Pane& pane, const World& world)
	{
		if (pane.view == PaneView::SceneCamera && !IsSceneCamera(world, pane.sceneCamera))
		{
			return PaneView::Editor;
		}
		// A 2D scene is flat already.
		if (IsFlat(pane.view) && world.GetSceneKind() == SceneKind::Scene2D)
		{
			return PaneView::Editor;
		}
		return pane.view;
	}

	std::vector<std::size_t> ViewportPanel::VisiblePanes() const
	{
		if (m_fillPane != kNoPane)
		{
			return {static_cast<std::size_t>(m_fillPane)};
		}
		std::vector<std::size_t> panes(PaneCount(m_layout));
		for (std::size_t i = 0; i < panes.size(); ++i)
		{
			panes[i] = i;
		}
		return panes;
	}

	bool ViewportPanel::IsToolCamera(CameraHandle camera) const
	{
		return camera.IsValid() && std::ranges::any_of(m_panes, [camera](const Pane& pane) { return pane.freeCamera.id == camera.id || pane.flatCamera.id == camera.id; });
	}

	CameraHandle ViewportPanel::GameCamera(app::LayerContext& context) const
	{
		const auto& cameras = context.Get<CameraManager>();
		if (Playing(context))
		{
			if (const CameraHandle main = cameras.GetMainCamera(); main.IsValid() && !IsToolCamera(main))
			{
				return main;
			}
		}
		if (const auto* cameraSystem = context.TryGet<CameraSystem>())
		{
			if (const CameraHandle backing = cameraSystem->GetMainCameraBacking(); cameras.TryGet(backing) != nullptr)
			{
				return backing;
			}
		}
		const CameraHandle remembered{m_gameCameraId};
		return cameras.TryGet(remembered) != nullptr ? remembered : CameraHandle{};
	}

	CameraHandle ViewportPanel::CameraOf(app::LayerContext& context, const Pane& pane) const
	{
		const World& world = context.Get<World>();
		const PaneView view = ViewOf(pane, world);
		if (view == PaneView::Game)
		{
			const CameraHandle game = GameCamera(context);
			return game.IsValid() ? game : m_panes[0].freeCamera;
		}
		if (view == PaneView::SceneCamera)
		{
			return CameraHandle{world.TryGet<CameraComponent>(pane.sceneCamera)->backingCamera};
		}
		return IsFlat(view) ? pane.flatCamera : pane.freeCamera;
	}

	void ViewportPanel::PoseFlatCamera(app::LayerContext& context, Pane& pane)
	{
		if (Camera* camera = context.Get<CameraManager>().TryGet(pane.flatCamera))
		{
			const glm::vec2 look = FlatYawPitch(pane.view);
			camera->SetYawPitch(look.x, look.y);
			camera->SetPosition(pane.flatCenter - camera->GetForward() * kFlatDistance);
			camera->SetOrthographic(pane.flatHeight, kEditorNear, kFlatDistance * 4.0f);
		}
	}

	void ViewportPanel::SetFlatView(Pane& source, glm::vec3 center, float height)
	{
		source.flatCenter = center;
		source.flatHeight = height;
		if (m_linkFlatViews)
		{
			for (Pane& pane: m_panes)
			{
				pane.flatCenter = center;
				pane.flatHeight = height;
			}
		}
	}

	void ViewportPanel::EnsurePaneCameras(app::LayerContext& context, bool scene2D)
	{
		auto& cameras = context.Get<CameraManager>();
		const CameraProjection wanted = scene2D ? CameraProjection::Orthographic : CameraProjection::Perspective;
		for (std::size_t i = 0; i < m_panes.size(); ++i)
		{
			Pane& pane = m_panes[i];
			const bool missing = cameras.TryGet(pane.freeCamera) == nullptr;
			const bool created = missing || m_reseedCameras;
			if (missing)
			{
				CameraDesc desc;
				desc.mode = CameraMode::Manual;
				desc.projection = wanted;
				pane.freeCamera = cameras.Create(desc);
			}
			Camera& camera = *cameras.TryGet(pane.freeCamera);
			if (!created && camera.GetProjection() == wanted)
			{
				continue;
			}
			// New, or the scene turned from 2D to 3D or back under it.
			if (scene2D)
			{
				camera.SetOrthographic(10.0f, kEditorNear, kEditorFar);
			}
			else
			{
				camera.SetPerspective(kEditorFov, kEditorNear, kEditorFar);
			}

			if (i != 0)
			{
				const Camera& first = *cameras.TryGet(m_panes[0].freeCamera);
				camera.SetPosition(first.GetPosition());
				camera.SetYawPitch(first.GetYaw(), first.GetPitch());
				if (scene2D)
				{
					camera.SetOrthographic(first.GetOrthographicHeight(), kEditorNear, kEditorFar);
				}
			}
			else if (created && m_hasPersistedCamera && !scene2D)
			{
				// A view carried over from the last session wins over the scene's own camera:
				// reopening a project should land where you left off.
				camera.SetPosition(m_persistedCamPosition);
				camera.SetYawPitch(m_persistedCamYaw, m_persistedCamPitch);
			}
			else if (created || scene2D)
			{
				const Camera* from = cameras.TryGet(GameCamera(context));
				if (scene2D)
				{
					// Square to the XY plane, whatever tilt or depth the game camera has: any
					// of it would make sprites look skewed.
					const glm::vec3 eye = from != nullptr ? from->GetPosition() : glm::vec3{0.0f};
					camera.SetPosition({eye.x, eye.y, 10.0f});
					camera.SetYawPitch(0.0f, 0.0f);
					if (from != nullptr && from->GetProjection() == CameraProjection::Orthographic)
					{
						camera.SetOrthographic(from->GetOrthographicHeight(), kEditorNear, kEditorFar);
					}
				}
				else if (from != nullptr)
				{
					const glm::mat4 pose = glm::inverse(from->GetViewMatrix());
					const glm::vec2 look = YawPitchOf(-glm::normalize(glm::vec3(pose[2])));
					camera.SetPosition(glm::vec3(pose[3]));
					camera.SetYawPitch(look.x, look.y);
				}
			}
		}
		m_reseedCameras = false;

		for (Pane& pane: m_panes)
		{
			if (!IsFlat(pane.view))
			{
				continue;
			}
			if (cameras.TryGet(pane.flatCamera) == nullptr)
			{
				const auto other = std::ranges::find_if(m_panes, [&](const Pane& candidate) { return &candidate != &pane && cameras.TryGet(candidate.flatCamera) != nullptr; });
				CameraDesc desc;
				desc.mode = CameraMode::Manual;
				desc.projection = CameraProjection::Orthographic;
				pane.flatCamera = cameras.Create(desc);
				if (m_linkFlatViews && other != m_panes.end())
				{
					pane.flatCenter = other->flatCenter;
					pane.flatHeight = other->flatHeight;
				}
				else
				{
					// Start on what the editor camera is looking at.
					const Camera& first = *cameras.TryGet(m_panes[0].freeCamera);
					pane.flatCenter = first.GetPosition() + first.GetForward() * first.GetFocusDistance();
				}
			}
			PoseFlatCamera(context, pane);
		}
	}

	void ViewportPanel::SetPaneView(Pane& pane, PaneView view, Entity sceneCamera)
	{
		if ((view == PaneView::Game) != (pane.view == PaneView::Game))
		{
			pane.show = view == PaneView::Game ? kGameShow : kEditorShow;
			pane.mode = SceneViewMode::Lit;
		}
		pane.view = view;
		pane.sceneCamera = sceneCamera;
	}

	void ViewportPanel::ArrangeForPlay()
	{
		m_fillBeforePlay = m_fillPane;
		m_activeBeforePlay = m_activePane;
		m_borrowedPane = kNoPane;

		const std::size_t count = PaneCount(m_layout);
		int game = kNoPane;
		for (std::size_t i = 0; i < count && game == kNoPane; ++i)
		{
			game = m_panes[i].view == PaneView::Game ? static_cast<int>(i) : kNoPane;
		}
		if (game == kNoPane)
		{
			// Play has to show the game somewhere. That view comes back on Stop.
			game = m_fillPane != kNoPane ? m_fillPane : 0;
			m_borrowedPane = game;
			m_borrowedState = m_panes[static_cast<std::size_t>(game)];
			SetPaneView(m_panes[static_cast<std::size_t>(game)], PaneView::Game);
		}
		if (m_fillPane != kNoPane || m_fillOnPlay)
		{
			m_fillPane = game;
		}
		m_activePane = static_cast<std::size_t>(game);
	}

	void ViewportPanel::RestoreAfterPlay()
	{
		if (m_borrowedPane != kNoPane)
		{
			m_panes[static_cast<std::size_t>(m_borrowedPane)] = m_borrowedState;
			m_borrowedPane = kNoPane;
		}
		m_fillPane = m_fillBeforePlay;
		m_activePane = m_activeBeforePlay;
	}

	void ViewportPanel::ToggleFill(std::size_t pane)
	{
		m_fillPane = m_fillPane == kNoPane ? static_cast<int>(pane) : kNoPane;
		m_activePane = pane;
	}

	void ViewportPanel::StartFlying(app::LayerContext& context, Pane& pane, Entity camera)
	{
		for (Pane& other: m_panes)
		{
			StopFlying(context, other);
		}
		World& world = context.Get<World>();
		auto& cameras = context.Get<CameraManager>();
		Camera* const free = cameras.TryGet(pane.freeCamera);
		const auto* transform = world.TryGet<TransformComponent>(camera);
		const Camera* const from = IsSceneCamera(world, camera) ? cameras.TryGet(CameraHandle{world.TryGet<CameraComponent>(camera)->backingCamera}) : nullptr;
		if (free == nullptr || transform == nullptr || from == nullptr)
		{
			return;
		}
		m_flightStart = transform->localToWorld;
		m_viewBeforeFlight = free->GetPosition();
		m_lookBeforeFlight = {free->GetYaw(), free->GetPitch()};

		SetPaneView(pane, PaneView::Editor, camera);
		pane.flying = true;
		const glm::vec3 eye = from->GetPosition();
		if (world.GetSceneKind() == SceneKind::Scene2D)
		{
			free->SetPosition({eye.x, eye.y, free->GetPosition().z});
			return;
		}
		const glm::vec2 look = YawPitchOf(from->GetForward());
		free->SetPosition(eye);
		free->SetYawPitch(look.x, look.y);
		if (from->GetProjection() == CameraProjection::Perspective)
		{
			free->SetPerspective(from->GetFovDegrees(), from->GetNearPlane(), from->GetFarPlane());
		}
	}

	void ViewportPanel::StopFlying(app::LayerContext& context, Pane& pane)
	{
		if (!pane.flying)
		{
			return;
		}
		pane.flying = false;
		World& world = context.Get<World>();
		const auto* transform = IsAlive(world, pane.sceneCamera) ? world.TryGet<TransformComponent>(pane.sceneCamera) : nullptr;
		if (auto* undo = context.TryGet<UndoStack>(); undo != nullptr && transform != nullptr && transform->localToWorld != m_flightStart)
		{
			std::vector<TransformCommand::Item> items{{pane.sceneCamera.id, m_flightStart, transform->localToWorld}};
			undo->Record(std::make_unique<TransformCommand>(std::move(items)));
		}
		if (Camera* camera = context.Get<CameraManager>().TryGet(pane.freeCamera))
		{
			camera->SetPosition(m_viewBeforeFlight);
			camera->SetYawPitch(m_lookBeforeFlight.x, m_lookBeforeFlight.y);
			if (camera->GetProjection() == CameraProjection::Perspective)
			{
				camera->SetPerspective(kEditorFov, kEditorNear, kEditorFar);
			}
		}
	}

	void ViewportPanel::MoveCameraToView(app::LayerContext& context, const Pane& pane, Entity camera)
	{
		World& world = context.Get<World>();
		const Camera* const view = context.Get<CameraManager>().TryGet(CameraOf(context, pane));
		const auto* transform = world.TryGet<TransformComponent>(camera);
		if (view == nullptr || transform == nullptr)
		{
			return;
		}
		const glm::mat4 before = transform->localToWorld;
		const glm::mat4 after = StandAt(*view, before, world.GetSceneKind() == SceneKind::Scene2D);
		ApplyWorldTransform(context, world, camera, after);
		if (auto* undo = context.TryGet<UndoStack>(); undo != nullptr && !Playing(context))
		{
			std::vector<TransformCommand::Item> items{{camera.id, before, after}};
			undo->Record(std::make_unique<TransformCommand>(std::move(items)));
		}
	}

	void ViewportPanel::StandGameAtView(app::LayerContext& context)
	{
		const World& world = context.Get<World>();
		if (CanStandGameAtView(world))
		{
			MoveCameraToView(context, m_panes[static_cast<std::size_t>(FramingPane(world))], ecs::GetMainCameraEntity(world));
		}
	}

	bool ViewportPanel::CanStandGameAtView(const World& world) const
	{
		return FramingPane(world) != kNoPane && ecs::GetMainCameraEntity(world).IsValid();
	}

	void ViewportPanel::OnUpdate(app::LayerContext& context)
	{
		auto* playState = context.TryGet<app::PlayState>();
		auto* cameras = context.TryGet<CameraManager>();
		if (playState == nullptr || cameras == nullptr)
		{
			return;
		}
		World& world = context.Get<World>();
		const bool playing = playState->IsPlaying();
		const bool scene2D = world.GetSceneKind() == SceneKind::Scene2D;

		for (Pane& pane: m_panes)
		{
			if (pane.flying && (playing || !IsSceneCamera(world, pane.sceneCamera)))
			{
				StopFlying(context, pane);
			}
			if (pane.view == PaneView::SceneCamera && !IsSceneCamera(world, pane.sceneCamera))
			{
				SetPaneView(pane, PaneView::Editor);
			}
		}
		if (playing != m_wasPlaying)
		{
			m_wasPlaying = playing;
			if (playing)
			{
				ArrangeForPlay();
			}
			else
			{
				RestoreAfterPlay();
				// Whatever the game made main goes with it, so it is not the one to remember.
				m_appliedMainId = cameras->GetMainCamera().id;
			}
		}
		EnsurePaneCameras(context, scene2D);

		for (const Pane& pane: m_panes)
		{
			const auto* transform = pane.flying ? world.TryGet<TransformComponent>(pane.sceneCamera) : nullptr;
			if (transform == nullptr)
			{
				continue;
			}
			const glm::mat4 next = StandAt(*cameras->TryGet(pane.freeCamera), transform->localToWorld, scene2D);
			if (next != transform->localToWorld)
			{
				ApplyWorldTransform(context, world, pane.sceneCamera, next);
			}
		}

		// A main camera this panel did not choose is the game's own.
		const CameraHandle main = cameras->GetMainCamera();
		if (!playing && main.IsValid() && main.id != m_appliedMainId && !IsToolCamera(main))
		{
			m_gameCameraId = main.id;
		}

		const std::vector<std::size_t> visible = VisiblePanes();
		std::vector<PaneSource> sources;
		for (const std::size_t index: visible)
		{
			const Pane& pane = m_panes[index];
			sources.push_back({ViewOf(pane, world), pane.mode == SceneViewMode::Lit && pane.Shows(kShowEffects) && pane.Shows(kShowFog)});
		}
		const int slot = MainPane(sources, playing);
		m_mainPane = slot == kNoPane ? kNoPane : static_cast<int>(visible[static_cast<std::size_t>(slot)]);

		const CameraHandle wanted = playing ? GameCamera(context) : CameraOf(context, m_panes[m_mainPane == kNoPane ? 0 : static_cast<std::size_t>(m_mainPane)]);
		if (wanted.IsValid() && wanted.id != main.id && (!playing || IsToolCamera(main)))
		{
			cameras->SetMainCamera(wanted);
		}
		m_appliedMainId = playing ? 0 : wanted.id;

		const Pane& active = m_panes[m_activePane];
		const bool gameActive = ViewOf(active, world) == PaneView::Game;
		cameras->SetEditorCamera(playing ? CameraHandle{} : gameActive ? m_panes[0].freeCamera : CameraOf(context, active));
		context.Get<Input>().SetDeviceInputWithheld(playing && IsVisible() && !gameActive);
	}

	// ── Settings ─────────────────────────────────────────────────────────────

	void ViewportPanel::LoadSettings(TomlConfig& config, app::LayerContext& context)
	{
		const auto number = [&config](const std::string& key, int fallback, int limit)
		{
			return std::clamp(static_cast<int>(config.GetFloat(key, static_cast<float>(fallback))), 0, limit);
		};
		m_layout = static_cast<ViewportLayout>(number("viewport.layout", static_cast<int>(m_layout), static_cast<int>(ViewportLayout::Count) - 1));
		m_split = {config.GetFloat("viewport.split_x", m_split.x), config.GetFloat("viewport.split_y", m_split.y)};
		for (std::size_t i = 0; i < m_panes.size(); ++i)
		{
			Pane& pane = m_panes[i];
			const std::string prefix = std::format("viewport.pane{}_", i);
			pane.view = static_cast<PaneView>(number(prefix + "view", static_cast<int>(pane.view), static_cast<int>(PaneView::Side)));
			pane.mode = static_cast<SceneViewMode>(number(prefix + "mode", static_cast<int>(pane.mode), static_cast<int>(SceneViewMode::Shadows)));
			pane.show = static_cast<std::uint32_t>(number(prefix + "show", static_cast<int>(pane.show), 0xFFFF));
		}
		m_linkFlatViews = config.GetBool("viewport.link_flat_views", m_linkFlatViews);
		m_gameSize = static_cast<GameSize>(number("viewport.game_size", static_cast<int>(m_gameSize), static_cast<int>(GameSize::Count) - 1));
		m_customGameSize = {number("viewport.game_width", m_customGameSize.x, 8192), number("viewport.game_height", m_customGameSize.y, 8192)};
		m_wholePixels = config.GetBool("viewport.whole_pixels", m_wholePixels);
		m_fillOnPlay = config.GetBool("viewport.fill_on_play", m_fillOnPlay);
		m_cameraSpeed = std::clamp(config.GetFloat("viewport.camera_speed", m_cameraSpeed), Camera::kMinMoveSpeed, Camera::kMaxMoveSpeed);
		m_gizmoLocal = config.GetBool("viewport.gizmo_local", m_gizmoLocal);
		for (std::size_t i = 0; i < m_snapOn.size(); ++i)
		{
			m_snapOn[i] = config.GetBool(std::format("viewport.snap{}_on", i), m_snapOn[i]);
			m_snapStep[i] = std::max(config.GetFloat(std::format("viewport.snap{}_step", i), m_snapStep[i]), 0.001f);
		}

		// One view was once shared by every project.
		for (const char* retired: {"viewport.camera_x", "viewport.camera_y", "viewport.camera_z", "viewport.camera_yaw", "viewport.camera_pitch"})
		{
			config.Erase(retired);
		}
		LoadCamera(config, context);
	}

	void ViewportPanel::LoadCamera(const TomlConfig& config, app::LayerContext& context)
	{
		const auto* project = context.TryGet<app::EditorProjectContext>();
		m_cameraKey = project != nullptr && project->IsLoaded() ? std::format("viewport.camera_{:016x}_", utils::Fnv1a(io::PlatformPaths::PathToUtf8(project->root))) : std::string{};
		// Nothing kept for this project yet: start from the scene's own framing.
		m_hasPersistedCamera = !m_cameraKey.empty() && config.Has(m_cameraKey + "x");
		m_persistedCamPosition = {config.GetFloat(m_cameraKey + "x", 0.0f), config.GetFloat(m_cameraKey + "y", 0.0f), config.GetFloat(m_cameraKey + "z", 0.0f)};
		m_persistedCamYaw = config.GetFloat(m_cameraKey + "yaw", 0.0f);
		m_persistedCamPitch = config.GetFloat(m_cameraKey + "pitch", 0.0f);
	}

	void ViewportPanel::ChangeProject(TomlConfig& config, app::LayerContext& context)
	{
		PersistCamera(config, context);
		LoadCamera(config, context);
		m_reseedCameras = true;
	}

	void ViewportPanel::SaveSettings(TomlConfig& config, app::LayerContext& /*context*/) const
	{
		// Not in the middle of a drag, which would rewrite the file every frame of it.
		if (ImGui::IsAnyMouseDown())
		{
			return;
		}
		config.Set("viewport.layout", static_cast<int>(m_layout));
		config.Set("viewport.split_x", m_split.x);
		config.Set("viewport.split_y", m_split.y);
		for (std::size_t i = 0; i < m_panes.size(); ++i)
		{
			const Pane& pane = static_cast<int>(i) == m_borrowedPane ? m_borrowedState : m_panes[i];
			const std::string prefix = std::format("viewport.pane{}_", i);
			// A scene camera belongs to one scene, so the next session starts on the editor's.
			config.Set(prefix + "view", static_cast<int>(pane.view == PaneView::SceneCamera ? PaneView::Editor : pane.view));
			config.Set(prefix + "mode", static_cast<int>(pane.mode));
			config.Set(prefix + "show", static_cast<int>(pane.show));
		}
		config.Set("viewport.link_flat_views", m_linkFlatViews);
		config.Set("viewport.game_size", static_cast<int>(m_gameSize));
		config.Set("viewport.game_width", m_customGameSize.x);
		config.Set("viewport.game_height", m_customGameSize.y);
		config.Set("viewport.whole_pixels", m_wholePixels);
		config.Set("viewport.fill_on_play", m_fillOnPlay);
		config.Set("viewport.camera_speed", m_cameraSpeed);
		config.Set("viewport.gizmo_local", m_gizmoLocal);
		for (std::size_t i = 0; i < m_snapOn.size(); ++i)
		{
			config.Set(std::format("viewport.snap{}_on", i), static_cast<bool>(m_snapOn[i]));
			config.Set(std::format("viewport.snap{}_step", i), m_snapStep[i]);
		}
	}

	void ViewportPanel::PersistCamera(TomlConfig& config, app::LayerContext& context) const
	{
		const auto* cameras = context.TryGet<CameraManager>();
		const Camera* camera = cameras != nullptr ? cameras->TryGet(m_panes[0].freeCamera) : nullptr;
		// A flat scene is framed afresh each time, and its camera would be a poor start for a 3D one.
		if (camera == nullptr || m_cameraKey.empty() || camera->GetProjection() == CameraProjection::Orthographic)
		{
			return;
		}
		// Written only when the value actually moved, so an untouched camera never
		// dirties the config and turns every frame into a settings save.
		const auto store = [&](const char* name, const float value)
		{
			const std::string key = m_cameraKey + name;
			if (std::abs(config.GetFloat(key, std::numeric_limits<float>::max()) - value) >= 1e-4f)
			{
				config.Set(key, value);
			}
		};
		// A flight borrows this camera, so keep the view it will return to.
		const bool flying = m_panes[0].flying;
		const glm::vec3 position = flying ? m_viewBeforeFlight : camera->GetPosition();
		store("x", position.x);
		store("y", position.y);
		store("z", position.z);
		store("yaw", flying ? m_lookBeforeFlight.x : camera->GetYaw());
		store("pitch", flying ? m_lookBeforeFlight.y : camera->GetPitch());
	}

	// ── Editing in a view ────────────────────────────────────────────────────

	bool ViewportPanel::DrawTransformGizmo(app::LayerContext& context, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect)
	{
		if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && !ImGui::GetIO().WantTextInput && !ImGui::IsMouseDown(ImGuiMouseButton_Right))
		{
			if (ImGui::IsKeyPressed(shortcuts::kGizmoMove.key))
			{
				m_gizmoOp = 0;
			}
			if (ImGui::IsKeyPressed(shortcuts::kGizmoRotate.key))
			{
				m_gizmoOp = 1;
			}
			if (ImGui::IsKeyPressed(shortcuts::kGizmoScale.key))
			{
				m_gizmoOp = 2;
			}
		}

		// A released drag is finalized before any early-out below, so losing the
		// selection on the release frame still records the command.
		if (m_gizmoDragging && !ImGuizmo::IsUsingAny())
		{
			FinishGizmoDrag(context);
		}

		auto& selection = context.Get<SceneSelection>();
		World& world = context.Get<World>();
		const Entity primary = selection.Primary();
		if (!IsAlive(world, primary))
		{
			return false;
		}
		auto* tc = world.TryGet<TransformComponent>(primary);
		// Handles on the camera you are steering or looking through would sit on your nose.
		const auto* own = world.TryGet<CameraComponent>(primary);
		const bool steered = (own != nullptr && context.Get<CameraManager>().TryGet(CameraHandle{own->backingCamera}) == m_viewCamera)
		                     || std::ranges::any_of(m_panes, [primary](const Pane& pane) { return pane.flying && pane.sceneCamera == primary; });
		if (tc == nullptr || steered)
		{
			return false;
		}
		const Camera& camera = *m_viewCamera;

		ImGuizmo::SetOrthographic(camera.GetProjection() == CameraProjection::Orthographic);
		// Arrows always point along the positive axes, whichever side the camera is on.
		ImGuizmo::AllowAxisFlip(false);
		ImGuizmo::SetDrawlist(ImGui::GetWindowDrawList());
		ImGuizmo::SetRect(imageMin.x, imageMin.y, imageSize.x, imageSize.y);

		{
			auto& gizmoStyle = ImGuizmo::GetStyle();
			const auto axis = [](const glm::vec4& c, const float a)
			{
				return ImVec4(c.r, c.g, c.b, a);
			};
			gizmoStyle.Colors[ImGuizmo::DIRECTION_X] = axis(colors::AxisX, 1.0f);
			gizmoStyle.Colors[ImGuizmo::DIRECTION_Y] = axis(colors::AxisY, 1.0f);
			gizmoStyle.Colors[ImGuizmo::DIRECTION_Z] = axis(colors::AxisZ, 1.0f);
			gizmoStyle.Colors[ImGuizmo::PLANE_X] = axis(colors::AxisX, 0.42f);
			gizmoStyle.Colors[ImGuizmo::PLANE_Y] = axis(colors::AxisY, 0.42f);
			gizmoStyle.Colors[ImGuizmo::PLANE_Z] = axis(colors::AxisZ, 0.42f);
			// kAccent (not colors::Primary) so a flavor/theme swap restyles the gizmo too.
			gizmoStyle.Colors[ImGuizmo::SELECTION] = ImVec4(chrome::kAccent.x, chrome::kAccent.y, chrome::kAccent.z, 0.9f);
		}

		const glm::mat4 view = camera.GetViewMatrix();
		const glm::mat4 proj = ScreenProjection(camera, renderAspect);

		bool constrain2D = world.GetSceneKind() == SceneKind::Scene2D;
		for (const Entity entity: selection.All())
		{
			constrain2D |= world.Has<SpriteRendererComponent>(entity);
		}
		auto& posing = context.Get<BonePosing>();
		const BonePosing::Bone* bone = posing.Picked();
		// A skeleton keeps its shape, so bones turn. What moves is a hand or foot, by bending its limb.
		const bool moveLimb = bone != nullptr && m_gizmoOp == 0 && CanMoveBone(posing.bones, posing.picked);
		const int gizmoOp = bone != nullptr && !moveLimb ? 1 : m_gizmoOp;
		const ImGuizmo::OPERATION op = constrain2D ? (gizmoOp == 0          ? static_cast<ImGuizmo::OPERATION>(ImGuizmo::TRANSLATE_X | ImGuizmo::TRANSLATE_Y)
		                                                     : gizmoOp == 1 ? ImGuizmo::ROTATE_Z
		                                                                    : static_cast<ImGuizmo::OPERATION>(ImGuizmo::SCALE_X | ImGuizmo::SCALE_Y))
		                                           : (gizmoOp == 0          ? ImGuizmo::TRANSLATE
		                                                     : gizmoOp == 1 ? ImGuizmo::ROTATE
		                                                                    : ImGuizmo::SCALE);
		const ImGuizmo::MODE mode = (gizmoOp == 2 || m_gizmoLocal) ? ImGuizmo::LOCAL : ImGuizmo::WORLD;

		// Ctrl does the opposite of the switch in the toolbar, for one drag.
		const auto tool = static_cast<std::size_t>(gizmoOp);
		const std::array<float, 3> steps{m_snapStep[tool], m_snapStep[tool], m_snapStep[tool]};
		// Steps made for placing objects are too coarse for a limb, so those move freely.
		const float* snap = (m_snapOn[tool] && !moveLimb) != ImGui::GetIO().KeyCtrl ? steps.data() : nullptr;

		// While the gizmo is idle, keep a fresh pre-drag snapshot of every entity the
		// gizmo would move. ImGuizmo only reports "using" once a drag has begun, so
		// the snapshot has to already exist by the time Manipulate first returns true.
		if (!m_gizmoDragging)
		{
			m_gizmoDragBefore.clear();
			m_gizmoDragBefore.push_back({primary.id, tc->localToWorld});
			if (selection.All().size() > 1)
			{
				for (const Entity other: selection.All())
				{
					if (other == primary || HasSelectedAncestor(world, other, selection))
					{
						continue;
					}
					if (const auto* otc = world.TryGet<TransformComponent>(other))
					{
						m_gizmoDragBefore.push_back({other.id, otc->localToWorld});
					}
				}
			}
		}

		glm::mat4 model = tc->localToWorld;
		if (bone != nullptr)
		{
			// Without the scale that armatures often carry.
			model = bone->world;
			for (int column = 0; column < 3; ++column)
			{
				model[column] = glm::vec4(glm::normalize(glm::vec3(model[column])), 0.0f);
			}
		}
		const glm::mat4 before = model;
		ImDrawList* const drawList = ImGui::GetWindowDrawList();
		const int clips = drawList->_ClipRectStack.Size;
		const bool moved = ImGuizmo::Manipulate(&view[0][0], &proj[0][0], op, mode, &model[0][0], nullptr, snap);
		// ImGuizmo leaves its clip rect behind when the object is behind the camera, which would
		// hide every view drawn after this one.
		while (drawList->_ClipRectStack.Size > clips)
		{
			drawList->PopClipRect();
		}
		if (bone != nullptr)
		{
			if (moved && moveLimb)
			{
				posing.turned = MoveBone(posing.bones, posing.picked, glm::vec3(model[3]), glm::vec3(tc->localToWorld[2]));
			}
			else if (moved)
			{
				posing.turned = {{.bone = posing.picked, .turn = glm::normalize(glm::quat_cast(glm::inverse(glm::mat3(before)) * glm::mat3(model)))}};
			}
			return true;
		}
		if (moved)
		{
			m_gizmoDragging = true;
			if (constrain2D)
			{
				glm::vec3 position{}, rotation{}, scale{};
				DecomposeTRS(model, position, rotation, scale);
				rotation.x = 0.0f;
				rotation.y = 0.0f;
				scale.z = 1.0f;
				model = ComposeTransform(position, rotation, scale);
			}
			const glm::mat4 worldDelta = model * glm::inverse(tc->localToWorld);
			ApplyWorldTransform(context, world, primary, model);
			if (selection.All().size() > 1)
			{
				for (const Entity other: selection.All())
				{
					if (other == primary || HasSelectedAncestor(world, other, selection))
					{
						continue;
					}
					if (const auto* otc = world.TryGet<TransformComponent>(other))
					{
						ApplyWorldTransform(context, world, other, worldDelta * otc->localToWorld);
					}
				}
			}
		}
		return true;
	}

	void ViewportPanel::DrawBones(const BonePosing& posing, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect, bool hovered)
	{
		m_hoveredBone.clear();
		const glm::mat4 viewProj = ScreenProjection(*m_viewCamera, renderAspect) * m_viewCamera->GetViewMatrix();
		std::vector<std::optional<glm::vec2>> heads(posing.bones.size());
		for (std::size_t index = 0; index < heads.size(); ++index)
		{
			if (ImVec2 at; ProjectPoint(viewProj, imageMin, imageSize, glm::vec3(posing.bones[index].world[3]), at))
			{
				heads[index] = glm::vec2(at.x, at.y);
			}
		}

		// The joint under the mouse, or else the bone that leads away from a joint.
		const glm::vec2 mouse = MousePos();
		std::int32_t under = -1;
		float nearest = 9.0f;
		const auto take = [&](const std::int32_t index, const float distance)
		{
			if (distance < nearest)
			{
				nearest = distance;
				under = index;
			}
		};
		hovered = hovered && !ImGuizmo::IsUsingAny();
		for (std::size_t index = 0; hovered && index < heads.size(); ++index)
		{
			if (heads[index])
			{
				take(static_cast<std::int32_t>(index), glm::distance(*heads[index], mouse));
			}
		}
		for (std::size_t index = 0; hovered && nearest == 9.0f && index < heads.size(); ++index)
		{
			const std::int32_t parent = posing.bones[index].parent;
			if (parent >= 0 && heads[index] && heads[static_cast<std::size_t>(parent)])
			{
				const glm::vec2 from = *heads[static_cast<std::size_t>(parent)];
				const glm::vec2 along = *heads[index] - from;
				const float part = glm::clamp(glm::dot(mouse - from, along) / std::max(glm::dot(along, along), 1e-3f), 0.0f, 1.0f);
				if (const float distance = glm::distance(mouse, from + along * part); distance < 6.0f)
				{
					take(parent, distance);
				}
			}
		}
		if (under >= 0)
		{
			m_hoveredBone = posing.bones[static_cast<std::size_t>(under)].name;
		}

		ImDrawList* const drawList = ImGui::GetWindowDrawList();
		const auto color = [&](const std::string& name) { return name == posing.picked ? chrome::kAccentHi : name == m_hoveredBone ? chrome::kText : chrome::WithAlpha(chrome::kText, 0.55f); };
		const ImU32 edge = chrome::U32(chrome::WithAlpha(chrome::kBg, 0.8f));
		for (std::size_t index = 0; index < heads.size(); ++index)
		{
			const std::int32_t parent = posing.bones[index].parent;
			if (parent < 0 || !heads[index] || !heads[static_cast<std::size_t>(parent)])
			{
				continue;
			}
			const glm::vec2 from = *heads[static_cast<std::size_t>(parent)];
			const glm::vec2 along = *heads[index] - from;
			const float length = glm::length(along);
			if (length < 2.0f)
			{
				continue;
			}
			// Widest near the joint it turns about.
			const glm::vec2 side = glm::vec2(-along.y, along.x) / length * std::min(length * 0.1f, 6.0f);
			const glm::vec2 middle = from + along * 0.15f;
			const ImVec4 tint = color(posing.bones[static_cast<std::size_t>(parent)].name);
			drawList->AddQuadFilled(Im(from), Im(middle + side), Im(*heads[index]), Im(middle - side), chrome::U32(chrome::WithAlpha(tint, tint.w * 0.5f)));
			drawList->AddQuad(Im(from), Im(middle + side), Im(*heads[index]), Im(middle - side), chrome::U32(tint));
		}
		for (std::size_t index = 0; index < heads.size(); ++index)
		{
			if (heads[index])
			{
				const std::string& name = posing.bones[index].name;
				const float radius = name == posing.picked || name == m_hoveredBone ? 4.5f : 2.5f;
				drawList->AddCircleFilled(Im(*heads[index]), radius + 1.0f, edge);
				drawList->AddCircleFilled(Im(*heads[index]), radius, chrome::U32(color(name)));
			}
		}
		if (!m_hoveredBone.empty())
		{
			const glm::vec2 at = mouse + glm::vec2(16.0f, -ImGui::GetFontSize());
			const ImVec2 size = ImGui::CalcTextSize(m_hoveredBone.c_str());
			const glm::vec2 room(5.0f, 3.0f);
			drawList->AddRectFilled(Im(at - room), Im(at + glm::vec2(size.x, size.y) + room), edge, 3.0f);
			drawList->AddText(Im(at), chrome::U32(chrome::kText), m_hoveredBone.c_str());
		}
	}

	void ViewportPanel::FinishGizmoDrag(app::LayerContext& context)
	{
		m_gizmoDragging = false;
		std::vector<GizmoDragEntry> before;
		before.swap(m_gizmoDragBefore);

		auto* undo = context.TryGet<UndoStack>();
		// Stop puts the scene back, so a drag in the running game is nothing to undo.
		if (undo == nullptr || before.empty() || Playing(context))
		{
			return;
		}
		World& world = context.Get<World>();
		std::vector<TransformCommand::Item> items;
		items.reserve(before.size());
		for (const GizmoDragEntry& entry: before)
		{
			const Entity entity{entry.id};
			if (!IsAlive(world, entity))
			{
				continue;
			}
			const auto* tc = world.TryGet<TransformComponent>(entity);
			if (tc == nullptr || tc->localToWorld == entry.before)
			{
				continue; // untouched by the drag (or gone) - nothing to record
			}
			items.push_back({entry.id, entry.before, tc->localToWorld});
		}
		if (!items.empty())
		{
			undo->Record(std::make_unique<TransformCommand>(std::move(items)));
		}
	}

	void ViewportPanel::DrawFlatGrid(glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect) const
	{
		const Camera& camera = *m_viewCamera;
		if (camera.GetProjection() != CameraProjection::Orthographic)
		{
			return;
		}
		// The two world axes in the plane of the picture.
		const glm::vec3 right = camera.GetRight();
		const glm::vec3 up = glm::cross(right, camera.GetForward());
		const glm::vec2 center{glm::dot(camera.GetPosition(), right), glm::dot(camera.GetPosition(), up)};
		const glm::vec2 view{camera.GetOrthographicHeight() * renderAspect, camera.GetOrthographicHeight()};
		const glm::vec2 min = center - view * 0.5f;
		const glm::vec2 max = center + view * 0.5f;

		const float rawStep = view.y / 20.0f;
		const float magnitude = std::pow(10.0f, std::floor(std::log10(glm::max(rawStep, 0.0001f))));
		const float normalized = rawStep / magnitude;
		const float step = (normalized < 2.0f ? 1.0f : normalized < 5.0f ? 2.0f : 5.0f) * magnitude;

		const auto axisColor = [](const glm::vec3& axis)
		{
			const glm::vec4 color = std::abs(axis.x) > 0.5f ? colors::AxisX : std::abs(axis.y) > 0.5f ? colors::AxisY : colors::AxisZ;
			return chrome::U32(chrome::WithAlpha(chrome::C(color), 0.60f));
		};
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const ImU32 gridColor = chrome::U32(chrome::WithAlpha(chrome::kMuted, 0.16f));
		for (int i = static_cast<int>(std::floor(min.x / step)); i <= static_cast<int>(std::ceil(max.x / step)); ++i)
		{
			const float x = imageMin.x + (static_cast<float>(i) * step - min.x) / view.x * imageSize.x;
			drawList->AddLine(ImVec2(x, imageMin.y), ImVec2(x, imageMin.y + imageSize.y), i == 0 ? axisColor(up) : gridColor, i == 0 ? 1.5f : 1.0f);
		}
		for (int i = static_cast<int>(std::floor(min.y / step)); i <= static_cast<int>(std::ceil(max.y / step)); ++i)
		{
			const float y = imageMin.y + (max.y - static_cast<float>(i) * step) / view.y * imageSize.y;
			drawList->AddLine(ImVec2(imageMin.x, y), ImVec2(imageMin.x + imageSize.x, y), i == 0 ? axisColor(right) : gridColor, i == 0 ? 1.5f : 1.0f);
		}
	}

	void ViewportPanel::NavigateFlat(Pane& pane, bool flat, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect)
	{
		Camera& camera = *m_viewCamera;
		const ImGuiIO& io = ImGui::GetIO();
		const glm::vec3 right = camera.GetRight();
		const glm::vec3 up = glm::cross(right, camera.GetForward());
		const float oldHeight = flat ? pane.flatHeight : camera.GetOrthographicHeight();
		glm::vec3 center = flat ? pane.flatCenter : camera.GetPosition();
		float height = oldHeight;

		// The right button erases tiles in a 2D scene, so there it does not pan.
		const bool panning = ImGui::IsItemActive() && (ImGui::IsMouseDown(ImGuiMouseButton_Middle) || (io.KeyAlt && ImGui::IsMouseDown(ImGuiMouseButton_Left)) || (flat && ImGui::IsMouseDown(ImGuiMouseButton_Right)));
		if (panning)
		{
			center += (right * (-io.MouseDelta.x / imageSize.x * renderAspect) + up * (io.MouseDelta.y / imageSize.y)) * height;
		}
		if (ImGui::IsItemHovered() && io.MouseWheel != 0.0f)
		{
			// Zoom about the mouse: what is under it stays there.
			const glm::vec2 uv = glm::clamp((MousePos() - imageMin) / imageSize, glm::vec2{0.0f}, glm::vec2{1.0f});
			height = glm::clamp(oldHeight * std::exp(-io.MouseWheel * 0.15f), 0.01f, 100000.0f);
			center += (right * ((uv.x - 0.5f) * renderAspect) + up * (0.5f - uv.y)) * (oldHeight - height);
		}
		if (!panning && height == oldHeight)
		{
			return;
		}
		if (flat)
		{
			SetFlatView(pane, center, height);
			return;
		}
		camera.SetPosition(center);
		camera.SetOrthographic(height, camera.GetNearPlane(), camera.GetFarPlane());
	}

	void ViewportPanel::NavigateFree(std::size_t index)
	{
		const ImGuiIO& io = ImGui::GetIO();
		const bool held = ImGui::IsItemActive();
		FreeLookInput input;
		input.look = held && ImGui::IsMouseDown(ImGuiMouseButton_Right);
		input.pan = held && ImGui::IsMouseDown(ImGuiMouseButton_Middle);
		input.orbit = held && io.KeyAlt && ImGui::IsMouseDown(ImGuiMouseButton_Left);
		if (input.look || input.pan || input.orbit)
		{
			input.mouseDelta = {io.MouseDelta.x, io.MouseDelta.y};
			if (m_turningPane == static_cast<int>(index))
			{
				m_turningPane = kNoPane;
			}
		}
		if (input.look && !io.WantTextInput)
		{
			const auto axis = [](ImGuiKey positive, ImGuiKey negative)
			{
				return (ImGui::IsKeyDown(positive) ? 1.0f : 0.0f) - (ImGui::IsKeyDown(negative) ? 1.0f : 0.0f);
			};
			input.move = {axis(ImGuiKey_D, ImGuiKey_A), axis(ImGuiKey_E, ImGuiKey_Q), axis(ImGuiKey_W, ImGuiKey_S)};
		}
		if (input.look || ImGui::IsItemHovered())
		{
			input.scroll = io.MouseWheel;
		}
		m_viewCamera->SetMoveSpeed(m_cameraSpeed);
		m_viewCamera->FreeLook(input, io.DeltaTime);
		m_cameraSpeed = m_viewCamera->GetMoveSpeed();
	}

	void ViewportPanel::FrameSelection(app::LayerContext& context, Pane& pane, bool flat)
	{
		World& world = context.Get<World>();
		const auto focus = ComputeSelectionFocusBox(world, context.Get<SceneSelection>().All());
		if (!focus)
		{
			return;
		}
		const float largest = glm::max(focus->size.x, glm::max(focus->size.y, focus->size.z));
		if (flat)
		{
			SetFlatView(pane, focus->center, glm::max(2.0f, 2.5f * largest));
		}
		else if (m_viewCamera->GetProjection() == CameraProjection::Orthographic)
		{
			m_viewCamera->SetPosition({focus->center.x, focus->center.y, m_viewCamera->GetPosition().z});
			m_viewCamera->SetOrthographic(glm::max(2.0f, 2.5f * glm::max(focus->size.x, focus->size.y)), m_viewCamera->GetNearPlane(), m_viewCamera->GetFarPlane());
		}
		else
		{
			m_viewCamera->FocusOn(focus->center, glm::max(4.0f, 2.5f * largest));
		}
	}

	void ViewportPanel::AcceptTextureDrop(app::LayerContext& context, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect)
	{
		if (!ImGui::BeginDragDropTarget())
		{
			return;
		}
		const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(dragdrop::kFilePayload);
		World& world = context.Get<World>();
		if (payload != nullptr && payload->DataSize == sizeof(dragdrop::FilePayload) && world.GetSceneKind() == SceneKind::Scene2D)
		{
			const auto* file = static_cast<const dragdrop::FilePayload*>(payload->Data);
			if (file->kind == dragdrop::FileKind::Texture)
			{
				const glm::vec2 uv = (MousePos() - imageMin) / imageSize;
				const glm::vec3 cameraPosition = m_viewCamera->GetPosition();
				const float height = m_viewCamera->GetOrthographicHeight();
				const glm::vec3 position{cameraPosition.x + (uv.x - 0.5f) * height * renderAspect, cameraPosition.y + (0.5f - uv.y) * height, 0.0f};
				const Entity entity = world.Create();
				world.Emplace<NameComponent>(entity, NameComponent{.name = file->displayName[0] != '\0' ? file->displayName : "Sprite"});
				TransformComponent transform{};
				transform.localToWorld[3] = glm::vec4(position, 1.0f);
				world.Emplace<TransformComponent>(entity, transform);
				world.Emplace<SpriteRendererComponent>(entity, SpriteRendererComponent{.texturePath = file->path});
				if (auto* database = context.TryGet<AssetDatabase>())
				{
					database->Register(MakeTextureSource(file->path));
				}
				context.Get<SceneSelection>().Select(entity);
				// Captured once the entity is fully built, so redo recreates it complete.
				if (auto* undo = context.TryGet<UndoStack>())
				{
					if (auto dropCommand = SubtreeLifetimeCommand::Capture(world, context.services, {entity}, /*createdByThisEdit=*/true, "Add Sprite"))
					{
						undo->Record(std::move(dropCommand));
					}
				}
			}
		}
		ImGui::EndDragDropTarget();
	}

	void ViewportPanel::HandleViewportPicking(app::LayerContext& context, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect)
	{
		if (ImGuizmo::IsOver() || ImGuizmo::IsUsingAny())
		{
			return;
		}
		// Collider 2D handles own the mouse while hovered or dragged; tile
		// painting owns it whenever a tool is active over the viewport.
		if (m_collider2DMouseCapture || m_tilePaintCapture)
		{
			return;
		}
		// Alt+LMB is the orbit chord, never a selection click.
		if (ImGui::GetIO().KeyAlt)
		{
			return;
		}
		// A click is a release that never dragged: camera orbits/looks move past
		if (!ImGui::IsItemHovered() || !ImGui::IsMouseReleased(ImGuiMouseButton_Left) || ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left, 4.0f))
		{
			return;
		}

		const glm::vec2 mouse = MousePos();
		const glm::vec2 uv = (mouse - imageMin) / imageSize;
		if (uv.x < 0.0f || uv.x > 1.0f || uv.y < 0.0f || uv.y > 1.0f)
		{
			return;
		}

		if (auto& posing = context.Get<BonePosing>(); !posing.bones.empty())
		{
			posing.picked = m_hoveredBone;
			if (!m_hoveredBone.empty())
			{
				return;
			}
		}

		// Camera and light icons are drawn over everything, so they are picked before it.
		Entity picked{};
		float nearest = 13.0f;
		for (const SceneIcon& icon: m_sceneIcons)
		{
			if (const float distance = glm::distance(icon.pos, mouse); distance < nearest)
			{
				nearest = distance;
				picked = icon.entity;
			}
		}
		if (!picked.IsValid())
		{
			const Camera& camera = *m_viewCamera;
			const glm::mat4 viewProj = camera.GetProjectionMatrix(renderAspect) * camera.GetViewMatrix();
			const Ray ray = BuildCameraRay(glm::inverse(viewProj), uv, camera.GetPosition(), camera.GetProjection() == CameraProjection::Orthographic);
			if (const PickHit hit = PickEntity(context.Get<World>(), context.TryGet<PhysicsSystem>(), ray, camera.GetFarPlane()); hit.IsValid())
			{
				picked = hit.entity;
			}
		}

		auto& selection = context.Get<SceneSelection>();
		if (ImGui::GetIO().KeyCtrl)
		{
			if (picked.IsValid())
			{
				selection.ToggleSelection(picked);
			}
		}
		else if (picked.IsValid())
		{
			selection.Select(picked);
		}
		else
		{
			selection.Clear();
		}
	}

	void ViewportPanel::DrawCameraGizmos(app::LayerContext& context, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect)
	{
		World& world = context.Get<World>();
		const auto& cameras = context.Get<CameraManager>();
		const bool scene2D = world.GetSceneKind() == SceneKind::Scene2D;
		auto& reg = world.GetRegistry();
		const auto* selection = context.TryGet<SceneSelection>();
		const glm::mat4 viewProj = ScreenProjection(*m_viewCamera, renderAspect) * m_viewCamera->GetViewMatrix();
		ImDrawList* drawList = ImGui::GetWindowDrawList();

		reg.view<CameraComponent, TransformComponent>().each(
		        [&](entt::entity handle, const CameraComponent& cam, const TransformComponent& tc)
		        {
			        const Entity e = World::FromEntt(handle);
			        const bool steered = std::ranges::any_of(m_panes, [e](const Pane& pane) { return pane.flying && pane.sceneCamera == e; });
			        if (steered || cameras.TryGet(CameraHandle{cam.backingCamera}) == m_viewCamera)
			        {
				        return; // the camera this view looks through
			        }
			        const bool isMain = reg.all_of<MainCameraComponent>(handle);
			        const bool isSelected = selection != nullptr && selection->Contains(e);

			        const glm::vec3 pos = glm::vec3(tc.localToWorld[3]);
			        const glm::vec3 right = glm::normalize(glm::vec3(tc.localToWorld[0]));
			        const glm::vec3 up = glm::normalize(glm::vec3(tc.localToWorld[1]));
			        const glm::vec3 fwd = -glm::normalize(glm::vec3(tc.localToWorld[2]));

			        const float nearD = std::max(0.02f, cam.nearPlane);
			        const float farD = std::clamp(cam.farPlane, nearD + 0.5f, nearD + 9.0f);
			        const bool orthographic = cam.projection == CameraProjection::Orthographic;
			        const float tanHalf = std::tan(glm::radians(cam.fovDegrees) * 0.5f);

			        const auto planeCorners = [&](float dist)
			        {
				        const float h = orthographic ? std::max(0.001f, cam.orthographicHeight) * 0.5f : tanHalf * dist;
				        const float w = h * m_gameAspect;
				        const glm::vec3 c = pos + fwd * dist;
				        return std::array<glm::vec3, 4>{c - right * w + up * h, c + right * w + up * h, c + right * w - up * h, c - right * w - up * h};
			        };

			        const ImVec4 baseColor = isMain || isSelected ? chrome::kAccentHi : chrome::kMuted;
			        const ImU32 color = chrome::U32(chrome::WithAlpha(baseColor, 0.9f));
			        const float thickness = isSelected ? 2.0f : 1.25f;
			        const auto line = [&](const glm::vec3& a, const glm::vec3& b)
			        {
				        ImVec2 sa, sb;
				        if (ProjectPoint(viewProj, imageMin, imageSize, a, sa) && ProjectPoint(viewProj, imageMin, imageSize, b, sb))
				        {
					        drawList->AddLine(sa, sb, color, thickness);
				        }
			        };
			        if (scene2D && orthographic)
			        {
				        // A 2D camera is a framing rectangle, not a near/far volume.
				        // Draw it on the XY content plane so it cannot read as a cube.
				        const float h = std::max(0.001f, cam.orthographicHeight) * 0.5f;
				        const float w = h * m_gameAspect;
				        const glm::vec3 center{pos.x, pos.y, 0.0f};
				        const std::array<glm::vec3, 4> frame{center + glm::vec3{-w, h, 0.0f}, center + glm::vec3{w, h, 0.0f}, center + glm::vec3{w, -h, 0.0f}, center + glm::vec3{-w, -h, 0.0f}};
				        for (std::size_t i = 0; i < 4; ++i)
				        {
					        line(frame[i], frame[(i + 1) % 4]);
				        }
			        }
			        else
			        {
				        const auto farC = planeCorners(farD);
				        const auto nearC = planeCorners(nearD);
				        for (std::size_t i = 0; i < 4; ++i)
				        {
					        line(farC[i], farC[(i + 1) % 4]);
					        line(orthographic ? nearC[i] : pos, farC[i]);
					        if (orthographic)
					        {
						        line(nearC[i], nearC[(i + 1) % 4]);
					        }
				        }
			        }

			        if (ImVec2 icon; ProjectPoint(viewProj, imageMin, imageSize, pos, icon))
			        {
				        drawList->AddCircleFilled(icon, 12.0f, chrome::U32(baseColor), 24);
				        if (isSelected)
				        {
					        drawList->AddCircle(icon, 13.5f, chrome::U32(chrome::kText), 24, 1.5f);
				        }
				        const float size = 13.0f;
				        const ImVec2 extent = chrome::MeasureSized(size, ICON_FA_VIDEO);
				        chrome::TextSized(drawList, size, ImVec2(icon.x - extent.x * 0.5f, icon.y - extent.y * 0.5f), chrome::kBg, ICON_FA_VIDEO);
				        m_sceneIcons.push_back({e, {icon.x, icon.y}});
			        }
		        });
	}

	void ViewportPanel::DrawLightIcons(app::LayerContext& context, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect)
	{
		World& world = context.Get<World>();
		const auto& selection = context.Get<SceneSelection>();
		const glm::mat4 viewProj = ScreenProjection(*m_viewCamera, renderAspect) * m_viewCamera->GetViewMatrix();
		const bool perspective = m_viewCamera->GetProjection() == CameraProjection::Perspective;
		const float size = ImGui::GetFontSize();
		const ImVec2 extent = chrome::MeasureSized(size, ICON_FA_LIGHTBULB);
		ImDrawList* drawList = ImGui::GetWindowDrawList();

		const auto draw = [&](entt::entity handle, const TransformComponent& tc)
		{
			const Entity entity = World::FromEntt(handle);
			const glm::vec3 pos = glm::vec3(tc.localToWorld[3]);
			ImVec2 at;
			if (ecs::HasDisabledAncestor(world, entity) || !ProjectPoint(viewProj, imageMin, imageSize, pos, at))
			{
				return;
			}
			// Far lights fade, or a lit street becomes a wall of bulbs.
			const float fade = perspective ? glm::clamp(1.2f - glm::distance(pos, m_viewCamera->GetPosition()) / 60.0f, 0.25f, 1.0f) : 0.9f;
			const bool selected = selection.Contains(entity);
			const ImVec2 min(at.x - extent.x * 0.5f, at.y - extent.y * 0.5f);
			chrome::TextSized(drawList, size, ImVec2(min.x + 1.0f, min.y + 1.0f), chrome::WithAlpha(chrome::kBg, fade * 0.8f), ICON_FA_LIGHTBULB);
			chrome::TextSized(drawList, size, min, selected ? chrome::kText : chrome::WithAlpha(chrome::C(colors::Yellow), fade), ICON_FA_LIGHTBULB);
			m_sceneIcons.push_back({entity, {at.x, at.y}});
		};
		auto& reg = world.GetRegistry();
		for (const auto handle: reg.view<PointLightComponent, TransformComponent>())
		{
			draw(handle, reg.get<TransformComponent>(handle));
		}
		for (const auto handle: reg.view<SpotLightComponent, TransformComponent>())
		{
			draw(handle, reg.get<TransformComponent>(handle));
		}
	}

	void ViewportPanel::DrawSpriteOutlines(app::LayerContext& context, glm::vec2 imageMin, glm::vec2 imageSize, float renderAspect)
	{
		const auto* selection = context.TryGet<SceneSelection>();
		if (selection == nullptr || selection->All().empty())
		{
			return;
		}
		const glm::mat4 viewProjection = ScreenProjection(*m_viewCamera, renderAspect) * m_viewCamera->GetViewMatrix();
		World& world = context.Get<World>();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		for (const Entity entity: selection->All())
		{
			const auto* sprite = world.TryGet<SpriteRendererComponent>(entity);
			const auto* transform = world.TryGet<TransformComponent>(entity);
			if (sprite == nullptr || transform == nullptr)
			{
				continue;
			}
			const glm::vec2 size = sprite->pixelSize / std::max(sprite->pixelsPerUnit, 0.001f);
			const std::array<glm::vec2, 4> local{
			        -sprite->pivot * size,
			        (glm::vec2(1.0f, 0.0f) - sprite->pivot) * size,
			        (glm::vec2(1.0f) - sprite->pivot) * size,
			        (glm::vec2(0.0f, 1.0f) - sprite->pivot) * size,
			};
			std::array<ImVec2, 4> screen;
			bool valid = true;
			for (std::size_t i = 0; i < local.size() && valid; ++i)
			{
				valid = ProjectPoint(viewProjection * transform->localToWorld, imageMin, imageSize, glm::vec3(local[i], 0.0f), screen[i]);
			}
			if (valid)
			{
				drawList->AddPolyline(screen.data(), 4, chrome::U32(chrome::kAccentHi), ImDrawFlags_Closed, 2.0f);
			}
		}
	}

	// ── Textures ─────────────────────────────────────────────────────────────

	void ViewportPanel::OnAttach(app::LayerContext& context)
	{
		context.Get<aether::RenderingSubsystem>().SetSceneViewportEnabled(context.services, true);
	}

	void ViewportPanel::OnDetach(app::LayerContext& context)
	{
		ReleaseTextures(context);
		DisableExtraViews(context);
		auto& input = context.Get<Input>();
		input.ClearMouseViewportTransform();
		input.SetDeviceInputWithheld(false);
		if (auto* cameras = context.TryGet<CameraManager>())
		{
			cameras->SetEditorCamera({});
		}
		auto& rendering = context.Get<aether::RenderingSubsystem>();
		rendering.SetMainViewOverlays({});
		rendering.SetSceneViewportEnabled(context.services, false);
	}

	void ViewportPanel::OnRenderTargetsInvalidated(app::LayerContext& context)
	{
		ReleaseTextures(context);
	}

	std::uint64_t ViewportPanel::TextureFor(app::LayerContext& context, std::size_t slot, gpu::ImageView view)
	{
		ViewTexture& texture = m_textures[slot];
		auto* imgui = context.TryGet<aether::ImguiSubsystem>();
		if (texture.view == view || imgui == nullptr)
		{
			return texture.id;
		}
		if (texture.id != 0)
		{
			imgui->UnregisterTexture(static_cast<ImTextureID>(texture.id));
		}
		texture = {};
		if (view != nullptr)
		{
			const ImTextureID id = imgui->RegisterTexture(view, gpu::ImageLayout::ShaderReadOnly);
			if (id != ImTextureID_Invalid)
			{
				texture = {static_cast<std::uint64_t>(id), view};
			}
		}
		return texture.id;
	}

	void ViewportPanel::ReleaseTextures(app::LayerContext& context)
	{
		for (std::size_t slot = 0; slot < m_textures.size(); ++slot)
		{
			(void) TextureFor(context, slot, nullptr);
		}
	}

	void ViewportPanel::DisableExtraViews(app::LayerContext& context)
	{
		// All but the last, which belongs to the UI Canvas window.
		for (CameraPreviewService& view: context.Get<aether::RenderingSubsystem>().GetSceneViews().first<aether::RenderingSubsystem::kSceneViewCount - 1>())
		{
			view.SetRequest({});
		}
	}

	void ViewportPanel::ApplyDebugToggles(const World& world)
	{
		// The overlay switch in Dev Tools covers every view, so turning it on there shows the
		// lines in all of them but the game's, which stays what the player sees.
		const bool rendering = IsDebugRenderingEnabled();
		if (rendering && !m_debugRenderingSeen)
		{
			for (Pane& pane: m_panes)
			{
				pane.show |= pane.view == PaneView::Game ? 0u : kShowDebugLines;
			}
		}
		const std::vector<std::size_t> visible = VisiblePanes();
		const bool colliders = std::ranges::any_of(visible, [this](std::size_t index) { return m_panes[index].Shows(kShowColliders); });
		if (colliders)
		{
			SetPhysicsDebugShapesEnabled(true);
			if (!rendering)
			{
				SetDebugRenderingEnabled(true);
				m_debugRenderingForColliders = true;
			}
		}
		else if (m_debugRenderingForColliders)
		{
			m_debugRenderingForColliders = false;
			if (std::ranges::none_of(m_panes, [](const Pane& pane) { return pane.Shows(kShowDebugLines); }))
			{
				SetDebugRenderingEnabled(false);
			}
		}
		m_debugRenderingSeen = IsDebugRenderingEnabled();
		(void) world;
	}

	// ── Drawing ──────────────────────────────────────────────────────────────

	void ViewportPanel::DrawLayoutMenu()
	{
		const bool pressed = ui::BarButton("Layout", "", "      ");
		const ImVec2 min = ImGui::GetItemRectMin();
		const float height = ImGui::GetItemRectSize().y;
		ui::LayoutGlyph(ImGui::GetWindowDrawList(), ImVec2(min.x + 7.0f, min.y + (height - 13.0f) * 0.5f), ImVec2(21.0f, 13.0f), m_layout, chrome::kAccentHi);
		ImGui::SetItemTooltip("Layout");
		const bool open = ui::BeginMenu("##layout", pressed, 314.0f);
		if (open)
		{
			constexpr std::array<const char*, 5> kNames{"One", "Side by side", "Stacked", "Three", "Four"};
			ImGui::Dummy(ImVec2(0.0f, 5.0f));
			for (std::size_t i = 0; i < kNames.size(); ++i)
			{
				if (i % 3 == 0)
				{
					ImGui::SetCursorPosX(10.0f);
				}
				else
				{
					ImGui::SameLine(0.0f, 6.0f);
				}
				const auto layout = static_cast<ViewportLayout>(i);
				if (ui::LayoutTile(kNames[i], layout, layout == m_layout))
				{
					m_layout = layout;
					m_split = {layout == ViewportLayout::Three ? 0.62f : 0.5f, 0.5f};
					m_fillPane = kNoPane;
					m_activePane = std::min(m_activePane, PaneCount(layout) - 1);
					ImGui::CloseCurrentPopup();
				}
			}
			ui::MenuDivider();
			if (ui::MenuRow(ICON_FA_EXPAND, "Fill with this view", {.checked = m_fillPane != kNoPane, .shortcut = shortcuts::kFillView.display}))
			{
				ToggleFill(m_activePane);
			}
			if (ui::MenuRow("", "Link the flat views", {.checked = m_linkFlatViews, .keepOpen = true}))
			{
				m_linkFlatViews = !m_linkFlatViews;
			}
		}
		ui::EndMenu(open);
	}

	void ViewportPanel::DrawToolbar(app::LayerContext& context)
	{
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		const float width = ImGui::GetContentRegionAvail().x;
		const float height = ImGui::GetFrameHeight();
		ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);

		// Each group of buttons sits on its own plate. Returns where the plate ends.
		const auto plate = [&](const char* id, float x, const ImVec4& color, const auto& contents)
		{
			ImGui::SetCursorScreenPos(ImVec2(x, origin.y + kToolbarPad));
			ImGui::PushStyleColor(ImGuiCol_ChildBg, color);
			ImGui::BeginChild(id, ImVec2(0.0f, 0.0f), ImGuiChildFlags_AutoResizeX | ImGuiChildFlags_AutoResizeY, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
			contents();
			ImGui::EndChild();
			ImGui::PopStyleColor();
			return ImGui::GetItemRectMax().x;
		};
		constexpr float kGap = 6.0f;

		float x = plate("##vpTools", origin.x + kGap, chrome::kPanel,
		        [&]
		        {
			        const auto tool = [&](const char* icon, int op, const char* tooltip)
			        {
				        // Wide enough for the icon's own advance, or it is pushed to the left.
				        const ImVec2 size(std::max(height, ImGui::CalcTextSize(icon).x + ImGui::GetStyle().FramePadding.x * 2.0f), height);
				        app::NameNextWidget(tooltip);
				        if (m_gizmoOp == op ? chrome::ActiveToolButton(icon, size) : chrome::GhostButton(icon, size))
				        {
					        m_gizmoOp = op;
				        }
				        ImGui::SetItemTooltip("%s", tooltip);
			        };
			        tool(ICON_FA_UP_DOWN_LEFT_RIGHT, 0, "Move (W)");
			        ImGui::SameLine(0.0f, 2.0f);
			        tool(ICON_FA_ROTATE, 1, "Rotate (E)");
			        ImGui::SameLine(0.0f, 2.0f);
			        tool(ICON_FA_EXPAND, 2, "Scale (R)");
		        });

		x = plate("##vpSpace", x + kGap, chrome::kPanel,
		        [&]
		        {
			        const bool pressed = ui::BarButton("Handle direction", ICON_FA_GLOBE, m_gizmoLocal ? "Local" : "World", {.text = chrome::kMuted});
			        ImGui::SetItemTooltip("Which way the handles point");
			        const bool open = ui::BeginMenu("##space", pressed, 190.0f);
			        if (open)
			        {
				        if (ui::MenuRow(ICON_FA_GLOBE, "World", {.checked = !m_gizmoLocal}))
				        {
					        m_gizmoLocal = false;
				        }
				        if (ui::MenuRow(ICON_FA_CUBE, "Local", {.checked = m_gizmoLocal}))
				        {
					        m_gizmoLocal = true;
				        }
			        }
			        ui::EndMenu(open);
		        });

		x = plate("##vpSnap", x + kGap, chrome::kPanel,
		        [&]
		        {
			        static constexpr std::array<float, 6> kMoveSteps{0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 5.0f};
			        static constexpr std::array<float, 6> kTurnSteps{5.0f, 10.0f, 15.0f, 30.0f, 45.0f, 90.0f};
			        static constexpr std::array<float, 6> kScaleSteps{0.01f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f};
			        const auto snap = [&](std::size_t tool, const char* icon, const char* name, const char* unit, const std::array<float, 6>& steps)
			        {
				        const ImVec4 color = m_snapOn[tool] ? chrome::kAccentHi : chrome::kMuted;
				        if (ui::BarButton(name, icon, std::format("{:g}{}", m_snapStep[tool], unit).c_str(), {.icon = color, .text = color, .caret = false}))
				        {
					        m_snapOn[tool] = !m_snapOn[tool];
				        }
				        const bool choose = ImGui::IsItemClicked(ImGuiMouseButton_Right);
				        ImGui::SetItemTooltip("%s: %s. Right-click for other steps, Ctrl to switch for one drag", name, m_snapOn[tool] ? "on" : "off");
				        ImGui::PushID(name);
				        const bool open = ui::BeginMenu("##steps", choose, 150.0f);
				        if (open)
				        {
					        ui::MenuCaption(name);
					        for (const float step: steps)
					        {
						        if (ui::MenuRow("", std::format("{:g}{}", step, unit).c_str(), {.checked = std::abs(step - m_snapStep[tool]) < 0.0001f}))
						        {
							        m_snapStep[tool] = step;
							        m_snapOn[tool] = true;
						        }
					        }
				        }
				        ui::EndMenu(open);
				        ImGui::PopID();
			        };
			        snap(0, ICON_FA_UP_DOWN_LEFT_RIGHT, "Move snapping", "", kMoveSteps);
			        ImGui::SameLine(0.0f, 0.0f);
			        snap(1, ICON_FA_ROTATE, "Rotate snapping", "°", kTurnSteps);
			        ImGui::SameLine(0.0f, 0.0f);
			        snap(2, ICON_FA_EXPAND, "Scale snapping", "", kScaleSteps);
		        });

		const float rightX = std::max(x + kGap, origin.x + width - m_rightControlsWidth - kGap);
		x = plate("##vpSpeed", rightX, chrome::kPanel,
		        [&]
		        {
			        const bool pressed = ui::BarButton("Camera speed", ICON_FA_PERSON_RUNNING, std::format("{:g} m/s", m_cameraSpeed).c_str(), {.text = chrome::kMuted});
			        ImGui::SetItemTooltip("Camera speed. Scroll while looking around to change it");
			        const bool open = ui::BeginMenu("##cameraSpeed", pressed, 170.0f);
			        if (open)
			        {
				        ui::MenuCaption("Camera speed");
				        for (const float speed: kCameraSpeeds)
				        {
					        if (ui::MenuRow("", std::format("{:g} m/s", speed).c_str(), {.checked = std::abs(speed - m_cameraSpeed) < 0.01f}))
					        {
						        m_cameraSpeed = speed;
					        }
				        }
			        }
			        ui::EndMenu(open);
		        });
		x = plate("##vpLayout", x + kGap, chrome::kPanel, [&] { DrawLayoutMenu(); });
		m_rightControlsWidth = x - rightX;

		ImGui::PopStyleVar(3);
		ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + height + kToolbarPad * 2.0f));
	}

	void ViewportPanel::DrawDividers(const ViewRect& area)
	{
		const auto panes = LayoutPanes(m_layout, area, m_split, kPaneGap);
		const auto divider = [&](const char* id, glm::vec2 min, glm::vec2 size, bool upright)
		{
			constexpr float kReach = 2.0f;
			(upright ? min.x : min.y) -= kReach;
			(upright ? size.x : size.y) += kReach * 2.0f;
			ImGui::SetCursorScreenPos(Im(min));
			ImGui::InvisibleButton(id, Im(glm::max(size, glm::vec2{1.0f})));
			if (ImGui::IsItemHovered() || ImGui::IsItemActive())
			{
				ImGui::SetMouseCursor(upright ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
				ImGui::GetWindowDrawList()->AddRectFilled(Im(min + (upright ? glm::vec2{kReach, 0.0f} : glm::vec2{0.0f, kReach})),
				        Im(min + size - (upright ? glm::vec2{kReach, 0.0f} : glm::vec2{0.0f, kReach})),
				        chrome::U32(chrome::WithAlpha(chrome::kAccent, 0.8f)));
			}
			float& split = upright ? m_split.x : m_split.y;
			if (ImGui::IsItemActive())
			{
				const glm::vec2 at = (MousePos() - area.min) / glm::max(area.size, glm::vec2{1.0f});
				split = glm::clamp(upright ? at.x : at.y, 0.15f, 0.85f);
			}
			if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
			{
				split = 0.5f;
			}
		};
		if (m_layout == ViewportLayout::SideBySide || m_layout == ViewportLayout::Three || m_layout == ViewportLayout::Four)
		{
			divider("##dividerX", {panes[0].Max().x, area.min.y}, {kPaneGap, area.size.y}, true);
		}
		if (m_layout == ViewportLayout::Stacked || m_layout == ViewportLayout::Four)
		{
			divider("##dividerY", {area.min.x, panes[0].Max().y}, {area.size.x, kPaneGap}, false);
		}
		else if (m_layout == ViewportLayout::Three)
		{
			divider("##dividerY", {panes[1].min.x, panes[1].Max().y}, {panes[1].size.x, kPaneGap}, false);
		}
	}

	void ViewportPanel::DrawCameraMenu(app::LayerContext& context, Pane& pane)
	{
		World& world = context.Get<World>();
		const bool scene2D = world.GetSceneKind() == SceneKind::Scene2D;
		const PaneView view = ViewOf(pane, world);
		const auto choose = [&](const char* icon, const char* label, PaneView target)
		{
			if (ui::MenuRow(icon, label, {.checked = view == target && !pane.flying}))
			{
				StopFlying(context, pane);
				SetPaneView(pane, target);
			}
		};
		choose(ICON_FA_VIDEO, "Editor camera", PaneView::Editor);
		choose(ICON_FA_PLAY, "Game camera", PaneView::Game);
		if (!scene2D)
		{
			ui::MenuDivider();
			ui::MenuCaption("Flat views");
			choose("", "Top", PaneView::Top);
			choose("", "Front", PaneView::Front);
			choose("", "Side", PaneView::Side);
		}

		auto& reg = world.GetRegistry();
		bool any = false;
		for (const auto handle: reg.view<CameraComponent, TransformComponent>())
		{
			const Entity entity = World::FromEntt(handle);
			if (!IsSceneCamera(world, entity))
			{
				continue;
			}
			if (!any)
			{
				ui::MenuDivider();
				ui::MenuCaption("Cameras in this scene");
				any = true;
			}
			ImGui::PushID(static_cast<int>(entity.id));
			if (ui::MenuRow(ICON_FA_VIDEO, NameOf(world, entity).c_str(), {.checked = view == PaneView::SceneCamera && pane.sceneCamera == entity}))
			{
				StopFlying(context, pane);
				SetPaneView(pane, PaneView::SceneCamera, entity);
			}
			ImGui::PopID();
		}

		ui::MenuDivider();
		const Entity selected = context.Get<SceneSelection>().Primary();
		const bool selectedCamera = IsSceneCamera(world, selected);
		if (pane.flying)
		{
			if (ui::MenuRow(ICON_FA_XMARK, "Stop flying the camera"))
			{
				StopFlying(context, pane);
			}
		}
		else if (ui::MenuRow(ICON_FA_PERSON_RUNNING, "Fly the selected camera", {.enabled = selectedCamera && !Playing(context)}))
		{
			StartFlying(context, pane, selected);
		}
		if (ui::MenuRow(ICON_FA_LOCATION_CROSSHAIRS, "Move camera to this view", {.enabled = selectedCamera && view == PaneView::Editor && !pane.flying}))
		{
			MoveCameraToView(context, pane, selected);
		}

		ui::MenuDivider();
		ui::MenuCaption("Scene type");
		const auto kind = [&](const char* label, SceneKind value)
		{
			if (ui::MenuRow("", label, {.checked = world.GetSceneKind() == value}))
			{
				world.SetSceneKind(value);
			}
		};
		kind("2D", SceneKind::Scene2D);
		kind("2D and 3D", SceneKind::Mixed);
		kind("3D", SceneKind::Scene3D);
	}

	void ViewportPanel::DrawModeMenu(Pane& pane)
	{
		const auto choose = [&pane](SceneViewMode mode)
		{
			if (ui::MenuRow(mode == SceneViewMode::Lit ? ICON_FA_SUN : "", ModeName(mode), {.checked = pane.mode == mode}))
			{
				pane.mode = mode;
			}
		};
		choose(SceneViewMode::Lit);
		choose(SceneViewMode::Unlit);
		choose(SceneViewMode::Wireframe);
		ui::MenuDivider();
		ui::MenuCaption("Inspect one part of the picture");
		choose(SceneViewMode::Depth);
		choose(SceneViewMode::Normals);
		choose(SceneViewMode::AmbientOcclusion);
		choose(SceneViewMode::Shadows);
	}

	void ViewportPanel::ShowRow(Pane& pane, const char* icon, const char* label, const ShowFlags bit, const char* unavailable)
	{
		if (ui::MenuRow(icon, label, {.checked = pane.Shows(bit) && unavailable == nullptr, .enabled = unavailable == nullptr, .keepOpen = true}))
		{
			pane.show ^= bit;
		}
		if (unavailable != nullptr && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
		{
			ImGui::SetTooltip("%s", unavailable);
		}
	}

	void ViewportPanel::DrawShowMenu(app::LayerContext& context, Pane& pane, bool isMain)
	{
		const PaneView view = ViewOf(pane, context.Get<World>());
		const bool game = view == PaneView::Game;
		const auto flag = [&pane](const char* icon, const char* label, ShowFlags bit, const char* unavailable = nullptr) { ShowRow(pane, icon, label, bit, unavailable); };
		const char* const elsewhere = "Only the view with full effects has this";
		if (!game)
		{
			const bool perspective = m_viewCamera == nullptr || m_viewCamera->GetProjection() == CameraProjection::Perspective;
			flag(ICON_FA_UP_DOWN_LEFT_RIGHT, "Handles", kShowHandles);
			flag(ICON_FA_BORDER_ALL, "Grid", kShowGrid, perspective ? "Shown in flat and 2D views" : nullptr);
			flag(ICON_FA_VIDEO, "Cameras", kShowCameras);
			flag(ICON_FA_LIGHTBULB, "Lights", kShowLights);
		}
		flag(ICON_FA_WEIGHT_HANGING, "Physics colliders", kShowColliders);
		flag(ICON_FA_TABLE_CELLS_LARGE, "Game UI", kShowGameUi, isMain ? nullptr : elsewhere);
		if (!game && !IsFlat(view))
		{
			ui::MenuDivider();
			flag(ICON_FA_FILM, "Effects", kShowEffects, isMain || !pane.Shows(kShowEffects) ? nullptr : elsewhere);
			flag(ICON_FA_SMOG, "Fog", kShowFog);
		}
		ui::MenuDivider();
		flag(ICON_FA_GAUGE_HIGH, "Stats", kShowStats);
		if (ui::MenuRow(ICON_FA_ELLIPSIS, m_showMore ? "Less" : "More", {.keepOpen = true}))
		{
			m_showMore = !m_showMore;
		}
		if (m_showMore)
		{
			DrawDiagnosticRows(context, pane);
		}
	}

	void ViewportPanel::DrawDiagnosticRows(app::LayerContext& context, Pane& pane)
	{
		const bool lines = pane.Shows(kShowDebugLines) && IsDebugRenderingEnabled();
		if (ui::MenuRow("", "Debug lines", {.checked = lines, .keepOpen = true}))
		{
			pane.show = lines ? pane.show & ~kShowDebugLines : pane.show | kShowDebugLines;
			if (!lines)
			{
				// Only this view asked, so the others stay as they are.
				SetDebugRenderingEnabled(true);
				m_debugRenderingSeen = true;
			}
		}
		ShowRow(pane, "", "Mouse position", kShowMousePosition);
		const bool collisionOnly = IsCollisionOnlyViewEnabled();
		if (ui::MenuRow("", "Collision only, every view", {.checked = collisionOnly, .keepOpen = true}))
		{
			SetCollisionOnlyViewEnabled(!collisionOnly);
		}
		if (auto* spriteAnimations = context.TryGet<aether::SpriteAnimationSystem>())
		{
			const bool animate = spriteAnimations->IsPreviewEnabled();
			if (ui::MenuRow("", "Animate sprites while editing", {.checked = animate, .keepOpen = true}))
			{
				spriteAnimations->SetPreviewEnabled(!animate);
			}
		}
	}

	int ViewportPanel::FramingPane(const World& world) const
	{
		const std::vector<std::size_t> visible = VisiblePanes();
		// The active view, unless it is one whose camera belongs to the game.
		const auto canFrame = [&](std::size_t index)
		{
			const PaneView view = ViewOf(m_panes[index], world);
			return view != PaneView::Game && view != PaneView::SceneCamera;
		};
		if (std::ranges::contains(visible, m_activePane) && canFrame(m_activePane))
		{
			return static_cast<int>(m_activePane);
		}
		const auto other = std::ranges::find_if(visible, canFrame);
		return other != visible.end() ? static_cast<int>(*other) : kNoPane;
	}

	void ViewportPanel::RequestFrameSelection(const World& world)
	{
		m_framePane = FramingPane(world);
		SetVisible(true);
	}

	void ViewportPanel::DrawViewMenu(app::LayerContext& context)
	{
		const World& world = context.Get<World>();
		const std::vector<std::size_t> visible = VisiblePanes();
		const bool selected = context.Get<SceneSelection>().Primary().IsValid();
		if (ui::MenuRow(ICON_FA_LOCATION_CROSSHAIRS, "Frame Selection", {.enabled = selected && CanFrameSelection(world), .shortcut = shortcuts::kFrameSelection.display}))
		{
			RequestFrameSelection(world);
		}
		ui::MenuDivider();

		Pane& pane = m_panes[m_activePane];
		ui::MenuCaption(visible.size() > 1 ? "Show in the active view" : "Show in the viewport");
		ShowRow(pane, "", "Stats", kShowStats);
		ShowRow(pane, "", "Physics colliders", kShowColliders);
		DrawDiagnosticRows(context, pane);
		ui::MenuDivider();
		ui::SubMenu(ICON_FA_EXPAND, "Game Size", GameSizeName(m_gameSize), [this] { DrawGameSizeMenu(); });
		if (ui::MenuRow("", "Fill the Panel on Play", {.checked = m_fillOnPlay, .keepOpen = true}))
		{
			m_fillOnPlay = !m_fillOnPlay;
		}
	}

	void ViewportPanel::DrawGameSizeMenu()
	{
		const auto choose = [this](GameSize size, bool keepOpen = false)
		{
			if (ui::MenuRow("", size == GameSize::Custom ? "Custom size..." : GameSizeName(size), {.checked = m_gameSize == size, .keepOpen = keepOpen}))
			{
				m_gameSize = size;
			}
		};
		choose(GameSize::Fill);
		choose(GameSize::Wide16x9);
		choose(GameSize::Tall4x3);
		choose(GameSize::Phone9x16);
		ui::MenuDivider();
		choose(GameSize::Full1080);
		choose(GameSize::Hd720);
		choose(GameSize::Custom, true);
		if (m_gameSize == GameSize::Custom)
		{
			ImGui::SetCursorPosX(40.0f);
			ImGui::SetNextItemWidth(160.0f);
			glm::ivec2 size = m_customGameSize;
			ImGui::InputInt2("##customGameSize", &size.x);
			// On leaving the field, not per digit: each new size rebuilds the render targets.
			if (ImGui::IsItemDeactivatedAfterEdit())
			{
				m_customGameSize = glm::clamp(size, glm::ivec2{64}, glm::ivec2{8192});
			}
		}
		if (ui::MenuRow("", "Whole pixels only", {.checked = m_wholePixels, .keepOpen = true}))
		{
			m_wholePixels = !m_wholePixels;
		}
		ImGui::SetItemTooltip("Scale the picture up in whole steps, for pixel art");
		ui::MenuDivider();
		ui::MenuCaption("When Play starts");
		if (ui::MenuRow("", "Stay in this layout", {.checked = !m_fillOnPlay, .keepOpen = true}))
		{
			m_fillOnPlay = false;
		}
		if (ui::MenuRow("", "Fill the panel", {.checked = m_fillOnPlay, .keepOpen = true}))
		{
			m_fillOnPlay = true;
		}
	}

	void ViewportPanel::DrawPaneHeader(app::LayerContext& context, std::size_t index, const ViewRect& rect, bool alone)
	{
		Pane& pane = m_panes[index];
		const World& world = context.Get<World>();
		const PaneView view = ViewOf(pane, world);
		const bool game = view == PaneView::Game;
		// A narrow view keeps the icons and drops the words.
		const bool wide = rect.size.x >= ImGui::GetFontSize() * 23.0f;

		ImGui::SetCursorScreenPos(ImVec2(rect.min.x + 8.0f, rect.min.y + 8.0f));
		std::string cameraLabel = view == PaneView::SceneCamera ? NameOf(world, pane.sceneCamera) : ViewName(view);
		if (pane.flying)
		{
			cameraLabel = "Flying " + NameOf(world, pane.sceneCamera);
		}
		const bool highlight = game || pane.flying;
		const char* icon = game ? ICON_FA_PLAY : IsFlat(view) ? ICON_FA_LAYER_GROUP : ICON_FA_VIDEO;
		bool pressed = ui::BarButton("Camera", icon, cameraLabel.c_str(), {.icon = highlight ? chrome::kAccentHi : chrome::kMuted, .text = highlight ? chrome::kAccentHi : chrome::kText, .plate = true});
		bool open = ui::BeginMenu("##camera", pressed);
		if (open)
		{
			DrawCameraMenu(context, pane);
		}
		ui::EndMenu(open);

		ImGui::SameLine(0.0f, 5.0f);
		if (game)
		{
			pressed = ui::BarButton("Game size", "", GameSizeName(m_gameSize), {.plate = true});
			open = ui::BeginMenu("##gameSize", pressed);
			if (open)
			{
				DrawGameSizeMenu();
			}
		}
		else
		{
			pressed = ui::BarButton("Drawing", ICON_FA_SUN, wide ? ModeName(pane.mode) : "", {.plate = true});
			open = ui::BeginMenu("##mode", pressed);
			if (open)
			{
				DrawModeMenu(pane);
			}
		}
		ui::EndMenu(open);

		ImGui::SameLine(0.0f, 5.0f);
		pressed = ui::BarButton("Show", ICON_FA_EYE, wide ? "Show" : "", {.plate = true});
		open = ui::BeginMenu("##show", pressed);
		if (open)
		{
			DrawShowMenu(context, pane, static_cast<int>(index) == m_mainPane || game);
		}
		ui::EndMenu(open);

		if (!alone || m_fillPane != kNoPane)
		{
			const char* fill = m_fillPane != kNoPane ? ICON_FA_COMPRESS : ICON_FA_EXPAND;
			ImGui::SetCursorScreenPos(ImVec2(rect.Max().x - 8.0f - 14.0f - ImGui::CalcTextSize(fill).x, rect.min.y + 8.0f));
			if (ui::BarButton("Fill", fill, "", {.caret = false, .plate = true}))
			{
				ToggleFill(index);
			}
			ImGui::SetItemTooltip("%s (%s)", m_fillPane != kNoPane ? "Back to all views" : "Fill the panel with this view", shortcuts::kFillView.display);
		}
	}

	void ViewportPanel::DrawPaneNotes(app::LayerContext& context, std::size_t index, const ViewRect& rect, const ViewRect& picture, gpu::Extent2D extent)
	{
		Pane& pane = m_panes[index];
		const World& world = context.Get<World>();
		const PaneView view = ViewOf(pane, world);
		const bool playing = Playing(context);
		const float height = ImGui::GetFontSize() * 0.86f + 7.0f;
		const float y = rect.Max().y - 8.0f - height;
		ImGui::SetCursorScreenPos(ImVec2(rect.min.x + 8.0f, y));

		bool first = true;
		const auto chip = [&first](const char* label, const ImVec4& color = chrome::kMuted, bool clickable = false)
		{
			if (!first)
			{
				ImGui::SameLine(0.0f, 5.0f);
			}
			first = false;
			return ui::Chip(label, color, clickable);
		};

		const Entity selected = context.Get<SceneSelection>().Primary();
		if (view == PaneView::Game)
		{
			const auto* playState = context.TryGet<app::PlayState>();
			const bool paused = playing && playState->IsPaused();
			if (!GameCamera(context).IsValid())
			{
				chip("No camera in this scene", chrome::kWarning);
			}
			chip(paused ? "Paused" : playing ? "Playing" : "Live preview", paused ? chrome::kWarning : playing ? chrome::kSuccess : chrome::kMuted);
			if (playing && !paused)
			{
				chip(context.Get<Input>().GameOwnsInput() ? "Esc to use the editor" : "Click to control the game");
			}
			else
			{
				chip(pane.Shows(kShowGameUi) ? "Full effects and game UI" : "Full effects");
			}
		}
		else if (pane.flying)
		{
			chip("Right-drag to look, WASD to fly");
			if (chip("Stop flying", chrome::kAccentHi, true))
			{
				StopFlying(context, pane);
			}
		}
		else if (view == PaneView::SceneCamera)
		{
			if (chip("Back to the editor camera", chrome::kMuted, true))
			{
				SetPaneView(pane, PaneView::Editor);
			}
		}
		else if (m_viewCamera != nullptr && m_viewCamera->GetProjection() == CameraProjection::Orthographic)
		{
			chip(std::format("{:.3g} m tall", m_viewCamera->GetOrthographicHeight()).c_str());
		}
		else if (IsSceneCamera(world, selected))
		{
			chip("Camera selected");
			if (chip("Look through", chrome::kMuted, true))
			{
				SetPaneView(pane, PaneView::SceneCamera, selected);
			}
		}
		else if (playing)
		{
			chip("Right-drag to look, WASD to fly");
		}

		const glm::vec2 mouse = MousePos();
		if (pane.Shows(kShowMousePosition) && picture.Contains(mouse))
		{
			const glm::vec2 pixel = (mouse - picture.min) / picture.size * glm::vec2{static_cast<float>(extent.width), static_cast<float>(extent.height)};
			chip(std::format("{:.0f}, {:.0f}", pixel.x, pixel.y).c_str());
		}

		// The numbers replace the word that turns them on.
		const bool stats = pane.Shows(kShowStats);
		if (!stats && view != PaneView::Game)
		{
			return;
		}
		std::string text = "Stats";
		if (stats)
		{
			text = std::format("{:.0f} fps   {} x {}", ImGui::GetIO().Framerate, extent.width, extent.height);
			if (playing && view == PaneView::Game)
			{
				const auto seconds = static_cast<int>(context.Get<app::PlayState>().PlayElapsedSeconds());
				text += std::format("   {}:{:02}", seconds / 60, seconds % 60);
			}
		}
		const float width = chrome::MeasureSized(ImGui::GetFontSize() * 0.86f, text.c_str()).x + 14.0f;
		const float x = rect.Max().x - 8.0f - width;
		if (!first && x < ImGui::GetItemRectMax().x + 5.0f)
		{
			return;
		}
		ImGui::SetCursorScreenPos(ImVec2(x, y));
		ImGui::PushID("Stats");
		if (ui::Chip(text.c_str(), chrome::kMuted, true))
		{
			pane.show ^= kShowStats;
		}
		ImGui::PopID();
	}

	void ViewportPanel::DrawOrientation(const ViewRect& rect, std::size_t index)
	{
		constexpr float kRadius = 38.0f;
		if (rect.size.x < 260.0f || rect.size.y < 220.0f)
		{
			return;
		}
		Camera& camera = *m_viewCamera;
		const glm::mat4 view = camera.GetViewMatrix();
		const std::array<glm::vec3, 3> axes{glm::vec3(view[0]), glm::vec3(view[1]), glm::vec3(view[2])};
		const ImVec2 center(rect.Max().x - kRadius - 12.0f, rect.min.y + 8.0f + ImGui::GetFrameHeight() + 10.0f + kRadius);
		if (const auto look = ui::OrientationBall(center, kRadius, axes))
		{
			m_turningPane = static_cast<int>(index);
			m_turnTarget = *look;
		}
		if (m_turningPane != static_cast<int>(index))
		{
			return;
		}
		// Swing round what the camera is looking at, the short way.
		const glm::vec3 pivot = camera.GetPosition() + camera.GetForward() * camera.GetFocusDistance();
		glm::vec2 left{std::remainder(m_turnTarget.x - camera.GetYaw(), 360.0f), m_turnTarget.y - camera.GetPitch()};
		if (glm::length(left) < 0.05f)
		{
			m_turningPane = kNoPane;
		}
		else
		{
			left *= std::exp(-ImGui::GetIO().DeltaTime * 18.0f);
		}
		camera.SetYawPitch(m_turnTarget.x - (m_turningPane == kNoPane ? 0.0f : left.x), m_turnTarget.y - (m_turningPane == kNoPane ? 0.0f : left.y));
		camera.SetPosition(pivot - camera.GetForward() * camera.GetFocusDistance());
	}

	void ViewportPanel::DrawCameraThumbnail(app::LayerContext& context, const ViewRect& rect)
	{
		const World& world = context.Get<World>();
		const Entity selected = context.Get<SceneSelection>().Primary();
		if (Playing(context) || !IsSceneCamera(world, selected) || rect.size.x < 480.0f || rect.size.y < 320.0f)
		{
			return;
		}
		const CameraHandle handle{world.TryGet<CameraComponent>(selected)->backingCamera};
		const Camera* camera = context.Get<CameraManager>().TryGet(handle);
		const std::vector<std::size_t> visible = VisiblePanes();
		const bool onScreen = std::ranges::any_of(visible, [&](std::size_t index) { return m_panes[index].flying || CameraOf(context, m_panes[index]).id == handle.id; });
		if (camera == nullptr || onScreen)
		{
			return;
		}
		constexpr gpu::Extent2D kExtent = CameraPreviewService::kThumbnailExtent;
		constexpr float kAspect = static_cast<float>(kExtent.width) / static_cast<float>(kExtent.height);
		CameraPreviewService& service = context.Get<aether::RenderingSubsystem>().GetSceneViews()[0];
		service.SetRequest({.enabled = true,
		        .view = camera->GetViewMatrix(),
		        .proj = camera->GetProjectionMatrix(kAspect),
		        .cameraPos = camera->GetPosition(),
		        .nearPlane = camera->GetNearPlane(),
		        .skybox = world.GetSceneKind() != SceneKind::Scene2D});
		const std::uint64_t texture = TextureFor(context, kThumbnailSlot, service.GetColorView());
		if (texture == 0)
		{
			return;
		}
		const glm::vec2 size{240.0f, 240.0f / kAspect};
		const glm::vec2 min = rect.Max() - size - glm::vec2{10.0f, 40.0f};
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		drawList->AddImage(ImTextureRef(static_cast<ImTextureID>(texture)), Im(min), Im(min + size));
		drawList->AddRect(Im(min), Im(min + size), chrome::U32(chrome::kStroke));
	}

	void ViewportPanel::DrawPane(app::LayerContext& context, std::size_t index, const ViewRect& rect, bool alone)
	{
		Pane& pane = m_panes[index];
		World& world = context.Get<World>();
		auto& rendering = context.Get<aether::RenderingSubsystem>();
		const PaneView view = ViewOf(pane, world);
		const bool game = view == PaneView::Game;
		const bool flat = IsFlat(view);
		const bool scene2D = world.GetSceneKind() == SceneKind::Scene2D;
		const bool playing = Playing(context);
		const bool active = index == m_activePane;
		m_viewCamera = context.Get<CameraManager>().TryGet(CameraOf(context, pane));
		m_sceneIcons.clear();

		// The picture: the main renderer's, or an extra view of this pane's own.
		const ImVec2 density = ImGui::GetIO().DisplayFramebufferScale;
		const glm::vec2 pixels = rect.size * glm::vec2{density.x, density.y};
		const bool settled = !ImGui::IsAnyMouseDown();
		gpu::Extent2D extent{};
		ViewRect picture = rect;
		std::uint64_t texture = 0;
		if (static_cast<int>(index) == m_mainPane || game)
		{
			auto& post = rendering.GetPostProcessStack();
			const glm::uvec2 wanted = GameTargetSize(game ? m_gameSize : GameSize::Fill, pixels, glm::uvec2{glm::max(m_customGameSize, glm::ivec2{1})});
			if (static_cast<int>(index) == m_mainPane && settled && (wanted.x != m_appliedMainExtent.width || wanted.y != m_appliedMainExtent.height))
			{
				// Only when this panel wants a new size, so one set from elsewhere stays.
				m_appliedMainExtent = {wanted.x, wanted.y};
				rendering.SetSceneViewportSettings(context.services, {.resolutionMode = SceneViewportResolutionMode::Custom, .customExtent = m_appliedMainExtent});
			}
			extent = post.GetExtent();
			if (extent.width == 0 || extent.height == 0)
			{
				extent = context.Get<Swapchain>().GetExtent();
			}
			picture = FitPicture(rect, {static_cast<float>(extent.width), static_cast<float>(extent.height)}, game && m_wholePixels);
			texture = TextureFor(context, 0, post.GetFinalColorImageView());
			if (static_cast<int>(index) == m_mainPane)
			{
				rendering.SetMainViewOverlays({.debugLines = pane.Shows(kShowDebugLines) || (scene2D && pane.Shows(kShowColliders)), .debugShapes = pane.Shows(kShowColliders), .gameUi = pane.Shows(kShowGameUi)});
			}
		}
		else if (m_viewCamera != nullptr)
		{
			if (settled || pane.extent.width == 0)
			{
				const glm::uvec2 wanted = GameTargetSize(GameSize::Fill, pixels, {});
				pane.extent = {wanted.x, wanted.y};
			}
			extent = pane.extent;
			CameraPreviewService& service = rendering.GetSceneViews()[1 + index];
			service.SetRequest({.enabled = true,
			        .view = m_viewCamera->GetViewMatrix(),
			        .proj = m_viewCamera->GetProjectionMatrix(rect.size.x / rect.size.y),
			        .cameraPos = m_viewCamera->GetPosition(),
			        .nearPlane = m_viewCamera->GetNearPlane(),
			        .extent = extent,
			        .mode = pane.mode,
			        .skybox = !scene2D && !flat,
			        .fog = !scene2D && !flat && pane.Shows(kShowFog),
			        .debugLines = pane.Shows(kShowDebugLines) || (scene2D && pane.Shows(kShowColliders)),
			        .debugShapes = pane.Shows(kShowColliders)});
			texture = TextureFor(context, kFirstPaneSlot + index, service.GetColorView());
		}
		const float aspect = picture.size.x / std::max(picture.size.y, 1.0f);

		ImDrawList* drawList = ImGui::GetWindowDrawList();
		ImGui::PushID(static_cast<int>(index));
		ImGui::PushClipRect(Im(rect.min), Im(rect.Max()), true);
		drawList->AddRectFilled(Im(rect.min), Im(rect.Max()), chrome::U32(chrome::kBg));
		if (texture != 0)
		{
			drawList->AddImage(ImTextureRef(static_cast<ImTextureID>(texture)), Im(picture.min), Im(picture.Max()));
		}

		const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && rect.Contains(MousePos());
		if (game)
		{
			m_gameAspect = aspect;
			m_mouseOverGame |= hovered && picture.Contains(MousePos());
			const ImVec2 origin = ImGui::GetWindowViewport()->Pos;
			context.Get<Input>().SetMouseViewportTransform(picture.min - glm::vec2{origin.x, origin.y}, picture.size, {static_cast<float>(extent.width), static_cast<float>(extent.height)});
		}

		bool overGizmo = false;
		if (!game && m_viewCamera != nullptr)
		{
			if (pane.Shows(kShowGrid))
			{
				DrawFlatGrid(picture.min, picture.size, aspect);
			}
			if (active)
			{
				DrawCollider2DHandles(context, picture.min, picture.size, aspect);
				HandleTilePainting(context, picture.min, picture.size, aspect);
			}
			DrawSpriteOutlines(context, picture.min, picture.size, aspect);
			if (pane.Shows(kShowLights))
			{
				DrawLightIcons(context, picture.min, picture.size, aspect);
			}
			if (pane.Shows(kShowCameras))
			{
				DrawCameraGizmos(context, picture.min, picture.size, aspect);
			}
			if (active)
			{
				m_hoveredBone.clear();
			}
			if (active && pane.Shows(kShowHandles) && !context.Get<BonePosing>().bones.empty())
			{
				// Also while the button is down, or the click would end on no bone.
				const bool pointing = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && rect.Contains(MousePos());
				DrawBones(context.Get<BonePosing>(), picture.min, picture.size, aspect, pointing);
			}
			if (active && pane.Shows(kShowHandles) && DrawTransformGizmo(context, picture.min, picture.size, aspect))
			{
				const bool steering = ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle);
				overGizmo = hovered && ((ImGuizmo::IsUsingAny() && ImGui::IsMouseDown(ImGuiMouseButton_Left)) || (ImGuizmo::IsOver() && !steering));
			}
		}

		// Not over the gizmo: a hitbox there steals its hover and stops the drag. And not over
		// the running game, which reads the mouse itself.
		if (!overGizmo && !(game && playing))
		{
			ImGui::SetCursorScreenPos(Im(rect.min));
			ImGui::SetNextItemAllowOverlap();
			ImGui::InvisibleButton("SceneViewportInput", Im(rect.size), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
			if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !m_collider2DMouseCapture && !m_tilePaintCapture && (!alone || m_fillPane != kNoPane))
			{
				ToggleFill(index);
			}
			if (!game && m_viewCamera != nullptr)
			{
				AcceptTextureDrop(context, picture.min, picture.size, aspect);
				if (view == PaneView::Editor && !scene2D)
				{
					NavigateFree(index);
				}
				else if (view != PaneView::SceneCamera)
				{
					NavigateFlat(pane, flat, picture.min, picture.size, aspect);
				}
				HandleViewportPicking(context, picture.min, picture.size, aspect);
			}
		}
		const bool frameKey = active && hovered && ImGui::IsKeyPressed(shortcuts::kFrameSelection.key, false) && !ImGui::GetIO().WantTextInput && !ImGui::IsMouseDown(ImGuiMouseButton_Right);
		const bool frameAsked = m_framePane == static_cast<int>(index);
		if (frameAsked)
		{
			m_framePane = kNoPane;
		}
		if ((frameKey || frameAsked) && !game && view != PaneView::SceneCamera && m_viewCamera != nullptr)
		{
			FrameSelection(context, pane, flat);
		}

		if (active && !game)
		{
			DrawCameraThumbnail(context, rect);
		}
		if (view == PaneView::Editor && !scene2D && m_viewCamera != nullptr)
		{
			DrawOrientation(rect, index);
		}
		DrawPaneNotes(context, index, rect, picture, extent);
		DrawPaneHeader(context, index, rect, alone);
		if (active && !alone)
		{
			drawList->AddRect(Im(rect.min), Im(rect.Max()), chrome::U32(chrome::kAccent), 0.0f, 0, 1.5f);
		}
		ImGui::PopClipRect();
		ImGui::PopID();
	}

	void ViewportPanel::OnImGui(app::LayerContext& context)
	{
		AE_PROFILE_ZONE();

		// Every pane asks again for what it needs, so a hidden one costs nothing.
		DisableExtraViews(context);
		m_mouseOverGame = false;
		m_collider2DMouseCapture = false;
		m_tilePaintCapture = false;
		ApplyDebugToggles(context.Get<World>());

		auto& input = context.Get<Input>();
		// The editor's cameras are steered from here, never through the game's input.
		input.SetMouseViewportInputActive(false);

		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		const bool shown = BeginWindow({}, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
		ImGui::PopStyleVar();
		const bool playing = Playing(context);
		if (shown)
		{
			DrawToolbar(context);
			const ImVec2 cursor = ImGui::GetCursorScreenPos();
			const ImVec2 room = ImGui::GetContentRegionAvail();
			const ViewRect area{{cursor.x, cursor.y}, glm::max(glm::vec2{room.x, room.y}, glm::vec2{2.0f})};

			const std::vector<std::size_t> visible = VisiblePanes();
			const bool alone = visible.size() == 1;
			auto rects = LayoutPanes(m_layout, area, m_split, kPaneGap);
			if (m_fillPane != kNoPane)
			{
				rects[visible.front()] = area;
			}

			// A press or a turn of the wheel makes that view the active one. A locked cursor
			// belongs to the game, wherever ImGui thinks it is.
			const bool pressed = ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right) || ImGui::IsMouseClicked(ImGuiMouseButton_Middle);
			if (pressed && !input.IsCursorLocked() && ImGui::IsWindowHovered())
			{
				for (const std::size_t index: visible)
				{
					if (rects[index].Contains(MousePos()))
					{
						m_activePane = index;
						if (playing)
						{
							// Clicking the game hands it the mouse and keyboard, and clicking
							// another view takes them back.
							input.SetGameOwnsInput(ViewOf(m_panes[index], context.Get<World>()) == PaneView::Game);
						}
					}
				}
			}
			const bool gameHasKeys = playing && ViewOf(m_panes[m_activePane], context.Get<World>()) == PaneView::Game;
			if (!gameHasKeys && ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(shortcuts::kFillView.key, false) && !ImGui::GetIO().WantTextInput && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows))
			{
				ToggleFill(m_activePane);
			}

			for (const std::size_t index: visible)
			{
				DrawPane(context, index, rects[index], alone);
			}
			if (!alone)
			{
				DrawDividers(area);
			}
		}

		// The game's pointer belongs to the game: it exists inside a live play session, over the game
		// image, and nowhere else. Decided here because this is the only place that knows both facts.
		if (auto* cursor = context.TryGet<aether::ui::CursorService>())
		{
			cursor->SetSuppressed(!(playing && m_mouseOverGame));
		}
		ImGui::End();
	}
} // namespace aether::editor
