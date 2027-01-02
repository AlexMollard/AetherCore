#include "AetherCore.hpp"

#ifdef _WIN32
# include <process.h>
#else
# include <unistd.h>
#endif
#include "editor/ControlMethods.hpp"
#include "editor/ControlDiagnostics.hpp"
#include "editor/ControlSchema.hpp"

#include "imgui/UiAutomationMethods.hpp"
#include "scene/Hierarchy.hpp"
#include "ui/UiComponents.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <future>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

#include "PlaySession.hpp"
#include "PlayState.hpp"
#include "GameplayPrerequisites.hpp"
#include "RuntimeProjectSettings.hpp"
#include "scripting/CSharpScriptingSubsystem.hpp"
#include "scripting/RustScriptingSubsystem.hpp"
#include "assets/AssetManager.hpp"
#include "camera/Camera.hpp"
#include "camera/CameraManager.hpp"
#include "EditorDragDrop.hpp"
#include "io/FileSystem.hpp"
#include "debug/ComponentDrawers.hpp"
#include "debug/EditorCommand.hpp"
#include "debug/EditorWindowActions.hpp"
#include "debug/StartupScene.hpp"
#include "platform/PlatformSubsystem.hpp"
#include "SceneSelection.hpp"
#include "editor/UndoStack.hpp"
#include "editor/ComponentCatalog.hpp"
#include "editor/ComponentFields.hpp"
#include "editor/AutosaveService.hpp"
#include "editor/EditorProjectContext.hpp"
#include "editor/EditorProjectPublisher.hpp"
#include "editor/ModelImport.hpp"
#include "editor/ModelImportPath.hpp"
#include "editor/ReflectionJson.hpp"
#include "gpu/ResourceRegistry.hpp"
#include "io/FileUtil.hpp"
#include "io/PlatformPaths.hpp"
#include "platform/Input.hpp"
#include "rendering/ScreenshotService.hpp"
#include "scene/CameraComponents.hpp"
#include "scene/EcsHelpers.hpp"
#include "scene/reflection/Reflection.hpp"
#include "utils/EngineSettings.hpp"
#include "utils/SettingsService.hpp"
#include "layers/AppLayer.hpp"
#include "rendering/RenderGraph.hpp"
#include "rendering/Renderer.hpp"
#include "rendering/RenderingSubsystem.hpp"
#include "scene/Components.hpp"
#include "scene/Entity.hpp"
#include "scene/Hierarchy.hpp"
#include "scene/LightComponents.hpp"
#include "scene/ModelSpawn.hpp"
#include "scene/SceneSerializer.hpp"
#include "scene/SceneSubsystem.hpp"
#include "scene/SceneWorkflow.hpp"
#include "scripting/SceneContext.hpp"
#include "scene/WorldStreaming.hpp"
#include "scene/World.hpp"
#include "utils/LogRingBuffer.hpp"
#include "utils/LogCategory.hpp"
#include "scene/TransformUtils.hpp"
#include "utils/Logger.hpp"
#include "assets/TileAssetStore.hpp"
#include "utils/ServiceContainer.hpp"
#include "vulkan/RenderGraphStorage.hpp"

namespace aether::editor
{
	using nlohmann::json;

	namespace
	{
		json GameplayPreflightFailure(app::GameplayLanguage language, std::string_view message)
		{
			auto report = app::BuildGameplayPrerequisiteReport(language, app::InspectGameplayPrerequisites(language));
			report.status = ::aether::scripting::AgentJobStatus::Failed;
			report.requiredChecks.push_back({"project-gameplay-selection", ::aether::scripting::AgentJobStatus::Failed});
			report.diagnostics.push_back({.code = "AE_GAMEPLAY_PREFLIGHT_FAILED", .severity = ::aether::scripting::AgentDiagnosticSeverity::Error, .message = std::string(message)});
			const auto serialized = ::aether::scripting::SerializeAgentReport(report);
			return json{{"ok", false}, {"state", "failed"}, {"message", message}, {"report", serialized.value()}};
		}

		constexpr std::size_t kMaxBatchItems = 10'000;
		const json kVec3 = {{"type", "array"}, {"items", {{"type", "number"}}}, {"minItems", 3}, {"maxItems", 3}};

		// One publish at a time, owned here rather than by a panel: the control endpoint has
		// no window to hang state off, and a publish must survive across the many handler
		// calls a caller makes while polling it. Handlers all run on the main loop thread, so
		// only `stage` needs guarding - the publish worker is the other writer.
		struct PublishJob
		{
			std::future<EditorProjectActionResult> future;
			std::atomic<float> completion{0.0f};
			std::mutex mutex;
			std::string stage;
			bool finished = false;
			EditorProjectActionResult result;
		};

		PublishJob& Job()
		{
			static PublishJob job;
			return job;
		}


		json BatchSchema(const json& itemSchema)
		{
			return Obj({{"items", json{{"type", "array"}, {"items", itemSchema}, {"minItems", 1}, {"maxItems", kMaxBatchItems}}}}, {"items"});
		}

		template<typename Operation>
		auto BatchOperation(Operation operation)
		{
			return [operation = std::move(operation)](const json& p, MethodContext& ctx) -> json
			{
				if (!p.contains("items") || !p["items"].is_array())
				{
					return json{{"error", "'items' must be an array"}};
				}
				const json& items = p["items"];
				if (items.empty() || items.size() > kMaxBatchItems)
				{
					return json{{"error", "'items' must contain between 1 and 10000 entries"}};
				}

				// One request, one history entry. Each item records its own command, so without
				// this a 200-entity batch cost 200 Ctrl+Z presses and left the scene in a
				// half-applied state between them.
				UndoStack::ScopedGroup group(ctx.services.TryGet<UndoStack>(), "Batch edit");

				json results = json::array();
				std::size_t succeeded = 0;
				for (std::size_t index = 0; index < items.size(); ++index)
				{
					json result;
					try
					{
						result = operation(items[index], ctx);
					}
					catch (const std::exception& ex)
					{
						AE_WARN(LogCategory::App, "Batch operation item {} threw: {}", index, ex.what());
						result = json{{"error", ex.what()}};
					}
					result["index"] = index;
					if (!result.contains("error"))
					{
						++succeeded;
					}
					results.push_back(std::move(result));
				}
				return json{{"requested", items.size()}, {"succeeded", succeeded}, {"failed", items.size() - succeeded}, {"results", std::move(results)}};
			};
		}

		// stable, unique id the endpoint exposes (callers never pass the source site).
		std::string LogicalTexName(const std::string& debugName)
		{
			const std::size_t paren = debugName.rfind(" (");
			return paren == std::string::npos ? debugName : debugName.substr(0, paren);
		}

		// An id no live registry can hold: entity handles are 32-bit and it takes four
		// billion entities to make 0xFFFFFFFF a real one. Garbage wire ids map here so
		// every caller's existing validity check rejects them.
		constexpr std::uint32_t kInvalidWireEntityId = std::numeric_limits<std::uint32_t>::max();

		// Entity ids are 32-bit and 0 is the engine's null. A wire id outside [0, 2^32)
		// used to wrap through the cast - -1 became 0xFFFFFFFF, 2^32 + n truncated to
		// entity n - silently retargeting the call onto whatever entity happened to hold
		// the wrapped id. Reject instead: garbage (wrong type, negative, too large)
		// becomes kInvalidWireEntityId, an absent key stays the null id 0.
		std::uint32_t IdOf(const json& p, const char* key = "id")
		{
			if (!p.contains(key))
			{
				return 0;
			}
			const json& id = p[key];
			if (!id.is_number_integer())
			{
				return kInvalidWireEntityId;
			}
			const std::int64_t value = id.get<std::int64_t>();
			return value >= 0 && value <= static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max()) ? static_cast<std::uint32_t>(value) : kInvalidWireEntityId;
		}

		// The collider shapes and Trigger Volume are ways to add one component, "Collider".
		std::string FieldsTypeOf(const std::string& type)
		{
			return type == "Box Collider" || type == "Sphere Collider" || type == "Capsule Collider" || type == "Cylinder Collider" || type == "Trigger Volume" ? "Collider" : type;
		}

		json NoEditableFields(const std::string& type)
		{
			if (type == "Script")
			{
				return json{{"error", "scripts have their own methods: read them with scene.scripts, attach one with scene.add_script, change its properties with scene.set_script"}};
			}
			return json{{"error", "component '" + type + "' has no editable fields"}};
		}

		std::string Lower(std::string text)
		{
			std::ranges::transform(text, text.begin(), [](const unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return text;
		}

		glm::vec3 ReadVec3(const json& obj, const char* key, glm::vec3 fallback)
		{
			if (!obj.contains(key) || !obj[key].is_array() || obj[key].size() != 3)
			{
				return fallback;
			}
			const auto& a = obj[key];
			return glm::vec3(a[0].get<float>(), a[1].get<float>(), a[2].get<float>());
		}

		json Vec3ToJson(const glm::vec3& v)
		{
			return json::array({v.x, v.y, v.z});
		}

		json ErrNoScene()
		{
			return json{{"error", "no scene subsystem"}};
		}

		// Naming the id matters when a call carries several: a bare "no such entity"
		// on a reparent left the caller guessing which of child/parent was stale.
		json ErrNoEntity(Entity entity)
		{
			return json{{"error", "no such entity #" + std::to_string(entity.id) + " (call scene.entities to list the live ones)"}};
		}

		const char* SceneKindName(SceneKind kind)
		{
			switch (kind)
			{
				case SceneKind::Scene2D:
					return "2d";
				case SceneKind::Mixed:
					return "mixed";
				case SceneKind::Scene3D:
				default:
					return "3d";
			}
		}

		const char* LogLevelName(LogLevel level)
		{
			switch (level)
			{
				case LogLevel::Error:
					return "error";
				case LogLevel::Warn:
					return "warn";
				case LogLevel::Info:
					return "info";
				case LogLevel::Verbose:
				default:
					return "verbose";
			}
		}

		std::optional<LogLevel> ParseLogLevel(std::string_view name)
		{
			if (name == "verbose")
			{
				return LogLevel::Verbose;
			}
			if (name == "info")
			{
				return LogLevel::Info;
			}
			if (name == "warn")
			{
				return LogLevel::Warn;
			}
			if (name == "error")
			{
				return LogLevel::Error;
			}
			return std::nullopt;
		}

		bool ContainsInsensitive(std::string_view text, std::string_view needle)
		{
			return std::ranges::search(text, needle, [](char lhs, char rhs) { return std::tolower(static_cast<unsigned char>(lhs)) == std::tolower(static_cast<unsigned char>(rhs)); }).begin() != text.end();
		}

	} // namespace

	namespace
	{
		// The producer loop's measured period, or 0 when the engine is not reachable.
		float LoopFrameMs(ServiceContainer& services)
		{
			auto* engine = services.TryGet<AetherCore>();
			return engine != nullptr ? engine->MedianFrameMs() : 0.0f;
		}
	}

	std::vector<ControlMethod> BuildControlMethods()
	{
		std::vector<ControlMethod> methods;

		methods.push_back({"info",
		        "engine_info",
		        "Live editor summary: current scene name and kind, entity count, frame index, fps, and any connected gamepads with their live stick/trigger/button state - the first thing to check when a controller seems dead.",
		        false,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        std::size_t count = 0;
			        if (scenes != nullptr)
			        {
				        for ([[maybe_unused]] auto e: scenes->GetWorld().View<NameComponent>())
				        {
					        ++count;
				        }
			        }
			        // Connected pads only, so this stays empty and quiet on a machine with no
			        // controller. "Is it even detected?" is the first question when a gamepad
			        // seems dead, and the answer is otherwise invisible from outside the process.
			        json gamepads = json::array();
			        if (auto* input = ctx.services.TryGet<Input>(); input != nullptr)
			        {
				        static constexpr std::array<const char*, 15> kButtonNames{
				                "a", "b", "x", "y", "lb", "rb", "back", "start", "guide", "lthumb", "rthumb", "dpad_up", "dpad_right", "dpad_down", "dpad_left"};
				        for (int slot = 0; slot < 4; ++slot)
				        {
					        if (!input->IsGamepadConnected(slot))
					        {
						        continue;
					        }
					        json held = json::array();
					        for (std::size_t b = 0; b < kButtonNames.size(); ++b)
					        {
						        if (input->IsGamepadButtonDown(static_cast<aether::GamepadButton>(b), slot))
						        {
							        held.push_back(kButtonNames[b]);
						        }
					        }
					        const glm::vec2 ls = input->GetGamepadStick(aether::GamepadStick::Left, slot);
					        const glm::vec2 rs = input->GetGamepadStick(aether::GamepadStick::Right, slot);
					        gamepads.push_back(json{{"slot", slot},
					                {"name", std::string(input->GetGamepadName(slot))},
					                {"leftStick", json::array({ls.x, ls.y})},
					                {"rightStick", json::array({rs.x, rs.y})},
					                {"leftTrigger", input->GetGamepadTrigger(aether::GamepadTrigger::Left, slot)},
					                {"rightTrigger", input->GetGamepadTrigger(aether::GamepadTrigger::Right, slot)},
					                {"buttons", held}});
				        }
			        }

			        const auto* playState = ctx.services.TryGet<app::PlayState>();
			        const char* mode = "editing";
			        bool paused = false;
			        double playElapsed = 0.0;
			        std::uint64_t playFrame = 0;
			        float speed = 1.0f;
			        if (playState != nullptr)
			        {
				        paused = playState->IsPaused();
				        mode = playState->IsPlaying() ? (paused ? "paused" : "playing") : (playState->IsCompiling() ? "compiling" : "editing");
				        playElapsed = playState->PlayElapsedSeconds();
				        playFrame = playState->PlayFrameCount();
				        speed = playState->TimeScale();
			        }
			        // The loop's own rate. ctx.fps comes from the simulation delta, which is snapped
			        // to the display cadence and therefore reads ~60 however fast the producer is
			        // actually running - the exact case worth being able to see.
			        const float loopFrameMs = LoopFrameMs(ctx.services);
			        auto* engineForIdle = ctx.services.TryGet<AetherCore>();
			        const auto* identityProject = ctx.services.TryGet<app::EditorProjectContext>();
			        const auto* identitySettings = ctx.services.TryGet<SettingsService>();
			        const auto* identityWindow = ctx.services.TryGet<Window>();
			        const auto* identityInput = ctx.services.TryGet<Input>();
			        const std::u8string identityRoot = identityProject != nullptr ? identityProject->root.generic_u8string() : std::u8string{};
			        return json{{"pid", static_cast<std::uint64_t>(
#ifdef _WIN32
			                _getpid()
#else
			                getpid()
#endif
			                )},
			                {"projectRoot", std::string(identityRoot.begin(), identityRoot.end())},
			                {"agentName", io::PlatformPaths::AgentSessionName()},
			                {"agentSession", io::PlatformPaths::IsAgentSession()},
			                {"background", io::PlatformPaths::IsAgentSession() && io::PlatformPaths::ReadEnvironmentVariable("AETHER_AGENT_BACKGROUND") == "1"},
			                {"windowTitle", identityWindow != nullptr ? identityWindow->Title() : ""},
			                {"windowVisible", identityWindow != nullptr && identityWindow->IsVisible()},
			                {"cursorLocked", identityInput != nullptr && identityInput->IsCursorLocked()},
			                {"cursorLockRequested", identityInput != nullptr && identityInput->IsCursorLockRequested()},
			                {"osCursorVisible", identityInput == nullptr || identityInput->IsOsCursorVisible()},
			                {"gameOwnsInput", identityInput != nullptr && identityInput->GameOwnsInput()},
			                {"editorModalInputBlocked", identityInput != nullptr && identityInput->IsEditorModalInputBlocked()},
			                {"autosaveEnabled", !io::PlatformPaths::IsAgentSession() && (identitySettings == nullptr || identitySettings->Get().app.autosaveSeconds > 0)},
			                {"cleanupRequired", io::PlatformPaths::IsAgentSession()},
			                {"frame", ctx.frameIndex},
			                {"fps", ctx.fps},
			                {"frameMs", loopFrameMs},
			                {"loopFps", loopFrameMs > 0.0f ? 1000.0f / loopFrameMs : 0.0f},
			                {"idleThrottled", engineForIdle != nullptr && engineForIdle->IsIdleThrottled()},
			                {"idleAllowed", engineForIdle != nullptr && engineForIdle->IsIdleThrottleAllowed()},
			                {"sinceActivity", engineForIdle != nullptr ? engineForIdle->SecondsSinceActivity() : 0.0f},
			                // Measured input-to-photon: latch to the flip that actually showed it.
			                {"latchToFlipMs", engineForIdle != nullptr ? engineForIdle->LatchToFlipMs() : 0.0f},
			                // Latency and frame-rate samples mean different things focused and not.
			                {"focused", engineForIdle != nullptr && engineForIdle->IsWindowFocused()},
			                // Monotonic: bracket a benchmark with two reads and discard the sample
			                // if this moved.
			                {"focusChanges", engineForIdle != nullptr ? engineForIdle->FocusChangeCount() : 0u},
			                {"scene", scenes != nullptr ? scenes->GetCurrentScene() : ""},
			                {"sceneKind", scenes != nullptr ? SceneKindName(scenes->GetWorld().GetSceneKind()) : "unknown"},
			                {"entities", count},
			                {"playState", mode},
			                {"paused", paused},
			                {"playElapsed", playElapsed},
			                {"playFrame", playFrame},
			                {"speed", speed},
			                {"gamepads", gamepads}};
		        }});

		methods.push_back({"project.gameplay_capabilities", "gameplay_capabilities",
		        "Inspect a project's gameplay language/profile and prerequisites. Defaults to the open project. Desktop Rust execution uses Cargo and the safe SDK.",
		        false, Obj({{"root", StrProp()}, {"language", json{{"type", "string"}, {"enum", {"csharp", "rust"}}}}}),
		        [](const json& params, MethodContext& ctx) -> json
		        {
			        std::filesystem::path root = params.value("root", std::string{});
			        if (root.empty() && !params.contains("language"))
			        {
				        if (const auto* project = ctx.services.TryGet<app::EditorProjectContext>()) { root = project->root; }
			        }
			        return app::DescribeProjectGameplayCapabilities(root, params.value("language", std::string{}));
		        }});

		methods.push_back({"project.gameplay_status",
		        "gameplay_status",
		        "Poll the current Rust build/load report and runtime diagnostics. Compilation failure never enters Play. C# returns its capabilities; its existing scripting diagnostics remain available through engine_info and console logs.",
		        false,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        if (auto* rust = ctx.services.TryGet<app::scripting::RustScriptingSubsystem>())
			        {
				        auto report = rust->Report();
				        if (report.status == ::aether::scripting::AgentJobStatus::Passed)
				        {
					        for (const auto& diagnostic: rust->Host().Diagnostics())
					        {
						        report.diagnostics.push_back(diagnostic);
						        if (diagnostic.severity == ::aether::scripting::AgentDiagnosticSeverity::Error)
						        {
							        report.status = ::aether::scripting::AgentJobStatus::Failed;
							        report.phase = "runtime";
						        }
					        }
				        }
				        const auto serialized = ::aether::scripting::SerializeAgentReport(report);
				        if (!serialized)
				        {
					        return json{{"error", serialized.error().message}};
				        }
				        return json{{"language", "rust"}, {"available", rust->Host().Gameplay().IsAvailable()}, {"report", *serialized}};
			        }
			        return app::DescribeGameplayCapabilities(app::GameplayLanguage::CSharp);
		        }});

		methods.push_back({"console.logs",
		        "get_console_log",
		        "Read a bounded tail of the live editor console. Filter by minimumLevel (verbose/info/warn/error), category, message text, or monotonic afterSeq for incremental polling. "
		        "'limit' caps how many entries come back (1-500, default 100) while 'matched' still reports how many the filter actually hit, so counting errors costs one small call rather than the whole tail.",
		        false,
		        Obj({{"limit", json{{"type", "integer"}, {"minimum", 1}, {"maximum", 500}}},
		                {"minimumLevel", json{{"type", "string"}, {"enum", json::array({"verbose", "info", "warn", "error"})}}},
		                {"category", StrProp()},
		                {"contains", StrProp()},
		                {"afterSeq", json{{"type", "integer"}, {"minimum", 0}}}}),
		        [](const json& params, MethodContext&) -> json
		        {
			        const int limit = std::clamp(params.value("limit", 100), 1, 500);
			        const std::string minimumLevelName = params.value("minimumLevel", std::string{"verbose"});
			        const std::optional<LogLevel> minimumLevel = ParseLogLevel(minimumLevelName);
			        if (!minimumLevel.has_value())
			        {
				        return json{{"error", "minimumLevel must be verbose, info, warn, or error"}};
			        }

			        const std::string category = params.value("category", std::string{});
			        const std::string contains = params.value("contains", std::string{});
			        const bool hasAfterSeq = params.contains("afterSeq");
			        const std::uint64_t afterSeq = hasAfterSeq ? params.value("afterSeq", std::uint64_t{0}) : 0;

			        std::vector<LogRingBuffer::Record> records;
			        LogRingBuffer::Get().Snapshot(records);
			        json entries = json::array();
			        std::size_t matched = 0;
			        for (auto it = records.rbegin(); it != records.rend(); ++it)
			        {
				        const LogRingBuffer::Record& record = *it;
				        if (record.level < *minimumLevel || (hasAfterSeq && record.seq <= afterSeq) || (!category.empty() && !ContainsInsensitive(record.category, category)) || (!contains.empty() && !ContainsInsensitive(record.message, contains)))
				        {
					        continue;
				        }
				        ++matched;
				        if (entries.size() >= static_cast<std::size_t>(limit))
				        {
					        continue;
				        }
				        entries.push_back(json{{"seq", record.seq}, {"time", record.time}, {"level", LogLevelName(record.level)}, {"category", record.category}, {"message", record.message}, {"file", std::filesystem::path(record.file).filename().string()}, {"line", record.line}});
			        }
			        std::reverse(entries.begin(), entries.end());
			        return json{{"entries", std::move(entries)},
			                {"matched", matched},
			                {"truncated", matched > static_cast<std::size_t>(limit)},
			                {"oldestSeq", records.empty() ? 0 : records.front().seq},
			                {"latestSeq", records.empty() ? 0 : records.back().seq}};
		        }});

		methods.push_back({"scene.entities",
		        "list_entities",
		        "List every entity in the live scene with id, name, world position, and parent id (0 when it sits at the root). The parent is what makes the list a tree rather than a flat set - without it nothing outside the editor can tell how the scene is nested. "
		        "A big scene is a big reply, so narrow it: 'component' keeps entities with that component (Camera, Rigid Body; names from list_component_types), 'name' keeps names containing that text in any case, and 'limit' caps the rows while 'matched' still counts them all.",
		        false,
		        Obj({{"component", StrProp()}, {"name", StrProp()}, {"limit", json{{"type", "integer"}, {"minimum", 1}}}}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        const std::string component = p.value("component", std::string{});
			        const auto* reflected = reflect::FindComponentType(component);
			        const auto* entry = FindComponent(component);
			        if (!component.empty() && reflected == nullptr && entry == nullptr)
			        {
				        return json{{"error", "unknown component '" + component + "' (names come from list_component_types)"}};
			        }
			        const std::string wanted = Lower(p.value("name", std::string{}));
			        const std::size_t limit = p.contains("limit") ? static_cast<std::size_t>(std::max(1, p["limit"].get<int>())) : std::numeric_limits<std::size_t>::max();

			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        json arr = json::array();
			        std::size_t matched = 0;
			        if (scenes != nullptr)
			        {
				        World& world = scenes->GetWorld();
				        for (auto enttEntity: world.View<NameComponent>())
				        {
					        const Entity entity = World::FromEntt(enttEntity);
					        if (!component.empty() && !(reflected != nullptr ? reflected->tryGetRawConst(world, entity) != nullptr : entry->has(world, entity)))
					        {
						        continue;
					        }
					        if (!wanted.empty() && !Lower(world.Get<NameComponent>(entity).name).contains(wanted))
					        {
						        continue;
					        }
					        if (++matched > limit)
					        {
						        continue;
					        }
					        json e{{"id", entity.id}, {"name", world.Get<NameComponent>(entity).name}};
					        if (const auto* t = world.TryGet<TransformComponent>(entity))
					        {
						        e["position"] = Vec3ToJson(glm::vec3(t->localToWorld[3]));
					        }
					        // 0 rather than absent for a root, so a caller can read the field
					        // unconditionally instead of having to know the difference between
					        // "no parent" and "this build does not report parents".
					        const auto* h = world.TryGet<HierarchyComponent>(entity);
					        e["parent"] = (h != nullptr) ? h->parent.id : 0u;
					        arr.push_back(std::move(e));
				        }
			        }
			        return json{{"entities", std::move(arr)}, {"matched", matched}};
		        }});

		methods.push_back({"ui.layout",
		        "ui_layout",
		        "Every UI element's RESOLVED rect after the last layout pass - what is actually on "
		        "screen, not what was authored - with its text, font, size and alignment. For "
		        "checking alignment, gutters and overlap numerically instead of reading pixels.",
		        false,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        if (scenes == nullptr)
			        {
				        return ErrNoScene();
			        }
			        World& world = scenes->GetWorld();

			        json arr = json::array();
			        for (auto enttEntity: world.View<ui::UIRect>())
			        {
				        const Entity entity = World::FromEntt(enttEntity);
				        const ui::UIRect& rect = world.Get<ui::UIRect>(entity);

				        json e{{"id", entity.id}};
				        if (const auto* name = world.TryGet<NameComponent>(entity))
				        {
					        e["name"] = name->name;
				        }
				        if (const auto* hierarchy = world.TryGet<HierarchyComponent>(entity); hierarchy != nullptr && hierarchy->parent.IsValid())
				        {
					        e["parent"] = hierarchy->parent.id;
				        }
				        // The resolved rect, which is the whole point: anchors and offsets are
				        // authored, but where an element LANDS is the product of every ancestor.
				        e["rect"] = json::array({rect.resolvedRect.x, rect.resolvedRect.y, rect.resolvedRect.z, rect.resolvedRect.w});
				        e["anchorMin"] = json::array({rect.anchorMin.x, rect.anchorMin.y});
				        e["anchorMax"] = json::array({rect.anchorMax.x, rect.anchorMax.y});
				        e["pivot"] = json::array({rect.pivot.x, rect.pivot.y});
				        e["active"] = ecs::IsActiveInHierarchy(world, entity);

				        json kinds = json::array();
				        if (world.Has<ui::UICanvas>(entity)) { kinds.push_back("canvas"); }
				        if (world.Has<ui::UIImage>(entity)) { kinds.push_back("image"); }
				        if (world.Has<ui::UIMask>(entity)) { kinds.push_back("mask"); }
				        if (world.Has<ui::UISelectable>(entity)) { kinds.push_back("selectable"); }
				        if (world.Has<ui::UIEffect>(entity)) { kinds.push_back("effect"); }
				        if (world.Has<ui::UIMaterial>(entity)) { kinds.push_back("material"); }
				        if (world.Has<ui::UISlider>(entity)) { kinds.push_back("slider"); }
				        if (world.Has<ui::UIToggle>(entity)) { kinds.push_back("toggle"); }
				        if (world.Has<ui::UIProgressBar>(entity)) { kinds.push_back("progress"); }

				        // Anything that draws glyphs reports what it will draw, so a caller can
				        // measure the string against the box it has to fit in.
				        if (const auto* text = world.TryGet<ui::UIText>(entity))
				        {
					        kinds.push_back("text");
					        e["text"] = text->text;
					        e["font"] = text->fontName;
					        e["pixelSize"] = text->pixelSize;
					        e["hAlign"] = static_cast<int>(text->hAlign);
					        e["vAlign"] = static_cast<int>(text->vAlign);
					        e["wrap"] = text->wrap;
				        }
				        if (const auto* button = world.TryGet<ui::UIButton>(entity))
				        {
					        kinds.push_back("button");
					        e["text"] = button->label;
					        e["font"] = button->fontName;
					        e["pixelSize"] = button->pixelSize;
					        e["hAlign"] = static_cast<int>(button->hAlign);
				        }
				        if (const auto* box = world.TryGet<ui::UITextBox>(entity))
				        {
					        kinds.push_back("textbox");
					        e["text"] = box->text;
					        e["font"] = box->fontName;
					        e["pixelSize"] = box->pixelSize;
				        }
				        e["kinds"] = std::move(kinds);
				        arr.push_back(std::move(e));
			        }
			        return json{{"elements", arr}, {"count", arr.size()}};
		        }});

		methods.push_back({"scene.get",
		        "get_entity",
		        "Full detail for one entity by id: name, world position, rotationEuler and scale (the same three channels scene.transform writes), its component type list, and 'editable' - the subset of those names get_component and set_component accept. Unreflected internals appear in 'components' under their raw C++ type name; they are real, just not addressable.",
		        false,
		        Obj({{"id", IntProp()}}, {"id"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        if (scenes == nullptr)
			        {
				        return ErrNoScene();
			        }
			        World& world = scenes->GetWorld();
			        const Entity entity{IdOf(p)};
			        const entt::entity enttEntity = World::ToEntt(entity);
			        if (!world.GetRegistry().valid(enttEntity))
			        {
				        return ErrNoEntity(entity);
			        }
			        json j{{"id", entity.id}};
			        if (const auto* n = world.TryGet<NameComponent>(entity))
			        {
				        j["name"] = n->name;
			        }
			        if (const auto* t = world.TryGet<TransformComponent>(entity))
			        {
				        const glm::mat4& m = t->localToWorld;
				        j["position"] = Vec3ToJson(glm::vec3(m[3]));
				        j["scale"] = Vec3ToJson(aether::ExtractScale(m));
				        // Reporting two thirds of a transform meant scene.transform could set a
				        // rotation this method could not show, so a caller had no way to read back
				        // the edit it had just made. Named to match the parameter that writes it,
				        // and decomposed the same way the Transform component reports it.
				        glm::vec3 decomposedPosition;
				        glm::vec3 euler;
				        glm::vec3 decomposedScale;
				        aether::DecomposeTRS(m, decomposedPosition, euler, decomposedScale);
				        j["rotationEuler"] = Vec3ToJson(euler);
			        }
			        // Report the catalog names get_component/set_component accept, not entt's raw
			        // C++ type names - the raw list could not be fed back into any other method.
			        // Anything reflection does not model (internal components with no editable
			        // fields) still gets listed under its raw name rather than disappearing.
			        json comps = json::array();
			        for (auto&& [typeId, storage]: world.GetRegistry().storage())
			        {
				        if (!storage.contains(enttEntity))
				        {
					        continue;
				        }
				        const std::string_view raw = storage.info().name();
				        const auto& types = reflect::ComponentTypes();
				        const auto match = std::find_if(types.begin(), types.end(), [raw](const reflect::ComponentType& t) { return t.cppTypeName == raw; });
				        comps.push_back(match != types.end() ? match->name : reflect::PrettyComponentName(raw));
			        }
			        j["components"] = comps;

			        // Which of those names get_component / set_component actually accept. The
			        // list above deliberately keeps unreflected internals under their raw C++
			        // names, so it cannot be used to decide what is editable - and a component
			        // carrying no editable fields (a tag such as Scene Transient) reports the
			        // same error whether it is present or absent, so probing was no answer
			        // either.
			        json editable = json::array();
			        for (const reflect::ComponentType& rt: reflect::ComponentTypes())
			        {
				        if (rt.tryGetRawConst(world, entity) != nullptr)
				        {
					        editable.push_back(rt.name);
				        }
			        }
			        for (const ComponentFieldSet& set: ComponentFieldSets())
			        {
				        json probe = json::object();
				        if (set.read(world, entity, ctx.services, probe))
				        {
					        editable.push_back(set.name);
				        }
			        }
			        j["editable"] = editable;
			        return j;
		        }});

		const auto createEntity = [](const json& p, MethodContext& ctx) -> json
		{
			auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			if (scenes == nullptr)
			{
				return ErrNoScene();
			}
			World& world = scenes->GetWorld();
			const Entity entity = world.Create();
			const std::string name = p.value("name", std::string("Entity"));
			world.Emplace<NameComponent>(entity, name);
			const glm::vec3 pos = ReadVec3(p, "position", glm::vec3(0.0f));
			const glm::vec3 euler = ReadVec3(p, "rotationEuler", glm::vec3(0.0f));
			const glm::vec3 scale = ReadVec3(p, "scale", glm::vec3(1.0f));
			const glm::mat4 transform = aether::ComposeTransform(pos, euler, scale);
			world.Emplace<TransformComponent>(entity, TransformComponent{transform});
			world.RegisterRoot(entity);
			if (auto* undo = ctx.services.TryGet<UndoStack>())
			{
				undo->Record(SubtreeLifetimeCommand::Capture(world, ctx.services, {entity}, /*createdByThisEdit=*/true, "Create"));
			}
			return json{{"id", entity.id}, {"name", name}};
		};
		methods.push_back({"scene.create", "create_entity", "Create an entity in the live scene. Returns its id.", true, Obj({{"name", StrProp()}, {"position", kVec3}, {"rotationEuler", kVec3}, {"scale", kVec3}}), createEntity});

		methods.push_back({"scene.add_prefab_instance",
		        "add_prefab_instance",
		        "Place a LINKED prefab instance in the live scene: the scene stores a reference (not a copy), so editing the prefab propagates to every instance. 'prefab' is the prefab's save name; optional 'position'/'rotationEuler'/'scale' place "
		        "the instance root. Returns the root id.",
		        true,
		        Obj({{"prefab", StrProp()}, {"position", kVec3}, {"rotationEuler", kVec3}, {"scale", kVec3}}, {"prefab"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        if (scenes == nullptr)
			        {
				        return ErrNoScene();
			        }
			        const std::string prefabName = p.value("prefab", std::string{});
			        if (prefabName.empty())
			        {
				        return json{{"error", "'prefab' is required"}};
			        }
			        const auto prefab = app::scene::ReadPrefabFile(prefabName);
			        if (!prefab)
			        {
				        return json{{"error", "prefab not found: " + prefabName}};
			        }
			        World& world = scenes->GetWorld();
			        const glm::vec3 pos = ReadVec3(p, "position", glm::vec3(0.0f));
			        const glm::vec3 euler = ReadVec3(p, "rotationEuler", glm::vec3(0.0f));
			        const glm::vec3 scale = ReadVec3(p, "scale", glm::vec3(1.0f));
			        const glm::mat4 transform = aether::ComposeTransform(pos, euler, scale);
			        const Entity root = app::scene::InstantiatePrefabInstance(prefabName, *prefab, world, app::scene::MakeApplySceneDeps(ctx.services), transform);
			        if (!root.IsValid())
			        {
				        return json{{"error", "failed to instantiate prefab"}};
			        }
			        if (auto* undo = ctx.services.TryGet<UndoStack>())
			        {
				        auto cmd = SubtreeLifetimeCommand::Capture(world, ctx.services, {root}, true, "Add Prefab");
				        if (cmd)
				        {
					        undo->Record(std::move(cmd));
				        }
			        }
			        return json{{"id", root.id}, {"prefab", prefabName}};
		        }});

		methods.push_back({"scene.unpack_prefab_instance",
		        "unpack_prefab_instance",
		        "Break a prefab instance's link: its expanded entities become plain scene entities that no longer track the prefab (and are saved individually). 'id' is the instance root. Returns how many entities were unpacked.",
		        true,
		        Obj({{"id", IntProp()}}, {"id"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        if (scenes == nullptr)
			        {
				        return ErrNoScene();
			        }
			        World& world = scenes->GetWorld();
			        const Entity root{IdOf(p)};
			        if (!world.GetRegistry().valid(World::ToEntt(root)) || !world.Has<PrefabInstanceComponent>(root))
			        {
				        return json{{"error", "not a prefab instance root"}};
			        }
			        // Snapshot the linkage before stripping it so undo can re-link in place.
			        auto cmd = UnpackPrefabCommand::Capture(world, root);
			        std::vector<Entity> subtree{root};
			        for (std::size_t i = 0; i < subtree.size(); ++i)
			        {
				        if (const auto* h = world.TryGet<HierarchyComponent>(subtree[i]))
				        {
					        subtree.insert(subtree.end(), h->children.begin(), h->children.end());
				        }
			        }
			        for (const Entity e: subtree)
			        {
				        world.Remove<PrefabLinkComponent>(e);
				        world.Remove<SceneTransientComponent>(e);
			        }
			        world.Remove<PrefabInstanceComponent>(root);
			        if (cmd)
			        {
				        if (auto* undo = ctx.services.TryGet<UndoStack>())
				        {
					        undo->Record(std::move(cmd));
				        }
			        }
			        return json{{"id", root.id}, {"unpacked", subtree.size()}};
		        }});

		methods.push_back({"scene.apply_prefab_instance",
		        "apply_prefab_instance",
		        "Apply a prefab instance's current state (its overrides included) back to the prefab file. Every other live instance is rebuilt immediately so the change shows at once, each keeping its own overrides; 'refreshed' returns their new ids (rebuilding changes them). 'id' is the instance root.",
		        true,
		        Obj({{"id", IntProp()}}, {"id"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        auto* assets = ctx.services.TryGet<AssetManager>();
			        if (scenes == nullptr || assets == nullptr)
			        {
				        return ErrNoScene();
			        }
			        World& world = scenes->GetWorld();
			        const Entity root{IdOf(p)};
			        const auto* inst = world.TryGet<PrefabInstanceComponent>(root);
			        if (inst == nullptr)
			        {
				        return json{{"error", "not a prefab instance root"}};
			        }
			        const std::string prefabName = inst->prefabPath;
			        std::vector<Entity> rebuilt;
			        if (!app::scene::ApplyPrefabInstanceToPrefab(world, root, app::scene::MakeApplySceneDeps(ctx.services), assets->GetMaterialRegistry(), assets->GetTextureRegistry(), &rebuilt))
			        {
				        return json{{"error", "failed to save prefab"}};
			        }
			        json refreshed = json::array();
			        for (const Entity e: rebuilt)
			        {
				        refreshed.push_back(e.id);
			        }
			        return json{{"id", root.id}, {"prefab", prefabName}, {"applied", true}, {"refreshed", refreshed}};
		        }});

		methods.push_back({"scene.save_prefab",
		        "save_prefab",
		        "Save an entity (with its children) as a prefab file under the project's prefabs folder - the Hierarchy's 'Save as Prefab'. 'name' is the prefab's save name (what add_prefab_instance takes); an existing prefab of that name is overwritten. The entity itself stays as it is: place linked copies with add_prefab_instance.",
		        true,
		        Obj({{"id", IntProp()}, {"name", StrProp()}}, {"id", "name"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        auto* assets = ctx.services.TryGet<AssetManager>();
			        if (scenes == nullptr || assets == nullptr)
			        {
				        return ErrNoScene();
			        }
			        World& world = scenes->GetWorld();
			        const Entity e{IdOf(p)};
			        if (!world.GetRegistry().valid(World::ToEntt(e)))
			        {
				        return json{{"error", "entity not found"}};
			        }
			        const std::string name = p.value("name", std::string{});
			        if (name.empty() || !app::scene::IsValidAssetName(name.c_str()))
			        {
				        return json{{"error", "invalid prefab name"}};
			        }
			        if (!app::scene::SavePrefabFile(name, app::scene::CapturePrefab(world, e, assets->GetMaterialRegistry(), assets->GetTextureRegistry())))
			        {
				        return json{{"error", "failed to save prefab"}};
			        }
			        return json{{"id", e.id}, {"prefab", name}, {"saved", true}};
		        }});

		methods.push_back({"scene.revert_prefab_instance",
		        "revert_prefab_instance",
		        "Discard a prefab instance's component overrides and re-expand it from the prefab. The instance keeps where it is: its root transform is placement, stored on the instance reference rather than as an override, so reverting does not move it back to the origin. 'id' is the instance root. Returns the new root id - the old subtree is destroyed, so an id held from before the call no longer resolves.",
		        true,
		        Obj({{"id", IntProp()}}, {"id"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        if (scenes == nullptr)
			        {
				        return ErrNoScene();
			        }
			        World& world = scenes->GetWorld();
			        const Entity root{IdOf(p)};
			        const auto* inst = world.TryGet<PrefabInstanceComponent>(root);
			        if (inst == nullptr)
			        {
				        return json{{"error", "not a prefab instance root"}};
			        }
			        const std::string prefabName = inst->prefabPath;
			        glm::mat4 xform(1.0f);
			        if (const auto* tc = world.TryGet<TransformComponent>(root))
			        {
				        xform = tc->localToWorld;
			        }
			        const auto prefab = app::scene::ReadPrefabFile(prefabName);
			        if (!prefab)
			        {
				        return json{{"error", "prefab not found: " + prefabName}};
			        }
			        auto* undo = ctx.services.TryGet<UndoStack>();
			        Entity newRoot;
			        {
				        // The subtree that went and the one that replaced it are halves of one
				        // edit: undoing between them would leave the scene with no instance at
				        // all, which is a state the user never asked for.
				        UndoStack::ScopedGroup group(undo, "Revert Prefab");
				        if (undo)
				        {
					        auto oldCmd = SubtreeLifetimeCommand::Capture(world, ctx.services, {root}, false, "Revert Prefab");
					        if (oldCmd)
					        {
						        undo->Record(std::move(oldCmd));
					        }
				        }
				        ecs::DestroyHierarchy(world, root);
				        newRoot = app::scene::InstantiatePrefabInstance(prefabName, *prefab, world, app::scene::MakeApplySceneDeps(ctx.services), xform);
				        if (undo)
				        {
					        auto newCmd = SubtreeLifetimeCommand::Capture(world, ctx.services, {newRoot}, true, "Revert Prefab");
					        if (newCmd)
					        {
						        undo->Record(std::move(newCmd));
					        }
				        }
			        }
			        return json{{"id", newRoot.id}, {"prefab", prefabName}, {"reverted", true}};
		        }});

		methods.push_back({"scene.add_model",
		        "add_model",
		        "Add a model file to the live scene as one operation - the seamless equivalent of dragging a glTF into the editor. Bakes the raw glTF if it hasn't been imported yet, then spawns the correct layout: a lone static mesh sits on a "
		        "single entity, while a multi-primitive or skinned model becomes a root with one child per primitive (each carrying its own material and skin). 'path' is a project:// URI or an absolute model path inside the open project; optional 'name', 'position', "
		        "'rotationEuler' (degrees) and 'scale' place it (skinned models authored in centimetres usually want scale ~0.01). Returns the root id and primitive count.",
		        true,
		        Obj({{"path", StrProp()}, {"name", StrProp()}, {"position", kVec3}, {"rotationEuler", kVec3}, {"scale", kVec3}}, {"path"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        if (scenes == nullptr)
			        {
				        return ErrNoScene();
			        }
			        const std::string path = p.value("path", std::string{});
			        if (path.empty())
			        {
				        return json{{"error", "'path' is required"}};
			        }
			        World& world = scenes->GetWorld();

			        const glm::vec3 pos = ReadVec3(p, "position", glm::vec3(0.0f));
			        const glm::vec3 euler = ReadVec3(p, "rotationEuler", glm::vec3(0.0f));
			        const glm::vec3 scl = ReadVec3(p, "scale", glm::vec3(1.0f));
			        const glm::mat4 m = aether::ComposeTransform(pos, euler, scl);

			        std::string error;
			        const auto* project = ctx.services.TryGet<app::EditorProjectContext>();
			        std::string normalizedPath;
			        if (!editor::NormalizeModelImportPath(path, project && project->IsLoaded() ? project->root : std::filesystem::path{}, normalizedPath, error))
			        {
				        return json{{"error", error}};
			        }
			        const Entity root = editor::ImportModelIntoScene(world, ctx.services, normalizedPath, m, p.value("name", std::string{}), error);
			        if (!root.IsValid())
			        {
				        return json{{"error", error.empty() ? std::string("model import failed") : error}};
			        }

			        std::string name = path;
			        if (const auto* nc = world.TryGet<NameComponent>(root))
			        {
				        name = nc->name;
			        }
			        int prims = 1;
			        if (auto* assets = ctx.services.TryGet<AssetManager>())
			        {
				        if (auto* sc = ctx.services.TryGet<app::scripting::SceneContext>())
				        {
					        prims = app::scene::ModelPrimitiveCount(*assets, *sc, normalizedPath);
				        }
			        }
			        if (auto* undo = ctx.services.TryGet<UndoStack>())
			        {
				        auto cmd = SubtreeLifetimeCommand::Capture(world, ctx.services, {root}, true, "Add Model");
				        if (cmd)
				        {
					        undo->Record(std::move(cmd));
				        }
			        }
			        return json{{"id", root.id}, {"name", name}, {"primitives", prims}};
		        }});

		methods.push_back({"scene.rename",
		        "rename_entity",
		        "Rename an entity by id.",
		        true,
		        Obj({{"id", IntProp()}, {"name", StrProp()}}, {"id", "name"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        if (scenes == nullptr)
			        {
				        return ErrNoScene();
			        }
			        World& world = scenes->GetWorld();
			        const Entity entity{IdOf(p)};
			        if (!world.GetRegistry().valid(World::ToEntt(entity)))
			        {
				        return ErrNoEntity(entity);
			        }
			        const std::string name = p.value("name", std::string{});
			        if (name.empty())
			        {
				        return json{{"error", "'name' is required"}};
			        }
			        const auto* nc = world.TryGet<NameComponent>(entity);
			        const std::string oldName = nc != nullptr ? nc->name : std::string{};
			        world.EmplaceOrReplace<NameComponent>(entity, NameComponent{.name = name});
			        if (auto* undo = ctx.services.TryGet<UndoStack>())
			        {
				        undo->Record(std::make_unique<RenameCommand>(entity.id, oldName, name));
			        }
			        return json{{"id", entity.id}, {"name", name}};
		        }});

		const auto parentEntity = [](const json& p, MethodContext& ctx) -> json
		{
			auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			if (scenes == nullptr)
			{
				return ErrNoScene();
			}
			World& world = scenes->GetWorld();
			const Entity child{IdOf(p)};
			const Entity parent{IdOf(p, "parent")};
			if (!world.GetRegistry().valid(World::ToEntt(child)))
			{
				return ErrNoEntity(child);
			}
			if (parent.id != 0 && !world.GetRegistry().valid(World::ToEntt(parent)))
			{
				return json{{"error", "no such parent"}};
			}
			// Say WHY a reparent was refused. The two ways it can fail are the two ways a
			// hierarchy stops being a tree, and from a bare ok:false they are
			// indistinguishable from each other and from a no-op.
			if (child == parent)
			{
				return json{{"error", "an entity cannot be its own parent"}, {"id", child.id}, {"ok", false}};
			}
			if (parent.id != 0 && aether::ecs::IsAncestor(world, parent, child))
			{
				return json{{"error", "that would make a cycle: the chosen parent is already a descendant of this entity"},
				        {"id", child.id},
				        {"parent", parent.id},
				        {"ok", false}};
			}
			const auto* hc = world.TryGet<HierarchyComponent>(child);
			const std::uint32_t oldParentId = hc != nullptr ? hc->parent.id : 0;
			const bool ok = aether::ecs::SetParent(world, child, parent);
			auto* undo = ctx.services.TryGet<UndoStack>();
			if (ok && undo)
			{
				undo->Record(std::make_unique<ReparentCommand>(child.id, oldParentId, parent.id));
			}
			return json{{"id", child.id}, {"parent", parent.id}, {"ok", ok}};
		};
		methods.push_back({"scene.parent", "parent_entity", "Set an entity's parent by id. parent=0 unparents it to the scene root.", true, Obj({{"id", IntProp()}, {"parent", IntProp()}}, {"id"}), parentEntity});

		const auto setTransform = [](const json& p, MethodContext& ctx) -> json
		{
			auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			if (scenes == nullptr)
			{
				return ErrNoScene();
			}
			World& world = scenes->GetWorld();
			const Entity entity{IdOf(p)};
			if (!world.GetRegistry().valid(World::ToEntt(entity)))
			{
				return ErrNoEntity(entity);
			}
			// Partial update: anything not supplied keeps its current value. The merge itself
			// lives in ComposeTransformOver so it can be tested; doing it here with identity
			// defaults is what silently threw away rotation and scale when only a position
			// was given.
			const auto* beforeTc = world.TryGet<TransformComponent>(entity);
			const glm::mat4 current = beforeTc != nullptr ? beforeTc->localToWorld : glm::mat4(1.0f);
			const auto optionalVec3 = [&p](const char* key) -> std::optional<glm::vec3>
			{
				if (!p.contains(key))
				{
					return std::nullopt;
				}
				return ReadVec3(p, key, glm::vec3(0.0f));
			};
			const glm::mat4 m = aether::ComposeTransformOver(current,
			        aether::PartialTransform{.position = optionalVec3("position"), .eulerDeg = optionalVec3("rotationEuler"), .scale = optionalVec3("scale")});
			const glm::mat4 before = beforeTc != nullptr ? beforeTc->localToWorld : m;
			if (world.TryGet<TransformComponent>(entity) == nullptr)
			{
				world.EmplaceOrReplace<TransformComponent>(entity, TransformComponent{m});
			}
			// Same path as the viewport gizmo: updates hierarchy children and
			// teleports any 3D/2D physics bodies so the pose isn't reverted by
			// the next physics sync.
			app::LayerContext lc{.services = ctx.services, .frameIndex = ctx.frameIndex};
			ApplyWorldTransform(lc, world, entity, m);
			if (auto* undo = ctx.services.TryGet<UndoStack>())
			{
				undo->Record(std::make_unique<TransformCommand>(std::vector<TransformCommand::Item>{{entity.id, before, m}}));
			}
			return json{{"id", entity.id}, {"ok", true}};
		};
		methods.push_back({"scene.transform",
		        "set_transform",
		        "Set an entity's transform (position / rotationEuler in degrees / scale) by id. Partial update: whatever you leave out keeps its current value.",
		        true,
		        Obj({{"id", IntProp()}, {"position", kVec3}, {"rotationEuler", kVec3}, {"scale", kVec3}}, {"id"}),
		        setTransform});

		const auto deleteEntity = [](const json& p, MethodContext& ctx) -> json
		{
			auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			if (scenes == nullptr)
			{
				return ErrNoScene();
			}
			World& world = scenes->GetWorld();
			const Entity entity{IdOf(p)};
			if (!world.GetRegistry().valid(World::ToEntt(entity)))
			{
				return ErrNoEntity(entity);
			}
			if (auto* undo = ctx.services.TryGet<UndoStack>())
			{
				undo->Record(SubtreeLifetimeCommand::Capture(world, ctx.services, {entity}, /*createdByThisEdit=*/false, "Delete"));
			}
			json children = json::array();
			const auto collect = [&](const auto& self, Entity at) -> void
			{
				if (const auto* h = world.TryGet<HierarchyComponent>(at))
				{
					for (const Entity child: h->children)
					{
						children.push_back(child.id);
						self(self, child);
					}
				}
			};
			collect(collect, entity);
			// Delete the whole subtree - a bare Destroy would orphan the children.
			ecs::DestroyHierarchy(world, entity);
			json reply{{"id", entity.id}, {"deleted", true}};
			if (!children.empty())
			{
				reply["deletedChildren"] = std::move(children);
			}
			return reply;
		};
		methods.push_back({"scene.delete", "delete_entity", "Delete an entity and everything under it from the live scene by id.", true, Obj({{"id", IntProp()}}, {"id"}), deleteEntity});

		// the Inspector's Add-Component palette uses, so the two never drift.
		const auto componentOp = [](bool add)
		{
			return [add](const json& p, MethodContext& ctx) -> json
			{
				auto* scenes = ctx.services.TryGet<SceneSubsystem>();
				if (scenes == nullptr)
				{
					return ErrNoScene();
				}
				World& world = scenes->GetWorld();
				const Entity entity{IdOf(p)};
				if (!world.GetRegistry().valid(World::ToEntt(entity)))
				{
					return ErrNoEntity(entity);
				}
				const std::string type = p.value("type", std::string{});
				// The catalog is the palette menu, so it knows colliders only under their
				// shape-specific names and misses plain reflected components entirely. Falling
				// back to reflection is what the editor's own add/remove already do; without it
				// this endpoint rejected names scene.component_types had just advertised.
				const ComponentCatalogEntry* entry = FindComponent(type);
				const reflect::ComponentType* reflected = entry != nullptr ? nullptr : reflect::FindComponentType(type);
				if (entry == nullptr && reflected == nullptr)
				{
					return json{{"error", "unknown component '" + type + "' (call scene.component_types / list_component_types)"}};
				}
				if (entry != nullptr && (!entry->addable || (add ? !entry->add : !entry->remove)))
				{
					return json{{"error", "'" + type + "' is reference-only and cannot be added/removed as a component (e.g. UI Text is authored as a UI entity)"}};
				}
				// The catalog gate above only covers palette entries - a component reached
				// through the reflection fallback (e.g. Collider, AE_NOT_ADDABLE because it
				// must be added alongside a Rigid Body via the catalog's own bespoke entry)
				// was never checked here at all, so scene.add_component could add it directly
				// and skip whatever invariant the catalog entry exists to enforce.
				if (add && type == "Collider")
				{
					return json{{"error", "a collider is added by its shape: 'Box Collider', 'Sphere Collider', 'Capsule Collider', 'Cylinder Collider' or 'Trigger Volume'"}};
				}
				if (reflected != nullptr && !reflected->addable)
				{
					return json{{"error", "'" + type + "' is reference-only and cannot be added/removed as a component"}};
				}
				// Report what actually happened. Claiming an add or a remove that did not occur
				// is not only a misleading answer - the undo entry recorded below would be for
				// a change that never happened, so the next undo appears to do nothing.
				const bool present = entry != nullptr ? (entry->has && entry->has(world, entity)) : (reflected->tryGetRawConst(world, entity) != nullptr);
				if (add && present)
				{
					return json{{"id", entity.id}, {"type", type}, {"added", false}, {"alreadyPresent", true}};
				}
				if (!add && !present)
				{
					return json{{"id", entity.id}, {"type", type}, {"removed", false}, {"notPresent", true}};
				}
				if (add)
				{
					if (entry != nullptr)
					{
						if (const std::string blockReason = ComponentAddBlockReason(world, entity, *entry); !blockReason.empty())
						{
							return json{{"error", "'" + type + "' cannot be added: " + blockReason}};
						}
					}
					if (!AddComponentTo(world, entity, type, ctx.services))
					{
						return json{{"error", "'" + type + "' could not be added"}};
					}
					if (auto* undo = ctx.services.TryGet<UndoStack>())
					{
						undo->Record(std::make_unique<AddComponentCommand>(entity.id, type));
					}
				}
				else
				{
					bool isReflected = false;
					json snapshot;
					CaptureComponentFields(world, entity, type, ctx.services, snapshot, isReflected);
					if (!RemoveComponentFrom(world, entity, type))
					{
						return json{{"error", "'" + type + "' could not be removed"}};
					}
					if (auto* undo = ctx.services.TryGet<UndoStack>())
					{
						undo->Record(std::make_unique<RemoveComponentCommand>(entity.id, type, std::move(snapshot), isReflected));
					}
				}
				return json{{"id", entity.id}, {"type", type}, {add ? "added" : "removed", true}};
			};
		};
		const auto addComponent = componentOp(true);
		const auto removeComponent = componentOp(false);
		methods.push_back({"scene.add_component",
		        "add_component",
		        "Add a component to an entity by id. 'type' is a ComponentCatalog name (call list_component_types for the set).",
		        true,
		        Obj({{"id", IntProp()}, {"type", StrProp()}}, {"id", "type"}),
		        addComponent});
		methods.push_back({"scene.remove_component", "remove_component", "Remove a component from an entity by id ('type' is a ComponentCatalog name).", true, Obj({{"id", IntProp()}, {"type", StrProp()}}, {"id", "type"}), removeComponent});

		methods.push_back({"scene.get_component",
		        "get_component",
		        "Read a component's editable fields - the same fields the Inspector shows - as a JSON object. 'type' is a component name (call list_component_types for the set and each type's fields). Returns {id, type, fields:{...}}, or an error "
		        "if the entity lacks that component.",
		        false,
		        Obj({{"id", IntProp()}, {"type", StrProp()}}, {"id", "type"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        if (scenes == nullptr)
			        {
				        return ErrNoScene();
			        }
			        World& world = scenes->GetWorld();
			        const Entity entity{IdOf(p)};
			        if (!world.GetRegistry().valid(World::ToEntt(entity)))
			        {
				        return ErrNoEntity(entity);
			        }
			        const std::string type = FieldsTypeOf(p.value("type", std::string{}));
			        if (const auto* rt = reflect::FindComponentType(type))
			        {
				        const void* comp = rt->tryGetRawConst(world, entity);
				        if (comp == nullptr)
				        {
					        return json{{"error", "entity has no '" + type + "' component"}};
				        }
				        json out = json::object();
				        for (const auto& f: rt->fields)
				        {
					        const reflect::FieldValue fv = f.get(comp);
					        if (f.type == reflect::FieldType::Enum && f.meta.enumTable != nullptr)
					        {
						        out[f.name] = f.meta.enumTable->NameOf(fv.enumValue);
					        }
					        else
					        {
						        out[f.name] = editor::FieldValueToJson(fv, &f);
					        }
				        }
				        return json{{"id", entity.id}, {"type", type}, {"fields", out}};
			        }
			        const auto* fields = editor::FindComponentFields(type);
			        if (fields == nullptr)
			        {
				        return NoEditableFields(type);
			        }
			        json out = json::object();
			        if (!fields->read(world, entity, ctx.services, out))
			        {
				        return json{{"error", "entity has no '" + type + "' component"}};
			        }
			        return json{{"id", entity.id}, {"type", type}, {"fields", out}};
		        }});

		const auto setComponent = [](const json& p, MethodContext& ctx) -> json
		{
			auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			if (scenes == nullptr)
			{
				return ErrNoScene();
			}
			World& world = scenes->GetWorld();
			const Entity entity{IdOf(p)};
			if (!world.GetRegistry().valid(World::ToEntt(entity)))
			{
				return ErrNoEntity(entity);
			}
			const std::string type = FieldsTypeOf(p.value("type", std::string{}));
			// get_component hands the object back under "fields", so accept that spelling too.
			// Reading a component, changing one number and posting it straight back is the
			// obvious thing to do with this pair, and it failed on the key name alone.
			const auto objectAt = [&p](const char* key) { return p.contains(key) && p[key].is_object(); };
			if (!objectAt("values") && !objectAt("fields"))
			{
				return json{{"error", "missing 'values' (an object of field name to value; 'fields' is accepted too, so get_component output can be posted back)"}};
			}
			const json values = objectAt("values") ? p["values"] : p["fields"];
			// Capture the before-state for undo.
			json beforeSnapshot;
			bool isReflected = false;
			editor::CaptureComponentFields(world, entity, type, ctx.services, beforeSnapshot, isReflected);
			if (const auto* rt = reflect::FindComponentType(type))
			{
				void* comp = rt->tryGetRaw(world, entity);
				if (comp == nullptr)
				{
					return json{{"error", "entity has no '" + type + "' component"}};
				}
				// Judge every value before setting any, so a refused call leaves the component alone.
				std::string problem = values.empty() ? "'values' is empty" : "";
				for (const auto& [key, value]: values.items())
				{
					const auto field = std::find_if(rt->fields.begin(), rt->fields.end(), [&key](const reflect::FieldDesc& f) { return f.name == key; });
					if (field == rt->fields.end())
					{
						std::string known;
						for (const auto& f: rt->fields)
						{
							known += (known.empty() ? "" : ", ") + f.name;
						}
						problem = "'" + type + "' has no field '" + key + "'; its fields are: " + known;
						break;
					}
					if (const std::string needs = editor::FieldValueNeeds(value, *field); !needs.empty())
					{
						problem = "'" + key + "' of '" + type + "' must be " + needs + ", got " + value.dump().substr(0, 80);
						break;
					}
				}
				if (!problem.empty())
				{
					return json{{"error", problem + ". Nothing was changed"}};
				}
				json applied = json::array();
				for (const auto& f: rt->fields)
				{
					if (values.contains(f.name))
					{
						f.set(comp, editor::JsonToFieldValue(values.at(f.name), f));
						applied.push_back(f.name);
					}
				}
				if (rt->postSet)
				{
					rt->postSet(world, entity);
				}
				if (auto* undo = ctx.services.TryGet<UndoStack>())
				{
					undo->Record(std::make_unique<SetComponentCommand>(entity.id, type, std::move(beforeSnapshot), values, isReflected));
				}
				return json{{"id", entity.id}, {"type", type}, {"applied", applied}};
			}
			const auto* fields = editor::FindComponentFields(type);
			if (fields == nullptr)
			{
				return NoEditableFields(type);
			}
			json current = json::object();
			if (!fields->read(world, entity, ctx.services, current))
			{
				return json{{"error", "entity has no '" + type + "' component"}};
			}
			// These have no reflected types, so a value must look like the one it replaces.
			for (const auto& [key, value]: values.items())
			{
				const auto now = current.find(key);
				if (now == current.end() || now->is_number() != value.is_number() || now->is_boolean() != value.is_boolean() || now->is_array() != value.is_array() || (now->is_array() && now->size() != value.size()))
				{
					return json{{"error", "'" + key + "' of '" + type + "' cannot be " + value.dump().substr(0, 80) + "; its fields are: " + fields->fields + ". Nothing was changed"}};
				}
			}
			const auto applied = fields->write(world, entity, values, ctx.services);
			if (applied.empty())
			{
				return json{{"error", "'values' is empty"}};
			}
			// Capture the after-state for redo.
			json afterSnapshot;
			bool dummy = false;
			editor::CaptureComponentFields(world, entity, type, ctx.services, afterSnapshot, dummy);
			if (auto* undo = ctx.services.TryGet<UndoStack>())
			{
				undo->Record(std::make_unique<SetComponentCommand>(entity.id, type, std::move(beforeSnapshot), std::move(afterSnapshot), isReflected));
			}
			return json{{"id", entity.id}, {"type", type}, {"applied", applied}};
		};
		methods.push_back({"scene.set_component",
		        "set_component",
		        "Set one or more editable fields on a component - the programmatic equivalent of editing it in the Inspector. 'type' is a component name; 'values' is an object mapping field name -> value for ONLY the fields you want to change "
		        "(partial update; call get_component or list_component_types for field names/types). 'fields' is accepted as a synonym, so get_component output can be posted straight back. Colours/vectors are [x,y,z(,w)] arrays. Returns {id, type, applied:[...]}.",
		        true,
		        Obj({{"id", IntProp()}, {"type", StrProp()}, {"values", json{{"type", "object"}}}, {"fields", json{{"type", "object"}}}}, {"id", "type"}),
		        setComponent});

		const json componentSpec = Obj({{"type", StrProp()}, {"values", json{{"type", "object"}}}, {"fields", json{{"type", "object"}}}}, {"type"});
		const json scriptSpec = Obj({{"type", StrProp()}, {"properties", json{{"type", "object"}}}}, {"type"});
		const json entitySpec = Obj({{"name", StrProp()},
		        {"position", kVec3},
		        {"rotationEuler", kVec3},
		        {"scale", kVec3},
		        {"parent", json{{"description", "Entity id, or the name of one in the scene or earlier in this request. Transforms stay world-space."}}},
		        {"components", json{{"type", "array"}, {"items", componentSpec}, {"maxItems", 64}}},
		        {"scripts", json{{"type", "array"}, {"description", "class names, or {type, properties}"}, {"maxItems", 64}}}});
		const json transformSpec = Obj({{"id", IntProp()}, {"position", kVec3}, {"rotationEuler", kVec3}, {"scale", kVec3}}, {"id"});
		const json componentItemSpec = Obj({{"id", IntProp()}, {"type", StrProp()}, {"values", json{{"type", "object"}}}, {"fields", json{{"type", "object"}}}}, {"id", "type"});

		const auto addComponentWithValues = [addComponent, setComponent, removeComponent](const json& p, MethodContext& ctx) -> json
		{
			json added = addComponent(p, ctx);
			if (added.contains("error") || (!p.contains("values") && !p.contains("fields")))
			{
				return added;
			}
			json updated = setComponent(p, ctx);
			if (updated.contains("error"))
			{
				if (added.value("added", false))
				{
					removeComponent(p, ctx);
				}
				return updated;
			}
			added["applied"] = std::move(updated["applied"]);
			return added;
		};

		// The entity a 'parent' means: an id, or a name that only one entity has.
		const auto findParent = [](const json& parent, MethodContext& ctx) -> json
		{
			if (parent.is_number_unsigned())
			{
				return parent;
			}
			if (!parent.is_string())
			{
				return json{{"error", "'parent' must be an entity id or name"}};
			}
			auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			if (scenes == nullptr)
			{
				return ErrNoScene();
			}
			std::vector<std::uint32_t> found;
			for (auto&& [entity, name]: scenes->GetWorld().GetRegistry().view<NameComponent>().each())
			{
				if (name.name == parent.get_ref<const std::string&>())
				{
					found.push_back(World::FromEntt(entity).id);
				}
			}
			if (found.size() != 1)
			{
				return json{{"error", std::to_string(found.size()) + " entities are named " + parent.dump() + "; 'parent' needs exactly one, or an id"}};
			}
			return found.front();
		};

		const auto createEntityWithComponents = [createEntity, addComponentWithValues, deleteEntity, findParent, parentEntity, scriptSpec](const json& p, MethodContext& ctx) -> json
		{
			json parent;
			if (p.contains("parent"))
			{
				parent = findParent(p["parent"], ctx);
				if (parent.is_object())
				{
					return parent;
				}
			}
			json created = createEntity(p, ctx);
			if (created.contains("error"))
			{
				return created;
			}
			const std::uint32_t id = created.value("id", std::uint32_t{0});
			// Anything that fails takes the half-made entity with it.
			const auto undone = [&](const json& result, const char* part, std::size_t index) -> json
			{
				deleteEntity(json{{"id", id}}, ctx);
				return json{{"error", result["error"]}, {part, index}};
			};
			if (!parent.is_null() && parent != 0u)
			{
				if (const json result = parentEntity(json{{"id", id}, {"parent", parent}}, ctx); result.contains("error"))
				{
					return undone(result, "parent", parent.get<std::size_t>());
				}
				created["parent"] = parent;
			}
			const auto addAll = [&](const char* list, const char* part, const auto& add) -> json
			{
				std::size_t index = 0;
				for (json request: p.value(list, json::array()))
				{
					if (request.is_string() && list == std::string_view("scripts"))
					{
						request = json{{"type", request}};
					}
					if (std::string problem = list == std::string_view("scripts") ? DescribeParameterProblem(request, scriptSpec, "a script") : std::string{}; !problem.empty() || !request.is_object())
					{
						return undone(json{{"error", problem.empty() ? "each script must be a class name or {type, properties}" : problem}}, part, index);
					}
					request["id"] = id;
					if (const json result = add(request, ctx); result.contains("error"))
					{
						return undone(result, part, index);
					}
					++index;
				}
				return {};
			};
			if (json failed = addAll("components", "componentIndex", addComponentWithValues); !failed.is_null())
			{
				return failed;
			}
			if (json failed = addAll("scripts", "scriptIndex", AddGameplayScript); !failed.is_null())
			{
				return failed;
			}
			return created;
		};

		methods.push_back({"scene.create_many",
		        "create_entities",
		        "Create up to 10,000 entities in one request and one undo step. Each item takes a name, a transform, a parent (id or name), components with their starting values, and scripts with their starting properties, so a whole "
		        "level fits in one call. Failures are reported per item and a failed item leaves nothing behind.",
		        true,
		        BatchSchema(entitySpec),
		        BatchOperation(createEntityWithComponents)});
		methods.push_back({"scene.transform_many",
		        "set_transforms",
		        "Set transforms for up to 10,000 entities in one request. Returns ordered per-item results with partial failures instead of aborting the batch.",
		        true,
		        BatchSchema(transformSpec),
		        BatchOperation(setTransform)});
		methods.push_back(
		        {"scene.delete_many", "delete_entities", "Delete up to 10,000 entities, each with everything under it, in one request. Returns ordered per-item results with partial failures.", true, BatchSchema(Obj({{"id", IntProp()}}, {"id"})), BatchOperation(deleteEntity)});
		methods.push_back({"scene.add_component_many",
		        "add_components",
		        "Add components to up to 10,000 entities in one request. Each item may also provide reflected field values, combining add and initialize without another round trip.",
		        true,
		        BatchSchema(componentItemSpec),
		        BatchOperation(addComponentWithValues)});
		methods.push_back({"scene.remove_component_many",
		        "remove_components",
		        "Remove components from up to 10,000 entities in one request, with ordered per-item results.",
		        true,
		        BatchSchema(Obj({{"id", IntProp()}, {"type", StrProp()}}, {"id", "type"})),
		        BatchOperation(removeComponent)});
		methods.push_back({"scene.set_component_many",
		        "set_components",
		        "Apply reflected component field updates to up to 10,000 entities in one request, with ordered per-item applied-field or error results.",
		        true,
		        BatchSchema(componentItemSpec),
		        BatchOperation(setComponent)});

		methods.push_back({"scene.assets",
		        "list_scene_assets",
		        "The scene and prefab NAMES the other methods take: scene.load and scene.save want a scene name, add_prefab_instance wants a prefab's save name. Both are bare names, not paths - assets.list globs the files but leaves the caller stripping a directory and two extensions off each one. 'current' is the scene loaded now.",
		        false,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        // These names were only reachable by getting one wrong: scene.load listed
			        // the scenes in its refusal and add_prefab_instance did not even do that.
			        const auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        return json{{"scenes", app::scene::ListSceneFiles()},
			                {"prefabs", app::scene::ListPrefabFiles()},
			                {"current", scenes != nullptr ? scenes->GetCurrentScene() : std::string{}}};
		        }});

		methods.push_back({"scene.component_types",
		        "list_component_types",
		        "List every component with its category and the fields get_component / set_component accept, each with its type or, for a choice, its allowed values. 'filter' keeps the ones whose name or category contains it, such as '2D' or 'UI'.",
		        false,
		        Obj({{"filter", StrProp()}}),
		        [](const json& p, MethodContext&) -> json
		        {
			        const std::string filter = Lower(p.value("filter", std::string{}));
			        const auto reflectedHint = [](const reflect::ComponentType& rt) -> std::string
			        {
				        std::string h;
				        for (const auto& f: rt.fields)
				        {
					        h += (h.empty() ? "" : ", ") + f.name + ":" + (f.meta.enumTable != nullptr ? editor::EnumChoices(*f.meta.enumTable) : editor::FieldTypeName(f.type));
				        }
				        return h;
			        };
			        json arr = json::array();
			        std::vector<std::string> listed;
			        for (const ComponentCatalogEntry& e: ComponentCatalog())
			        {
				        if (!e.addable)
				        {
					        continue;
				        }
				        json entry = {{"name", e.name}, {"category", e.category}};
				        if (const auto* rt = reflect::FindComponentType(FieldsTypeOf(e.name)))
				        {
					        entry["fields"] = reflectedHint(*rt);
				        }
				        else if (const auto* fields = editor::FindComponentFields(e.name))
				        {
					        entry["fields"] = fields->fields;
				        }
				        arr.push_back(entry);
				        listed.push_back(e.name);
			        }
			        for (const reflect::ComponentType& rt: reflect::ComponentTypes())
			        {
				        if (std::find(listed.begin(), listed.end(), rt.name) != listed.end())
				        {
					        continue;
				        }
				        arr.push_back(json{{"name", rt.name}, {"category", rt.category}, {"fields", reflectedHint(rt)}});
			        }
			        std::erase_if(arr.get_ref<json::array_t&>(), [&filter](const json& c) { return !Lower(c["name"].get<std::string>()).contains(filter) && !Lower(c["category"].get<std::string>()).contains(filter); });
			        return json{{"components", arr}};
		        }});

		methods.push_back({"scene.save",
		        "save_scene",
		        "Save the live scene to its committable .scene.toml. Defaults to the current scene; pass 'name' to save a copy under a different name. A new scene that was never saved takes the name. startup:true also makes it the scene the game starts on.",
		        true,
		        Obj({{"name", StrProp()}, {"startup", BoolProp()}}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        auto* assets = ctx.services.TryGet<AssetManager>();
			        if (scenes == nullptr || assets == nullptr)
			        {
				        return json{{"error", "no scene/asset subsystem"}};
			        }
			        const std::string name = p.value("name", scenes->GetCurrentScene());
			        if (name.empty())
			        {
				        return json{{"error", "no scene name (open a scene first, or pass 'name')"}};
			        }
			        if (!app::scene::IsValidAssetName(name) && !name.contains("://"))
			        {
				        return json{{"error", "'" + name + "' cannot be a file name"}};
			        }
			        const bool neverSaved = !app::scene::ReadSceneFile(scenes->GetCurrentScene()).has_value() || scenes->GetCurrentScene() == "Untitled";
			        const bool ok = app::scene::QuickSave(ctx.services.Get<World>(), name, assets->GetMaterialRegistry(), assets->GetTextureRegistry(), ctx.services.TryGet<Renderer>());
			        // Tilemap cells live in their own .tiles asset, so flush any edited-in-
			        // memory maps too - else the saved project keeps stale tiles.
			        if (auto* tiles = ctx.services.TryGet<TileAssetStore>())
			        {
				        if (const auto flushed = tiles->FlushDirtyTileMaps(); !flushed.has_value())
				        {
					        AE_WARN(LogCategory::App, "save_scene: failed to flush edited tilemap(s): {}", flushed.error().message);
				        }
			        }
			        if (!ok)
			        {
				        // A save that quietly does nothing is the one failure in this surface
				        // that loses work, so it says which file it could not write. The
				        // specific cause - unwritable directory, failed write - is in the log.
				        const std::string path = io::PlatformPaths::PathToUtf8(std::filesystem::u8path(app::scene::ScenesDirectory()) / (name + ".scene.toml"));
				        return json{{"saved", false}, {"scene", name}, {"error", "could not write '" + path + "' - see the log for the reason"}};
			        }
			        if (neverSaved)
			        {
				        scenes->SetCurrentScene(name);
			        }
			        // A copy saved under another name does not save the current document.
			        // Match the UI save baseline only after this document's write succeeds.
			        if (name == scenes->GetCurrentScene())
			        {
				        if (auto* undo = ctx.services.TryGet<UndoStack>())
				        {
					        undo->MarkSaved();
				        }
			        }
			        json reply{{"saved", ok}, {"scene", name}, {"current", scenes->GetCurrentScene()}};
			        if (p.value("startup", false))
			        {
				        app::LayerContext lc{.services = ctx.services, .frameIndex = ctx.frameIndex};
				        std::string problem;
				        if (!SetStartupScene(lc, name, problem))
				        {
					        reply["error"] = "the scene was saved, but not made the startup scene: " + problem;
				        }
				        reply["startup"] = problem.empty();
			        }
			        return reply;
		        }});

		methods.push_back({"scene.load",
		        "load_scene",
		        "Switch the live editor to a scene by name (tears the current scene down first).",
		        true,
		        Obj({{"name", StrProp()}}, {"name"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        if (scenes == nullptr)
			        {
				        return ErrNoScene();
			        }
			        const std::string name = p.value("name", std::string{});
			        if (name.empty())
			        {
				        return json{{"error", "'name' is required"}};
			        }

			        // Capture before state for undo.
			        auto* undo = ctx.services.TryGet<UndoStack>();
			        auto* assets = ctx.services.TryGet<AssetManager>();
			        World& world = scenes->GetWorld();
			        const std::string beforeScene = scenes->GetCurrentScene();
			        auto beforeDesc = app::scene::CaptureScene(world, assets->GetMaterialRegistry(), assets->GetTextureRegistry(), ctx.services.TryGet<Renderer>());

			        const bool loaded = app::scene::SwitchScene(name, scenes->GetWorld(), app::scene::MakeApplySceneDeps(ctx.services), app::scene::OnLoadFailure::KeepCurrent);
			        if (loaded)
			        {
				        scenes->SetCurrentScene(name);
			        }

			        if (undo != nullptr && loaded)
			        {
				        auto afterDesc = app::scene::CaptureScene(world, assets->GetMaterialRegistry(), assets->GetTextureRegistry(), ctx.services.TryGet<Renderer>());
				        SceneReplaceCommand cmd(beforeDesc, afterDesc, beforeScene, name);
				        undo->Record(std::make_unique<SceneReplaceCommand>(std::move(cmd)));
			        }

			        if (!loaded)
			        {
				        // Every other method says why it refused. This returned a bare
				        // loaded:false, so a caller could not tell a typo from a parse error,
				        // even though the engine had already logged the reason.
				        std::vector<std::string> available = app::scene::ListSceneFiles();
				        std::string detail = "could not load scene '" + name + "' (the current scene is untouched)";
				        if (!available.empty())
				        {
					        detail += "; available: ";
					        for (std::size_t i = 0; i < available.size(); ++i)
					        {
						        detail += (i > 0 ? ", " : "") + available[i];
					        }
				        }
				        return json{{"scene", name}, {"loaded", false}, {"error", detail}};
			        }
			        return json{{"scene", name}, {"loaded", loaded}};
		        }});

		methods.push_back({"scene.new",
		        "new_scene",
		        "Replace the live scene with the engine's starter scene. 'kind' picks the domain: '3d' (default) or '2d' (orthographic camera, sprite/tilemap/2D-physics features). empty:true leaves out its sample objects and keeps only the camera and, in 3D, the light. save_scene with a name gives it its file.",
		        true,
		        Obj({{"kind", json{{"type", "string"}, {"enum", json::array({"2d", "3d"})}}}, {"empty", BoolProp()}}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        if (scenes == nullptr)
			        {
				        return ErrNoScene();
			        }

			        // Capture before state for undo.
			        auto* undo = ctx.services.TryGet<UndoStack>();
			        auto* assets = ctx.services.TryGet<AssetManager>();
			        World& world = scenes->GetWorld();
			        const std::string beforeScene = scenes->GetCurrentScene();
			        auto beforeDesc = app::scene::CaptureScene(world, assets->GetMaterialRegistry(), assets->GetTextureRegistry(), ctx.services.TryGet<Renderer>());

			        const SceneKind kind = p.value("kind", std::string{"3d"}) == "2d" ? SceneKind::Scene2D : SceneKind::Scene3D;
			        const std::string name = app::scene::NewScene(scenes->GetWorld(), app::scene::MakeApplySceneDeps(ctx.services), kind, p.value("empty", false));
			        if (!name.empty())
			        {
				        scenes->SetCurrentScene(name);
			        }

			        if (undo != nullptr && !name.empty())
			        {
				        auto afterDesc = app::scene::CaptureScene(world, assets->GetMaterialRegistry(), assets->GetTextureRegistry(), ctx.services.TryGet<Renderer>());
				        undo->Record(std::make_unique<SceneReplaceCommand>(std::move(beforeDesc), std::move(afterDesc), beforeScene, name));
			        }

			        return json{{"scene", name}, {"kind", kind == SceneKind::Scene2D ? "2d" : "3d"}, {"ok", !name.empty()}};
		        }});

		const auto playHandler = [](const char* which)
		{
			return [which](const json& params, MethodContext& ctx) -> json
			{
				app::LayerContext lc{.services = ctx.services, .frameIndex = ctx.frameIndex};
				bool ok = false;
				const std::string w = which;
				const auto* selected = ctx.services.TryGet<app::ProjectScriptingSettings>();
				const auto* currentPlay = ctx.services.TryGet<app::PlayState>();
				if (w == "play" || (w == "step" && (currentPlay == nullptr || !currentPlay->IsPlaying())) || (w == "toggle" && (currentPlay == nullptr || !currentPlay->IsPlaying())))
				{
					if (const auto preflight = app::ValidatePlaySessionGameplay(ctx.services); !preflight)
					{
						auto failure = GameplayPreflightFailure(selected != nullptr ? selected->language : app::GameplayLanguage::CSharp, preflight.error().message);
						failure["state"] = "editing";
						return failure;
					}
				}
				if (w == "play")
				{
					ok = StartPlaySession(lc);
				}
				else if (w == "stop")
				{
					ok = StopPlaySession(lc);
				}
				else if (w == "pause")
				{
					ok = PausePlaySession(lc);
				}
				else if (w == "resume")
				{
					ok = ResumePlaySession(lc);
				}
				else if (w == "step")
				{
					// `frames` exists so a capture can be taken at a KNOWN frame. Rendering is
					// bit-identical while paused, but the simulation is not static, so two runs
					// only compare if they are stopped on the same frame - and reaching one a
					// step at a time is a round trip per frame.
					ok = StepPlaySession(lc, std::max(1, params.value("frames", 1)));
				}
				else
				{
					ok = TogglePlaySession(lc);
				}
				const auto* playState = ctx.services.TryGet<app::PlayState>();
				const bool noCamera = w == "play" && !ecs::GetMainCameraEntity(ctx.services.Get<World>()).IsValid();
				const auto report = [playState, ok, noCamera]() -> json
				{
					const char* state = "editing";
					bool paused = false;
					double elapsed = 0.0;
					std::uint64_t frames = 0;
					float speed = 1.0f;
					if (playState != nullptr)
					{
						paused = playState->IsPaused();
						state = playState->IsPlaying() ? (paused ? "paused" : "playing") : (playState->IsCompiling() ? "compiling" : "editing");
						elapsed = playState->PlayElapsedSeconds();
						frames = playState->PlayFrameCount();
						speed = playState->TimeScale();
					}
					json reply{{"ok", ok}, {"playing", playState != nullptr && playState->IsPlaying()}, {"paused", paused}, {"state", state}, {"elapsed", elapsed}, {"frame", frames}, {"speed", speed}};
					if (noCamera)
					{
						reply["warning"] = "the scene has no main camera, so the game has nothing to look through: add a Camera, or call set_main_camera";
					}
					return reply;
				};
				if (w == "play" && ok && playState != nullptr && params.value("wait", false))
				{
					// Shorter than aether-ctl's own 30 s, so a long build is answered, not timed out.
					const auto* scripting = ctx.services.TryGet<app::scripting::CSharpScriptingSubsystem>();
					ctx.later = [playState, scripting, report, deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25)]() -> std::optional<json>
					{
						if (playState->IsCompiling() && std::chrono::steady_clock::now() < deadline)
						{
							return std::nullopt;
						}
						if (!playState->IsPlaying() && !playState->IsCompiling())
						{
							if (scripting != nullptr && !scripting->ScriptErrors().empty())
							{
								return json{{"error", "Play did not start. " + scripting->ScriptErrors().back()}};
							}
							return json{{"error", "Play did not start; read console.logs with minimumLevel 'error' for the reason"}};
						}
						return report();
					};
				}
				return report();
			};
		};
		methods.push_back({"engine.play",
		        "play",
		        "Enter Play mode (async): rebuild the C# scripts on a worker thread, then snapshot + start. Returns immediately with state='compiling'; poll info.playState until 'playing', or pass wait:true to be answered once the game runs (or the build fails; still 'compiling' after 25 s means keep polling). Other requests queue behind a waiting one. The editor never blocks. Mirrors the Play button.",
		        true,
		        Obj({{"wait", BoolProp()}}),
		        playHandler("play")});
		methods.push_back({"engine.reload_scripts",
		        "reload_scripts",
		        "Build the project's C# scripts and load them, as F5 does, so a script you have just written can be attached and its properties set. Answers with the script types, or with the compile errors. Stop Play first.",
		        true,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* scripting = ctx.services.TryGet<app::scripting::CSharpScriptingSubsystem>();
			        if (scripting == nullptr)
			        {
				        return json{{"error", "this project has no C# scripts to reload; a Rust project loads its module on Play"}};
			        }
			        const auto* playState = ctx.services.TryGet<app::PlayState>();
			        if (playState != nullptr && (playState->IsPlaying() || playState->IsCompiling()))
			        {
				        return json{{"error", "scripts cannot reload while the game runs: call engine.stop first"}};
			        }
			        ctx.later = [scripting, requested = false, before = std::uint32_t{0}, deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25)]() mutable -> std::optional<json>
			        {
				        // Opening a project builds and loads its scripts too. Idle means that is over, so
				        // the next load is this one's.
				        std::string ignored;
				        if (!requested && scripting->PollRebuildStatus(ignored) == app::scripting::CSharpScriptingSubsystem::BuildStatus::Idle)
				        {
					        before = scripting->ScriptReloadGeneration();
					        scripting->RequestReload();
					        requested = true;
				        }
				        if (!requested || scripting->HasReloadRequest())
				        {
					        return std::chrono::steady_clock::now() < deadline ? std::nullopt : std::optional<json>{json{{"error", "the scripts are still building; call this again"}}};
				        }
				        if (scripting->ScriptReloadGeneration() == before)
				        {
					        return json{{"error", scripting->ScriptErrors().empty() ? "the scripts did not build" : scripting->ScriptErrors().back()}};
				        }
				        return json{{"types", scripting->GetScriptTypeNames()}};
			        };
			        return {};
		        }});
		methods.push_back({"engine.stop", "stop", "Exit Play mode and restore the pre-play scene snapshot.", true, Obj(), playHandler("stop")});
		methods.push_back({"engine.toggle_play", "toggle_play", "Toggle Play/Stop.", true, Obj(), playHandler("toggle")});
		methods.push_back({"engine.pause", "pause", "Freeze the running simulation (state='paused'). Session stays live; no-op unless playing.", true, Obj(), playHandler("pause")});
		methods.push_back({"engine.resume", "resume", "Unfreeze a paused simulation (state='playing'). No-op unless playing.", true, Obj(), playHandler("resume")});
		methods.push_back({"engine.step",
		        "step",
		        "Advance the simulation exactly {frames} frames (default 1; pauses first if running). Use for frame-by-frame debugging, and to reach a KNOWN frame before render.capture_texture - a paused frame renders bit-identically, so two runs stopped on the same frame can be compared pixel for pixel.",
		        true,
		        Obj({{"frames", json{{"type", "integer"}, {"minimum", 1}, {"maximum", 100000}}}}),
		        playHandler("step")});
		methods.push_back({"engine.set_speed",
		        "set_speed",
		        "Set the play-speed multiplier (0.05-16; 1=normal, <1 slow-mo, >1 fast-forward). Persists across Play sessions, and 'info' reports the current value as 'speed'.",
		        true,
		        Obj({{"speed", json{{"type", "number"}, {"minimum", 0.05}, {"maximum", 16.0}}}}, {"speed"}),
		        [](const json& params, MethodContext& ctx) -> json
		        {
			        auto* playState = ctx.services.TryGet<app::PlayState>();
			        if (playState == nullptr)
			        {
				        return json{{"ok", false}, {"error", "play state unavailable"}};
			        }
			        if (params.contains("speed") && params["speed"].is_number())
			        {
				        playState->SetTimeScale(params["speed"].get<float>());
			        }
			        return json{{"ok", true}, {"speed", playState->TimeScale()}};
		        }});
		methods.push_back({"engine.send_input",
		        "send_input",
		        "Inject synthetic keyboard state for headless playtesting: {down:[names], up:[names], clear?:bool}. Keys stay held until released, `clear`, or Stop. Names: left/right/up/down, space, enter, escape, tab, shift, ctrl, alt, "
		        "backspace, delete, home, end, pageup, pagedown, f1-f12, or a single letter a-z / digit 0-9. OR'd over the real keyboard, so IsKeyDown and the IsKeyPressed down-edge both fire. Pass {text:\"...\"} to type characters into a focused text field. GAMEPAD: {pad_connected:true} presents a synthetic controller (slot via {pad_slot}, default 0); {pad_down:[names], pad_up:[names]} with a/b/x/y, lb/rb, lt/rt, back/start/guide, lthumb/rthumb, dpad_up/dpad_down/dpad_left/dpad_right; {pad_axis:{left_x:0.5, left_y:-1.0}} sets axes with names left_x/left_y/right_x/right_y/left_trigger/right_trigger. Axis values use the RAW controller convention (-1 is stick UP, and a released trigger is -1, not 0) so the engine's own normalisation is what gets exercised rather than bypassed.",
		        true,
		        Obj({{"down", json{{"type", "array"}, {"items", StrProp()}}},
		                {"up", json{{"type", "array"}, {"items", StrProp()}}},
		                {"clear", json{{"type", "boolean"}}},
		                {"text", StrProp()},
		                {"mouse_down", json{{"type", "array"}, {"items", StrProp()}}},
		                {"mouse_up", json{{"type", "array"}, {"items", StrProp()}}},
		                {"mouse_world", json{{"type", "array"}, {"items", json{{"type", "number"}}}}},
		                {"mouse_pos", json{{"type", "array"}, {"items", json{{"type", "number"}}}}},
		                {"pad_connected", json{{"type", "boolean"}}},
		                {"pad_slot", json{{"type", "integer"}}},
		                {"pad_down", json{{"type", "array"}, {"items", StrProp()}}},
		                {"pad_up", json{{"type", "array"}, {"items", StrProp()}}},
		                {"pad_axis", json{{"type", "object"}}}}),
		        [](const json& params, MethodContext& ctx) -> json
		        {
			        auto* input = ctx.services.TryGet<Input>();
			        if (input == nullptr)
			        {
				        return json{{"ok", false}, {"error", "input service unavailable"}};
			        }
			        if (params.value("clear", false))
			        {
				        input->ClearSyntheticKeys();
				        input->ClearSyntheticMouse();
				        input->ClearSyntheticChars();
				        input->ClearSyntheticGamepads();
			        }
			        json applied = json::array();
			        json unknown = json::array();
			        const auto apply = [&](const char* field, bool down)
			        {
				        if (!params.contains(field) || !params[field].is_array())
				        {
					        return;
				        }
				        for (const auto& entry: params[field])
				        {
					        if (!entry.is_string())
					        {
						        continue;
					        }
					        const std::string name = entry.get<std::string>();
					        const int code = Input::KeyCodeFromName(name);
					        if (code >= 0)
					        {
						        input->SetSyntheticKey(code, down);
						        applied.push_back(name);
					        }
					        else
					        {
						        unknown.push_back(name);
					        }
				        }
			        };
			        apply("down", true);
			        apply("up", false);

			        // Typed text goes through the same char queue a real keyboard fills, so a
			        // headless test drives text fields exactly like a player: type, then Enter.
			        if (params.contains("text") && params["text"].is_string())
			        {
				        input->SetSyntheticChars(params["text"].get<std::string>());
			        }

			        // Mouse: buttons by name, and an injected cursor. `mouse_world` is the useful one for
			        // tests - aim at a world position and let the main camera do the projection, so a
			        // click-and-drag tool (drawing, painting) can be driven without knowing pixels.
			        const auto mouseButton = [](const std::string& n) -> int
			        {
				        if (n == "left")
				        {
					        return 0;
				        }
				        if (n == "right")
				        {
					        return 1;
				        }
				        if (n == "middle")
				        {
					        return 2;
				        }
				        return -1;
			        };
			        const auto applyMouse = [&](const char* field, bool down)
			        {
				        if (!params.contains(field) || !params[field].is_array())
				        {
					        return;
				        }
				        for (const auto& entry: params[field])
				        {
					        if (!entry.is_string())
					        {
						        continue;
					        }
					        const std::string name = entry.get<std::string>();
					        if (const int b = mouseButton(name); b >= 0)
					        {
						        input->SetSyntheticMouseButton(b, down);
						        applied.push_back(name);
					        }
					        else
					        {
						        unknown.push_back(name);
					        }
				        }
			        };
			        applyMouse("mouse_down", true);
			        applyMouse("mouse_up", false);

			        if (params.contains("mouse_pos") && params["mouse_pos"].is_array() && params["mouse_pos"].size() == 2)
			        {
				        input->SetSyntheticMousePos({params["mouse_pos"][0].get<float>(), params["mouse_pos"][1].get<float>()});
				        applied.push_back("mouse_pos");
			        }
			        else if (params.contains("mouse_world") && params["mouse_world"].is_array() && params["mouse_world"].size() == 2)
			        {
				        // Invert the ortho screen->world the scripts use (see aether_camera_screen_to_world).
				        auto& world = ctx.services.Get<World>();
				        const aether::Entity cam = aether::ecs::GetMainCameraEntity(world);
				        const auto* cc = world.TryGet<aether::CameraComponent>(cam);
				        const auto* tc = world.TryGet<aether::TransformComponent>(cam);
				        const glm::vec2 target = input->GetMouseTargetSize();
				        if (cc == nullptr || tc == nullptr || target.x <= 0.0f || target.y <= 0.0f)
				        {
					        unknown.push_back("mouse_world");
				        }
				        else
				        {
					        const glm::vec2 wp{params["mouse_world"][0].get<float>(), params["mouse_world"][1].get<float>()};
					        const glm::vec3 camPos = glm::vec3(tc->localToWorld[3]);
					        const float halfH = cc->orthographicHeight * 0.5f;
					        const float halfW = halfH * (target.x / target.y);
					        const float ndcX = halfW > 0.0f ? (wp.x - camPos.x) / halfW : 0.0f;
					        const float ndcY = halfH > 0.0f ? (wp.y - camPos.y) / halfH : 0.0f;
					        input->SetSyntheticMousePos({(ndcX + 1.0f) * 0.5f * target.x, (1.0f - ndcY) * 0.5f * target.y});
					        applied.push_back("mouse_world");
				        }
			        }
			        // Gamepad. Injected at the RAW controller convention on purpose: the whole
			        // point of the deadzone and sign handling in Input is the conversion, and a
			        // test that injects already-converted values would prove nothing about it.
			        const int padSlot = params.value("pad_slot", 0);
			        if (params.contains("pad_connected") && params["pad_connected"].is_boolean())
			        {
				        input->SetSyntheticGamepadConnected(padSlot, params["pad_connected"].get<bool>());
				        applied.push_back("pad_connected");
			        }

			        const auto padButton = [](const std::string& n) -> int
			        {
				        static const std::unordered_map<std::string, aether::GamepadButton> kNames{
				                {"a", aether::GamepadButton::A},
				                {"b", aether::GamepadButton::B},
				                {"x", aether::GamepadButton::X},
				                {"y", aether::GamepadButton::Y},
				                {"lb", aether::GamepadButton::LeftBumper},
				                {"rb", aether::GamepadButton::RightBumper},
				                {"back", aether::GamepadButton::Back},
				                {"start", aether::GamepadButton::Start},
				                {"guide", aether::GamepadButton::Guide},
				                {"lthumb", aether::GamepadButton::LeftThumb},
				                {"rthumb", aether::GamepadButton::RightThumb},
				                {"dpad_up", aether::GamepadButton::DpadUp},
				                {"dpad_right", aether::GamepadButton::DpadRight},
				                {"dpad_down", aether::GamepadButton::DpadDown},
				                {"dpad_left", aether::GamepadButton::DpadLeft},
				        };
				        const auto it = kNames.find(n);
				        return it != kNames.end() ? static_cast<int>(it->second) : -1;
			        };
			        const auto applyPad = [&](const char* field, bool down)
			        {
				        if (!params.contains(field) || !params[field].is_array())
				        {
					        return;
				        }
				        for (const auto& entry: params[field])
				        {
					        if (!entry.is_string())
					        {
						        continue;
					        }
					        const std::string name = entry.get<std::string>();
					        // lt/rt are triggers, not buttons - accept them here anyway and drive the
					        // axis, because "press the right trigger" is what a test author means and
					        // making them reach for pad_axis with a -1..1 value is a trap.
					        if (name == "lt" || name == "rt")
					        {
						        input->SetSyntheticGamepadAxis(padSlot, name == "lt" ? aether::GamepadAxis::LeftTrigger : aether::GamepadAxis::RightTrigger, down ? 1.0f : -1.0f);
						        applied.push_back(name);
						        continue;
					        }
					        if (const int b = padButton(name); b >= 0)
					        {
						        input->SetSyntheticGamepadButton(padSlot, static_cast<aether::GamepadButton>(b), down);
						        applied.push_back(name);
					        }
					        else
					        {
						        unknown.push_back(name);
					        }
				        }
			        };
			        applyPad("pad_down", true);
			        applyPad("pad_up", false);

			        if (params.contains("pad_axis") && params["pad_axis"].is_object())
			        {
				        static const std::unordered_map<std::string, aether::GamepadAxis> kAxes{
				                {"left_x", aether::GamepadAxis::LeftX},
				                {"left_y", aether::GamepadAxis::LeftY},
				                {"right_x", aether::GamepadAxis::RightX},
				                {"right_y", aether::GamepadAxis::RightY},
				                {"left_trigger", aether::GamepadAxis::LeftTrigger},
				                {"right_trigger", aether::GamepadAxis::RightTrigger},
				        };
				        for (const auto& [name, value]: params["pad_axis"].items())
				        {
					        const auto it = kAxes.find(name);
					        if (it == kAxes.end() || !value.is_number())
					        {
						        unknown.push_back(name);
						        continue;
					        }
					        input->SetSyntheticGamepadAxis(padSlot, it->second, value.get<float>());
					        applied.push_back(name);
				        }
			        }

			        return json{{"ok", true}, {"applied", applied}, {"unknown", unknown}};
		        }});

		methods.push_back({"engine.play_input_sequence",
		        "play_input_sequence",
		        "Play a timed input sequence for auto-testing (frame-accurate, on the game clock: times are simulated seconds, so a pause or slow frames stretch it in wall time). Provide 'text' (inline) or 'file' (path to a .seq file). Each line is '<time_seconds> <op> [keys...]' where op is hold (keys stay down until a "
		        "later release/clear), press/tap (a real key edge every time: down now, auto-released ~0.1s later - use this for repeated presses in one sequence), release/up (release keys; 'release all' clears everything), clear (keys and a "
		        "sequence-set stick), or stick <x> <y> (gamepad 0's left stick, raw -1..1 like send_input's pad_axis left_x/left_y, held until the next stick line) - an analog direction on the same frame-accurate clock; keys use the "
		        "same names as send_input. '#' starts a comment. Held keys stay down after the last event: end with 'clear'. Pass {stop:true} to abort a "
		        "running sequence (keys and stick released). Returns {events, duration}.",
		        true,
		        Obj({{"text", StrProp()}, {"file", StrProp()}, {"stop", json{{"type", "boolean"}}}}),
		        [](const json& params, MethodContext& ctx) -> json
		        {
			        auto* input = ctx.services.TryGet<Input>();
			        if (input == nullptr)
			        {
				        return json{{"ok", false}, {"error", "input service unavailable"}};
			        }
			        if (params.value("stop", false))
			        {
				        input->StopInputSequence();
				        return json{{"ok", true}, {"stopped", true}};
			        }
			        std::string text;
			        if (params.contains("text") && params["text"].is_string())
			        {
				        text = params["text"].get<std::string>();
			        }
			        else if (params.contains("file") && params["file"].is_string())
			        {
				        const std::string path = params["file"].get<std::string>();
				        auto contents = io::file_util::ReadText(path);
				        if (!contents)
				        {
					        return json{{"ok", false}, {"error", "could not read sequence file: " + path}};
				        }
				        text = *contents;
			        }
			        else
			        {
				        return json{{"ok", false}, {"error", "provide 'text' (inline) or 'file' (path)"}};
			        }

			        std::string error;
			        std::vector<Input::InputSequenceEvent> events = Input::ParseInputSequence(text, error);
			        if (!error.empty())
			        {
				        return json{{"ok", false}, {"error", error}};
			        }
			        if (events.empty())
			        {
				        return json{{"ok", false}, {"error", "sequence has no events"}};
			        }
			        float duration = 0.0f;
			        for (const Input::InputSequenceEvent& e: events)
			        {
				        duration = std::max(duration, e.time);
			        }
			        const std::size_t count = events.size();
			        input->PlayInputSequence(std::move(events));
			        return json{{"ok", true}, {"events", count}, {"duration", duration}};
		        }});

		methods.push_back({"scene.environment",
		        "scene_environment",
		        "Read or edit the scene's sun and ambient lighting (what scene.save writes to the [environment] block). Every field is optional; "
		        "pass any of sunColor, sunIntensity, ambient, objectAmbient, objectLight0Color, objectLight1Color as [r,g,b] (sunIntensity a number) "
		        "to change them live. Returns the current values. Save the scene to keep them.",
		        true,
		        Obj({{"sunColor", kVec3}, {"sunIntensity", NumProp()}, {"ambient", kVec3}, {"objectAmbient", kVec3}, {"objectLight0Color", kVec3}, {"objectLight1Color", kVec3}}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* renderer = ctx.services.TryGet<Renderer>();
			        if (renderer == nullptr)
			        {
				        return json{{"ok", false}, {"error", "renderer unavailable"}};
			        }
			        const glm::vec3 sunDir = renderer->GetDirectionalLightDirection();
			        const float sunIntensity = p.contains("sunIntensity") && p["sunIntensity"].is_number() ? p["sunIntensity"].get<float>()
			                                                                                              : renderer->GetDirectionalLightIntensity();
			        renderer->SetDirectionalLight(sunDir, sunIntensity);
			        renderer->SetSunColor(ReadVec3(p, "sunColor", renderer->GetSunColor()));
			        renderer->SetAmbientLight(ReadVec3(p, "ambient", renderer->GetAmbientLight()));
			        renderer->SetObjectLights(ReadVec3(p, "objectAmbient", glm::vec3(renderer->GetObjectAmbientVector())),
			                glm::vec3(renderer->GetObjectLight0DirectionVector()),
			                ReadVec3(p, "objectLight0Color", glm::vec3(renderer->GetObjectLight0ColorVector())),
			                glm::vec3(renderer->GetObjectLight1DirectionVector()),
			                ReadVec3(p, "objectLight1Color", glm::vec3(renderer->GetObjectLight1ColorVector())));
			        const auto v = [](glm::vec3 c) { return json::array({c.x, c.y, c.z}); };
			        return json{{"ok", true},
			                {"sunColor", v(renderer->GetSunColor())},
			                {"sunIntensity", renderer->GetDirectionalLightIntensity()},
			                {"ambient", v(renderer->GetAmbientLight())},
			                {"objectAmbient", v(glm::vec3(renderer->GetObjectAmbientVector()))},
			                {"objectLight0Color", v(glm::vec3(renderer->GetObjectLight0ColorVector()))},
			                {"objectLight1Color", v(glm::vec3(renderer->GetObjectLight1ColorVector()))}};
		        }});

		methods.push_back({"rendergraph",
		        "query_rendergraph",
		        "Dump the live render graph: every compiled pass with its type, dependencies, produced/consumed frame products, and last CPU time.",
		        false,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* rendering = ctx.services.TryGet<RenderingSubsystem>();
			        if (rendering == nullptr)
			        {
				        return json{{"error", "no rendering subsystem"}};
			        }
			        json arr = json::array();
			        for (const RenderGraph::PassInfo& pass: rendering->GetRenderGraph().GetPasses())
			        {
				        arr.push_back(json{{"name", pass.name},
				                {"index", pass.index},
				                {"graphics", pass.isGraphics},
				                {"compute", pass.isCompute},
				                {"asyncCompute", pass.isAsyncCompute},
				                {"compiled", pass.isCompiled},
				                {"culled", pass.isCulled},
				                {"dependencies", pass.logicalDependencies},
				                {"producedFrameProducts", pass.producedFrameProducts},
				                {"consumedFrameProducts", pass.consumedFrameProducts},
				                {"colorWriteCount", pass.colorWriteCount},
				                {"hasDepthWrite", pass.hasDepthWrite},
				                {"cpuTimeMs", pass.lastCpuTimeMs},
				                {"gpuTimeMs", pass.lastGpuTimeMs}});
			        }
			        return json{{"passes", arr}};
		        }});

		methods.push_back({"streaming.status", "streaming_status",
		        "Live streaming regions, requests, asset residency and budgets. Render allocator and driver baseline is available separately through render.memory.",
		        false, Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* scene = ctx.services.TryGet<app::scripting::SceneContext>();
			        if (!scene || !scene->streaming)
				        return json{{"active", false}, {"regions", json::array()}, {"sources", json::array()}, {"requests", json::array()}, {"renderMemoryMethod", "render.memory"}};
			        auto result = json::parse(scene->streaming->GetDiagnosticsJson(), nullptr, false);
			        if (result.is_discarded() || !result.is_object())
				        return json{{"error", "invalid streaming diagnostics"}};
			        result["active"] = true;
			        result["renderMemoryMethod"] = "render.memory";
			        return result;
		        }});

		methods.push_back({"streaming.source", "streaming_source",
		        "Set or remove a streaming source. Priority is 0 critical through 3 background.",
		        true, Obj({{"id", StrProp()}, {"remove", BoolProp()}, {"position", kVec3}, {"loadRadius", NumProp()}, {"prefetchRadius", NumProp()}, {"priority", IntProp()}}, {"id"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* scene = ctx.services.TryGet<app::scripting::SceneContext>();
			        if (!scene || !scene->streaming) return json{{"error", "streaming inactive"}};
			        if (!p.contains("id") || !p["id"].is_string()) return json{{"error", "id must be a string"}};
			        const auto id = p["id"].get<std::string>();
			        if (id.empty() || id.size() > 256) return json{{"error", "invalid source id"}};
			        if (p.contains("remove") && !p["remove"].is_boolean()) return json{{"error", "remove must be boolean"}};
			        if (p.value("remove", false)) return json{{"ok", scene->streaming->RemoveSource(id)}};
			        if (!p.contains("position") || !p["position"].is_array() || p["position"].size() != 3 ||
			                !p.contains("loadRadius") || !p["loadRadius"].is_number() || !p.contains("prefetchRadius") || !p["prefetchRadius"].is_number())
				        return json{{"error", "position, loadRadius and prefetchRadius are required"}};
			        if (p.contains("priority") && (!p["priority"].is_number_integer() || p["priority"].get<double>() < 0 || p["priority"].get<double>() > 3))
				        return json{{"error", "priority must be 0..3"}};
			        streaming::Source source;
			        source.id = id;
			        for (int i = 0; i < 3; ++i)
			        {
				        if (!p["position"][i].is_number()) return json{{"error", "position must contain numbers"}};
				        source.position[i] = p["position"][i].get<float>();
				        if (!std::isfinite(source.position[i])) return json{{"error", "position must be finite"}};
			        }
			        source.loadRadius = p["loadRadius"].get<float>();
			        source.prefetchRadius = p["prefetchRadius"].get<float>();
			        if (!std::isfinite(source.loadRadius) || !std::isfinite(source.prefetchRadius) || source.loadRadius < 0 || source.prefetchRadius < source.loadRadius)
				        return json{{"error", "invalid source radii"}};
			        source.priority = static_cast<io::IOPriority>(p.value("priority", 2));
			        auto result = scene->streaming->SetSource(std::move(source));
			        if (!result) return json{{"error", result.error().message}};
			        return json{{"ok", true}};
		        }});

		methods.push_back({"streaming.request", "streaming_request",
		        "Request a region for activation or prefetch; returns the request ID and current state.",
		        true, Obj({{"region", StrProp()}, {"activate", BoolProp()}, {"priority", IntProp()}}, {"region"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* scene = ctx.services.TryGet<app::scripting::SceneContext>();
			        if (!scene || !scene->streaming) return json{{"error", "streaming inactive"}};
			        if (!p.contains("region") || !p["region"].is_string()) return json{{"error", "region must be a string"}};
			        const auto region = p["region"].get<std::string>();
			        if (region.empty() || region.size() > 256) return json{{"error", "invalid region id"}};
			        if (p.contains("activate") && !p["activate"].is_boolean()) return json{{"error", "activate must be boolean"}};
			        if (p.contains("priority") && (!p["priority"].is_number_integer() || p["priority"].get<double>() < 0 || p["priority"].get<double>() > 3))
				        return json{{"error", "priority must be 0..3"}};
			        const auto id = scene->streaming->Request(region, p.value("activate", true), static_cast<io::IOPriority>(p.value("priority", 2)));
			        if (!id) return json{{"error", "request rejected"}};
			        return json{{"id", id}, {"state", static_cast<std::uint32_t>(scene->streaming->GetRequestState(id))}};
		        }});

		for (const bool cancel : {true, false})
		{
			methods.push_back({cancel ? "streaming.cancel" : "streaming.release", cancel ? "streaming_cancel" : "streaming_release",
			        cancel ? "Cancel a streaming request." : "Release a streaming request claim.",
			        true, Obj({{"id", IntProp()}}, {"id"}),
			        [cancel](const json& p, MethodContext& ctx) -> json
			        {
				        auto* scene = ctx.services.TryGet<app::scripting::SceneContext>();
				        if (!scene || !scene->streaming) return json{{"error", "streaming inactive"}};
				        if (!p.contains("id") || !p["id"].is_number_integer() || (!p["id"].is_number_unsigned() && p["id"].get<std::int64_t>() <= 0))
					        return json{{"error", "id must be a positive integer"}};
				        const auto id = p["id"].get<std::uint64_t>();
				        if (!id) return json{{"error", "id must be a positive integer"}};
				        const bool ok = cancel ? scene->streaming->Cancel(id) : scene->streaming->Release(id);
				        return json{{"ok", ok}, {"id", id}, {"state", static_cast<std::uint32_t>(scene->streaming->GetRequestState(id))}};
			        }});
		}

		methods.push_back({"render.stats",
		        "render_stats",
		        "Render-graph frame statistics: pass/barrier counts, transient-image cache hit/miss, and the transient GPU heap capacity vs. bytes used - the engine's per-frame allocation profile.",
		        false,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* rendering = ctx.services.TryGet<RenderingSubsystem>();
			        if (rendering == nullptr)
			        {
				        return json{{"error", "no rendering subsystem"}};
			        }
			        const FrameStats& s = rendering->GetRenderGraph().GetFrameStats();
			        return json{{"passCount", s.passCount},
			                {"barrierCount", s.barrierCount},
			                {"transientImageCount", s.transientImageCount},
			                {"transientBufferCount", s.transientBufferCount},
			                {"transientAllocatedTotal", s.transientAllocated},
			                {"transientCacheHitTotal", s.transientCacheHit},
			                {"transientCacheMissTotal", s.transientCacheMiss},
			                {"pendingDestructions", s.pendingDestructions},
			                {"cacheSize", s.cacheSize},
			                {"pooledImageCount", s.pooledImageCount},
			                {"pooledBufferCount", s.pooledBufferCount},
			                {"aliasedImageCount", s.aliasedImageCount},
			                {"aliasedBufferCount", s.aliasedBufferCount},
			                {"heapCapacityBytes", s.heapCapacity},
			                {"heapUsedBytes", s.heapUsed},
			                {"transientLogicalBytes", s.transientLogicalBytes},
			                {"transientPhysicalBytes", s.transientPhysicalBytes},
			                {"frame", ctx.frameIndex},
			                {"fps", ctx.fps},
			                {"frameMs", LoopFrameMs(ctx.services)}};
		        }});

		methods.push_back({"render.benchmark",
		        "render_benchmark",
		        "Per-pass GPU and CPU timing for the last rendered frame, sorted by GPU time (slowest first), plus the hottest pass, graph totals for both, and this frame's fps. GPU time is the one that answers \"what does this pass cost\" - CPU time here is only the cost of RECORDING the pass, so a heavy shader shows as expensive on gpuTimeMs and near-free on cpuTimeMs. Poll repeatedly to sample min/avg/max; single frames vary by ~10%.",
		        false,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* rendering = ctx.services.TryGet<RenderingSubsystem>();
			        if (rendering == nullptr)
			        {
				        return json{{"error", "no rendering subsystem"}};
			        }
			        std::vector<RenderGraph::PassInfo> passes = rendering->GetRenderGraph().GetPasses();
			        std::erase_if(passes, [](const RenderGraph::PassInfo& p) { return p.isCulled || !p.isCompiled; });
			        // Sorted by GPU time, because that is what a pass actually costs. Sorting
			        // by CPU time puts whichever pass recorded the most draw calls on top and
			        // buries the expensive shaders, which reads as "the renderer is cheap".
			        std::ranges::sort(passes, std::ranges::greater{}, &RenderGraph::PassInfo::lastGpuTimeMs);
			        json arr = json::array();
			        float totalCpu = 0.0f;
			        float totalGpu = 0.0f;
			        for (const RenderGraph::PassInfo& p: passes)
			        {
				        totalCpu += p.lastCpuTimeMs;
				        totalGpu += p.lastGpuTimeMs;
				        arr.push_back(json{{"name", p.name}, {"gpuTimeMs", p.lastGpuTimeMs}, {"cpuTimeMs", p.lastCpuTimeMs}, {"graphics", p.isGraphics}, {"compute", p.isCompute}, {"asyncCompute", p.isAsyncCompute}});
			        }
			        json result{{"passes", arr}, {"activePassCount", passes.size()}, {"totalGpuMs", totalGpu}, {"totalCpuMs", totalCpu}, {"frame", ctx.frameIndex}, {"fps", ctx.fps}};
			        if (!passes.empty())
			        {
				        result["hottest"] = json{{"name", passes.front().name}, {"gpuTimeMs", passes.front().lastGpuTimeMs}, {"cpuTimeMs", passes.front().lastCpuTimeMs}};
			        }
			        return result;
		        }});

		methods.push_back({"viewport.screenshot",
		        "screenshot",
		        "Take a screenshot: capture the current editor frame, to SEE what the editor is rendering. Saves a full-size .png ('path', or a default under the user data folder's screenshots) and a small JPEG 'preview' beside it, at most 1568 px wide or high, which MCP shows as a picture. preview:false skips that. view:\"game\" captures the running game alone, as a player sees it, without the editor around it; 'size' [w, h] then sets its resolution.",
		        false,
		        Obj({{"path", StrProp()}, {"preview", BoolProp()}, {"view", json{{"type", "string"}, {"enum", json::array({"editor", "game"})}}}, {"size", json{{"type", "array"}, {"items", json{{"type", "integer"}, {"minimum", 64}, {"maximum", 8192}}}, {"minItems", 2}, {"maxItems", 2}}}}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* shot = ctx.services.TryGet<ScreenshotService>();
			        if (shot == nullptr || !shot->IsInitialized())
			        {
				        return json{{"error", "no screenshot service"}};
			        }
			        std::string path = p.value("path", std::string{});
			        if (path.empty())
			        {
				        const std::filesystem::path dir = io::PlatformPaths::GetUserConfigDir() / "screenshots";
				        path = io::PlatformPaths::PathToUtf8(dir / ("shot_" + std::to_string(ctx.frameIndex) + ".png"));
			        }
			        const bool preview = p.value("preview", true);
			        if (p.value("view", std::string{}) != "game")
			        {
				        if (p.contains("size"))
				        {
					        return json{{"error", "'size' goes with view:\"game\""}};
				        }
				        ctx.later = ReplyWhenCaptured(shot->Request(path, -1.0f, preview), path, "capture failed", preview);
				        return {};
			        }
			        const auto* play = ctx.services.TryGet<app::PlayState>();
			        auto* rendering = ctx.services.TryGet<RenderingSubsystem>();
			        if (play == nullptr || !play->IsPlaying() || rendering == nullptr)
			        {
				        return json{{"error", "view:\"game\" needs the game running: call play with wait:true first"}};
			        }
			        const SceneViewportSettings before = rendering->GetSceneViewportSettings();
			        std::optional<gpu::Extent2D> wanted;
			        if (p.contains("size"))
			        {
				        wanted = gpu::Extent2D{p["size"][0].get<std::uint32_t>(), p["size"][1].get<std::uint32_t>()};
				        rendering->SetSceneViewportSettings(ctx.services, {.resolutionMode = SceneViewportResolutionMode::Custom, .customExtent = *wanted});
			        }
			        ctx.later = [shot, rendering, &services = ctx.services, before, wanted, path, preview, settle = wanted ? 8 : 0, deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8),
			                            pending = std::function<std::optional<json>()>{}]() mutable -> std::optional<json>
			        {
				        const auto finish = [&](json reply) -> json
				        {
					        if (wanted)
					        {
						        rendering->SetSceneViewportSettings(services, before);
					        }
					        return reply;
				        };
				        if (pending)
				        {
					        auto reply = pending();
					        return reply ? std::optional<json>{finish(std::move(*reply))} : std::nullopt;
				        }
				        const gpu::Extent2D now = rendering->GetPostProcessStack().GetExtent();
				        if (wanted && (now.width != wanted->width || now.height != wanted->height))
				        {
					        return std::chrono::steady_clock::now() < deadline ? std::nullopt : std::optional<json>{finish(json{{"error", "the game view did not take the new size"}})};
				        }
				        // Frames already on their way were drawn at the old size.
				        if (settle-- > 0)
				        {
					        return std::nullopt;
				        }
				        const auto textures = gpu::ResourceRegistry::ListDebugTextures();
				        const auto found = std::ranges::find_if(textures, [](const gpu::DebugTextureInfo& t) { return t.debugName.contains("PostProcess.FinalColor"); });
				        if (found == textures.end())
				        {
					        return finish(json{{"error", "the game view has not been drawn yet"}});
				        }
				        pending = ReplyWhenCaptured(
				                shot->RequestImage(gpu::ResourceRegistry::ResolveTextureImage(found->handle), found->extent, found->format, found->aspect, gpu::ImageLayout::ShaderReadOnly, path, preview), path, "capture failed", preview);
				        return std::nullopt;
			        };
			        return {};
		        }});

		methods.push_back({"render.textures",
		        "list_textures",
		        "List every registered texture / render target (shadow atlas, GBuffer, scene color, asset textures): name, format, extent, aspect, mips, layers, bindless slot.",
		        false,
		        Obj(),
		        [](const json&, MethodContext&) -> json
		        {
			        json arr = json::array();
			        for (const gpu::DebugTextureInfo& t: gpu::ResourceRegistry::ListDebugTextures())
			        {
				        arr.push_back(json{{"name", LogicalTexName(t.debugName)},
				                {"source", t.debugName},
				                {"format", static_cast<int>(t.format)},
				                {"width", t.extent.width},
				                {"height", t.extent.height},
				                {"aspect", static_cast<int>(t.aspect)},
				                {"mipLevels", t.mipLevels},
				                {"arrayLayers", t.arrayLayers},
				                {"bindlessSlot", t.hasBindlessSampled ? static_cast<int>(t.bindlessSampledSlot) : -1}});
			        }
			        return json{{"textures", arr}};
		        }});

		methods.push_back({"render.memory",
		        "render_memory",
		        "GPU memory breakdown: what the driver says this process holds, what the allocator holds for it, and every texture / buffer that makes it up (largest first). Use it to find out where VRAM actually goes. "
		        "'limit' caps how many texture and buffer rows come back (default 24); pass 0 for the totals and heap figures with no rows, which is the whole answer when you only want to compare counts or watch for a leak.",
		        false,
		        Obj({{"limit", IntProp()}}),
		        [](const json& p, MethodContext&) -> json
		        {
			        const auto limit = static_cast<std::size_t>(p.value("limit", 24));

			        const gpu::GpuMemoryReport report = gpu::ResourceRegistry::QueryMemoryReport();
			        json heaps = json::array();
			        for (const gpu::MemoryHeapReport& heap: report.heaps)
			        {
				        heaps.push_back(json{{"heapIndex", heap.heapIndex},
				                {"deviceLocal", heap.deviceLocal},
				                {"heapSizeBytes", heap.heapSize},
				                {"allocatorBlockBytes", heap.blockBytes},
				                {"allocatorUsedBytes", heap.allocationBytes},
				                {"blockCount", heap.blockCount},
				                {"allocationCount", heap.allocationCount},
				                {"processUsageBytes", heap.processUsage},
				                {"processBudgetBytes", heap.processBudget}});
			        }

			        auto textures = gpu::ResourceRegistry::ListDebugTextures();
			        std::ranges::sort(textures, std::ranges::greater{}, &gpu::DebugTextureInfo::allocationBytes);
			        gpu::DeviceSize textureBytes = 0;
			        gpu::DeviceSize aliasedTextureCount = 0;
			        json textureRows = json::array();
			        for (const gpu::DebugTextureInfo& t: textures)
			        {
				        textureBytes += t.allocationBytes;
				        aliasedTextureCount += t.ownsAllocation ? 0u : 1u;
				        if (textureRows.size() >= limit)
				        {
					        continue;
				        }
				        textureRows.push_back(json{{"name", LogicalTexName(t.debugName)},
				                {"bytes", t.allocationBytes},
				                {"width", t.extent.width},
				                {"height", t.extent.height},
				                {"format", static_cast<int>(t.format)},
				                {"mipLevels", t.mipLevels},
				                {"arrayLayers", t.arrayLayers},
				                {"aliased", !t.ownsAllocation}});
			        }

			        auto buffers = gpu::ResourceRegistry::ListDebugBuffers();
			        std::ranges::sort(buffers, std::ranges::greater{}, &gpu::DebugBufferInfo::allocationBytes);
			        gpu::DeviceSize bufferBytes = 0;
			        gpu::DeviceSize mappedBufferBytes = 0;
			        json bufferRows = json::array();
			        for (const gpu::DebugBufferInfo& b: buffers)
			        {
				        bufferBytes += b.allocationBytes;
				        mappedBufferBytes += b.hostMapped ? b.allocationBytes : 0;
				        if (bufferRows.size() >= limit)
				        {
					        continue;
				        }
				        bufferRows.push_back(json{{"name", LogicalTexName(b.debugName)}, {"bytes", b.allocationBytes}, {"sizeBytes", b.size}, {"hostMapped", b.hostMapped}, {"aliased", !b.ownsAllocation}});
			        }

			        return json{{"allocatorBlockBytes", report.blockBytes},
			                {"allocatorUsedBytes", report.allocationBytes},
			                {"allocatorBlockCount", report.blockCount},
			                {"allocatorAllocationCount", report.allocationCount},
			                {"heaps", heaps},
			                {"textureCount", textures.size()},
			                {"textureBytes", textureBytes},
			                {"aliasedTextureCount", aliasedTextureCount},
			                {"bufferCount", buffers.size()},
			                {"bufferBytes", bufferBytes},
			                {"mappedBufferBytes", mappedBufferBytes},
			                {"textures", textureRows},
			                {"buffers", bufferRows}};
		        }});

		methods.push_back({"render.capture_texture",
		        "capture_texture",
		        "Capture a registered texture / render target (name from list_textures) to a .png and return its path - use it to SEE any GPU texture, not just the viewport. Handles 8-bit color, depth (normalized grayscale) and HDR (tonemapped) "
		        "targets. Also writes the small JPEG 'preview' that screenshot does; preview:false skips it.",
		        false,
		        Obj({{"name", StrProp()}, {"path", StrProp()}, {"preview", BoolProp()}}, {"name"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* shot = ctx.services.TryGet<ScreenshotService>();
			        if (shot == nullptr || !shot->IsInitialized())
			        {
				        return json{{"error", "no screenshot service"}};
			        }
			        const std::string name = p.value("name", std::string{});
			        const auto textures = gpu::ResourceRegistry::ListDebugTextures();
			        auto it = std::ranges::find_if(textures, [&](const gpu::DebugTextureInfo& t) { return LogicalTexName(t.debugName) == name; });
			        if (it == textures.end())
			        {
				        it = std::ranges::find_if(textures, [&](const gpu::DebugTextureInfo& t) { return t.debugName == name; });
			        }
			        if (it == textures.end())
			        {
				        return json{{"error", "no texture named '" + name + "' (call list_textures)"}};
			        }
			        // Never sampled means it rests in a layout the capture does not expect, and the
			        // multisampled targets, which cannot be copied, are all in this group.
			        const auto has = [](const gpu::DebugTextureInfo& t, gpu::ImageUsage usage) { return (t.usage & usage) != gpu::ImageUsage::None; };
			        if (!has(*it, gpu::ImageUsage::Sampled))
			        {
				        return json{{"error", "'" + name + "' is never sampled (multisampled or attachment-only), so it cannot be captured"}};
			        }
			        std::string path = p.value("path", std::string{});
			        if (path.empty())
			        {
				        std::string safe = name;
				        for (char& c: safe)
				        {
					        if (c == '$' || c == '/' || c == '\\' || c == ':' || c == ' ')
					        {
						        c = '_';
					        }
				        }
				        path = io::PlatformPaths::PathToUtf8(io::PlatformPaths::GetUserConfigDir() / "screenshots" / ("tex_" + safe + ".png"));
			        }
			        const auto capture = [shot, path, preview = p.value("preview", true)](const gpu::DebugTextureInfo& t)
			        {
				        void* image = gpu::ResourceRegistry::ResolveTextureImage(t.handle);
				        return ReplyWhenCaptured(shot->RequestImage(image, t.extent, t.format, t.aspect, gpu::ImageLayout::ShaderReadOnly, path, preview), path, "capture failed (format may be unsupported - 8-bit color only)", preview);
			        };

			        // An aliased target shares its memory with passes that run after it, so by the
			        // end of the frame it holds their data. Ask the graph for a copyable one with
			        // memory of its own, and capture that once it exists.
			        const std::string target = LogicalTexName(it->debugName);
			        const std::optional<std::uint32_t> transient = ParseHeapTransient(target);
			        auto* rendering = ctx.services.TryGet<RenderingSubsystem>();
			        if (!transient || rendering == nullptr)
			        {
				        ctx.later = capture(*it);
				        return {};
			        }
			        RenderGraph* graph = &rendering->GetRenderGraph();
			        graph->KeepTransientContents(transient);
			        ctx.later = [graph, capture, has, kept = std::format("RenderGraph.Transient.Pooled[{}]", *transient), deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8),
			                            pending = std::function<std::optional<json>()>{}]() mutable -> std::optional<json>
			        {
				        if (!pending)
				        {
					        const auto live = gpu::ResourceRegistry::ListDebugTextures();
					        const auto found = std::ranges::find_if(live, [&](const gpu::DebugTextureInfo& t) { return LogicalTexName(t.debugName) == kept && has(t, gpu::ImageUsage::TransferSrc); });
					        if (found != live.end())
					        {
						        pending = capture(*found);
					        }
					        else if (std::chrono::steady_clock::now() >= deadline)
					        {
						        graph->KeepTransientContents(std::nullopt);
						        return json{{"error", "capture failed: the render graph never gave the target its own memory"}};
					        }
					        return std::nullopt;
				        }
				        std::optional<json> reply = pending();
				        if (reply)
				        {
					        graph->KeepTransientContents(std::nullopt);
				        }
				        return reply;
			        };
			        return {};
		        }});

		methods.push_back({"scene.stats",
		        "scene_stats",
		        "Per-component-type entity counts in the live scene - a histogram over the ECS storage pools.",
		        false,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        if (scenes == nullptr)
			        {
				        return ErrNoScene();
			        }
			        World& world = scenes->GetWorld();
			        json counts = json::object();
			        for (auto&& [id, storage]: world.GetRegistry().storage())
			        {
				        counts[std::string(storage.info().name())] = storage.size();
			        }
			        std::size_t total = 0;
			        for ([[maybe_unused]] auto e: world.View<NameComponent>())
			        {
				        ++total;
			        }
			        return json{{"sceneKind", SceneKindName(world.GetSceneKind())}, {"entities", total}, {"componentCounts", counts}};
		        }});

		methods.push_back({"scene.lights",
		        "list_lights",
		        "Every light in the live scene: id, name, type (point/spot), world position, color, intensity, radius, shadow-casting flag (spots also report cone angles and aim direction).",
		        false,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        if (scenes == nullptr)
			        {
				        return ErrNoScene();
			        }
			        World& world = scenes->GetWorld();
			        json arr = json::array();
			        for (auto enttEntity: world.View<PointLightComponent>())
			        {
				        const Entity e = World::FromEntt(enttEntity);
				        const auto& L = world.Get<PointLightComponent>(e);
				        json j{{"id", e.id}, {"type", "point"}, {"color", Vec3ToJson(L.color)}, {"intensity", L.intensity}, {"radius", L.radius}, {"castsShadow", L.castsShadow}};
				        if (const auto* n = world.TryGet<NameComponent>(e))
				        {
					        j["name"] = n->name;
				        }
				        if (const auto* t = world.TryGet<TransformComponent>(e))
				        {
					        j["position"] = Vec3ToJson(glm::vec3(t->localToWorld[3]));
				        }
				        arr.push_back(std::move(j));
			        }
			        for (auto enttEntity: world.View<SpotLightComponent>())
			        {
				        const Entity e = World::FromEntt(enttEntity);
				        const auto& L = world.Get<SpotLightComponent>(e);
				        json j{{"id", e.id},
				                {"type", "spot"},
				                {"color", Vec3ToJson(L.color)},
				                {"intensity", L.intensity},
				                {"radius", L.radius},
				                {"castsShadow", L.castsShadow},
				                {"innerAngleDeg", glm::degrees(L.innerAngleRad)},
				                {"outerAngleDeg", glm::degrees(L.outerAngleRad)}};
				        if (const auto* n = world.TryGet<NameComponent>(e))
				        {
					        j["name"] = n->name;
				        }
				        if (const auto* t = world.TryGet<TransformComponent>(e))
				        {
					        j["position"] = Vec3ToJson(glm::vec3(t->localToWorld[3]));
					        j["direction"] = Vec3ToJson(-glm::normalize(glm::vec3(t->localToWorld[2])));
				        }
				        arr.push_back(std::move(j));
			        }
			        return json{{"lights", arr}};
		        }});

		methods.push_back({"camera.set_main",
		        "set_main_camera",
		        "Make an entity's Camera the one the game looks through. The first Camera added to a scene without one already is. Undo does not cover this; 'was' names the camera to set back.",
		        true,
		        Obj({{"id", IntProp()}}, {"id"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        World& world = ctx.services.Get<World>();
			        const Entity entity{IdOf(p)};
			        if (!world.GetRegistry().valid(World::ToEntt(entity)))
			        {
				        return ErrNoEntity(entity);
			        }
			        if (!world.Has<CameraComponent>(entity))
			        {
				        return json{{"error", "the entity has no Camera component"}};
			        }
			        const Entity before = ecs::GetMainCameraEntity(world);
			        ecs::SetMainCameraEntity(world, entity);
			        return json{{"id", entity.id}, {"was", before.id}};
		        }});

		methods.push_back({"camera.info",
		        "camera_info",
		        "Active camera: projection mode, world position, forward direction, vertical field of view, and orthographic height.",
		        false,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* cams = ctx.services.TryGet<CameraManager>();
			        if (cams == nullptr)
			        {
				        return json{{"error", "no camera manager"}};
			        }
			        const Camera* cam = cams->TryGetEditorCamera();
			        if (cam == nullptr)
			        {
				        return json{{"error", "no active camera"}};
			        }
			        return json{{"projection", cam->GetProjection() == CameraProjection::Orthographic ? "orthographic" : "perspective"},
			                {"position", Vec3ToJson(cam->GetPosition())},
			                {"forward", Vec3ToJson(cam->GetForward())},
			                {"fovDegrees", cam->GetFovDegrees()},
			                {"orthographicHeight", cam->GetOrthographicHeight()}};
		        }});

		methods.push_back({"editor.open_scene_dialog",
		        "open_scene_dialog",
		        "Open the editor's Open Scene dialog (the same one as File > Open).",
		        true,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* windows = ctx.services.TryGet<EditorWindowActions>();
			        if (windows == nullptr || !windows->openSceneDialog)
			        {
				        return json{{"error", "no editor window actions (editor only)"}};
			        }
			        windows->openSceneDialog();
			        return json{{"opened", true}};
		        }});

		methods.push_back({"editor.windows",
		        "list_windows",
		        "List every editor panel/window and whether it is currently open. Names feed set_window.",
		        false,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* windows = ctx.services.TryGet<EditorWindowActions>();
			        if (windows == nullptr || !windows->list)
			        {
				        return json{{"error", "no editor window actions (editor only)"}};
			        }
			        json arr = json::array();
			        for (const EditorWindowInfo& w: windows->list())
			        {
				        arr.push_back(json{{"name", w.name}, {"visible", w.visible}});
			        }
			        return json{{"windows", arr}};
		        }});

		const auto historyStep = [](bool redo)
		{
			return [redo](const json&, MethodContext& ctx) -> json
			{
				auto* undo = ctx.services.TryGet<UndoStack>();
				auto* actions = ctx.services.TryGet<EditorWindowActions>();
				if (undo == nullptr || actions == nullptr || !actions->historyStep)
				{
					return json{{"error", "no undo stack (editor only)"}};
				}
				const auto* playState = ctx.services.TryGet<app::PlayState>();
				if (playState == nullptr)
				{
					return json{{"queued", false}, {"reason", "play state unavailable"}};
				}
				if (playState->IsPlaying() || playState->IsCompiling())
				{
					return json{{"queued", false}, {"reason", "undo and redo are unavailable while playing or compiling"}};
				}
				const int depth = redo ? undo->RedoDepth() : undo->UndoDepth();
				if (depth <= 0)
				{
					return json{{"queued", false}, {"reason", redo ? "nothing to redo" : "nothing to undo"}};
				}
				actions->historyStep(redo);
				// The step is taken while the next frame draws. An open dialog can hold it back.
				ctx.later = [undo, redo, depth, frames = 10]() mutable -> std::optional<json>
				{
					const bool done = static_cast<int>(redo ? undo->RedoDepth() : undo->UndoDepth()) != depth;
					if (!done && frames-- > 0)
					{
						return std::nullopt;
					}
					return json{{"queued", true}, {"done", done}, {"undoDepth", undo->UndoDepth()}, {"redoDepth", undo->RedoDepth()}};
				};
				return {};
			};
		};

		methods.push_back({"editor.undo",
		        "undo",
		        "Undo the last scene edit, exactly as Ctrl+Z does - selection is remapped through the undone command. Replies once the step has been taken, with the depths it left ('done' is false if an open dialog held it back). Refused while playing or "
		        "compiling, and when there is nothing to undo ('queued' comes back false).",
		        true,
		        Obj(),
		        historyStep(false)});

		methods.push_back({"editor.redo",
		        "redo",
		        "Redo the last undone scene edit, exactly as Ctrl+Y does. Like editor.undo, it replies once the step has been taken, and 'queued' comes back false when the redo stack is empty.",
		        true,
		        Obj(),
		        historyStep(true)});

		methods.push_back({"editor.undo_status",
		        "undo_status",
		        "How deep the editor's undo and redo stacks are, and whether the scene has unsaved edits. Pair it with editor.undo / editor.redo to tell what they will do, and whether one actually consumed an entry.",
		        false,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* undo = ctx.services.TryGet<UndoStack>();
			        if (undo == nullptr)
			        {
				        return json{{"error", "no undo stack (editor only)"}};
			        }
			        return json{{"undoDepth", undo->UndoDepth()},
			                {"redoDepth", undo->RedoDepth()},
			                {"canUndo", undo->UndoDepth() > 0},
			                {"canRedo", undo->RedoDepth() > 0},
			                {"unsavedChanges", undo->HasUnsavedChanges()}};
		        }});

		// Shutting the editor down was reachable only by killing the process, which skips
		// every save and teardown and leaves staged build outputs locked. This is the
		// title-bar X: the unsaved-changes prompt still gets its say, so an automated
		// session answers it the same way a person would.
		methods.push_back({"app.quit",
		        "quit_app",
		        "Ask the application to close, exactly as the title-bar X does. Unsaved work still raises the confirmation prompt rather than being discarded, so check the response's `unsaved` flag and answer the dialog (Save/Discard/Cancel) before expecting the process to exit. A clean editor exits before it can answer at all, so a transport timeout here means it closed - only a reply means it is still up.",
		        true,
		        Obj({}),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* platform = ctx.services.TryGet<PlatformSubsystem>();
			        if (platform == nullptr)
			        {
				        return json{{"error", "no platform subsystem"}};
			        }
			        platform->GetWindow().RequestClose();
			        // The description has always told callers to check this flag; it was never
			        // actually returned. An automation caller that reads "requested" as "the
			        // editor is closing" waits on a process that is in fact sitting on the
			        // confirmation dialog.
			        const auto* undo = ctx.services.TryGet<UndoStack>();
			        const bool unsaved = undo != nullptr && undo->HasUnsavedChanges();
			        return json{{"requested", true}, {"unsaved", unsaved}};
		        }});

		methods.push_back({"editor.window_set",
		        "set_window",
		        "Open or close an editor panel by name (from list_windows; case-insensitive), e.g. show the Inspector so a screenshot captures it. Pass focus to also bring it to the front of its dock node - a panel sharing a node with others is visible while its tab is behind theirs, which reads as a panel that draws nothing.",
		        true,
		        Obj({{"name", StrProp()}, {"visible", json{{"type", "boolean"}}}, {"focus", json{{"type", "boolean"}}}}, {"name", "visible"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* windows = ctx.services.TryGet<EditorWindowActions>();
			        if (windows == nullptr || !windows->setVisible)
			        {
				        return json{{"error", "no editor window actions (editor only)"}};
			        }
			        const std::string name = p.value("name", std::string{});
			        const bool visible = p.value("visible", true);
			        if (!windows->setVisible(name, visible))
			        {
				        return json{{"error", "no window named '" + name + "' (call list_windows)"}};
			        }
			        bool focused = false;
			        if (visible && p.value("focus", false) && windows->focusWindow)
			        {
				        focused = windows->focusWindow(name);
			        }
			        return json{{"name", name}, {"visible", visible}, {"focused", focused}};
		        }});

		// Settings over the control endpoint, so "this setting applies without a restart"
		// is a claim that can be TESTED rather than asserted. Without it the only way to
		// change a setting is the panel's combo boxes, which a headless session cannot drive
		// - and a live-apply hook that is wired but never exercised looks exactly like one
		// that works.
		methods.push_back({"settings.get",
		        "get_settings",
		        "Read one engine setting by key (e.g. 'window.mode', 'graphics.renderScale') as text, plus whether it is marked as needing a restart. Omit `key` to list every setting.",
		        false,
		        Obj({{"key", StrProp()}}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* settings = ctx.services.TryGet<SettingsService>();
			        if (settings == nullptr)
			        {
				        return json{{"error", "no settings service"}};
			        }
			        const std::string key = p.value("key", std::string{});
			        if (key.empty())
			        {
				        json all = json::object();
				        ForEachSettingField(settings->Get(),
				                [&](std::string_view candidate, const auto&)
				                {
					                std::string text;
					                if (GetSettingValueAsString(settings->Get(), candidate, text))
					                {
						                all[std::string(candidate)] = text;
					                }
				                });
				        return json{{"settings", all}};
			        }
			        std::string text;
			        if (!GetSettingValueAsString(settings->Get(), key, text))
			        {
				        return json{{"error", "no setting named '" + key + "' (call settings.get with no 'key' to list every setting)"}};
			        }
			        return json{{"key", key}, {"value", text}, {"restartRequired", SettingMetadata(key).restartRequired}};
		        }});

		methods.push_back({"settings.set",
		        "set_setting",
		        "Set one engine setting by key and apply it live, exactly as the Settings panel does: {key, value} with value as text ('true', '0.5', 'borderless'). Does not save to disk unless {save:true}.",
		        true,
		        Obj({{"key", StrProp()}, {"value", StrProp()}, {"save", json{{"type", "boolean"}}}}, {"key", "value"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* settings = ctx.services.TryGet<SettingsService>();
			        if (settings == nullptr)
			        {
				        return json{{"error", "no settings service"}};
			        }
			        const std::string key = p.value("key", std::string{});
			        const std::string value = p.value("value", std::string{});
			        const bool save = p.value("save", false);
			        if (!(save ? SetSettingValueFromString(settings->Values(), key, value) : settings->PreviewField(key, value)))
			        {
				        // The two causes were reported as one either/or, which states a
				        // falsehood about whichever half is not to blame. Reading the
				        // setting back separates them, and its current value shows the
				        // shape the new one has to parse as.
				        std::string current;
				        if (GetSettingValueAsString(settings->Get(), key, current))
				        {
					        return json{{"error", "'" + value + "' is not a valid value for '" + key + "' (it currently reads '" + current + "')"}};
				        }
				        return json{{"error", "no setting named '" + key + "' (call settings.get with no 'key' to list every setting)"}};
			        }
			        if (key.starts_with("streaming.")) EngineSettingsIO::Sanitize(settings->Values());
			        if (save)
			        {
				        settings->ApplyField(key);
				        settings->Save();
			        }
			        std::string readBack;
			        (void) GetSettingValueAsString(settings->Get(), key, readBack);
			        return json{{"key", key}, {"value", readBack}, {"restartRequired", SettingMetadata(key).restartRequired}};
		        }});

		methods.push_back({"editor.layouts_list",
		        "list_layouts",
		        "List the built-in workflow dock layouts (e.g. '2D / Sprites', 'Rendering / Look-dev'). Names feed apply_layout.",
		        false,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* windows = ctx.services.TryGet<EditorWindowActions>();
			        if (windows == nullptr || !windows->listLayouts)
			        {
				        return json{{"error", "no editor window actions (editor only)"}};
			        }
			        return json{{"layouts", windows->listLayouts()}};
		        }});

		methods.push_back({"editor.layout_apply",
		        "apply_layout",
		        "Apply a built-in workflow dock layout by name (from list_layouts; case-insensitive): rebuilds the dockspace and shows that workflow's panels.",
		        true,
		        Obj({{"name", StrProp()}}, {"name"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* windows = ctx.services.TryGet<EditorWindowActions>();
			        if (windows == nullptr || !windows->applyLayout)
			        {
				        return json{{"error", "no editor window actions (editor only)"}};
			        }
			        const std::string name = p.value("name", std::string{});
			        if (!windows->applyLayout(name))
			        {
				        return json{{"error", "no layout named '" + name + "' (call list_layouts)"}};
			        }
			        return json{{"applied", name}};
		        }});

		methods.push_back({"editor.inspect_component",
		        "inspect_component",
		        "Open the Inspector and scroll a specific component's drawer into view (force-opening it), e.g. 'Rigid Body' or 'Material'. Select an entity first. Matches the section label case-insensitively - use it to frame a component for a "
		        "screenshot.",
		        true,
		        Obj({{"component", StrProp()}}, {"component"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* windows = ctx.services.TryGet<EditorWindowActions>();
			        if (windows == nullptr || !windows->focusInspectorComponent)
			        {
				        return json{{"error", "no editor window actions (editor only)"}};
			        }
			        const std::string component = p.value("component", std::string{});
			        if (component.empty())
			        {
				        return json{{"error", "component name required"}};
			        }
			        windows->focusInspectorComponent(component);
			        return json{{"focused", component}};
		        }});

		methods.push_back({"scene.select",
		        "select_entity",
		        "Select entities in the editor. Pass 'id' for a single entity (0 clears the selection), or 'ids' for a multi-selection - the same state a ctrl-click builds, which is what the bulk-edit paths and the Inspector's multi-entity mode "
		        "act on. The last id given becomes the primary (what the Inspector shows). Ids that name no live entity come back under 'unknown' rather than being dropped silently.",
		        true,
		        Obj({{"id", IntProp()}, {"ids", json{{"type", "array"}, {"items", IntProp()}}}}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* selection = ctx.services.TryGet<SceneSelection>();
			        if (selection == nullptr)
			        {
				        return json{{"error", "no selection service (editor only)"}};
			        }
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        if (scenes == nullptr)
			        {
				        return ErrNoScene();
			        }
			        // Multi-selection: Replace() already dedupes and drops invalid entries, so the
			        // result is the same shape a ctrl-click selection has.
			        if (p.contains("ids") && p["ids"].is_array())
			        {
				        World& world = scenes->GetWorld();
				        std::vector<Entity> picked;
				        json unknown = json::array();
				        for (const auto& v: p["ids"])
				        {
					        if (!v.is_number_integer())
					        {
						        continue;
					        }
					        const auto raw = static_cast<std::uint32_t>(v.get<std::int64_t>());
					        const Entity e{raw};
					        if (raw != 0 && world.GetRegistry().valid(World::ToEntt(e)))
					        {
						        picked.push_back(e);
					        }
					        else
					        {
						        unknown.push_back(raw);
					        }
				        }
				        if (picked.empty())
				        {
					        selection->Clear();
				        }
				        else
				        {
					        const Entity primary = picked.back();
					        selection->Replace(picked, primary);
				        }
				        json ids = json::array();
				        for (const Entity e: selection->All())
				        {
					        ids.push_back(e.id);
				        }
				        json j{{"selected", ids}, {"primary", selection->Primary().IsValid() ? selection->Primary().id : 0u}};
				        if (!unknown.empty())
				        {
					        j["unknown"] = unknown;
				        }
				        return j;
			        }
			        const std::uint32_t id = IdOf(p);
			        if (id == 0)
			        {
				        selection->Clear();
				        return json{{"selected", 0}};
			        }
			        const Entity entity{id};
			        if (!scenes->GetWorld().GetRegistry().valid(World::ToEntt(entity)))
			        {
				        return ErrNoEntity(entity);
			        }
			        selection->Select(entity);
			        json j{{"selected", entity.id}};
			        if (const auto* n = scenes->GetWorld().TryGet<NameComponent>(entity))
			        {
				        j["name"] = n->name;
			        }
			        return j;
		        }});

		methods.push_back({"editor.select_asset",
		        "select_asset",
		        "Select a file as the current ASSET selection, exactly as clicking it in the File Explorer does: the Material, Texture and Inspector windows all follow it. Path is a project-relative or VFS path.",
		        true,
		        Obj({{"path", StrProp()}}, {"path"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        auto* selection = ctx.services.TryGet<SceneSelection>();
			        if (selection == nullptr)
			        {
				        return json{{"error", "no selection service (editor only)"}};
			        }
			        const std::string path = p.value("path", std::string{});
			        if (path.empty())
			        {
				        return json{{"error", "path is required"}};
			        }
			        // Checked before Exists, which ASSERTS on a path with no scheme and takes
			        // the editor down with it - a control method must answer bad input, not
			        // die of it.
			        if (path.find("://") == std::string::npos)
			        {
				        return json{{"error", "path must be a virtual path, e.g. project://assets/materials/Rock.material.toml"}};
			        }
			        if (!io::FileSystem::Exists(path))
			        {
				        return json{{"error", "file not found: " + path}};
			        }
			        // The same classification a click goes through, so what the control server
			        // selects and what the explorer selects are the same thing.
			        const dragdrop::FileKind kind = dragdrop::ClassifyFile(std::filesystem::path(path));
			        const SceneSelection::AssetKind assetKind = ToSelectionKind(kind);
			        selection->SelectAsset(assetKind, path, std::filesystem::path(path).filename().generic_string());
			        return json{{"selected", path}, {"kind", static_cast<int>(assetKind)}};
		        }});

		methods.push_back({"scene.selection",
		        "get_selection",
		        "The current editor selection: the primary entity id (0 if none) plus all selected ids.",
		        false,
		        Obj(),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        auto* selection = ctx.services.TryGet<SceneSelection>();
			        if (selection == nullptr)
			        {
				        return json{{"error", "no selection service (editor only)"}};
			        }
			        const Entity primary = selection->Primary();
			        json ids = json::array();
			        for (const Entity e: selection->All())
			        {
				        ids.push_back(e.id);
			        }
			        json j{{"primary", primary.IsValid() ? primary.id : 0u}, {"selected", ids}};
			        // The selected ASSET as well, which editor.select_asset could set but
			        // nothing could read back - so a test could drive the asset browser and
			        // never check what it had actually selected.
			        if (selection->HasAsset())
			        {
				        const SceneSelection::Asset& asset = selection->SelectedAsset();
				        j["asset"] = asset.path;
				        j["assetName"] = asset.displayName;
			        }
			        auto* scenes = ctx.services.TryGet<SceneSubsystem>();
			        if (scenes != nullptr && primary.IsValid())
			        {
				        if (const auto* n = scenes->GetWorld().TryGet<NameComponent>(primary))
				        {
					        j["primaryName"] = n->name;
				        }
			        }
			        return j;
		        }});

		methods.push_back({"editor.recovery_list",
		        "recovery_list",
		        "Autosaved recovery copies that are NEWER than the scene they shadow, newest first. Empty after a clean save, which is the normal case. Each entry gives the scene name and how far ahead of the saved file it is.",
		        false,
		        Obj({}, {}),
		        [](const json&, MethodContext& ctx) -> json
		        {
			        const auto* project = ctx.services.TryGet<app::EditorProjectContext>();
			        if (project == nullptr || !project->IsLoaded())
			        {
				        return json{{"error", "no project is open"}};
			        }
			        json list = json::array();
			        for (const RecoveredScene& rec: AutosaveService::FindRecoverable(*project))
			        {
				        list.push_back(json{{"scene", rec.sceneName}, {"file", rec.recoveryFile.string()}, {"secondsAheadOfScene", rec.secondsAheadOfScene}});
			        }
			        return json{{"recoverable", list}};
		        }});

		methods.push_back({"editor.recovery_restore",
		        "recovery_restore",
		        "Promote a scene's autosaved recovery copy over its saved file. Explicit on purpose - nothing is ever restored automatically. Refuses if the copy does not parse, so a stale-but-valid scene is never destroyed by a bad one. Reload the scene afterwards to see it.",
		        true,
		        Obj({{"scene", StrProp()}}, {"scene"}),
		        [](const json& p, MethodContext& ctx) -> json
		        {
			        const auto* project = ctx.services.TryGet<app::EditorProjectContext>();
			        if (project == nullptr || !project->IsLoaded())
			        {
				        return json{{"error", "no project is open"}};
			        }
			        const std::string scene = p.value("scene", std::string{});
			        if (scene.empty())
			        {
				        return json{{"error", "'scene' is required"}};
			        }
			        std::string error;
			        // Restore replaces the saved file with the recovery copy; a background
			        // autosave write still queued from before the restore would land on top
			        // with a fresh mtime and be offered right back on the next open.
			        AutosaveService::InvalidatePendingWrites();
			        if (!AutosaveService::Restore(*project, scene, error))
			        {
				        return json{{"error", error}};
			        }
			        return json{{"restored", scene}};
		        }});

		// Publishing takes minutes (script build, asset pack, verify) and control handlers run
		// on the main loop thread, so this is start + poll rather than one blocking call - the
		// same shape the Build panel uses, which is where the work actually happens.
		methods.push_back({"project.publish",
		        "publish_project",
		        "Publish the open project to a standalone package (Builds/<platform>/<product>). Runs asynchronously; poll publish_status for progress and the result. Desktop uses the editor build configuration; Web builds Release with the project's selected profile "
		        "preflight and browser verification.",
		        true,
		        Obj({{"target", {{"type", "string"}, {"enum", json::array({"desktop", "web"})}, {"default", "desktop"}}}}, {}),
		        [](const json& params, MethodContext& ctx) -> json
		        {
			        auto* project = ctx.services.TryGet<app::EditorProjectContext>();
			        if (project == nullptr)
			        {
				        return json{{"error", "no project is open"}};
			        }
			        if (const auto preflight = app::ValidateProjectGameplaySelection(project->root, project->language); !preflight)
			        {
				        return GameplayPreflightFailure(project->language, preflight.error().message);
			        }
			        const auto selected = params.value("target", "desktop");
			        if (selected != "desktop" && selected != "web")
			        {
				        return json{{"error", "unsupported publish target"}};
			        }
			        const auto target = selected == "web" ? PublishTarget::Web : PublishTarget::Desktop;
			        PublishJob& job = Job();
			        if (job.future.valid())
			        {
				        return json{{"error", "a publish is already running; poll publish_status"}};
			        }
			        const PublishPlan plan = PlanPublish(*project, target);
			        job.finished = false;
			        job.result = {};
			        job.completion.store(0.0f, std::memory_order_release);
			        {
				        const std::scoped_lock lock(job.mutex);
				        job.stage = "Starting";
			        }
			        const app::EditorProjectContext projectCopy = *project;
			        job.future = std::async(std::launch::async,
			                [projectCopy, target]()
			                {
				                return PublishProject(
				                        projectCopy,
				                        [](const float completion, const std::string_view stage)
				                        {
					                        PublishJob& j = Job();
					                        j.completion.store(completion, std::memory_order_release);
					                        const std::scoped_lock lock(j.mutex);
					                        j.stage = std::string(stage);
					                        return true;
				                        },
				                        target);
			                });
			        return json{{"status", "started"}, {"outputDir", plan.outputDir.string()}, {"config", plan.configName}, {"product", plan.productName}};
		        }});

		methods.push_back({"project.publish_status",
		        "publish_status",
		        "Progress and result of the publish started by publish_project: state is idle, running, succeeded or failed.",
		        false,
		        Obj({}, {}),
		        [](const json&, MethodContext&) -> json
		        {
			        PublishJob& job = Job();
			        if (job.future.valid())
			        {
				        if (job.future.wait_for(std::chrono::seconds{0}) != std::future_status::ready)
				        {
					        std::string stage;
					        {
						        const std::scoped_lock lock(job.mutex);
						        stage = job.stage;
					        }
					        return json{{"state", "running"}, {"completion", job.completion.load(std::memory_order_acquire)}, {"stage", stage}};
				        }
				        try
				        {
					        job.result = job.future.get();
				        }
				        catch (const std::exception& ex)
				        {
					        job.result = {.succeeded = false, .message = std::string("Publishing failed: ") + ex.what()};
				        }
				        job.finished = true;
			        }
			        if (!job.finished)
			        {
				        return json{{"state", "idle"}};
			        }
			        json j{{"state", job.result.succeeded ? "succeeded" : "failed"}, {"message", job.result.message}, {"outputPath", job.result.outputPath.string()}};
			        if (!job.result.remediation.empty())
			        {
				        j["remediation"] = job.result.remediation;
			        }
			        if (!job.result.executable.empty())
			        {
				        j["executable"] = io::PlatformPaths::PathToUtf8(job.result.executable);
			        }
			        if (!job.result.warnings.empty())
			        {
				        j["warnings"] = job.result.warnings;
			        }
			        if (!job.result.reportPath.empty())
			        {
				        j["reportPath"] = job.result.reportPath.generic_string();
			        }
			        return j;
		        }});

		Append2DAuthoringMethods(methods);
		AppendAnimationMethods(methods);
		AppendPixelArtMethods(methods);
		AppendUiAutomationMethods(methods);
		AppendTwinsanityMethods(methods);

		// Every scene-mutating method records its own typed command at the point of
		// mutation - there is no generic snapshot-diff wrapper. A method that mutates
		// only files or editor view state (save, atlas.slice, animation.create,
		// tiles.add_layer, editor.camera) records nothing, which is correct: there is
		// no scene state to restore.
		return methods;
	}
} // namespace aether::editor
