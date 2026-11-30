#include "pch.h"
#include "catch_amalgamated.hpp"
#include "parsers/buildscript_parser.hpp"

using namespace vcxproj;

// Helper to find a project by name
static const Project* find_project(const Solution& sol, const std::string& name) {
    for (const auto& proj : sol.projects) {
        if (proj.name == name) return &proj;
    }
    return nullptr;
}

// Helper to check if a vector contains a substring
static bool contains_substring(const std::vector<std::string>& vec, const std::string& sub) {
    for (const auto& s : vec) {
        if (s.find(sub) != std::string::npos) return true;
    }
    return false;
}

// Helper to check if a vector contains an exact string
static bool contains(const std::vector<std::string>& vec, const std::string& val) {
    return std::find(vec.begin(), vec.end(), val) != vec.end();
}

// ============================================================================
// PUBLIC dependency propagation
// ============================================================================

TEST_CASE("PUBLIC dependency propagates public_includes", "[dependency_propagation]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:CoreLib]
type = lib
public_includes = core_include

[project:App]
type = exe
target_link_libraries(PUBLIC CoreLib)
)");
    auto* app = find_project(sol, "App");
    REQUIRE(app != nullptr);

    // App's configurations should have CoreLib's public_includes propagated
    auto it = app->configurations.find("Debug|Win32");
    REQUIRE(it != app->configurations.end());
    CHECK(contains_substring(it->second.cl_compile.additional_include_directories, "core_include"));
}

TEST_CASE("PUBLIC dependency propagates public_defines", "[dependency_propagation]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:CoreLib]
type = lib
public_defines = USE_CORE

[project:App]
type = exe
target_link_libraries(PUBLIC CoreLib)
)");
    auto* app = find_project(sol, "App");
    REQUIRE(app != nullptr);

    auto it = app->configurations.find("Debug|Win32");
    REQUIRE(it != app->configurations.end());
    CHECK(contains(it->second.cl_compile.preprocessor_definitions, "USE_CORE"));
}

TEST_CASE("PUBLIC dependency propagates public_libs", "[dependency_propagation]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:CoreLib]
type = lib
public_libs = kernel32.lib

[project:App]
type = exe
target_link_libraries(PUBLIC CoreLib)
)");
    auto* app = find_project(sol, "App");
    REQUIRE(app != nullptr);

    auto it = app->configurations.find("Debug|Win32");
    REQUIRE(it != app->configurations.end());
    CHECK(contains(it->second.link.additional_dependencies, "kernel32.lib"));
}

// ============================================================================
// PRIVATE dependency does NOT propagate transitively
// ============================================================================

TEST_CASE("PRIVATE dependency does not propagate transitively", "[dependency_propagation]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:InternalLib]
type = lib
public_includes = internal_include
public_defines = INTERNAL_DEF

[project:MiddleLib]
type = lib
target_link_libraries(PRIVATE InternalLib)

[project:App]
type = exe
target_link_libraries(PUBLIC MiddleLib)
)");
    auto* app = find_project(sol, "App");
    REQUIRE(app != nullptr);

    auto it = app->configurations.find("Debug|Win32");
    REQUIRE(it != app->configurations.end());

    // App should NOT have InternalLib's includes/defines (PRIVATE boundary)
    CHECK_FALSE(contains_substring(it->second.cl_compile.additional_include_directories, "internal_include"));
    CHECK_FALSE(contains(it->second.cl_compile.preprocessor_definitions, "INTERNAL_DEF"));
}

// ============================================================================
// INTERFACE dependency
// ============================================================================

TEST_CASE("INTERFACE dependency propagates to dependents", "[dependency_propagation]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:HeaderLib]
type = interface
public_includes = header_include
public_defines = HEADER_DEF

[project:App]
type = exe
target_link_libraries(PUBLIC HeaderLib)
)");
    auto* app = find_project(sol, "App");
    REQUIRE(app != nullptr);

    auto it = app->configurations.find("Debug|Win32");
    REQUIRE(it != app->configurations.end());
    CHECK(contains_substring(it->second.cl_compile.additional_include_directories, "header_include"));
    CHECK(contains(it->second.cl_compile.preprocessor_definitions, "HEADER_DEF"));
}

// ============================================================================
// Transitive PUBLIC chain
// ============================================================================

TEST_CASE("Transitive PUBLIC chain propagates through multiple levels", "[dependency_propagation]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:BaseLib]
type = lib
public_includes = base_include
public_defines = BASE_DEF

[project:MiddleLib]
type = lib
target_link_libraries(PUBLIC BaseLib)
public_includes = middle_include

[project:App]
type = exe
target_link_libraries(PUBLIC MiddleLib)
)");
    auto* app = find_project(sol, "App");
    REQUIRE(app != nullptr);

    auto it = app->configurations.find("Debug|Win32");
    REQUIRE(it != app->configurations.end());

    // App should have both MiddleLib and BaseLib public properties
    CHECK(contains_substring(it->second.cl_compile.additional_include_directories, "middle_include"));
    CHECK(contains_substring(it->second.cl_compile.additional_include_directories, "base_include"));
    CHECK(contains(it->second.cl_compile.preprocessor_definitions, "BASE_DEF"));
}

// ============================================================================
// Mixed visibility
// ============================================================================

TEST_CASE("Mixed visibility: PUBLIC then PRIVATE stops propagation", "[dependency_propagation]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:DeepLib]
type = lib
public_defines = DEEP_DEF

[project:MiddleLib]
type = lib
target_link_libraries(PRIVATE DeepLib)
public_defines = MIDDLE_DEF

[project:App]
type = exe
target_link_libraries(PUBLIC MiddleLib)
)");
    auto* app = find_project(sol, "App");
    REQUIRE(app != nullptr);

    auto it = app->configurations.find("Debug|Win32");
    REQUIRE(it != app->configurations.end());

    // App gets MiddleLib's public defines (through PUBLIC)
    CHECK(contains(it->second.cl_compile.preprocessor_definitions, "MIDDLE_DEF"));
    // App does NOT get DeepLib's public defines (blocked by PRIVATE in MiddleLib)
    CHECK_FALSE(contains(it->second.cl_compile.preprocessor_definitions, "DEEP_DEF"));
}

// ============================================================================
// Multiple dependencies
// ============================================================================

TEST_CASE("Multiple PUBLIC dependencies all propagate", "[dependency_propagation]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:LibA]
type = lib
public_defines = DEF_A

[project:LibB]
type = lib
public_defines = DEF_B

[project:App]
type = exe
target_link_libraries(
    PUBLIC
        LibA
        LibB
)
)");
    auto* app = find_project(sol, "App");
    REQUIRE(app != nullptr);

    auto it = app->configurations.find("Debug|Win32");
    REQUIRE(it != app->configurations.end());
    CHECK(contains(it->second.cl_compile.preprocessor_definitions, "DEF_A"));
    CHECK(contains(it->second.cl_compile.preprocessor_definitions, "DEF_B"));
}

// ============================================================================
// WHOLE_ARCHIVE support
// ============================================================================

TEST_CASE("WHOLE_ARCHIVE parsed on single-line target_link_libraries", "[whole_archive]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:ImGui]
type = lib

[project:ImGuizmo]
type = lib

[project:Engine]
type = dll
target_link_libraries(PRIVATE WHOLE_ARCHIVE ImGui PRIVATE ImGuizmo)
)");
    auto* engine = find_project(sol, "Engine");
    REQUIRE(engine != nullptr);
    REQUIRE(engine->project_references.size() == 2);

    auto& ref0 = engine->project_references[0];
    CHECK(ref0.name == "ImGui");
    CHECK(ref0.visibility == DependencyVisibility::PRIVATE);
    CHECK(ref0.whole_archive == true);

    auto& ref1 = engine->project_references[1];
    CHECK(ref1.name == "ImGuizmo");
    CHECK(ref1.visibility == DependencyVisibility::PRIVATE);
    CHECK(ref1.whole_archive == false);
}

TEST_CASE("WHOLE_ARCHIVE parsed on multi-line target_link_libraries", "[whole_archive]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:ImGui]
type = lib

[project:ImGuizmo]
type = lib

[project:Engine]
type = dll
target_link_libraries(
    PRIVATE WHOLE_ARCHIVE ImGui
    PRIVATE ImGuizmo
)
)");
    auto* engine = find_project(sol, "Engine");
    REQUIRE(engine != nullptr);
    REQUIRE(engine->project_references.size() == 2);

    CHECK(engine->project_references[0].name == "ImGui");
    CHECK(engine->project_references[0].whole_archive == true);

    CHECK(engine->project_references[1].name == "ImGuizmo");
    CHECK(engine->project_references[1].whole_archive == false);
}

TEST_CASE("WHOLE_ARCHIVE resets after one dependency", "[whole_archive]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:LibA]
type = lib

[project:LibB]
type = lib

[project:App]
type = exe
target_link_libraries(PRIVATE WHOLE_ARCHIVE LibA LibB)
)");
    auto* app = find_project(sol, "App");
    REQUIRE(app != nullptr);
    REQUIRE(app->project_references.size() == 2);

    CHECK(app->project_references[0].name == "LibA");
    CHECK(app->project_references[0].whole_archive == true);

    CHECK(app->project_references[1].name == "LibB");
    CHECK(app->project_references[1].whole_archive == false);
}

TEST_CASE("Multiple WHOLE_ARCHIVE dependencies", "[whole_archive]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:LibA]
type = lib

[project:LibB]
type = lib

[project:LibC]
type = lib

[project:App]
type = exe
target_link_libraries(PRIVATE WHOLE_ARCHIVE LibA WHOLE_ARCHIVE LibB LibC)
)");
    auto* app = find_project(sol, "App");
    REQUIRE(app != nullptr);
    REQUIRE(app->project_references.size() == 3);

    CHECK(app->project_references[0].name == "LibA");
    CHECK(app->project_references[0].whole_archive == true);

    CHECK(app->project_references[1].name == "LibB");
    CHECK(app->project_references[1].whole_archive == true);

    CHECK(app->project_references[2].name == "LibC");
    CHECK(app->project_references[2].whole_archive == false);
}

TEST_CASE("WHOLE_ARCHIVE with PUBLIC visibility", "[whole_archive]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:SharedLib]
type = lib

[project:App]
type = exe
target_link_libraries(PUBLIC WHOLE_ARCHIVE SharedLib)
)");
    auto* app = find_project(sol, "App");
    REQUIRE(app != nullptr);
    REQUIRE(app->project_references.size() == 1);

    CHECK(app->project_references[0].name == "SharedLib");
    CHECK(app->project_references[0].visibility == DependencyVisibility::PUBLIC);
    CHECK(app->project_references[0].whole_archive == true);
}

TEST_CASE("WHOLE_ARCHIVE does not propagate transitively", "[whole_archive]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:CoreLib]
type = lib

[project:MidLib]
type = lib
target_link_libraries(PUBLIC CoreLib)

[project:App]
type = exe
target_link_libraries(PUBLIC WHOLE_ARCHIVE MidLib)
)");
    auto* app = find_project(sol, "App");
    REQUIRE(app != nullptr);

    // MidLib should be whole_archive
    bool found_mid = false;
    bool found_core = false;
    for (const auto& dep : app->project_references) {
        if (dep.name == "MidLib") {
            found_mid = true;
            CHECK(dep.whole_archive == true);
        }
        // CoreLib should NOT be in App's direct project_references with whole_archive
        // (it's only added transitively via propagation, not as a direct ref)
        if (dep.name == "CoreLib") {
            found_core = true;
            CHECK(dep.whole_archive == false);
        }
    }
    CHECK(found_mid == true);
    // CoreLib is not a direct dependency of App, so it won't be in project_references
    // The whole_archive flag only lives on direct project_references
}

// ============================================================================
// INTERFACE dependency propagates public_libdirs
// ============================================================================

TEST_CASE("INTERFACE library public_libdirs propagate to consumer", "[dependency_propagation]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:SDL2]
type = interface
public_libdirs = /opt/homebrew/lib
public_libs = SDL2

[project:App]
type = exe
target_link_libraries(PUBLIC SDL2)
)");
    auto* app = find_project(sol, "App");
    REQUIRE(app != nullptr);

    auto it = app->configurations.find("Debug|Win32");
    REQUIRE(it != app->configurations.end());
    CHECK(contains_substring(it->second.link.additional_library_directories, "/opt/homebrew/lib"));
    CHECK(contains(it->second.link.additional_dependencies, "SDL2"));
}

// ============================================================================
// INTERFACE visibility propagates through to downstream consumer
// ============================================================================

TEST_CASE("INTERFACE visibility propagates properties to downstream consumer", "[dependency_propagation]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:SDL2]
type = interface
public_includes = sdl2_include
public_libdirs = /opt/homebrew/lib
public_defines = USE_SDL2

[project:EngineCore]
type = lib
target_link_libraries(INTERFACE SDL2)

[project:Game]
type = exe
target_link_libraries(PUBLIC EngineCore)
)");
    auto* game = find_project(sol, "Game");
    REQUIRE(game != nullptr);

    auto it = game->configurations.find("Debug|Win32");
    REQUIRE(it != game->configurations.end());
    CHECK(contains_substring(it->second.cl_compile.additional_include_directories, "sdl2_include"));
    CHECK(contains_substring(it->second.link.additional_library_directories, "/opt/homebrew/lib"));
    CHECK(contains(it->second.cl_compile.preprocessor_definitions, "USE_SDL2"));

    // EngineCore should NOT have SDL2's properties (INTERFACE means "not for me")
    auto* engine = find_project(sol, "EngineCore");
    REQUIRE(engine != nullptr);
    auto eit = engine->configurations.find("Debug|Win32");
    REQUIRE(eit != engine->configurations.end());
    CHECK_FALSE(contains_substring(eit->second.cl_compile.additional_include_directories, "sdl2_include"));
    CHECK_FALSE(contains_substring(eit->second.link.additional_library_directories, "/opt/homebrew/lib"));
    CHECK_FALSE(contains(eit->second.cl_compile.preprocessor_definitions, "USE_SDL2"));
}

// ============================================================================
// public_ldflags
// ============================================================================

TEST_CASE("public_ldflags reach the images that link a library, not static libraries", "[dependency_propagation]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:Backend]
type = lib
public_ldflags = /DELAYLOAD:driver.dll

[project:Middle]
type = lib
target_link_libraries(PUBLIC Backend)

[project:App]
type = exe
ldflags = /DELAYLOAD:driver.dll.mui /OWN
target_link_libraries(PUBLIC Middle)

[project:Both]
type = exe
target_link_libraries(PUBLIC Middle Backend)

[project:Server]
type = exe
)");
    const auto options = [&](const char* name) {
        const auto* project = find_project(sol, name);
        REQUIRE(project != nullptr);
        auto it = project->configurations.find("Debug|Win32");
        REQUIRE(it != project->configurations.end());
        return it->second.link.additional_options;
    };
    CHECK(options("Backend").empty());
    CHECK(options("Middle").empty());
    // The own option that only shares a prefix does not count as the propagated one.
    CHECK(options("App") == "/DELAYLOAD:driver.dll.mui /OWN /DELAYLOAD:driver.dll");
    CHECK(options("Both") == "/DELAYLOAD:driver.dll");
    CHECK(options("Server").empty());
}

TEST_CASE("public_ldflags do not cross a PRIVATE edge", "[dependency_propagation]") {
    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:Backend]
type = lib
public_link_options = /FROMBACKEND

[project:Plugin]
type = dll
target_link_libraries(PRIVATE Backend)

[project:App]
type = exe
target_link_libraries(PUBLIC Plugin)
)");
    const auto* plugin = find_project(sol, "Plugin");
    const auto* app = find_project(sol, "App");
    REQUIRE(plugin != nullptr);
    REQUIRE(app != nullptr);
    CHECK(plugin->configurations.at("Debug|Win32").link.additional_options == "/FROMBACKEND");
    CHECK(app->configurations.at("Debug|Win32").link.additional_options.empty());
}
