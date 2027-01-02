if(AETHERCORE_WEB_RUNTIME)
    set(_web_app_sources
        scene/SceneSerializerToml.cpp
        scene/SceneSerializerIdentity.cpp
        scene/SceneDocumentExpansion.cpp
        scene/SceneStreamingDependencies.cpp
        scene/TimelineTargets.cpp
        scene/WorldStreaming.cpp
        systems/TimelineSystem.cpp
        web/WebScene.cpp
        web/WebModels.cpp
        web/WebSceneUi.cpp
        web/WebGameplay.cpp
        web/WebStreamingBackend.cpp
        web/WebStreamingSnapshot.cpp
        web/WebGameplaySnapshot.cpp
        web/WebSceneSnapshot.cpp
        web/WebModelSnapshot.cpp
        web/WebPersistentAssets.cpp
        net/NetworkContext.cpp
        net/ServerConnection.cpp
        net/NetworkSystems.cpp
        net/NetTraversalSessionWeb.cpp
        net/NetInterpolation.cpp
        net/NetOwnership.cpp
        net/NetRagdoll.cpp
        net/NetRelevancy.cpp
        net/NetRewind.cpp
        net/NetRpc.cpp
        net/NetScriptFields.cpp
        net/NetSerialize.cpp
        net/NetSession.cpp
        net/NetSnapshot.cpp
        net/NetSpawn.cpp
        net/NetVelocity.cpp
        net/ReplicationSchema.cpp
        scripting/GameplayHost.cpp
        scripting/modules/TagSlots.cpp
        scene/reflection/Audio.reflect.cpp
        scene/reflection/CoreComponents.reflect.cpp
        scene/reflection/Reflection.cpp
        scene/reflection/Physics2D.reflect.cpp
        scene/reflection/Physics.reflect.cpp
        scene/reflection/CharacterController.reflect.cpp
        scene/reflection/MoreComponents.reflect.cpp)
    if(NOT AETHERCORE_WEB_MANAGED)
    add_executable(GameRuntime web/WebMain.cpp web/WebApplication.cpp)
    target_sources(GameRuntime PRIVATE ${_web_app_sources})
    target_include_directories(GameRuntime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_include_directories(GameRuntime PRIVATE "${CMAKE_SOURCE_DIR}/src/include")
    target_link_libraries(GameRuntime PRIVATE Engine)
    target_compile_options(GameRuntime PRIVATE -fno-exceptions --use-port=emdawnwebgpu)
    target_link_options(GameRuntime PRIVATE -fno-exceptions --use-port=emdawnwebgpu -sASSERTIONS=2 -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1048576
        -sEXIT_RUNTIME=0 -sENVIRONMENT=web,node -sFETCH=1 -lwebsocket.js)
    set_target_properties(GameRuntime PROPERTIES OUTPUT_NAME AetherGame SUFFIX ".js"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/web")
    endif()
    if(AETHERCORE_WEB_MANAGED)
        set(_managed_sources ${_web_app_sources})
        list(FILTER _managed_sources EXCLUDE REGEX "\\.reflect\\.cpp$")
        set(_managed_registrations ${_web_app_sources})
        list(FILTER _managed_registrations INCLUDE REGEX "\\.reflect\\.cpp$")
        add_library(WebManagedRegistrations OBJECT ${_managed_registrations})
        target_include_directories(WebManagedRegistrations PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
        target_link_libraries(WebManagedRegistrations PRIVATE Engine)
        target_compile_options(WebManagedRegistrations PRIVATE -fno-exceptions --use-port=emdawnwebgpu)
        add_library(WebManagedRuntime STATIC web/BrowserManaged.cpp web/WebApplication.cpp
            scripting/CSharpGameplayHost.cpp
            # The same 3D exports native C# uses (Gameplay3D logic, SceneContext-addressed world).
            scripting/SceneContext.cpp
            scripting/interop/PhysicsExports.cpp scripting/interop/CharacterExports.cpp
            scripting/interop/DebugExports.cpp
            scripting/interop/AssetsExports.cpp
            scripting/interop/AudioExports.cpp
            scripting/interop/InputExports.cpp
            scripting/interop/CameraExports.cpp
            scripting/interop/UiExports.cpp
            scripting/interop/WorldExports.cpp
            scripting/interop/MeshRendererExports.cpp
            scripting/interop/ComponentExports.cpp
            scripting/interop/RagdollExports.cpp scripting/interop/AnimationExports.cpp
            scripting/interop/NetExports.cpp net/NetRpcExports.cpp net/BrowserScriptBridges.cpp
            scripting/interop/ServerConnectionExports.cpp
            ${_managed_sources})
        add_dependencies(WebManagedRuntime WebManagedRegistrations)
        target_include_directories(WebManagedRuntime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/src/include")
        target_link_libraries(WebManagedRuntime PRIVATE Engine)
        target_compile_definitions(WebManagedRuntime PRIVATE AE_WEB_MANAGED=1)
        target_compile_options(WebManagedRuntime PRIVATE -fno-exceptions --use-port=emdawnwebgpu)
        # This existing adapter contains native exception guards; the engine remains exception-free.
        set_source_files_properties(scripting/CSharpGameplayHost.cpp PROPERTIES COMPILE_OPTIONS -fexceptions)
        set_target_properties(WebManagedRuntime PROPERTIES OUTPUT_NAME AetherHost PREFIX "")
        file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/web-managed-libraries.txt"
            CONTENT "$<TARGET_FILE:WebManagedRuntime>\n$<TARGET_FILE:Engine>\n$<TARGET_FILE:box2d>\n$<TARGET_FILE:libzstd_static>\n$<TARGET_FILE:Jolt>\n$<JOIN:$<TARGET_OBJECTS:WebManagedRegistrations>,\n>\n")
        add_custom_target(GameRuntime
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/project/dotnet_wasm.py"
                --project "${AETHER_WEB_MANAGED_PROJECT}" --build "${CMAKE_BINARY_DIR}"
            DEPENDS WebManagedRuntime VERBATIM)
    endif()
    # A separate worker-owned WASM instance performs scene parsing and expansion.
    add_executable(SceneStreamingParser
        web/WebStreamingParser.cpp
        scene/SceneSerializerToml.cpp scene/SceneSerializerIdentity.cpp scene/SceneDocumentExpansion.cpp scene/SceneStreamingDependencies.cpp
        scene/reflection/Audio.reflect.cpp scene/reflection/CoreComponents.reflect.cpp
        scene/reflection/Reflection.cpp scene/reflection/Physics2D.reflect.cpp
        scene/reflection/Physics.reflect.cpp scene/reflection/CharacterController.reflect.cpp
        scene/reflection/MoreComponents.reflect.cpp)
    target_include_directories(SceneStreamingParser PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/src/include")
    target_link_libraries(SceneStreamingParser PRIVATE Engine)
    target_compile_options(SceneStreamingParser PRIVATE -fno-exceptions --use-port=emdawnwebgpu)
    target_link_options(SceneStreamingParser PRIVATE -fno-exceptions --use-port=emdawnwebgpu --no-entry
        -sMODULARIZE=1 -sEXPORT_NAME=createAetherSceneParser -sENVIRONMENT=worker
        -sINITIAL_MEMORY=16777216 -sMAXIMUM_MEMORY=134217728 -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1048576
        "-sEXPORTED_FUNCTIONS=['_malloc','_free','_stream_parser_reset','_stream_parser_mount','_stream_parser_alias','_stream_parser_prepare','_stream_parser_prepare_snapshot','_stream_parser_build_mips','_stream_parser_data','_stream_parser_size','_stream_parser_dependencies_data','_stream_parser_dependencies_size','_stream_parser_error']"
        "-sEXPORTED_RUNTIME_METHODS=['UTF8ToString','stringToUTF8','lengthBytesUTF8','HEAPU8']")
    set_target_properties(SceneStreamingParser PROPERTIES OUTPUT_NAME AetherSceneParser SUFFIX ".js"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/web")
    add_dependencies(GameRuntime SceneStreamingParser)
    return()
endif()

file(GLOB_RECURSE APP_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
list(FILTER APP_SOURCES EXCLUDE REGEX "[/\\\\]web[/\\\\]")
list(FILTER APP_SOURCES EXCLUDE REGEX "[/\\\\]net[/\\\\](NetTraversalSessionWeb|BrowserScriptBridges)\\.cpp$")
file(GLOB_RECURSE APP_HEADERS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.hpp")

# ── Editor-side sources (src/editor) ────────────────────────────────────────
# The editor framework split moved editor/, debug/, imgui/, launcher/ and
# materialgraph/ out of src/app into a sibling src/editor tree. Include prefixes
# were preserved (headers are still included as "editor/Foo.hpp" etc.), so the
# only change is where those paths resolve from: src/editor joins the include
# path wherever editor-side headers are needed.
set(AETHERCORE_EDITOR_TREE_DIR "${CMAKE_SOURCE_DIR}/src/editor")
file(GLOB_RECURSE EDITOR_TREE_SOURCES CONFIGURE_DEPENDS "${AETHERCORE_EDITOR_TREE_DIR}/*.cpp")
file(GLOB_RECURSE EDITOR_TREE_HEADERS CONFIGURE_DEPENDS "${AETHERCORE_EDITOR_TREE_DIR}/*.hpp")

# ── Editor sources ──────────────────────────────────────────────────────────
# The full editor: the app runtime tree plus the whole editor tree, excluding
# only launcher/ (its LauncherMain.cpp is a second main()).
set(APP_EDITOR_SOURCES ${APP_SOURCES} ${EDITOR_TREE_SOURCES})
list(FILTER APP_EDITOR_SOURCES EXCLUDE REGEX "[/\\\\]launcher[/\\\\]")

# ── GameRuntime sources ─────────────────────────────────────────────────────
# Shipped runtime: no editor UI, no imgui (tooling-only; see rendering/IUiOverlay.hpp +
# the AETHERCORE_WITH_IMGUI gate in Application.cpp), no launcher. src/app now holds
# ONLY runtime code - the editor-side trees above moved to src/editor - so the only
# remaining exclusion is the one dev-only layer that stayed behind. project/ STAYS in:
# it is runtime code (ProjectPaths, ProjectStartupScene, ProjectCommon), used by
# RuntimeProjectSettings and EngineTests - not editor tooling.
set(APP_RUNTIME_SOURCES ${APP_SOURCES})
set(APP_RUNTIME_HEADERS ${APP_HEADERS})
list(FILTER APP_RUNTIME_SOURCES EXCLUDE REGEX "[/\\\\]layers[/\\\\]DebugLayer\\.cpp$")
# ImGui bridge TU: editor-only, never in a shipped runtime. It lives in the runtime
# tree (scripting/interop) but only compiles where imgui is linked.
list(FILTER APP_RUNTIME_SOURCES EXCLUDE REGEX "EditorGuiExports")
list(FILTER APP_RUNTIME_HEADERS EXCLUDE REGEX "[/\\\\]layers[/\\\\]DebugLayer\\.hpp$")

# ── Launcher sources ────────────────────────────────────────────────────────
# Slim project-hub front end (own entry launcher/LauncherMain.cpp + LauncherLayer + shared
# ProjectCommon + app framework + imgui). Excludes the editor, C# host, scene systems, and
# serialization - it runs on a UiShell engine and only spawns Editor. From debug/ it keeps
# only ProjectLauncherWindow (its other deps are header-only).
set(APP_LAUNCHER_SOURCES ${APP_SOURCES} ${EDITOR_TREE_SOURCES})
# Authored-scene inspection belongs to the project CLI, not the UiShell hub.
# Its full scene parser is intentionally absent from the Launcher dependency set.
list(REMOVE_ITEM APP_LAUNCHER_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/project/ProjectInspection.cpp")
list(FILTER APP_LAUNCHER_SOURCES EXCLUDE REGEX "[/\\\\]main\\.cpp$")
list(FILTER APP_LAUNCHER_SOURCES EXCLUDE REGEX "[/\\\\]PlaySession\\.cpp$")
# NB: these two are anchored to the src/editor tree root. A bare "[/\\]editor[/\\]"
# segment regex would also match the tree root itself ("src\editor\...") and wipe
# every editor-side source, imgui/ and materialgraph/ included.
list(FILTER APP_LAUNCHER_SOURCES EXCLUDE REGEX "[/\\\\]src[/\\\\]editor[/\\\\]debug[/\\\\]")
list(FILTER APP_LAUNCHER_SOURCES EXCLUDE REGEX "[/\\\\]src[/\\\\]editor[/\\\\]editor[/\\\\]")
# The Twinsanity editor flavour (level convert, panels) drives the scene serializer and the C# host,
# neither of which the hub links.
list(FILTER APP_LAUNCHER_SOURCES EXCLUDE REGEX "[/\\\\]src[/\\\\]editor[/\\\\]twinsanity[/\\\\]")
list(FILTER APP_LAUNCHER_SOURCES EXCLUDE REGEX "[/\\\\]scripting[/\\\\]")
list(FILTER APP_LAUNCHER_SOURCES EXCLUDE REGEX "[/\\\\]systems[/\\\\]")
list(FILTER APP_LAUNCHER_SOURCES EXCLUDE REGEX "[/\\\\]scene[/\\\\]")
# The hub links no networking at all, and net/ reaches into scripting/ and systems/,
# both already excluded above - exclude the whole directory rather than chase it TU by TU.
list(FILTER APP_LAUNCHER_SOURCES EXCLUDE REGEX "[/\\\\]net[/\\\\]")
list(FILTER APP_LAUNCHER_SOURCES EXCLUDE REGEX "[/\\\\]layers[/\\\\]DebugLayer\\.cpp$")
list(FILTER APP_LAUNCHER_SOURCES EXCLUDE REGEX "[/\\\\]layers[/\\\\]ScriptedSceneLayer\\.cpp$")
list(APPEND APP_LAUNCHER_SOURCES "${AETHERCORE_EDITOR_TREE_DIR}/debug/ProjectLauncherWindow.cpp")
# Shared localhost ENet transport only. The Launcher supplies its own small method
# table in LauncherLayer.cpp; the editor-only ControlMethods.cpp stays excluded.
list(APPEND APP_LAUNCHER_SOURCES "${AETHERCORE_EDITOR_TREE_DIR}/editor/ControlServer.cpp")
# ControlServer's refusal text lives here, and it is pure string/JSON work over the
# method table - no editor dependency, so the slim Launcher can take it. It has to be
# listed: editor/ is excluded wholesale above, so a file ControlServer.cpp needs is not
# picked up just because it sits next to it.
list(APPEND APP_LAUNCHER_SOURCES "${AETHERCORE_EDITOR_TREE_DIR}/editor/ControlDiagnostics.cpp")
# Shared report serialization is runtime-safe and also serves Launcher preflight.
list(APPEND APP_LAUNCHER_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/scripting/AgentDiagnostics.cpp")
# Startup-scene name validation only: this TU contains pure identity/string helpers,
# with no world, rendering, scripting or full scene-parser implementation dependency.
list(APPEND APP_LAUNCHER_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/scene/SceneSerializerIdentity.cpp")

# ── RuntimeFramework ────────────────────────────────────────────────────────
# The runtime source set, compiled ONCE and consumed by Editor, GameRuntime and EngineTests.
# Before this library, Editor and GameRuntime compiled most of src/app identically and
# EngineTests compiled a third copy by path; measured on a clean build, 20% of all compile
# time went on recompiling the same sources for a second and third target.
#
# It can be shared because almost nothing in src/app actually reads the macros that differ
# between the targets: AETHERCORE_EDITOR_APP, AETHERCORE_WITH_IMGUI, AETHERCORE_SCENE_APP
# and AETHER_SCRIPT_BUILD_ENABLED are consumed by exactly four files, listed below, and
# those stay per-target. Everything else produces byte-identical objects either way.
#
# An OBJECT library rather than STATIC, deliberately: a static library only contributes the
# objects something references, and much of this code registers itself through static
# initialisers - the component reflection tables above all. Those objects have no referenced
# symbol, so a static library would drop them and the components would quietly disappear.
set(APP_CONFIG_SENSITIVE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/Application.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/main.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/layers/ScriptedSceneLayer.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/scripting/CSharpScriptingSubsystem.cpp"
)

set(APP_FRAMEWORK_SOURCES ${APP_RUNTIME_SOURCES})
list(REMOVE_ITEM APP_FRAMEWORK_SOURCES ${APP_CONFIG_SENSITIVE_SOURCES})

add_library(RuntimeFramework OBJECT ${APP_FRAMEWORK_SOURCES} ${APP_RUNTIME_HEADERS})
# PUBLIC: the OBJECT lib needs src/app to compile its own sources, and consumers
# (Editor/GameRuntime/EngineTests) get it transitively - no per-target copy needed.
# src/editor is also PUBLIC: some runtime TUs include editor-side headers through
# their preserved prefixes (PlaySession.cpp -> "editor/UndoStack.hpp" ->
# "debug/EditorCommand.hpp"), which now resolve under src/editor.
target_include_directories(RuntimeFramework PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${AETHERCORE_EDITOR_TREE_DIR}")
target_link_libraries(RuntimeFramework PUBLIC Engine)
# Header-only, so this adds nothing to a shipped binary. Needed because runtime sources
# (PlaySession.cpp -> editor/UndoStack.hpp -> debug/EditorCommand.hpp) transitively include
# <nlohmann/json.hpp>; the Editor previously supplied it per-target.
# shortcut: runtime still compiles the editor command header; split PlaySession's
# UndoStack usage into a runtime-owned dirty flag when the editor moves out for real.
target_link_libraries(RuntimeFramework PUBLIC nlohmann_json::nlohmann_json)
# Definitions every consumer agrees on, carried PUBLIC so the framework's own sources
# (EngineContentPaths.cpp reads the *_SOURCE_DIR dev hints) and Editor/GameRuntime/EngineTests
# all see them. Anything target-specific belongs on the target - if a shared source ever
# needs one, it stops being shared and moves to APP_CONFIG_SENSITIVE_SOURCES.
target_compile_definitions(RuntimeFramework PUBLIC
    AETHERCORE_SCENE_APP=1
    AETHER_SCENES_SOURCE_DIR="${CMAKE_SOURCE_DIR}/resources/scenes"
    AETHER_PREFABS_SOURCE_DIR="${CMAKE_SOURCE_DIR}/resources/prefabs"
    AETHER_MANAGED_SDK_PROJECT="${CMAKE_SOURCE_DIR}/managed/AetherCore/AetherCore.csproj"
    AETHER_RUST_SDK_MANIFEST="${CMAKE_SOURCE_DIR}/rust/aethercore-abi/Cargo.toml"
    AETHER_RUST_GAMEPLAY_SDK_MANIFEST="${CMAKE_SOURCE_DIR}/rust/aethercore/Cargo.toml"
    AETHER_RUST_BUILD_PROJECT="${CMAKE_SOURCE_DIR}/CMake/RustGameplayDriver"
)
aethercore_target_defaults(RuntimeFramework)

# What each executable still compiles for itself: its own sources, minus everything the
# framework objects already cover. Both keep the four config-sensitive files, compiled with
# their own target definitions.
list(REMOVE_ITEM APP_EDITOR_SOURCES ${APP_FRAMEWORK_SOURCES})
list(REMOVE_ITEM APP_RUNTIME_SOURCES ${APP_FRAMEWORK_SOURCES})

# Shader compilation is declared independently of the Editor: engine.pak baking (below)
# depends on CompileShaders even in runtime-only builds where AETHERCORE_BUILD_EDITOR=OFF.
aethercore_declare_shader_compilation()

if(AETHERCORE_BUILD_EDITOR)
add_executable(Editor)
target_sources(Editor
    PRIVATE
        ${APP_EDITOR_SOURCES}
        ${APP_HEADERS}
        ${EDITOR_TREE_HEADERS})
endif()
add_executable(GameRuntime)
target_sources(GameRuntime
    PRIVATE
        ${APP_RUNTIME_SOURCES}
        ${APP_RUNTIME_HEADERS})

if(WIN32)
    set(AETHERCORE_APP_ICON_RC_PATH "${CMAKE_SOURCE_DIR}/resources/branding/aethercore-app-icon.ico")
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/AetherCoreEditor.rc.in"
        "${CMAKE_CURRENT_BINARY_DIR}/AetherCoreEditor.rc"
        @ONLY
    )
    target_sources(GameRuntime PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/AetherCoreEditor.rc")
    if(AETHERCORE_BUILD_EDITOR)
        target_sources(Editor PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/AetherCoreEditor.rc")
    endif()
endif()

# src/app headers come from RuntimeFramework's INTERFACE include dir; no per-target copy.

if(AETHERCORE_BUILD_EDITOR)
target_link_libraries(Editor PRIVATE Engine AssetPipeline imgui RuntimeFramework)
endif()
target_link_libraries(GameRuntime PRIVATE Engine RuntimeFramework)

# CoreCLR resolves AetherHost P/Invokes from the process's dynamic symbol table.
# ELF otherwise drops these unreferenced C exports even though the object files link.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_target_properties(GameRuntime PROPERTIES ENABLE_EXPORTS ON)
    if(TARGET Editor)
        set_target_properties(Editor PROPERTIES ENABLE_EXPORTS ON)
    endif()
endif()

# Editor control endpoint (localhost JSON-over-ENet for the AetherCore MCP / aether-ctl).
# Linked ONLY into Editor - editor/ is excluded from GameRuntime, so a shipped game links
# neither ENet nor JSON.
if(AETHERCORE_BUILD_EDITOR)
target_link_libraries(Editor PRIVATE nlohmann_json::nlohmann_json enet)
if(WIN32)
    target_link_libraries(Editor PRIVATE ws2_32 winmm)
endif()
endif()

if(AETHERCORE_BUILD_EDITOR)
aethercore_target_defaults(Editor)
endif()
aethercore_target_defaults(GameRuntime)
if(AETHERCORE_BUILD_EDITOR)
aethercore_enable_slang_shader_compilation(Editor)
aethercore_enable_dead_strip_report(Editor)
endif()
aethercore_enable_dead_strip_report(GameRuntime)

if(AETHERCORE_BUILD_EDITOR)
set_target_properties(Editor PROPERTIES
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
    # F5 boots straight into AETHERCORE_PROJECT_DIR; the Launcher passes --project when it spawns.
    VS_DEBUGGER_COMMAND_ARGUMENTS "--project \"${AETHERCORE_PROJECT_DIR}\""
)
endif()
set_target_properties(GameRuntime PROPERTIES
    OUTPUT_NAME "AetherGame"
    # Published games are windowed applications and should not allocate a console.
    WIN32_EXECUTABLE TRUE
    VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
)
# GameRuntime shares a conventional `main` entry point with Editor. Preserve that
# entry point while selecting the Windows GUI subsystem above.
if(MSVC)
    target_compile_options(RuntimeFramework PRIVATE /bigobj)
    if(AETHERCORE_BUILD_EDITOR)
        target_compile_options(Editor PRIVATE /bigobj)
    endif()
    target_compile_options(GameRuntime PRIVATE /bigobj)
	target_link_options(GameRuntime PRIVATE /ENTRY:mainCRTStartup)
endif()

if(AETHERCORE_BUILD_EDITOR)
target_compile_definitions(Editor PRIVATE
    AETHERCORE_EDITOR_APP=1
    # SCENE_APP wires ECS scene systems; WITH_IMGUI builds the overlay. Editor is both;
    # launcher is tooling-only; GameRuntime is scene-only.
    AETHERCORE_SCENE_APP=1
    AETHERCORE_WITH_IMGUI=1
    AETHER_ENGINE_RESOURCES_DIR="${CMAKE_SOURCE_DIR}/resources"
    AETHER_SHADER_BUILD_DIR="${AETHERCORE_SHADER_OUTPUT_DIR}"
    AETHER_SCENES_SOURCE_DIR="${CMAKE_SOURCE_DIR}/resources/scenes"
    AETHER_PREFABS_SOURCE_DIR="${CMAKE_SOURCE_DIR}/resources/prefabs"
    AETHER_MANAGED_SDK_PROJECT="${CMAKE_SOURCE_DIR}/managed/AetherCore/AetherCore.csproj"
    # Cache strings (root CMakeLists), not $<TARGET_FILE_NAME> genexes, so the publish
    # verifier's expectations survive a runtime-only configure without the real targets.
    AETHER_GAME_RUNTIME_EXE_NAME="${AETHER_GAME_RUNTIME_EXE_NAME}"
    # So the publish verifier can reject a package that bundles the editor exe.
    AETHER_EDITOR_EXE_NAME="${AETHER_EDITOR_EXE_NAME}"
    # The Editor's CWD is the build-tree root (see AGENTS.md), not the repo root, so a
    # plain relative path from CWD would resolve to the wrong place - the same problem
    # AETHER_SHADER_INCLUDE_DIR below already solves for shaders. Read by
    # debug/KenneyBrowserPanel.cpp.
    AETHERCORE_KENNEY_MANIFEST="${CMAKE_SOURCE_DIR}/tools/assetpack/kenney_packs.toml"
    AETHERCORE_KENNEY_CACHE_DIR="${CMAKE_SOURCE_DIR}/.temp/kenney-cache"
)

# Dev-only project shader compilation (ShaderCompiler, src/editor/editor). Defined only when
# CMake found slangc; otherwise ShaderCompiler::CanCompileShaders() is a graceful no-op.
# GameRuntime never gets it (editor code lives outside its src/app source set).
if(SLANGC_EXECUTABLE)
    target_compile_definitions(Editor PRIVATE
        AETHER_SLANGC_EXE="${SLANGC_EXECUTABLE}"
        AETHER_SLANG_ARGS="${AETHERCORE_SLANG_SHADER_ARGS}"
        # Engine shader include dir, so project shaders can #include the engine's shared shader
        # headers ("include/DevicePointer.slangh", "include/FrameConstants.slangh", etc.).
        AETHER_SHADER_INCLUDE_DIR="${AETHERCORE_SHADER_SOURCE_DIR}")
endif()
endif()

target_compile_definitions(GameRuntime PRIVATE
    AETHERCORE_SCENE_APP=1
    AETHER_SCENES_SOURCE_DIR="${CMAKE_SOURCE_DIR}/resources/scenes"
    AETHER_PREFABS_SOURCE_DIR="${CMAKE_SOURCE_DIR}/resources/prefabs"
    AETHER_MANAGED_SDK_PROJECT="${CMAKE_SOURCE_DIR}/managed/AetherCore/AetherCore.csproj"
)

# ── Managed (C#) assemblies ────────────────────────────────────────────────
# Build the engine C# projects and deploy them next to the app's data/ so DotNetHost can
# load them at startup. ArtifactsPath keeps obj/bin in the build tree; gated on
# AETHER_HAS_DOTNET so a machine without the .NET SDK still builds. We `dotnet build` the
# leaf AetherCore.Interop.csproj directly (it pulls in the SDK via ProjectReference), NOT
# the checked-in .slnx, so the build stays generator-agnostic. Project game scripts
# (AetherGame) are NOT built here - the editor builds them at runtime and publish bakes them.
if(AETHER_HAS_DOTNET)
    set(_aether_interop_proj "${CMAKE_SOURCE_DIR}/managed/AetherCore.Interop/AetherCore.Interop.csproj")
    set(_aether_managed_cfg "$<IF:$<CONFIG:Debug>,Debug,Release>")
    set(_aether_managed_cfgdir "$<IF:$<CONFIG:Debug>,debug,release>")
    # Interop's output dir carries both the boot assembly (+runtimeconfig) and the SDK dll.
    set(_aether_interop_out "${CMAKE_BINARY_DIR}/managed/bin/AetherCore.Interop/${_aether_managed_cfgdir}")

    add_custom_target(ManagedAssemblies ALL
        # MSVC's LIB environment variable can contain optional toolset paths that
        # are absent on some installations. They are irrelevant to C# compilation
        # but cause CSC to emit CS1668, so do not propagate LIB to dotnet.
        COMMAND "${CMAKE_COMMAND}" -E env --unset=LIB "${AETHER_DOTNET_EXE}" build "${_aether_interop_proj}"
                -c ${_aether_managed_cfg} --nologo -v:m
                -p:ArtifactsPath=${CMAKE_BINARY_DIR}/managed
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/data/scripts/managed"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
                "${_aether_interop_out}" "${CMAKE_BINARY_DIR}/data/scripts/managed"
        COMMENT "Building C# engine managed assemblies (AetherCore SDK + AetherCore.Interop)"
        VERBATIM USES_TERMINAL)

    add_dependencies(GameRuntime ManagedAssemblies)
    target_link_libraries(GameRuntime PRIVATE DotNet::NetHost)
    if(AETHERCORE_BUILD_EDITOR)
        add_dependencies(Editor ManagedAssemblies)
        target_link_libraries(Editor PRIVATE DotNet::NetHost)
    endif()

    # Compiling a project's scripts is an EDITOR capability, and this is what says so. A
    # shipped GameRuntime loads the assembly it was given and never builds one, so it must
    # not carry the compiler path at all.
    #
    # The compiling itself is done in-process by Roslyn (managed/AetherCore.Interop/
    # ScriptCompiler.cs), not by invoking `dotnet` - which is why the editor runs on a
    # machine with no .NET SDK on it.
    if(AETHERCORE_BUILD_EDITOR)
        target_compile_definitions(Editor PRIVATE
            AETHER_SCRIPT_BUILD_ENABLED=1
            AETHER_MANAGED_CONFIG="$<IF:$<CONFIG:Debug>,Debug,Release>"
            AETHER_MANAGED_CONFIGDIR="$<IF:$<CONFIG:Debug>,debug,release>")
    endif()

    # (managed assemblies + nethost.dll are staged into the shared app bundle once by
    # StageAppBundle below, not copied per target.)
endif()

if(NVIDIA_AFTERMATH_FOUND)
    get_target_property(_am_dll Nvidia::Aftermath IMPORTED_LOCATION)
endif()

# ── Asset pipeline ─────────────────────────────────────────────────────────
# engine.pak (fonts + branding + compiled engine shaders) is engine-owned content every
# runtime target needs. EngineAssetsPak packs it exactly ONCE; each target then only COPIES
# it next to its exe. Do not pack the whole resources/ tree (may hold sample project
# content) - engine.pak stays engine-owned.
#
# project.pak (a project's baked content) is NOT built by any normal target: the editor
# mounts project:// at the raw project folder + bakes on demand, and the launcher loads no
# project. It is a shipping artifact, produced by the editor's publish flow only.
add_custom_target(EngineAssetsPak
    COMMAND "${CMAKE_COMMAND}" -E remove_directory
        "${CMAKE_BINARY_DIR}/engine_assets"
    COMMAND "${CMAKE_COMMAND}" -E make_directory
        "${CMAKE_BINARY_DIR}/engine_assets/fonts"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${CMAKE_SOURCE_DIR}/resources/fonts"
        "${CMAKE_BINARY_DIR}/engine_assets/fonts"
    COMMAND "${CMAKE_COMMAND}" -E make_directory
        "${CMAKE_BINARY_DIR}/engine_assets/branding"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CMAKE_SOURCE_DIR}/resources/branding/aethercore-icon-white.png"
        "${CMAKE_BINARY_DIR}/engine_assets/branding/aethercore-icon-white.png"
    # Prototype greybox textures (Kenney CC0 "Prototype Textures", see
    # resources/textures/prototype/CREDITS.md): the default material every
    # newly-added primitive wears until a real one is assigned, so it needs to
    # ship in engine.pak the same way fonts/branding do.
    COMMAND "${CMAKE_COMMAND}" -E make_directory
        "${CMAKE_BINARY_DIR}/engine_assets/textures/prototype"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${CMAKE_SOURCE_DIR}/resources/textures/prototype"
        "${CMAKE_BINARY_DIR}/engine_assets/textures/prototype"
    # .spv ship inside engine.pak (shaders://, see FileSystem::InitializeDefaultMounts). The
    # make_directory keeps this working when shader compilation was skipped (no slangc / no
    # .slang) - copy_directory would otherwise hard-fail on a missing source.
    COMMAND "${CMAKE_COMMAND}" -E make_directory
        "${AETHERCORE_SHADER_OUTPUT_DIR}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory
        "${CMAKE_BINARY_DIR}/engine_assets/shaders"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${AETHERCORE_SHADER_OUTPUT_DIR}"
        "${CMAKE_BINARY_DIR}/engine_assets/shaders"
    COMMAND "$<TARGET_FILE:AssetPacker>"
        "${CMAKE_BINARY_DIR}/engine_assets"
        "${CMAKE_BINARY_DIR}/data/engine.pak"
    # Shipped default settings (layer 2), staged in build-root data/config so every target
    # and the editor's publish staging copy from one place.
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/data/config"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CMAKE_SOURCE_DIR}/resources/config/EngineSettings.toml"
        "${CMAKE_BINARY_DIR}/data/config/EngineSettings.toml"
    COMMENT "Packing engine runtime assets to data/engine.pak (once)"
    VERBATIM
)
# engine.pak embeds compiled .spv, so wait for CompileShaders. AssetPacker is a genex ref
# in the commands; make the tool dependency explicit for custom-target robustness.
if(TARGET CompileShaders)
    add_dependencies(EngineAssetsPak CompileShaders)
endif()
add_dependencies(EngineAssetsPak AssetPacker)

# ── App bundle staging ──────────────────────────────────────────────────────
# Editor, GameRuntime and Launcher share one output directory - the "editor bundle" the
# publisher ships wholesale (EditorProjectPublisher copies the exe dir as a unit). The
# runtime payload is staged into it exactly ONCE here, not copied per target; that removes
# the old 3x-redundant copies and the copy-race serialisation between the apps.
# The bundle IS the executable's own directory: EditorProjectPublisher takes
# GetExecutableDir() and ships it wholesale. Multi-config generators (Visual Studio) put the
# exe under <config>/, single-config ones (Ninja) put it straight in the target binary dir -
# so hard-coding the config subdirectory staged the payload one level BELOW the exe under
# Ninja. Publishing then failed looking for src/app/data/engine.pak, and nethost.dll never
# landed beside the editor, which is why launching it needed the dotnet host pack on PATH.
get_property(_aether_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(_aether_multi_config)
    set(_aether_app_bundle_dir "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>")
else()
    set(_aether_app_bundle_dir "${CMAKE_CURRENT_BINARY_DIR}")
endif()

# The runtime payload, declared ONCE. Two consumers read it: the build-tree staging
# below, and the install rules that produce a redistributable. Those used to be the same
# list written twice, which is a list that drifts - and the failure mode is the worst
# kind, a release missing one file that every developer's machine still has lying around
# from their build tree.
#
# Each entry is "<kind>|<source>|<destination relative to the executable>", where kind is
# `file` for one file or `dir` for a directory's contents.
include("${CMAKE_SOURCE_DIR}/CMake/ThirdPartyNotices.cmake")
set(_aether_payload
    "file|${CMAKE_BINARY_DIR}/data/THIRD_PARTY_NOTICES.txt|THIRD_PARTY_NOTICES.txt"
    "file|${CMAKE_SOURCE_DIR}/docs/DISTRIBUTION.md|DISTRIBUTION.md"
    "file|${CMAKE_BINARY_DIR}/data/engine.pak|data/engine.pak"
    "file|${CMAKE_BINARY_DIR}/data/config/EngineSettings.toml|data/config/EngineSettings.toml"

    # What "New Project" copies FROM. These used to be read straight out of the source
    # tree through AETHER_SCENES_SOURCE_DIR and friends, which is a path that exists only
    # on the machine that built the engine - so scaffolding a project worked for a
    # developer and failed for everyone who was handed the binaries. Shipped here, and
    # found through PlatformPaths::ResolveBundlePath, they travel with the executable.
    # Only scenes: resources/prefabs does not exist and never has, so
    # AETHER_PREFABS_SOURCE_DIR has always named a dead path. EnginePrefabTemplatesDir
    # resolves to nothing and the prefab lookup falls through to the settings-resolved
    # location, which is what it should always have done.
    "dir|${CMAKE_SOURCE_DIR}/resources/scenes|data/templates/scenes"

    # The SDK C# SOURCE, not just the built assembly: a generated game .csproj carries a
    # ProjectReference to it, and the generated solution pairs the two so an IDE resolves
    # engine types. Referencing the shipped AetherCore.dll instead would work for the
    # compile and lose both. The nesting mirrors the source tree (managed/AetherCore next
    # to managed/Directory.Build.props) because the csproj resolves the props by walking
    # up from itself - flattening it here would silently drop TargetFramework.
    "dir|${CMAKE_SOURCE_DIR}/managed/AetherCore|data/sdk/managed/AetherCore"
    "file|${CMAKE_SOURCE_DIR}/managed/Directory.Build.props|data/sdk/managed/Directory.Build.props"
    "file|${CMAKE_SOURCE_DIR}/rust/aethercore-abi/src/services.rs|data/sdk/rust/aethercore-abi/src/services.rs"
    "file|${CMAKE_SOURCE_DIR}/rust/aethercore/Cargo.toml|data/sdk/rust/aethercore/Cargo.toml"
    "file|${CMAKE_SOURCE_DIR}/rust/aethercore/src/lib.rs|data/sdk/rust/aethercore/src/lib.rs"
    "file|${CMAKE_SOURCE_DIR}/rust/aethercore/src/provider.rs|data/sdk/rust/aethercore/src/provider.rs"
    "file|${CMAKE_SOURCE_DIR}/CMake/RustGameplay.cmake|data/sdk/rust/RustGameplay.cmake"
    "file|${CMAKE_SOURCE_DIR}/CMake/BuildRustGameplay.cmake|data/sdk/rust/BuildRustGameplay.cmake"
    "file|${CMAKE_SOURCE_DIR}/CMake/ManagedGameplayDriver/CMakeLists.txt|data/sdk/managed-build/CMakeLists.txt"
    "file|${CMAKE_SOURCE_DIR}/CMake/ManagedGameplayDriver/Build.cmake|data/sdk/managed-build/Build.cmake"
    "file|${CMAKE_SOURCE_DIR}/CMake/RustGameplayDriver/CMakeLists.txt|data/sdk/rust/build/CMakeLists.txt"
    "file|${CMAKE_SOURCE_DIR}/rust/aethercore-abi/Cargo.toml|data/sdk/rust/aethercore-abi/Cargo.toml"
    "file|${CMAKE_SOURCE_DIR}/rust/aethercore-abi/src/lib.rs|data/sdk/rust/aethercore-abi/src/lib.rs"
    "file|${CMAKE_SOURCE_DIR}/rust/aethercore-abi/src/generated.rs|data/sdk/rust/aethercore-abi/src/generated.rs"
)
if(AETHER_HAS_DOTNET)
    list(APPEND _aether_payload "dir|${CMAKE_BINARY_DIR}/data/scripts/managed|data/scripts/managed")
endif()
if(WIN32 AND AETHER_NETHOST_DLL)
    list(APPEND _aether_payload "file|${AETHER_NETHOST_DLL}|nethost.dll")
endif()
if(TARGET velopack AND AETHERCORE_BUILD_LAUNCHER)
    # Renamed: this is the name its import library asks Windows for.
    list(APPEND _aether_payload "file|${AETHER_VELOPACK_DLL}|velopack_libc.dll")
endif()

set(_aether_stage_cmds "")
foreach(_entry IN LISTS _aether_payload)
    string(REPLACE "|" ";" _parts "${_entry}")
    list(GET _parts 0 _kind)
    list(GET _parts 1 _src_raw)
    list(GET _parts 2 _dst)
    # nethost.dll is found through the Windows environment, so its path arrives with
    # backslashes. install() re-parses its arguments as CMake source, where "\P" of
    # "C:\Program Files" is an invalid escape and a hard configure error.
    file(TO_CMAKE_PATH "${_src_raw}" _src)
    if(_kind STREQUAL "dir")
        list(APPEND _aether_stage_cmds
            COMMAND "${CMAKE_COMMAND}" -E copy_directory "${_src}" "${_aether_app_bundle_dir}/${_dst}")
        install(DIRECTORY "${_src}/" DESTINATION "${_dst}" COMPONENT Runtime)
    else()
        list(APPEND _aether_stage_cmds
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_src}" "${_aether_app_bundle_dir}/${_dst}")
        get_filename_component(_dst_dir "${_dst}" DIRECTORY)
        get_filename_component(_dst_name "${_dst}" NAME)
        # A payload entry that sits at the bundle root (nethost.dll) has no directory
        # part, and install(FILES) rejects an empty DESTINATION.
        if(_dst_dir STREQUAL "")
            set(_dst_dir ".")
        endif()
        get_filename_component(_src_name "${_src}" NAME)
        if(_src_name STREQUAL _dst_name)
            install(FILES "${_src}" DESTINATION "${_dst_dir}" COMPONENT Runtime)
        else()
            install(FILES "${_src}" DESTINATION "${_dst_dir}" RENAME "${_dst_name}" COMPONENT Runtime)
        endif()
    endif()
endforeach()

add_custom_target(StageAppBundle ${_aether_stage_cmds}
    COMMENT "Staging the app bundle (engine.pak, settings, templates, SDK, managed, nethost)"
    VERBATIM)
add_dependencies(StageAppBundle EngineAssetsPak)
if(AETHER_HAS_DOTNET)
    add_dependencies(StageAppBundle ManagedAssemblies)
endif()
if(AETHERCORE_BUILD_EDITOR)
add_dependencies(Editor StageAppBundle)
endif()
add_dependencies(GameRuntime StageAppBundle)


# Aftermath's DLL is dev-only + editor-only (VulkanContext gate + Engine's /DELAYLOAD);
# only the editor gets it, and the publisher explicitly skips it.
if(NVIDIA_AFTERMATH_FOUND AND TARGET Editor)
    add_custom_command(TARGET Editor POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_am_dll}" "$<TARGET_FILE_DIR:Editor>"
        COMMENT "Copying GFSDK_Aftermath_Lib.x64.dll to the editor"
        VERBATIM)
endif()

if(AETHERCORE_PROJECT_DIR AND NOT EXISTS "${AETHERCORE_PROJECT_DIR}/ProjectSettings.toml")
    message(WARNING "AETHERCORE_PROJECT_DIR='${AETHERCORE_PROJECT_DIR}' is not an Aether project root; the dev runtime will boot with no project.")
endif()

# The editor's publish flow packages AetherGame.exe from its own (shared) dir, so the
# runtime must be built and co-located whenever the editor is.
if(AETHERCORE_BUILD_EDITOR)
add_dependencies(Editor GameRuntime)
endif()

# ── Launcher ────────────────────────────────────────────────────────────────
# The project hub, its own process built from APP_LAUNCHER_SOURCES (above). Runs on a
# UiShell engine and, on open/create, spawns a full-engine Editor process for the chosen
# project. It reuses only the generic local control transport; no editor methods, C# host,
# or scene systems are linked into the hub.
if(AETHERCORE_BUILD_LAUNCHER)
add_executable(Launcher)
target_sources(Launcher PRIVATE ${APP_LAUNCHER_SOURCES} ${APP_HEADERS} ${EDITOR_TREE_HEADERS})
target_include_directories(Launcher PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${AETHERCORE_EDITOR_TREE_DIR}")
target_link_libraries(Launcher PRIVATE Engine imgui nlohmann_json::nlohmann_json enet)
if(WIN32)
    target_link_libraries(Launcher PRIVATE ws2_32 winmm)
endif()
if(TARGET velopack)
    target_link_libraries(Launcher PRIVATE velopack)
    target_compile_definitions(Launcher PRIVATE AETHERCORE_UPDATE_URL="${AETHERCORE_UPDATE_URL}")
endif()
if(MSVC)
    # The installed entry point must not open a console; development builds keep theirs.
    set_target_properties(Launcher PROPERTIES WIN32_EXECUTABLE "$<CONFIG:Release,MinSizeRel>")
    target_link_options(Launcher PRIVATE /ENTRY:mainCRTStartup)
endif()

# Same Windows icon as the Editor (reuse the .rc configured above). 101 ICON is the
# Explorer/taskbar icon; GLFW_ICON is the runtime window icon GLFW loads.
if(WIN32)
    target_sources(Launcher PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/AetherCoreEditor.rc")
endif()

# Tooling app (imgui) but NOT a scene app: no ECS systems, no CoreCLR. The editor name +
# build-injected dev path feed ResolveToolExecutable so the launcher can spawn the editor;
# the AETHER_* paths let ProjectCommon scaffold new projects. The editor exe name is a
# cache string (root CMakeLists) so it resolves even without the Editor target.
target_compile_definitions(Launcher PRIVATE
    AETHERCORE_WITH_IMGUI=1
    AETHER_EDITOR_EXE_NAME="${AETHER_EDITOR_EXE_NAME}"
    AETHER_EDITOR_EXE_PATH="${_aether_app_bundle_dir}/${AETHER_EDITOR_EXE_NAME}"
    AETHER_MANAGED_SDK_PROJECT="${CMAKE_SOURCE_DIR}/managed/AetherCore/AetherCore.csproj"
    AETHER_RUST_SDK_MANIFEST="${CMAKE_SOURCE_DIR}/rust/aethercore-abi/Cargo.toml"
    AETHER_RUST_GAMEPLAY_SDK_MANIFEST="${CMAKE_SOURCE_DIR}/rust/aethercore/Cargo.toml"
    AETHER_RUST_BUILD_PROJECT="${CMAKE_SOURCE_DIR}/CMake/RustGameplayDriver"
    AETHER_SCENES_SOURCE_DIR="${CMAKE_SOURCE_DIR}/resources/scenes")

aethercore_target_defaults(Launcher)
aethercore_enable_dead_strip_report(Launcher)
set_target_properties(Launcher PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")

# The launcher shares the app bundle (engine.pak etc. staged by StageAppBundle) and spawns
# Editor.exe, so it depends on both.
add_dependencies(Launcher StageAppBundle)
if(TARGET Editor)
add_dependencies(Launcher Editor)
endif()
endif()

# The three executables a redistributable carries. Deliberately NOT "everything in the
# bundle directory": that also holds import libraries, PDBs, CMake scaffolding and the
# Aftermath DLL, which is a dev-only crash-analysis dependency the publisher already
# refuses to ship.
#
# Everything here is in the `Runtime` component so that `cmake --install --component
# Runtime` yields ONLY the app. The third-party libraries CPM fetches register install
# rules of their own, and an uncomponented install collects all of them - the first
# attempt produced 51 MB of Jolt/box2d/freetype headers and import libraries around a
# handful of actual product files.
if(AETHERCORE_BUILD_LAUNCHER)
    install(TARGETS Launcher RUNTIME DESTINATION "." COMPONENT Runtime)
endif()
if(AETHERCORE_BUILD_EDITOR)
    install(TARGETS Editor RUNTIME DESTINATION "." COMPONENT Runtime)
endif()
install(TARGETS GameRuntime RUNTIME DESTINATION "." COMPONENT Runtime)
if(MSVC)
    # Beside the exes, so neither the installer nor the portable zip needs the redistributable.
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION ".")
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_COMPONENT Runtime)
    include(InstallRequiredSystemLibraries)
endif()

target_link_libraries(RuntimeFramework PUBLIC ${CMAKE_DL_LIBS})
