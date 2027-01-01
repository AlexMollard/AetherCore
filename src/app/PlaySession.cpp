#include "PlaySession.hpp"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "PlayState.hpp"
#include "ProjectScripting.hpp"
#include "RuntimeProjectSettings.hpp"
#include "editor/EditorProjectContext.hpp"
#include "utils/SettingsService.hpp"
#include "utils/Logger.hpp"
#include "animation/SpriteAnimationSystem.hpp"
#include "assets/AssetManager.hpp"
#include "audio/AudioSubsystem.hpp"
#include "assets/TileAssetStore.hpp"
#include "SceneSelection.hpp"
#include "editor/UndoStack.hpp"
#include "net/NetworkContext.hpp"
#include "rendering/Renderer.hpp"
#include "scene/SceneSerializer.hpp"
#include "scene/SceneSubsystem.hpp"
#include "platform/Input.hpp"
#include "scene/World.hpp"
#include "scripting/CSharpScriptingSubsystem.hpp"
#include "scripting/RustScriptingSubsystem.hpp"
#include "GameplayPrerequisites.hpp"
#include "systems/ScriptComponentSystem.hpp"

namespace aether::app
{
	namespace
	{
		// thread once the async script build has succeeded and scripts are loaded,
		void EnterPlayingMode(LayerContext& context, PlayState& playState, AssetManager& assets)
		{
			World& world = context.Get<World>();
			playState.stopSnapshot = scene::CaptureScene(world, assets.GetMaterialRegistry(), assets.GetTextureRegistry(), context.TryGet<Renderer>());
			if (const auto* scenes = context.TryGet<SceneSubsystem>())
			{
				playState.stopSceneName = scenes->GetCurrentScene();
			}
			if (const auto* selection = context.TryGet<aether::editor::SceneSelection>())
			{
				playState.stopSelection = selection->All();
				playState.stopSelectionPrimary = selection->Primary();
			}
			else
			{
				playState.stopSelection.clear();
				playState.stopSelectionPrimary = {};
			}
			if (auto* spriteAnimations = context.TryGet<SpriteAnimationSystem>())
			{
				spriteAnimations->ResetForPlay(world);
			}
			// Snapshot tile cells too - they live in shared assets, not the ECS, so a
			// script painting during play would otherwise persist past Stop.
			if (auto* tiles = context.TryGet<TileAssetStore>())
			{
				playState.tileStopSnapshot = tiles->SnapshotTileMaps();
			}
			// The game owns mouse/keyboard input for the editor's own panels from the first
			// frame of Play - see Input::GameOwnsInput's own doc comment. Independent of
			// cursor lock: a menu-driven game that never locks still needs this, or its
			// menus are competing with File Explorer for the same click from frame one.
			if (auto* input = context.TryGet<Input>())
			{
				input->SetGameOwnsInput(true);
			}
			playState.SetMode(PlayState::Mode::Playing);
			if (const auto prepare = std::exchange(playState.prepare, {}))
			{
				prepare(context);
			}
		}
	} // namespace

	Expected<void> ValidatePlaySessionGameplay(const ServiceContainer& services)
	{
		const auto* selected = services.TryGet<ProjectScriptingSettings>();
		const auto activeLanguage = selected != nullptr ? selected->language : GameplayLanguage::CSharp;
		const auto* project = services.TryGet<EditorProjectContext>();
		const auto* settings = services.TryGet<SettingsService>();
		auto current = ValidateProjectGameplaySelection(project != nullptr ? project->root : std::filesystem::path{}, activeLanguage,
		        settings != nullptr ? std::optional<std::string_view>(settings->Get().scripting.language) : std::nullopt);
		if (!current)
		{
			return std::unexpected(current.error());
		}
		if (activeLanguage == GameplayLanguage::Rust)
		{
			const auto prerequisites = BuildGameplayPrerequisiteReport(activeLanguage, InspectGameplayPrerequisites(activeLanguage));
			if (prerequisites.status == aether::scripting::AgentJobStatus::Failed)
			{
				AE_UNEXPECTED(AetherError::Engine(prerequisites.diagnostics.front().message));
			}
		}
		return {};
	}

	bool StartPlaySession(LayerContext& context, std::function<void(LayerContext&)> prepare)
	{
		if (auto gameplay = ValidatePlaySessionGameplay(context.services); !gameplay)
		{
			AE_ERROR(LogCategory::App, "{}", gameplay.error().message);
			return false;
		}
		auto* playState = context.TryGet<PlayState>();
		auto* assets = context.TryGet<AssetManager>();
		if (playState == nullptr || assets == nullptr || playState->IsPlaying() || playState->IsCompiling())
		{
			return false;
		}
		// Takes the place of one left by a start whose build failed.
		playState->prepare = std::move(prepare);

		// Recompile project shaders (editor-provided hook) so shader edits are picked up on Play,
		// the same way the C# scripts are rebuilt below. Refreshing the overlay bumps the shader
		// generation, which makes the renderer rebuild effect pipelines from the fresh .spv.
		if (auto* shaderHook = context.TryGet<ProjectShaderRecompileHook>(); shaderHook != nullptr && shaderHook->recompile)
		{
			shaderHook->recompile();
		}

		if (auto* rust = context.TryGet<scripting::RustScriptingSubsystem>())
		{
			if (!rust->BeginRebuild()) { return false; }
			playState->SetMode(PlayState::Mode::Compiling);
			return true;
		}
		if (auto* scripting = context.TryGet<scripting::CSharpScriptingSubsystem>())
		{
			// Kick the rebuild off on a worker thread and enter Compiling. The editor
			scripting->BeginRebuildFromSource();
			playState->SetMode(PlayState::Mode::Compiling);
			return true;
		}

		EnterPlayingMode(context, *playState, *assets);
		return true;
	}

	void UpdatePlaySession(LayerContext& context)
	{
		auto* playState = context.TryGet<PlayState>();
		if (playState == nullptr || !playState->IsCompiling())
		{
			return;
		}

		if (auto* rust = context.TryGet<scripting::RustScriptingSubsystem>())
		{
			const auto status = rust->PollRebuild();
			if (status == scripting::RustScriptingSubsystem::BuildStatus::Running) { return; }
			if (status == scripting::RustScriptingSubsystem::BuildStatus::Succeeded)
			{
				if (auto* system = context.TryGet<ScriptComponentSystem>()) { system->Invalidate(context.Get<World>()); }
				if (const auto loaded = rust->LoadBuiltModule(); loaded)
				{
					if (auto* assets = context.TryGet<AssetManager>()) { EnterPlayingMode(context, *playState, *assets); }
				}
				else { playState->SetMode(PlayState::Mode::Editing); }
			}
			else { playState->SetMode(PlayState::Mode::Editing); }
			rust->ClearRebuild();
			return;
		}
		auto* scripting = context.TryGet<scripting::CSharpScriptingSubsystem>();
		auto* assets = context.TryGet<AssetManager>();
		if (scripting == nullptr || assets == nullptr)
		{
			playState->SetMode(PlayState::Mode::Editing);
			return;
		}

		using BuildStatus = scripting::CSharpScriptingSubsystem::BuildStatus;
		std::string buildError;
		switch (scripting->PollRebuildStatus(buildError))
		{
			case BuildStatus::Running:
				return;

			case BuildStatus::Idle:
				playState->SetMode(PlayState::Mode::Editing);
				return;

			case BuildStatus::Failed:
				scripting->ReportScriptError("Script rebuild failed:\n" + buildError);
				scripting->ClearRebuild();
				playState->SetMode(PlayState::Mode::Editing);
				return;

			case BuildStatus::Succeeded:
				scripting->ClearRebuild();
				if (scripting->IsAvailable())
				{
					scripting->ClearErrors();
					scripting->LoadScripts();
				}
				EnterPlayingMode(context, *playState, *assets);
				return;
		}
	}

	bool StopPlaySession(LayerContext& context)
	{
		auto* playState = context.TryGet<PlayState>();
		if (playState == nullptr)
		{
			return false;
		}

		if (playState->IsCompiling())
		{
			if (auto* rust = context.TryGet<scripting::RustScriptingSubsystem>()) { rust->ClearRebuild(); }
			if (auto* scripting = context.TryGet<scripting::CSharpScriptingSubsystem>())
			{
				scripting->ClearRebuild();
			}
			playState->SetMode(PlayState::Mode::Editing);
			return true;
		}

		if (!playState->IsPlaying())
		{
			return false;
		}

		// Drop any synthetic keys/mouse a headless playtest was holding so they don't
		// leak into edit mode. The cursor lock goes with them: a script's request must not
		// survive into edit mode or leak into the very first frame of the next Play
		// session before that session's own OnStart has a chance to ask again. Input
		// ownership goes with them too, for the identical reason - the editor must own
		// its own panels the instant Play stops, not whatever GameOwnsInput happened to
		// be at the moment Stop was pressed.
		if (auto* input = context.TryGet<Input>())
		{
			input->ClearSyntheticKeys();
			input->ClearSyntheticMouse();
			input->RequestCursorLock(false);
			input->SetCursorLocked(false);
			input->SetGameOwnsInput(false);
			input->StopRumble();
		}

		World& world = context.Get<World>();
		auto* selection = context.TryGet<aether::editor::SceneSelection>();
		std::vector<Entity> selectionToRestore = playState->stopSelection;
		Entity primaryToRestore = playState->stopSelectionPrimary;
		if (selection != nullptr && !selection->All().empty())
		{
			selectionToRestore = selection->All();
			primaryToRestore = selection->Primary();
		}

		playState->SetMode(PlayState::Mode::Editing);

		// The scene is about to be snapshotted back: no sound of the dead
		// session may survive it (looping ambience would play over edit mode
		// forever). Level music goes with it - PlayMusic state is play state.
		if (auto* audio = context.TryGet<aether::audio::AudioSubsystem>())
		{
			audio->StopAllVoices();
			audio->SetSuspended(false);
		}

		if (auto* scriptSystem = context.TryGet<ScriptComponentSystem>())
		{
			scriptSystem->Invalidate(world);
		}

		// A NET SESSION IS RUNTIME STATE AND MUST NOT OUTLIVE PLAY, exactly like the
		// script instances torn down above and the scene restored below. Left running,
		// the next Play in this process is silently still a client: Net.IsClient and
		// Net.IsConnected are both still true, so a game takes its client branch and
		// spawns nothing, and an editor that has ever joined a host can never go back to
		// single-player without a restart.
		//
		// Through Stop(), never by dropping the socket. Stop is what gives back the 2D
		// bodies this peer took off local simulation (a player character left kinematic
		// never falls again), destroys the entities the session spawned rather than
		// leaving them to be duplicated by the next join, and tells the other peers the
		// session ended on purpose. A bare Disconnect would leave every one of those
		// behind.
		//
		// Placed after Invalidate so no live script instance is holding an entity Stop
		// is about to destroy, and before the scene restore so the restore sees a world
		// with no session leftovers in it. Generic: nothing here knows what game is
		// playing, only that its session ends when play does.
		if (auto* network = context.TryGet<aether::net::NetworkContext>())
		{
			network->Stop(world);
			// And the verdict on the link that just ended goes with it. Stop deliberately
			// keeps the reason - a game reads it after the session is already gone - but
			// it describes a link in a world that no longer exists, and a game asking
			// "why did my session end?" on the NEXT Play must not be answered by the
			// last one.
			network->SetDisconnectReason({});
		}

		if (playState->stopSnapshot)
		{
			const auto& snapshot = *playState->stopSnapshot;
			const std::vector<Entity> restored = scene::RestoreSceneInPlace(snapshot, world, scene::MakeApplySceneDeps(context.services));
			const auto remapRestored = [&snapshot, &restored](Entity e)
			{
				for (std::size_t i = 0; i < snapshot.entities.size() && i < restored.size(); ++i)
				{
					if (snapshot.entities[i].entityId == e.id)
					{
						return restored[i];
					}
				}
				return e;
			};
			for (Entity& e: selectionToRestore)
			{
				e = remapRestored(e);
			}
			primaryToRestore = remapRestored(primaryToRestore);
			// The undo/redo history addresses the same pre-play entity ids the remap above
			// just walked. RestoreSceneInPlace keeps ids that stayed live but recreates
			// anything destroyed mid-play under a fresh one, so once any id moved, a
			// recorded command can hit the wrong entity (or a dead one) on the next
			// Ctrl+Z. IEditorCommand exposes no id remap, so drop the history in that
			// case - but NOT via editor::ResetEditHistory: that is for a REPLACED document
			// and pins cleanDepth = 0, which would report outstanding pre-play edits as
			// saved (the one thing the unsaved-changes tracking must never do; see
			// UndoStack.hpp). Clear() + MarkUnsaved() keeps the truth instead: the restored
			// document differs from disk by exactly what it differed by before Play. When
			// no id moved the history is still valid and stays usable across the session.
			bool idsShifted = false;
			for (std::size_t i = 0; i < snapshot.entities.size() && i < restored.size(); ++i)
			{
				if (snapshot.entities[i].entityId != restored[i].id)
				{
					idsShifted = true;
					break;
				}
			}
			if (idsShifted)
			{
				if (auto* undo = context.services.TryGet<editor::UndoStack>())
				{
					const bool hadUnsavedChanges = undo->HasUnsavedChanges();
					undo->Clear();
					if (hadUnsavedChanges)
					{
						undo->MarkUnsaved();
					}
				}
			}
			playState->stopSnapshot.reset();
			// A script may have switched scenes mid-play; the snapshot restore
			// brings back the edited scene, so the name must follow it.
			if (auto* scenes = context.TryGet<SceneSubsystem>())
			{
				scenes->SetCurrentScene(playState->stopSceneName);
			}
		}
		// Revert any tile edits a script made during play (mirrors the ECS restore).
		// Wholesale swap: play-time paints undo, maps loaded during play drop out.
		if (auto* tiles = context.TryGet<TileAssetStore>())
		{
			tiles->RestoreTileMaps(std::move(playState->tileStopSnapshot));
		}
		playState->tileStopSnapshot.clear();

		playState->stopSelection.clear();
		playState->stopSelectionPrimary = {};

		if (selection != nullptr)
		{
			selection->Replace(std::move(selectionToRestore), primaryToRestore);
			selection->Prune(world);
		}
		return true;
	}

	bool TogglePlaySession(LayerContext& context)
	{
		const auto* playState = context.TryGet<PlayState>();
		if (playState == nullptr)
		{
			return false;
		}
		return (playState->IsPlaying() || playState->IsCompiling()) ? StopPlaySession(context) : StartPlaySession(context);
	}

	bool PausePlaySession(LayerContext& context)
	{
		auto* playState = context.TryGet<PlayState>();
		if (playState == nullptr || !playState->IsPlaying())
		{
			return false;
		}
		if (auto* input = context.TryGet<Input>())
		{
			input->StopRumble();
		}
		playState->SetPaused(true);
		if (auto* audio = context.TryGet<aether::audio::AudioSubsystem>())
		{
			audio->SetSuspended(true);
		}
		return true;
	}

	bool ResumePlaySession(LayerContext& context)
	{
		auto* playState = context.TryGet<PlayState>();
		if (playState == nullptr || !playState->IsPlaying())
		{
			return false;
		}
		playState->SetPaused(false);
		if (auto* audio = context.TryGet<aether::audio::AudioSubsystem>())
		{
			audio->SetSuspended(false);
		}
		return true;
	}

	bool TogglePausePlaySession(LayerContext& context)
	{
		auto* playState = context.TryGet<PlayState>();
		if (playState == nullptr || !playState->IsPlaying())
		{
			return false;
		}
		playState->SetPaused(!playState->IsPaused());
		if (auto* input = context.TryGet<Input>(); input != nullptr && playState->IsPaused())
		{
			input->StopRumble();
		}
		if (auto* audio = context.TryGet<aether::audio::AudioSubsystem>())
		{
			audio->SetSuspended(playState->IsPaused());
		}
		return true;
	}

	bool StepPlaySession(LayerContext& context, int frames)
	{
		auto* playState = context.TryGet<PlayState>();
		if (playState == nullptr || !playState->IsPlaying())
		{
			return false;
		}
		// A step only makes sense against a frozen sim, so pause first if needed.
		if (!playState->IsPaused())
		{
			playState->SetPaused(true);
			if (auto* input = context.TryGet<Input>())
			{
				input->StopRumble();
			}
		}
		playState->RequestStep(frames);
		return true;
	}
} // namespace aether::app
