# Engine/tooling unit tests. Test sources are globbed (CONFIGURE_DEPENDS) like the rest of
# the build; the app-side TUs below live in src/app and src/editor and are listed
# explicitly since they can't be globbed from here.
file(GLOB_RECURSE ENGINE_TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
# The intentional fault is a separate child executable, never a unit-test TU.
list(REMOVE_ITEM ENGINE_TEST_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/probes/AsanHeapProbe.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/probes/AsanLiteralNarrow.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/probes/AsanLiteralWide.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/probes/AsanLiteralMain.cpp")
list(REMOVE_ITEM ENGINE_TEST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/probes/LauncherEditorProbe.cpp")

add_executable(EngineTests
    ${ENGINE_TEST_SOURCES}
    # The shared runtime/framework TUs (scene, scene/reflection, net, scripting,
    # systems, project, materialgraph, EngineContentPaths, RuntimeProjectSettings) come
    # from the RuntimeFramework OBJECT library below - no third copy is compiled here.
    #
    # What remains listed is either editor/tooling-only code the framework does not
    # carry (src/editor/{editor,debug,imgui}) or a per-target file
    # (CSharpScriptingSubsystem.cpp - macro-config-sensitive, see src/app/CMakeLists.txt).
    "${CMAKE_SOURCE_DIR}/src/editor/editor/ShaderCompiler.cpp"
    # ShaderCompiler resolves material graphs through the materialgraph/ tree, which
    # moved out of the framework's runtime set along with the rest of the editor tree.
    "${CMAKE_SOURCE_DIR}/src/editor/materialgraph/MaterialGraph.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/debug/ScenePicker.cpp"
    # Autosave's recovery rules: pure filesystem logic, and the half where a mistake
    # destroys work rather than merely failing to save it.
    "${CMAKE_SOURCE_DIR}/src/editor/editor/AutosaveRecovery.cpp"
    # What a refused control call says: pure text over pure data, and the difference
    # between a caller that can fix the call and one that has to go and read describe.
    "${CMAKE_SOURCE_DIR}/src/editor/editor/ControlDiagnostics.cpp"
    # Compile/link-only: the managed assemblies are never staged next to EngineTests.exe,
    # so scripting has no scripts to load here. (nethost.dll IS staged by the POST_BUILD
    # below - Engine imports it unconditionally once the .NET host pack is found.) The
    # macro that turns on project-script compilation (AETHER_SCRIPT_BUILD_ENABLED) is an
    # Editor-only define and is deliberately NOT set here. DotNetHost.cpp
    # (src/engine/scripting) needs no listing - it is globbed into Engine already.
    "${CMAKE_SOURCE_DIR}/src/app/scripting/CSharpScriptingSubsystem.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/imgui/ImguiFrameData.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/editor/AsepriteSpriteImporter.cpp"
    # Publish planning and package verification. Pure/near-pure halves of the publish
    # pipeline; the IO steps stay out of the test build.
    "${CMAKE_SOURCE_DIR}/src/editor/editor/publish/PublishPlan.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/editor/publish/PublishReport.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/editor/publish/PublishVerify.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/editor/publish/PublishTransaction.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/editor/publish/PublishIcon.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/imgui/UiInputScript.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/imgui/UiAutomation.cpp"
    # Editor undo/redo command logic under test. The typed component commands
    # (add/remove/set) resolve components through the editor catalog and the
    # hand-authored field sets, so both TUs are compiled in alongside them.
    "${CMAKE_SOURCE_DIR}/src/editor/editor/UndoStack.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/editor/Notifications.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/editor/ScriptProblems.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/editor/SelectionEdits.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/debug/EditorCommand.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/editor/ComponentCatalog.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/editor/ComponentFields.cpp"
    "${CMAKE_SOURCE_DIR}/src/editor/editor/TimelineEditing.cpp"
)
target_link_libraries(EngineTests PRIVATE Engine AssetPipeline RuntimeFramework doctest::doctest imgui nlohmann_json::nlohmann_json)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(LauncherEditorProbe probes/LauncherEditorProbe.cpp)
    target_sources(EngineTests PRIVATE "${CMAKE_SOURCE_DIR}/src/editor/launcher/LauncherProcess.cpp")
    target_compile_definitions(EngineTests PRIVATE AETHER_LAUNCHER_PROBE="$<TARGET_FILE:LauncherEditorProbe>")
    add_dependencies(EngineTests LauncherEditorProbe)
endif()
# The editor-side TUs above include their headers through preserved prefixes
# ("editor/...", "imgui/..."), which now resolve under src/editor.
target_include_directories(EngineTests PRIVATE "${CMAKE_SOURCE_DIR}/src/editor")
# Engine carries a real DotNetHost (AETHER_HAS_DOTNET is a PUBLIC define), so this exe
# imports nethost.dll even though no test touches scripting. Stage the DLL beside it;
# IsAvailable() may then return true, but no test depends on it being false.
if(AETHER_HAS_DOTNET AND WIN32)
    add_custom_command(TARGET EngineTests POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${AETHER_NETHOST_DLL}" "$<TARGET_FILE_DIR:EngineTests>"
        COMMENT "Staging nethost.dll next to EngineTests")
endif()
target_include_directories(EngineTests PRIVATE "${xxHash_SOURCE_DIR}")   # pak index-hash tests
# Box2D headers for the direct dependency smoke test in tests/physics2d (Engine links
# box2d PRIVATE; everything else goes through Physics2DSystem).
target_include_directories(EngineTests PRIVATE "${box2d_SOURCE_DIR}/include")
# Mirror App's scenes dir so ReadSceneFile("default") resolves the committed template.
target_compile_definitions(EngineTests PRIVATE AETHER_SCENES_SOURCE_DIR="${CMAKE_SOURCE_DIR}/resources/scenes")
target_compile_definitions(EngineTests PRIVATE AETHER_TESTS_SOURCE_DIR="${CMAKE_SOURCE_DIR}/tests")
target_compile_definitions(EngineTests PRIVATE AETHER_TEST_CMAKE="${CMAKE_COMMAND}")
# The generated-shader compile test drives the editor's ShaderCompiler, which needs the same
# slangc, arguments and engine include dir the app is given. Absent when CMake found no
# slangc, and the test skips itself in that case.
if(SLANGC_EXECUTABLE)
    target_compile_definitions(EngineTests PRIVATE
        AETHER_SLANGC_EXE="${SLANGC_EXECUTABLE}"
        AETHER_SLANG_ARGS="${AETHERCORE_SLANG_SHADER_ARGS}"
        AETHER_SHADER_INCLUDE_DIR="${AETHERCORE_SHADER_SOURCE_DIR}")
endif()

aethercore_target_defaults(EngineTests)
if(MSVC)
    target_compile_options(EngineTests PRIVATE /bigobj)
    # Incremental links of this target intermittently produce a binary whose
    # indirect calls trip CFG (FAST_FAIL_GUARD_ICALL_CHECK_FAILURE) after a
    # test-TU-only rebuild. Full links are cheap here; force them.
    target_link_options(EngineTests PRIVATE /INCREMENTAL:NO)
endif()
set_target_properties(EngineTests PROPERTIES FOLDER "Tests")
# A separate reporter stream cannot be corrupted by concurrent logger stderr.
# Qualification discovers this exact output path from CTest's command inventory.
add_test(NAME EngineTests COMMAND EngineTests
    --reporters=xml
    "--out=${CMAKE_BINARY_DIR}/EngineTests-$<CONFIG>.doctest.xml")

# The manifest keeps the additive raw declarations aligned with the existing C# exports.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(AETHERCORE_ENABLE_ASAN)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_executable(ASANHeapProbe probes/AsanHeapProbe.cpp)
    target_link_libraries(ASANHeapProbe PRIVATE Engine)
    aethercore_target_defaults(ASANHeapProbe)
    add_dependencies(EngineTests ASANHeapProbe)
    add_test(NAME ASANHeapRedzones
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/verify_asan_heap.py"
            --probe "$<TARGET_FILE:ASANHeapProbe>"
            --report "${CMAKE_BINARY_DIR}/asan-heap-probe-$<CONFIG>.json")
    set_tests_properties(ASANHeapRedzones PROPERTIES TIMEOUT 90)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND WIN32)
        add_executable(ASANLiteralProbe probes/AsanLiteralNarrow.cpp probes/AsanLiteralWide.cpp probes/AsanLiteralMain.cpp)
        aethercore_target_defaults(ASANLiteralProbe)
        add_dependencies(EngineTests ASANLiteralProbe)
        add_test(NAME ASANLiteralRegistration COMMAND ASANLiteralProbe)
        set_tests_properties(ASANLiteralRegistration PROPERTIES TIMEOUT 30
            ENVIRONMENT "ASAN_OPTIONS=detect_odr_violation=2:halt_on_error=1:detect_leaks=0")
    endif()
endif()
if(Python3_Interpreter_FOUND)
    add_test(NAME GameplayApiParity
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/gameplay-api/generate.py" --check)
    add_test(NAME GameplayApiGeneratorTests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/gameplay-api/test_generate.py")
endif()

# ── Managed (C#) SDK tests ──────────────────────────────────────────────────
# The xUnit suite over managed/AetherCore (the C# SDK). Registered as a CTest test so
# one `ctest` run covers both suites; `dotnet test` restores and builds the project
# itself, so nothing is added to the default build and a developer who never runs the
# tests pays nothing for them.
#
# Gated on AETHER_HAS_DOTNET exactly like every other managed step: with no .NET SDK on
# the machine the test is simply not registered, and the C++ build is untouched. The
# .csproj is invoked directly, never the checked-in .slnx, so the build stays
# generator-agnostic (see the managed assemblies block in src/app/CMakeLists.txt).
#
# ArtifactsPath is its own directory rather than the engine's managed/ one: the test run
# must never be able to overwrite the assemblies the editor and the runtime load.
if(AETHER_HAS_DOTNET)
    add_test(NAME ManagedTests
        COMMAND "${CMAKE_COMMAND}" -E env --unset=LIB
                "${AETHER_DOTNET_EXE}" test
                "${CMAKE_SOURCE_DIR}/managed/AetherCore.Tests/AetherCore.Tests.csproj"
                -c $<IF:$<CONFIG:Debug>,Debug,Release> --nologo
                -p:ArtifactsPath=${CMAKE_BINARY_DIR}/managed-tests)
    set_tests_properties(ManagedTests PROPERTIES TIMEOUT 900)
else()
    message(STATUS "AetherCore: .NET SDK not found - managed SDK tests skipped")
endif()
