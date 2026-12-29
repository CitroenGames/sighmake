#include "pch.h"
#include <algorithm>
#include "catch_amalgamated.hpp"
#include "parsers/buildscript_parser.hpp"
#include "generators/vcxproj_generator.hpp"
#include "common/build_cache.hpp"
#include "generators/makefile_generator.hpp"
#include "generators/cmake_generator.hpp"
#include "parsers/vcxproj_reader.hpp"
#include "pugixml.hpp"

using namespace vcxproj;
namespace fs = std::filesystem;

// Helper: parse a buildscript, generate vcxproj to temp dir, return the path
struct GeneratedProject {
    fs::path temp_dir;
    fs::path vcxproj_path;
    fs::path sln_path;  // .sln or .slnx
    Solution solution;

    GeneratedProject() = default;
    GeneratedProject(const GeneratedProject&) = delete;
    GeneratedProject& operator=(const GeneratedProject&) = delete;
    GeneratedProject(GeneratedProject&& other) noexcept
        : temp_dir(std::move(other.temp_dir)),
          vcxproj_path(std::move(other.vcxproj_path)),
          sln_path(std::move(other.sln_path)),
          solution(std::move(other.solution)) {
        other.temp_dir.clear();
    }
    GeneratedProject& operator=(GeneratedProject&& other) noexcept {
        if (this != &other) {
            std::error_code ec;
            if (!temp_dir.empty()) fs::remove_all(temp_dir, ec);
            temp_dir = std::move(other.temp_dir);
            vcxproj_path = std::move(other.vcxproj_path);
            sln_path = std::move(other.sln_path);
            solution = std::move(other.solution);
            other.temp_dir.clear();
        }
        return *this;
    }

    ~GeneratedProject() {
        if (!temp_dir.empty()) {
            std::error_code ec;
            fs::remove_all(temp_dir, ec);
        }
    }
};

static GeneratedProject generate_from_buildscript(const std::string& buildscript) {
    GeneratedProject result;
    result.temp_dir = fs::temp_directory_path() / "sighmake_test_vcxproj";
    std::error_code ec;
    fs::remove_all(result.temp_dir, ec);
    fs::create_directories(result.temp_dir);

    BuildscriptParser parser;
    result.solution = parser.parse_string(buildscript, result.temp_dir.string());

    VcxprojGenerator generator;
    generator.generate(result.solution, result.temp_dir.string());

    // .vcxproj / .sln / .slnx land in temp_dir/build/ by default now. Search
    // parent and temp_dir too as fallbacks so older-style test fixtures keep
    // passing while they're transitioned.
    auto search_dir = [&](const fs::path& dir) {
        if (!fs::exists(dir)) return;
        for (auto& entry : fs::directory_iterator(dir)) {
            if (entry.path().extension() == ".vcxproj") {
                result.vcxproj_path = entry.path();
            }
            if (entry.path().extension() == ".sln" || entry.path().extension() == ".slnx") {
                result.sln_path = entry.path();
            }
        }
    };
    search_dir(result.temp_dir / "build");
    search_dir(result.temp_dir);
    search_dir(result.temp_dir.parent_path());

    return result;
}

// Helper to read file content
static std::string read_file(const fs::path& path) {
    std::ifstream f(path);
    return std::string((std::istreambuf_iterator<char>(f)),
                        std::istreambuf_iterator<char>());
}

TEST_CASE("Just My Code emits exact compiler XML only for selected configurations", "[vcxproj_generator][jmc]") {
    std::string settings;
    std::map<std::string, bool> expected;
    SECTION("absent") {}
    SECTION("true") {
        settings = "support_just_my_code = true\n";
        expected = {{"Debug|Win32", true}, {"Debug|x64", true},
                    {"Release|Win32", true}, {"Release|x64", true}};
    }
    SECTION("false") {
        settings = "support_just_my_code = false\n";
        expected = {{"Debug|Win32", false}, {"Debug|x64", false},
                    {"Release|Win32", false}, {"Release|x64", false}};
    }
    SECTION("configuration across platforms") {
        settings = "support_just_my_code[Debug|Win32] = false\n"
                   "support_just_my_code[Debug|x64] = false\n";
        expected = {{"Debug|Win32", false}, {"Debug|x64", false}};
    }
    SECTION("platform") {
        settings = "support_just_my_code[x64] = false\n";
        expected = {{"Debug|x64", false}, {"Release|x64", false}};
    }
    SECTION("combined selector") {
        settings = "support_just_my_code[Debug|Win32] = false\n";
        expected = {{"Debug|Win32", false}};
    }
    SECTION("configuration section") {
        settings = "[config:Debug|Win32]\nsupport_just_my_code = false\n"
                   "[config:Debug|x64]\n[config:Release|Win32]\n[config:Release|x64]\n";
        expected = {{"Debug|Win32", false}};
    }
    auto gen = generate_from_buildscript(
        "[solution]\nname = Jmc\nconfigurations = Debug, Release\nplatforms = Win32, x64\n"
        "[project:App]\n" + settings);
    pugi::xml_document doc;
    REQUIRE(doc.load_file(gen.vcxproj_path.string().c_str()));
    const auto root = doc.child("Project");
    size_t groups = 0;
    for (auto group : root.children("ItemDefinitionGroup")) {
        ++groups;
        const std::string condition = group.attribute("Condition").value();
        const auto start = condition.find("=='");
        REQUIRE(start != std::string::npos);
        const auto key = condition.substr(start + 3, condition.size() - start - 4);
        const auto cl = group.child("ClCompile");
        const auto node = cl.child("SupportJustMyCode");
        const auto it = expected.find(key);
        const auto setting = gen.solution.projects[0].configurations.at(key).cl_compile.support_just_my_code;
        if (it == expected.end()) {
            CHECK_FALSE(node);
            CHECK_FALSE(setting.has_value());
        } else {
            REQUIRE(node);
            CHECK(setting == it->second);
            std::ostringstream xml;
            node.print(xml, "", pugi::format_raw);
            CHECK(xml.str() == std::string("<SupportJustMyCode>") +
                  (it->second ? "true" : "false") + "</SupportJustMyCode>");
        }
        CHECK(std::string(cl.child("AdditionalOptions").text().get()).find("/JMC") == std::string::npos);
        CHECK(std::string(cl.child("Optimization").text().get()) ==
              (key.find("Debug|") == 0 ? "Disabled" : "MaxSpeed"));
    }
    CHECK(groups == 4);
    CHECK(doc.select_nodes("//SupportJustMyCode").size() == expected.size());
}

TEST_CASE("C# regeneration preserves unchanged projects and escapes literal source names", "[csharp]") {
    GeneratedProject gen;
    gen.temp_dir = fs::temp_directory_path() / ("sighmake_csharp_" + generate_uuid());
    fs::create_directories(gen.temp_dir);
    std::ofstream(gen.temp_dir / "A;B.cs") << "class Example {}";
    BuildscriptParser parser;
    auto solution = parser.parse_string(R"(
[solution]
name = Managed
configurations = Debug, Release
platforms = x64
[project:First]
language = C#
type = dll
target_framework = net10.0
sources = *.cs, Other.cs, Other.cs
Other.cs:excluded[Release|x64] = true
[project:Second]
language = C#
type = dll
target_framework = net10.0
sources = Other.cs
)", gen.temp_dir.string());
    REQUIRE(solution.projects.size() == 2);
    auto& project = solution.projects[0];
    REQUIRE(project.sources.size() == 2);
    REQUIRE(solution.projects[1].sources.size() == 1);
    const auto path = gen.temp_dir / "First.csproj";
    VcxprojGenerator generator;
    REQUIRE(generator.generate_csproj(project, solution, path.string()));
    const auto original = read_file(path);
    CHECK(original.find("Include=\"A%3BB.cs\"") != std::string::npos);
    CHECK(original.find("!='Release|x64'") != std::string::npos);

    // Backdate the file so even a fast rewrite on a coarse filesystem is detectable.
    fs::last_write_time(path, fs::last_write_time(path) - std::chrono::hours(1));
    const auto previous = fs::last_write_time(path);
    REQUIRE(generator.generate_csproj(project, solution, path.string()));
    // Keep Catch2 from trying to stream libc++'s 128-bit file clock count.
    CHECK((fs::last_write_time(path) == previous));
    project.target_framework = "net9.0";
    REQUIRE(generator.generate_csproj(project, solution, path.string()));
    CHECK(read_file(path).find("<TargetFramework>net9.0</TargetFramework>") != std::string::npos);
}

TEST_CASE("C# code-behind pairs only with XAML in its own directory", "[csharp]") {
    GeneratedProject gen;
    gen.temp_dir = fs::temp_directory_path() / ("sighmake_xaml_" + generate_uuid());
    fs::create_directories(gen.temp_dir);
    BuildscriptParser parser;
    auto solution = parser.parse_string(R"(
[solution]
name = Desktop
configurations = Debug
platforms = x64
[project:Views]
language = C#
type = dll
target_framework = net10.0-windows
use_wpf = true
sources = UI/View.xaml, UI/View.xaml.cs, UI/Panel.xaml, UI/Panel.cs, Data/View.cs, Data/View.xaml.cs
)", gen.temp_dir.string());
    REQUIRE(solution.projects.size() == 1);
    const auto path = gen.temp_dir / "Views.csproj";
    VcxprojGenerator generator;
    REQUIRE(generator.generate_csproj(solution.projects.front(), solution, path.string()));
    pugi::xml_document doc;
    REQUIRE(doc.load_file(path.string().c_str()));
    CHECK(doc.select_nodes("//Compile").size() == 4);
    CHECK(doc.select_nodes("//Compile/DependentUpon").size() == 2);
    CHECK(doc.select_node("//Compile[contains(@Include, 'UI')]/DependentUpon[.='View.xaml']"));
    CHECK(doc.select_node("//Compile[contains(@Include, 'UI')]/DependentUpon[.='Panel.xaml']"));
}

TEST_CASE("C# projects preserve managed settings and references", "[csharp]") {
    GeneratedProject gen;
    gen.temp_dir = fs::temp_directory_path() / ("sighmake_csharp_" + generate_uuid());
    fs::create_directories(gen.temp_dir / "build");
    BuildscriptParser parser;
    auto solution = parser.parse_string(R"(
[solution]
name = Mixed
configurations = Debug, Release
platforms = Win32, x64
[project:Contracts]
type = dll
target_framework = net10.0
sources = Contracts.cs
[project:Host]
language = C#
type = dll
target_framework = net10.0
csharp_version = 14.0
nullable = enable
implicit_usings = enable
allow_unsafe = true
generate_runtime_configuration_files = true
outdir = artifacts/host
append_target_framework_to_output_path = false
assembly_references = libs/Prebuilt.dll
defines = HOST
sources = Host.cs, DebugOnly.cs
DebugOnly.cs:excluded[Release|x64] = true
target_link_libraries(PUBLIC Contracts)
[project:Native]
type = exe
sources = main.cpp
dependencies = Host
)", gen.temp_dir.string());
    REQUIRE(solution.projects.size() == 3);
    auto& host = solution.projects[1];
    CHECK(host.language == "C#");
    CHECK(detect_project_language(solution.projects[0]) == "C#");
    CHECK(host.sources[0].type == FileType::CSharpCompile);
    VcxprojGenerator generator;
    auto path = gen.temp_dir / "build" / "Host.csproj";
    REQUIRE(generator.generate_csproj(host, solution, path.string()));
    pugi::xml_document doc;
    REQUIRE(doc.load_file(path.string().c_str()));
    auto root = doc.child("Project");
    CHECK(std::string(root.child("PropertyGroup").child_value("BaseIntermediateOutputPath")) == "obj/Host/");
    CHECK(std::string(root.child("Import").attribute("Sdk").value()) == "Microsoft.NET.Sdk");
    CHECK(std::string(doc.select_node("/Project/PropertyGroup/TargetFramework").node().child_value()) == "net10.0");
    CHECK(std::string(doc.select_node("/Project/PropertyGroup/AllowUnsafeBlocks").node().child_value()) == "true");
    CHECK(std::string(doc.select_node("/Project/PropertyGroup/GenerateRuntimeConfigurationFiles").node().child_value()) == "true");
    CHECK(std::string(doc.select_node("/Project/PropertyGroup/EnableDefaultItems").node().child_value()) == "false");
    CHECK(doc.select_nodes("/Project/ItemGroup/Compile").size() == 2);
    CHECK(std::string(doc.select_node("/Project/ItemGroup/Compile[contains(@Include, 'DebugOnly')]").node().attribute("Condition").value()).find("Release|x64") != std::string::npos);
    CHECK(std::string(doc.select_node("/Project/PropertyGroup/OutputPath[starts-with(text(), '..')]").node().child_value()).find("artifacts") != std::string::npos);
    CHECK(std::string(doc.select_node("/Project/PropertyGroup/PlatformTarget").node().child_value()) == "x86");
    auto ref = doc.select_node("/Project/ItemGroup/ProjectReference").node();
    CHECK(fs::path(ref.attribute("Include").value()).extension() == ".csproj");
    CHECK(std::string(ref.child_value("ReferenceOutputAssembly")) == "true");
    CHECK(std::string(doc.select_node("/Project/PropertyGroup/AppendTargetFrameworkToOutputPath").node().child_value()) == "false");
    auto asm_ref = doc.select_node("/Project/ItemGroup/Reference").node();
    CHECK(std::string(asm_ref.attribute("Include").value()) == "Prebuilt");
    CHECK(std::string(asm_ref.child_value("HintPath")).find("Prebuilt.dll") != std::string::npos);
    // libs/Prebuilt.dll (relative to the buildscript in temp_dir) must resolve
    // relative to build/Host.csproj, i.e. one level up (..\libs\Prebuilt.dll).
    CHECK(std::string(asm_ref.child_value("HintPath")).substr(0, 2) == "..");
    CHECK(std::string(asm_ref.child_value("Private")) == "true");
    REQUIRE(generator.generate_vcxproj(solution.projects[2], solution, (gen.temp_dir / "build/Native.vcxproj").string()));
    pugi::xml_document native;
    REQUIRE(native.load_file((gen.temp_dir / "build/Native.vcxproj").string().c_str()));
    auto native_ref = native.select_node("//ProjectReference").node();
    CHECK(fs::path(native_ref.attribute("Include").value()).extension() == ".csproj");
    CHECK(std::string(native_ref.child_value("LinkLibraryDependencies")) == "false");
    REQUIRE(generator.generate_sln(solution, (gen.temp_dir / "Mixed.sln").string()));
    REQUIRE(generator.generate_slnx(solution, (gen.temp_dir / "Mixed.slnx").string()));
    CHECK(read_file(gen.temp_dir / "Mixed.sln").find("9A19103F-16F7-4668-BE54-9A1E7A4F7556") != std::string::npos);
    CHECK(read_file(gen.temp_dir / "Mixed.slnx").find(".csproj") != std::string::npos);
    CHECK(read_file(gen.temp_dir / "Mixed.slnx").find("Solution=\"*|x64\" Project=\"x64\"") != std::string::npos);
    BuildscriptWriter writer;
    REQUIRE(writer.write_buildscript(host, (gen.temp_dir / "Host.buildscript").string()));
    auto roundtrip = parser.parse((gen.temp_dir / "Host.buildscript").string());
    REQUIRE(roundtrip.projects.size() == 1);
    CHECK(roundtrip.projects[0].language == "C#");
    CHECK(roundtrip.projects[0].target_framework == "net10.0");
    CHECK(roundtrip.projects[0].allow_unsafe);
    CHECK_FALSE(roundtrip.projects[0].append_target_framework_to_output_path);
    REQUIRE(roundtrip.projects[0].assembly_references.size() == 1);
    CHECK(roundtrip.projects[0].assembly_references[0].find("Prebuilt.dll") != std::string::npos);
    CHECK(roundtrip.projects[0].sources.size() == 2);
    MakefileGenerator make;
    CMakeGenerator cmake;
    CHECK(make.generate(solution, gen.temp_dir.string()));
    CHECK_FALSE(cmake.generate(solution, gen.temp_dir.string()));
    SECTION("Missing framework fails") {
        host.target_framework.clear();
        CHECK_FALSE(generator.generate_csproj(host, solution, path.string()));
    }
    SECTION("Native source in managed project fails") {
        host.sources.push_back(solution.projects[2].sources[0]);
        CHECK_FALSE(generator.generate_csproj(host, solution, path.string()));
    }
    SECTION("Managed source in explicit native project fails") {
        auto native_project = solution.projects[2];
        native_project.sources.push_back(host.sources[0]);
        CHECK_FALSE(generator.generate_vcxproj(native_project, solution, path.string()));
    }
    SECTION("Native assembly reference fails") {
        host.project_references.emplace_back("Native");
        CHECK_FALSE(generator.generate_csproj(host, solution, path.string()));
        host.project_references.back().link_library_dependencies = false;
        CHECK(generator.generate_csproj(host, solution, path.string()));
    }
}

TEST_CASE("Native projects restore the C# projects they reference", "[csharp][restore]") {
    GeneratedProject gen;
    gen.temp_dir = fs::temp_directory_path() / ("sighmake_restore_" + generate_uuid());
    fs::create_directories(gen.temp_dir / "build");
    BuildscriptParser parser;
    auto solution = parser.parse_string(R"(
[solution]
name = Restore
configurations = Debug, Release
platforms = x64
[project:Host]
language = C#
type = dll
target_framework = net10.0
sources = Host.cs
[project:Native]
type = exe
sources = main.cpp
dependencies = Host
[project:Plain]
type = exe
sources = plain.cpp
)", gen.temp_dir.string());
    REQUIRE(solution.projects.size() == 3);
    VcxprojGenerator generator;
    // Generate the project files one by one (as the mixed C# test does): off Windows, the whole-solution generate() only accepts
    // managed-only solutions, so a native + C# solution returns false on the macOS and Linux CI runners.
    REQUIRE(generator.generate_csproj(solution.projects[0], solution, (gen.temp_dir / "build/Host_.csproj").string()));
    REQUIRE(generator.generate_vcxproj(solution.projects[1], solution, (gen.temp_dir / "build/Native_.vcxproj").string()));
    REQUIRE(generator.generate_vcxproj(solution.projects[2], solution, (gen.temp_dir / "build/Plain_.vcxproj").string()));

    // A native project with a C# reference restores it before the references resolve (a fresh clone has no project.assets.json).
    pugi::xml_document doc;
    REQUIRE(doc.load_file((gen.temp_dir / "build/Native_.vcxproj").string().c_str()));
    auto target = doc.select_node("/Project/Target[@Name='SighmakeRestoreCSharpReferences']").node();
    REQUIRE(target);
    CHECK(std::string(target.attribute("BeforeTargets").value()) == "ResolveProjectReferences");
    auto item = target.child("ItemGroup").child("_SighmakeUnrestoredProject");
    REQUIRE(item);
    CHECK(std::string(item.attribute("Include").value()) == "Host_.csproj");
    CHECK(std::string(item.attribute("Condition").value()) == "!Exists('obj/Host/project.assets.json')");
    auto task = target.child("MSBuild");
    REQUIRE(task);
    CHECK(std::string(task.attribute("Targets").value()) == "Restore");
    CHECK(std::string(task.attribute("Properties").value()).find("SighmakeRestoringReferences=true") != std::string::npos);

    // The assets path must match the C# project's own BaseIntermediateOutputPath (both files live side by side in build/).
    pugi::xml_document cs;
    REQUIRE(cs.load_file((gen.temp_dir / "build/Host_.csproj").string().c_str()));
    CHECK(std::string(cs.select_node("/Project/PropertyGroup/BaseIntermediateOutputPath").node().text().get()) == "obj/Host/");

    // The restore runs under different global properties than the build, so the build re-evaluates the project and sees the generated props.
    CHECK(std::string(target.attribute("Condition").value()) == "'$(SighmakeRestoringReferences)' != 'true'");

    // A project without C# references gets no restore target.
    pugi::xml_document plain;
    REQUIRE(plain.load_file((gen.temp_dir / "build/Plain_.vcxproj").string().c_str()));
    CHECK_FALSE(plain.select_node("/Project/Target[@Name='SighmakeRestoreCSharpReferences']").node());
}

TEST_CASE("A managed-only solution generates without Visual Studio on every host", "[csharp][managed_only]") {
    // Only SDK-style C# projects: generate() writes the .csproj files and one .slnx before any Visual Studio detection, on
    // Windows too, so a machine with the .NET SDK and no Visual Studio (or one without the .NET workload) can generate them.
    GeneratedProject gen;
    gen.temp_dir = fs::temp_directory_path() / ("sighmake_managed_only_" + generate_uuid());
    fs::create_directories(gen.temp_dir);
    BuildscriptParser parser;
    auto solution = parser.parse_string(R"(
[solution]
name = ManagedOnly
configurations = Debug, Release
platforms = x64
[project:Game]
language = C#
type = dll
target_framework = net10.0
sources = Game.cs
target_link_libraries(PUBLIC Contracts)
[project:Contracts]
language = C#
type = dll
target_framework = net10.0
sources = Contracts.cs
)", gen.temp_dir.string());
    REQUIRE(solution.projects.size() == 2);
    VcxprojGenerator generator;
    REQUIRE(generator.generate(solution, gen.temp_dir.string()));
    const fs::path build = gen.temp_dir / "build";
    for (const auto& project : solution.projects)
        CHECK(fs::exists(build / VcxprojGenerator::csproj_filename(project)));
    // Always .slnx (never the Visual Studio version dependent .sln), and no native project files.
    fs::path slnx;
    bool native_files = false;
    for (const auto& entry : fs::directory_iterator(build))
    {
        if (entry.path().extension() == ".slnx") slnx = entry.path();
        native_files |= entry.path().extension() == ".vcxproj" || entry.path().extension() == ".sln";
    }
    REQUIRE_FALSE(slnx.empty());
    CHECK(slnx.filename().string().rfind("ManagedOnly", 0) == 0);
    CHECK(read_file(slnx).find(VcxprojGenerator::csproj_filename(solution.projects[0])) != std::string::npos);
    CHECK_FALSE(native_files);
}

TEST_CASE("C# AppendTargetFrameworkToOutputPath is opt-in and assembly references emit HintPath", "[csharp]") {
    std::string settings;
    bool expect_node = false;
    SECTION("default (unset) omits the property") {
        expect_node = false;
    }
    SECTION("explicit true omits the property") {
        settings = "append_target_framework_to_output_path = true\n";
        expect_node = false;
    }
    SECTION("explicit false emits the property") {
        settings = "append_target_framework_to_output_path = false\n";
        expect_node = true;
    }

    GeneratedProject gen;
    gen.temp_dir = fs::temp_directory_path() / ("sighmake_csharp_atf_" + generate_uuid());
    fs::create_directories(gen.temp_dir / "build");
    BuildscriptParser parser;
    auto solution = parser.parse_string(
        "[solution]\nname = Atf\nconfigurations = Debug\nplatforms = x64\n"
        "[project:Host]\nlanguage = C#\ntype = dll\ntarget_framework = net10.0\n"
        "sources = Host.cs\n"
        "assembly_references = libs/External.dll, libs/Other.dll\n" + settings,
        gen.temp_dir.string());
    REQUIRE(solution.projects.size() == 1);
    auto& host = solution.projects[0];
    REQUIRE(host.assembly_references.size() == 2);
    CHECK(host.append_target_framework_to_output_path == !expect_node);

    VcxprojGenerator generator;
    auto path = gen.temp_dir / "build" / "Host.csproj";
    REQUIRE(generator.generate_csproj(host, solution, path.string()));

    pugi::xml_document doc;
    REQUIRE(doc.load_file(path.string().c_str()));
    auto node = doc.select_node("/Project/PropertyGroup/AppendTargetFrameworkToOutputPath").node();
    if (expect_node) {
        REQUIRE(node);
        CHECK(std::string(node.child_value()) == "false");
    } else {
        CHECK_FALSE(node);
    }

    auto refs = doc.select_nodes("/Project/ItemGroup/Reference");
    REQUIRE(refs.size() == 2);
    auto first = refs[0].node();
    CHECK(std::string(first.attribute("Include").value()) == "External");
    std::string hint = first.child_value("HintPath");
    CHECK(hint.find("External.dll") != std::string::npos);
    // libs/External.dll (relative to the buildscript in temp_dir) must resolve
    // relative to build/Host.csproj, i.e. one level up.
    CHECK(hint.substr(0, 2) == "..");
    CHECK(std::string(first.child_value("Private")) == "true");
    auto second = refs[1].node();
    CHECK(std::string(second.attribute("Include").value()) == "Other");
    CHECK(std::string(second.child_value("HintPath")).find("Other.dll") != std::string::npos);
}

// ============================================================================
// Basic vcxproj structure
// ============================================================================

TEST_CASE("VcxprojGenerator creates valid XML", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
std = 17
)");

    REQUIRE(!gen.vcxproj_path.empty());
    REQUIRE(fs::exists(gen.vcxproj_path));

    pugi::xml_document doc;
    auto result = doc.load_file(gen.vcxproj_path.string().c_str());
    CHECK(result.status == pugi::status_ok);

    auto project_node = doc.child("Project");
    CHECK(!project_node.empty());
}

TEST_CASE("VcxprojGenerator sets ConfigurationType", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    // Find ConfigurationType node
    std::string config_type;
    for (auto& pg : doc.child("Project").children("PropertyGroup")) {
        auto ct = pg.child("ConfigurationType");
        if (!ct.empty()) {
            config_type = ct.text().as_string();
            break;
        }
    }
    CHECK(config_type == "Application");
}

TEST_CASE("VcxprojGenerator sets LanguageStandard", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
std = 17
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    // Find LanguageStandard node in ClCompile ItemDefinitionGroup
    std::string lang_std;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto cl = idg.child("ClCompile");
        auto ls = cl.child("LanguageStandard");
        if (!ls.empty()) {
            lang_std = ls.text().as_string();
            break;
        }
    }
    CHECK(lang_std == "stdcpp17");
}

TEST_CASE("VcxprojGenerator includes source files in ClCompile", "[vcxproj_generator]") {
    // Create temp source files so the parser can find them
    auto temp_dir = fs::temp_directory_path() / "sighmake_test_vcxproj_sources";
    fs::create_directories(temp_dir);
    std::ofstream(temp_dir / "main.cpp") << "int main() { return 0; }";
    std::ofstream(temp_dir / "util.cpp") << "void foo() {}";

    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
sources = main.cpp, util.cpp
)", temp_dir.string());

    VcxprojGenerator generator;
    generator.generate(sol, temp_dir.string());

    // Find the generated vcxproj
    fs::path vcxproj_path;
    // .vcxproj now lands in temp_dir/build/ by default; recurse so tests that
    // scan with a fresh iterator still find it without restructuring each case.
    for (auto& entry : fs::recursive_directory_iterator(temp_dir)) {
        if (entry.path().extension() == ".vcxproj") {
            vcxproj_path = entry.path();
            break;
        }
    }

    REQUIRE(!vcxproj_path.empty());
    pugi::xml_document doc;
    doc.load_file(vcxproj_path.string().c_str());

    // Count ClCompile items
    int compile_count = 0;
    for (auto& ig : doc.child("Project").children("ItemGroup")) {
        for (auto& ci : ig.children("ClCompile")) {
            compile_count++;
        }
    }
    CHECK(compile_count >= 2);

    // Cleanup
    std::error_code ec;
    fs::remove_all(temp_dir, ec);
}

TEST_CASE("VcxprojGenerator includes header files in ClInclude", "[vcxproj_generator]") {
    auto temp_dir = fs::temp_directory_path() / "sighmake_test_vcxproj_headers";
    fs::create_directories(temp_dir);
    std::ofstream(temp_dir / "main.cpp") << "int main() { return 0; }";
    std::ofstream(temp_dir / "types.h") << "#pragma once";

    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
sources = main.cpp
headers = types.h
)", temp_dir.string());

    VcxprojGenerator generator;
    generator.generate(sol, temp_dir.string());

    fs::path vcxproj_path;
    // .vcxproj now lands in temp_dir/build/ by default; recurse so tests that
    // scan with a fresh iterator still find it without restructuring each case.
    for (auto& entry : fs::recursive_directory_iterator(temp_dir)) {
        if (entry.path().extension() == ".vcxproj") {
            vcxproj_path = entry.path();
            break;
        }
    }

    REQUIRE(!vcxproj_path.empty());
    pugi::xml_document doc;
    doc.load_file(vcxproj_path.string().c_str());

    int include_count = 0;
    for (auto& ig : doc.child("Project").children("ItemGroup")) {
        for (auto& ci : ig.children("ClInclude")) {
            include_count++;
        }
    }
    CHECK(include_count >= 1);

    std::error_code ec;
    fs::remove_all(temp_dir, ec);
}

TEST_CASE("VcxprojGenerator creates solution file", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = TestSln
configurations = Debug
platforms = Win32

[project:App]
type = exe
)");

    REQUIRE(!gen.sln_path.empty());
    REQUIRE(fs::exists(gen.sln_path));

    std::string content = read_file(gen.sln_path);
    // Solution file (either .sln or .slnx) should contain the project name
    CHECK(content.find("App") != std::string::npos);
}

TEST_CASE("VcxprojGenerator sets PreprocessorDefinitions", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
defines = MY_DEFINE
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found_define = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto cl = idg.child("ClCompile");
        auto pd = cl.child("PreprocessorDefinitions");
        if (!pd.empty()) {
            std::string defs = pd.text().as_string();
            if (defs.find("MY_DEFINE") != std::string::npos) {
                found_define = true;
            }
        }
    }
    CHECK(found_define);
}

TEST_CASE("VcxprojGenerator handles static library type", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:Lib]
type = lib
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    std::string config_type;
    for (auto& pg : doc.child("Project").children("PropertyGroup")) {
        auto ct = pg.child("ConfigurationType");
        if (!ct.empty()) {
            config_type = ct.text().as_string();
            break;
        }
    }
    CHECK(config_type == "StaticLibrary");
}

// ============================================================================
// PCH in vcxproj output
// ============================================================================

TEST_CASE("VcxprojGenerator sets PrecompiledHeader to Use", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
pch = Use
pch_header = pch.h
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found_pch = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto cl = idg.child("ClCompile");
        auto pch_node = cl.child("PrecompiledHeader");
        if (!pch_node.empty()) {
            std::string mode = pch_node.text().as_string();
            if (mode == "Use") found_pch = true;
        }
    }
    CHECK(found_pch);
}

TEST_CASE("VcxprojGenerator sets PrecompiledHeaderFile", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
pch = Use
pch_header = pch.h
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found_header = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto cl = idg.child("ClCompile");
        auto pch_file = cl.child("PrecompiledHeaderFile");
        if (!pch_file.empty()) {
            std::string header = pch_file.text().as_string();
            if (header == "pch.h") found_header = true;
        }
    }
    CHECK(found_header);
}

// ============================================================================
// DLL type
// ============================================================================

TEST_CASE("VcxprojGenerator handles DynamicLibrary type", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:Dll]
type = dll
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    std::string config_type;
    for (auto& pg : doc.child("Project").children("PropertyGroup")) {
        auto ct = pg.child("ConfigurationType");
        if (!ct.empty()) {
            config_type = ct.text().as_string();
            break;
        }
    }
    CHECK(config_type == "DynamicLibrary");
}

// ============================================================================
// Driver (sys) type
// ============================================================================

TEST_CASE("VcxprojGenerator handles Driver type", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:MyDriver]
type = sys
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    std::string config_type;
    for (auto& pg : doc.child("Project").children("PropertyGroup")) {
        auto ct = pg.child("ConfigurationType");
        if (!ct.empty()) {
            config_type = ct.text().as_string();
            break;
        }
    }
    CHECK(config_type == "Driver");
}

TEST_CASE("VcxprojGenerator Driver type emits Link section", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:MyDriver]
type = sys
subsystem = Native
entry_point = DriverEntry
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found_link = false;
    bool found_subsystem = false;
    bool found_entry_point = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto link = idg.child("Link");
        if (!link.empty()) {
            found_link = true;
            auto sub = link.child("SubSystem");
            if (!sub.empty() && std::string(sub.text().as_string()) == "Native") {
                found_subsystem = true;
            }
            auto ep = link.child("EntryPointSymbol");
            if (!ep.empty() && std::string(ep.text().as_string()) == "DriverEntry") {
                found_entry_point = true;
            }
        }
    }
    CHECK(found_link);
    CHECK(found_subsystem);
    CHECK(found_entry_point);
}

// ============================================================================
// Multiple configurations and platforms
// ============================================================================

TEST_CASE("VcxprojGenerator handles Debug and Release configs", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug, Release
platforms = Win32

[project:App]
type = exe
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    int idg_count = 0;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        (void)idg;
        idg_count++;
    }
    CHECK(idg_count >= 2);
}

TEST_CASE("VcxprojGenerator handles Win32 and x64 platforms", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32, x64

[project:App]
type = exe
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    int idg_count = 0;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        (void)idg;
        idg_count++;
    }
    CHECK(idg_count >= 2);
}

TEST_CASE("VcxprojGenerator produces correct ProjectConfiguration items", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug, Release
platforms = Win32

[project:App]
type = exe
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    int pc_count = 0;
    for (auto& ig : doc.child("Project").children("ItemGroup")) {
        for (auto& pc : ig.children("ProjectConfiguration")) {
            (void)pc;
            pc_count++;
        }
    }
    CHECK(pc_count >= 2);
}

// ============================================================================
// Build events and output directories
// ============================================================================

TEST_CASE("VcxprojGenerator sets PostBuildEvent", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(
        "[solution]\n"
        "name = Test\n"
        "configurations = Debug\n"
        "platforms = Win32\n\n"
        "[project:App]\n"
        "type = exe\n"
        "postbuild = echo done\n"
    );

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found_postbuild = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto pbe = idg.child("PostBuildEvent");
        if (!pbe.empty()) {
            auto cmd = pbe.child("Command");
            if (!cmd.empty()) {
                std::string cmd_str = cmd.text().as_string();
                if (!cmd_str.empty()) found_postbuild = true;
            }
        }
    }
    CHECK(found_postbuild);
}

TEST_CASE("VcxprojGenerator sets target name and extension", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
target_name = myapp
target_ext = .com
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found_name = false;
    bool found_ext = false;
    for (auto& pg : doc.child("Project").children("PropertyGroup")) {
        auto tn = pg.child("TargetName");
        if (!tn.empty() && std::string(tn.text().as_string()) == "myapp") found_name = true;
        auto te = pg.child("TargetExt");
        if (!te.empty() && std::string(te.text().as_string()) == ".com") found_ext = true;
    }
    CHECK(found_name);
    CHECK(found_ext);
}

// ============================================================================
// Solution format
// ============================================================================

TEST_CASE("VcxprojGenerator solution file has configuration mappings", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = TestSln
configurations = Debug, Release
platforms = Win32

[project:App]
type = exe
)");

    REQUIRE(!gen.sln_path.empty());
    REQUIRE(fs::exists(gen.sln_path));

    std::string content = read_file(gen.sln_path);
    // Should contain Debug and Release configurations
    CHECK(content.find("Debug") != std::string::npos);
    CHECK(content.find("Release") != std::string::npos);
}

// ============================================================================
// Additional settings
// ============================================================================

TEST_CASE("VcxprojGenerator sets RuntimeLibrary", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found_runtime = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto cl = idg.child("ClCompile");
        auto rl = cl.child("RuntimeLibrary");
        if (!rl.empty()) {
            std::string rtl = rl.text().as_string();
            if (!rtl.empty()) found_runtime = true;
        }
    }
    CHECK(found_runtime);
}

TEST_CASE("VcxprojGenerator sets AdditionalIncludeDirectories", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
includes = src, include
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found_includes = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto cl = idg.child("ClCompile");
        auto aid = cl.child("AdditionalIncludeDirectories");
        if (!aid.empty()) {
            std::string dirs = aid.text().as_string();
            if (!dirs.empty()) found_includes = true;
        }
    }
    CHECK(found_includes);
}

TEST_CASE("VcxprojGenerator sets WarningLevel", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
warning_level = Level4
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found_wl = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto cl = idg.child("ClCompile");
        auto wl = cl.child("WarningLevel");
        if (!wl.empty()) {
            std::string level = wl.text().as_string();
            if (level == "Level4") found_wl = true;
        }
    }
    CHECK(found_wl);
}

TEST_CASE("VcxprojGenerator sets Optimization per config", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug, Release
platforms = Win32

[project:App]
type = exe
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found_disabled = false;
    bool found_maxspeed = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto cl = idg.child("ClCompile");
        auto opt = cl.child("Optimization");
        if (!opt.empty()) {
            std::string level = opt.text().as_string();
            if (level == "Disabled") found_disabled = true;
            if (level == "MaxSpeed") found_maxspeed = true;
        }
    }
    CHECK(found_disabled);
    CHECK(found_maxspeed);
}

TEST_CASE("VcxprojGenerator sets ExceptionHandling", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
exception_handling = Sync
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto cl = idg.child("ClCompile");
        auto eh = cl.child("ExceptionHandling");
        if (!eh.empty() && std::string(eh.text().as_string()) == "Sync") {
            found = true;
        }
    }
    CHECK(found);
}

// ============================================================================
// Per-file settings in vcxproj output
// ============================================================================

TEST_CASE("VcxprojGenerator sets per-file PCH Create", "[vcxproj_generator]") {
    auto temp_dir = fs::temp_directory_path() / "sighmake_test_vcxproj_perfile_pch";
    fs::create_directories(temp_dir);
    std::ofstream(temp_dir / "pch.cpp") << "#include \"pch.h\"";
    std::ofstream(temp_dir / "main.cpp") << "int main() { return 0; }";

    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
sources = pch.cpp, main.cpp
pch = Use
pch_header = pch.h
pch.cpp:pch = Create
pch.cpp:pch_header = pch.h
)", temp_dir.string());

    VcxprojGenerator generator;
    generator.generate(sol, temp_dir.string());

    fs::path vcxproj_path;
    // .vcxproj now lands in temp_dir/build/ by default; recurse so tests that
    // scan with a fresh iterator still find it without restructuring each case.
    for (auto& entry : fs::recursive_directory_iterator(temp_dir)) {
        if (entry.path().extension() == ".vcxproj") {
            vcxproj_path = entry.path();
            break;
        }
    }

    REQUIRE(!vcxproj_path.empty());
    pugi::xml_document doc;
    doc.load_file(vcxproj_path.string().c_str());

    bool found_create = false;
    for (auto& ig : doc.child("Project").children("ItemGroup")) {
        for (auto& ci : ig.children("ClCompile")) {
            std::string include_attr = ci.attribute("Include").as_string();
            if (include_attr.find("pch.cpp") != std::string::npos) {
                auto pch_node = ci.child("PrecompiledHeader");
                if (!pch_node.empty() && std::string(pch_node.text().as_string()) == "Create") {
                    found_create = true;
                }
            }
        }
    }
    CHECK(found_create);

    std::error_code ec;
    fs::remove_all(temp_dir, ec);
}

TEST_CASE("VcxprojGenerator sets per-file ExcludedFromBuild", "[vcxproj_generator]") {
    auto temp_dir = fs::temp_directory_path() / "sighmake_test_vcxproj_perfile_excl";
    fs::create_directories(temp_dir);
    std::ofstream(temp_dir / "main.cpp") << "int main() { return 0; }";
    std::ofstream(temp_dir / "unused.cpp") << "void unused() {}";

    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
sources = main.cpp, unused.cpp
unused.cpp:exclude = true
)", temp_dir.string());

    VcxprojGenerator generator;
    generator.generate(sol, temp_dir.string());

    fs::path vcxproj_path;
    // .vcxproj now lands in temp_dir/build/ by default; recurse so tests that
    // scan with a fresh iterator still find it without restructuring each case.
    for (auto& entry : fs::recursive_directory_iterator(temp_dir)) {
        if (entry.path().extension() == ".vcxproj") {
            vcxproj_path = entry.path();
            break;
        }
    }

    REQUIRE(!vcxproj_path.empty());
    pugi::xml_document doc;
    doc.load_file(vcxproj_path.string().c_str());

    bool found_excluded = false;
    for (auto& ig : doc.child("Project").children("ItemGroup")) {
        for (auto& ci : ig.children("ClCompile")) {
            std::string include_attr = ci.attribute("Include").as_string();
            if (include_attr.find("unused.cpp") != std::string::npos) {
                auto excl = ci.child("ExcludedFromBuild");
                if (!excl.empty()) {
                    found_excluded = true;
                }
            }
        }
    }
    CHECK(found_excluded);

    std::error_code ec;
    fs::remove_all(temp_dir, ec);
}

TEST_CASE("VcxprojGenerator sets per-file Optimization", "[vcxproj_generator]") {
    auto temp_dir = fs::temp_directory_path() / "sighmake_test_vcxproj_perfile_opt";
    fs::create_directories(temp_dir);
    std::ofstream(temp_dir / "main.cpp") << "int main() { return 0; }";
    std::ofstream(temp_dir / "slow.cpp") << "void slow() {}";

    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Release
platforms = Win32

[project:App]
type = exe
sources = main.cpp, slow.cpp
slow.cpp:optimization = Disabled
)", temp_dir.string());

    VcxprojGenerator generator;
    generator.generate(sol, temp_dir.string());

    fs::path vcxproj_path;
    // .vcxproj now lands in temp_dir/build/ by default; recurse so tests that
    // scan with a fresh iterator still find it without restructuring each case.
    for (auto& entry : fs::recursive_directory_iterator(temp_dir)) {
        if (entry.path().extension() == ".vcxproj") {
            vcxproj_path = entry.path();
            break;
        }
    }

    REQUIRE(!vcxproj_path.empty());
    pugi::xml_document doc;
    doc.load_file(vcxproj_path.string().c_str());

    bool found_opt = false;
    for (auto& ig : doc.child("Project").children("ItemGroup")) {
        for (auto& ci : ig.children("ClCompile")) {
            std::string include_attr = ci.attribute("Include").as_string();
            if (include_attr.find("slow.cpp") != std::string::npos) {
                auto opt_node = ci.child("Optimization");
                if (!opt_node.empty() && std::string(opt_node.text().as_string()) == "Disabled") {
                    found_opt = true;
                }
            }
        }
    }
    CHECK(found_opt);

    std::error_code ec;
    fs::remove_all(temp_dir, ec);
}

// ============================================================================
// File type handling in vcxproj output
// ============================================================================

TEST_CASE("VcxprojGenerator includes MASM files", "[vcxproj_generator]") {
    auto temp_dir = fs::temp_directory_path() / "sighmake_test_vcxproj_masm";
    fs::create_directories(temp_dir);
    std::ofstream(temp_dir / "main.cpp") << "int main() { return 0; }";
    std::ofstream(temp_dir / "code.asm") << "; assembly";

    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
sources = main.cpp
masm = code.asm
)", temp_dir.string());

    VcxprojGenerator generator;
    generator.generate(sol, temp_dir.string());

    fs::path vcxproj_path;
    // .vcxproj now lands in temp_dir/build/ by default; recurse so tests that
    // scan with a fresh iterator still find it without restructuring each case.
    for (auto& entry : fs::recursive_directory_iterator(temp_dir)) {
        if (entry.path().extension() == ".vcxproj") {
            vcxproj_path = entry.path();
            break;
        }
    }

    REQUIRE(!vcxproj_path.empty());
    pugi::xml_document doc;
    doc.load_file(vcxproj_path.string().c_str());

    bool found_masm = false;
    for (auto& ig : doc.child("Project").children("ItemGroup")) {
        for (auto& mi : ig.children("MASM")) {
            found_masm = true;
        }
    }
    CHECK(found_masm);

    std::error_code ec;
    fs::remove_all(temp_dir, ec);
}

TEST_CASE("VcxprojGenerator includes ResourceCompile files", "[vcxproj_generator]") {
    auto temp_dir = fs::temp_directory_path() / "sighmake_test_vcxproj_rc";
    fs::create_directories(temp_dir);
    std::ofstream(temp_dir / "main.cpp") << "int main() { return 0; }";
    std::ofstream(temp_dir / "app.rc") << "// resource file";

    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
sources = main.cpp
resources = app.rc
)", temp_dir.string());

    VcxprojGenerator generator;
    generator.generate(sol, temp_dir.string());

    fs::path vcxproj_path;
    // .vcxproj now lands in temp_dir/build/ by default; recurse so tests that
    // scan with a fresh iterator still find it without restructuring each case.
    for (auto& entry : fs::recursive_directory_iterator(temp_dir)) {
        if (entry.path().extension() == ".vcxproj") {
            vcxproj_path = entry.path();
            break;
        }
    }

    REQUIRE(!vcxproj_path.empty());
    pugi::xml_document doc;
    doc.load_file(vcxproj_path.string().c_str());

    bool found_rc = false;
    for (auto& ig : doc.child("Project").children("ItemGroup")) {
        for (auto& ri : ig.children("ResourceCompile")) {
            found_rc = true;
        }
    }
    CHECK(found_rc);

    std::error_code ec;
    fs::remove_all(temp_dir, ec);
}

// ============================================================================
// Linker settings in vcxproj output
// ============================================================================

TEST_CASE("VcxprojGenerator sets SubSystem in Link", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
subsystem = Windows
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto link = idg.child("Link");
        auto ss = link.child("SubSystem");
        if (!ss.empty() && std::string(ss.text().as_string()) == "Windows") {
            found = true;
        }
    }
    CHECK(found);
}

TEST_CASE("VcxprojGenerator sets AdditionalDependencies in Link", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
additional_dependencies = ws2_32.lib, user32.lib
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto link = idg.child("Link");
        auto ad = link.child("AdditionalDependencies");
        if (!ad.empty()) {
            std::string deps = ad.text().as_string();
            if (deps == "ws2_32.lib;user32.lib;%(AdditionalDependencies)") {
                found = true;
            }
        }
    }
    CHECK(found);
}

TEST_CASE("VcxprojGenerator sets AdditionalLibraryDirectories in Link", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
libdirs = lib/x86
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto link = idg.child("Link");
        auto ald = link.child("AdditionalLibraryDirectories");
        if (!ald.empty()) {
            std::string dirs = ald.text().as_string();
            if (!dirs.empty()) {
                found = true;
            }
        }
    }
    CHECK(found);
}

// ============================================================================
// Build events with messages in vcxproj output
// ============================================================================

TEST_CASE("VcxprojGenerator sets PreBuildEvent with message", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(
        "[solution]\n"
        "name = Test\n"
        "configurations = Debug\n"
        "platforms = Win32\n\n"
        "[project:App]\n"
        "type = exe\n\n"
        "[config:Debug|Win32]\n"
        "prebuild = echo pre\n"
        "prebuild_message = Running prebuild step\n"
    );

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    bool found_cmd = false;
    bool found_msg = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto pbe = idg.child("PreBuildEvent");
        if (!pbe.empty()) {
            auto cmd = pbe.child("Command");
            if (!cmd.empty() && !std::string(cmd.text().as_string()).empty()) {
                found_cmd = true;
            }
            auto msg = pbe.child("Message");
            if (!msg.empty() && !std::string(msg.text().as_string()).empty()) {
                found_msg = true;
            }
        }
    }
    CHECK(found_cmd);
    CHECK(found_msg);
}

TEST_CASE("VcxprojGenerator creates ProjectReference for dependencies", "[vcxproj_generator]") {
    auto temp_dir = fs::temp_directory_path() / "sighmake_test_vcxproj_projref";
    std::error_code ec;
    fs::remove_all(temp_dir, ec);
    fs::create_directories(temp_dir);

    BuildscriptParser parser;
    auto sol = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:LibA]
type = lib

[project:App]
type = exe
depends = LibA
)", temp_dir.string());

    VcxprojGenerator generator;
    generator.generate(sol, temp_dir.string());

    // Find App's vcxproj (not LibA's)
    fs::path app_vcxproj;
    for (auto& entry : fs::recursive_directory_iterator(temp_dir)) {
        if (entry.path().extension() == ".vcxproj") {
            std::string content;
            std::ifstream f(entry.path());
            content.assign((std::istreambuf_iterator<char>(f)),
                            std::istreambuf_iterator<char>());
            if (content.find("Application") != std::string::npos) {
                app_vcxproj = entry.path();
                break;
            }
        }
    }

    if (!app_vcxproj.empty()) {
        pugi::xml_document doc;
        doc.load_file(app_vcxproj.string().c_str());

        bool found_ref = false;
        bool found_build_only_ref = false;
        for (auto& ig : doc.child("Project").children("ItemGroup")) {
            for (auto& pr : ig.children("ProjectReference")) {
                found_ref = true;
                auto link_libs = pr.child("LinkLibraryDependencies");
                if (link_libs && std::string(link_libs.text().as_string()) == "false") {
                    found_build_only_ref = true;
                }
            }
        }
        CHECK(found_ref);
        CHECK(found_build_only_ref);
    }

    fs::remove_all(temp_dir, ec);
}

TEST_CASE("VcxprojGenerator resolves ProjectReference by target_name alias", "[vcxproj_generator]") {
    auto result = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = x64

[project:Tool_TextureTool]
type = dll
target_name = TextureTool
sources = texture.cpp

[project:Tool_Importer]
type = dll
sources = importer.cpp
target_link_libraries(TextureTool)
)");

    fs::path importer_vcxproj = result.temp_dir / "build" / "Tool_Importer_.vcxproj";
    REQUIRE(fs::exists(importer_vcxproj));

    pugi::xml_document doc;
    doc.load_file(importer_vcxproj.string().c_str());

    bool found_ref = false;
    for (auto& ig : doc.child("Project").children("ItemGroup")) {
        for (auto& pr : ig.children("ProjectReference")) {
            if (std::string(pr.attribute("Include").as_string()) == "Tool_TextureTool_.vcxproj") {
                found_ref = true;
            }
        }
    }
    CHECK(found_ref);
}

TEST_CASE("VcxprojGenerator emits IgnoreAllDefaultLibraries", "[vcxproj_generator]") {
    auto result = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug, Release
platforms = Win32

[project:MyDriver]
type = sys
sources = main.cpp
ignore_all_default_libraries = true
)");
    REQUIRE(!result.vcxproj_path.empty());
    pugi::xml_document doc;
    doc.load_file(result.vcxproj_path.string().c_str());

    bool found = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto link = idg.child("Link");
        if (link) {
            auto node = link.child("IgnoreAllDefaultLibraries");
            if (node) {
                CHECK(std::string(node.text().as_string()) == "true");
                found = true;
            }
        }
    }
    CHECK(found);
}

TEST_CASE("VcxprojGenerator emits ModuleDefinitionFile", "[vcxproj_generator]") {
    auto result = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug, Release
platforms = Win32

[project:MyDLL]
type = dll
sources = main.cpp
module_def = exports.def
)");
    REQUIRE(!result.vcxproj_path.empty());
    pugi::xml_document doc;
    doc.load_file(result.vcxproj_path.string().c_str());

    bool found = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto link = idg.child("Link");
        if (link) {
            auto node = link.child("ModuleDefinitionFile");
            if (node) {
                std::string val = node.text().as_string();
                CHECK(val.find("exports.def") != std::string::npos);
                found = true;
            }
        }
    }
    CHECK(found);
}

TEST_CASE("VcxprojGenerator emits MessageCompile items", "[vcxproj_generator]") {
    // Create a dummy .mc file
    auto temp_dir = fs::temp_directory_path() / "sighmake_test_mc";
    std::error_code ec;
    fs::remove_all(temp_dir, ec);
    fs::create_directories(temp_dir);
    std::ofstream(temp_dir / "main.cpp") << "int main() { return 0; }";
    std::ofstream(temp_dir / "errors.mc") << "; mc file";

    BuildscriptParser parser;
    auto solution = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:MyProj]
type = exe
sources = main.cpp
mc = errors.mc
mc_header_dir = $(IntDir)
)", temp_dir.string());

    VcxprojGenerator generator;
    generator.generate(solution, temp_dir.string());

    // Find vcxproj
    fs::path vcxproj_path;
    // .vcxproj now lands in temp_dir/build/ by default; recurse so tests that
    // scan with a fresh iterator still find it without restructuring each case.
    for (auto& entry : fs::recursive_directory_iterator(temp_dir)) {
        if (entry.path().extension() == ".vcxproj") {
            vcxproj_path = entry.path();
            break;
        }
    }
    REQUIRE(!vcxproj_path.empty());

    pugi::xml_document doc;
    doc.load_file(vcxproj_path.string().c_str());

    // Check for MessageCompile item
    bool found_mc = false;
    for (auto& ig : doc.child("Project").children("ItemGroup")) {
        for (auto& mc : ig.children("MessageCompile")) {
            found_mc = true;
        }
    }
    CHECK(found_mc);

    // Check for MessageCompile settings in ItemDefinitionGroup
    bool found_mc_settings = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto mc = idg.child("MessageCompile");
        if (mc) {
            found_mc_settings = true;
        }
    }
    CHECK(found_mc_settings);

    fs::remove_all(temp_dir, ec);
}

TEST_CASE("VcxprojGenerator emits Midl items", "[vcxproj_generator]") {
    auto temp_dir = fs::temp_directory_path() / "sighmake_test_idl";
    std::error_code ec;
    fs::remove_all(temp_dir, ec);
    fs::create_directories(temp_dir);
    std::ofstream(temp_dir / "main.cpp") << "int main() { return 0; }";
    std::ofstream(temp_dir / "iface.idl") << "// idl file";

    BuildscriptParser parser;
    auto solution = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:MyProj]
type = dll
sources = main.cpp
idl = iface.idl
midl_flags = -Oicf
)", temp_dir.string());

    VcxprojGenerator generator;
    generator.generate(solution, temp_dir.string());

    fs::path vcxproj_path;
    // .vcxproj now lands in temp_dir/build/ by default; recurse so tests that
    // scan with a fresh iterator still find it without restructuring each case.
    for (auto& entry : fs::recursive_directory_iterator(temp_dir)) {
        if (entry.path().extension() == ".vcxproj") {
            vcxproj_path = entry.path();
            break;
        }
    }
    REQUIRE(!vcxproj_path.empty());

    pugi::xml_document doc;
    doc.load_file(vcxproj_path.string().c_str());

    // Check for Midl item
    bool found_idl = false;
    for (auto& ig : doc.child("Project").children("ItemGroup")) {
        for (auto& midl : ig.children("Midl")) {
            found_idl = true;
        }
    }
    CHECK(found_idl);

    // Check for Midl settings in ItemDefinitionGroup
    bool found_midl_settings = false;
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        auto midl = idg.child("Midl");
        if (midl) {
            found_midl_settings = true;
        }
    }
    CHECK(found_midl_settings);

    fs::remove_all(temp_dir, ec);
}

TEST_CASE("VcxprojGenerator emits project file filters", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = FileFilterTest
configurations = Debug
platforms = Win32

[project:App]
type = exe
sources = main.cpp
folder("graphics") {
    sources = renderer.cpp
    headers = renderer.hpp
    folder("shaders") {
        resources = shader.rc
    }
}
)");

    REQUIRE(!gen.vcxproj_path.empty());
    fs::path filters_path = gen.vcxproj_path;
    filters_path += ".filters";
    REQUIRE(fs::exists(filters_path));

    pugi::xml_document doc;
    auto result = doc.load_file(filters_path.string().c_str());
    REQUIRE(result.status == pugi::status_ok);

    auto root = doc.child("Project");
    REQUIRE(root);

    bool found_graphics = false;
    bool found_shaders = false;
    bool renderer_filtered = false;
    bool header_filtered = false;
    bool resource_filtered = false;
    bool main_filtered = false;

    for (auto& ig : root.children("ItemGroup")) {
        for (auto& filter : ig.children("Filter")) {
            std::string include = filter.attribute("Include").as_string();
            if (include == "graphics") found_graphics = true;
            if (include == "graphics\\shaders") found_shaders = true;
        }
        for (auto& file : ig.children()) {
            std::string include = file.attribute("Include").as_string();
            std::string filename = fs::path(include).filename().string();
            std::string filter = file.child("Filter").text().as_string();
            if (filename == "renderer.cpp" && filter == "graphics") renderer_filtered = true;
            if (filename == "renderer.hpp" && filter == "graphics") header_filtered = true;
            if (filename == "shader.rc" && filter == "graphics\\shaders") resource_filtered = true;
            if (filename == "main.cpp" && !filter.empty()) main_filtered = true;
        }
    }

    CHECK(found_graphics);
    CHECK(found_shaders);
    CHECK(renderer_filtered);
    CHECK(header_filtered);
    CHECK(resource_filtered);
    CHECK_FALSE(main_filtered);
}

// ============================================================================
// Nested solution folders
// ============================================================================

TEST_CASE("SLN with nested solution folders has folder-to-folder nesting", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = NestedTest
configurations = Debug
platforms = Win32

folder("Engine") {
    folder("ThirdParty") {
        [project:ZLib]
        type = lib
    }
    [project:Core]
    type = lib
}
[project:App]
type = exe
)");

    // Check the .sln file was generated
    REQUIRE(!gen.sln_path.empty());
    REQUIRE(fs::exists(gen.sln_path));

    std::string sln_content = read_file(gen.sln_path);

    if (gen.sln_path.extension() == ".sln") {
        // Both folders should appear as solution folder project entries
        CHECK(sln_content.find("{2150E333-8FDC-42A3-9474-1A3956D46DE8}") != std::string::npos);

        // NestedProjects section should exist
        CHECK(sln_content.find("GlobalSection(NestedProjects)") != std::string::npos);

        // Find folder UUIDs from the solution data
        std::string engine_uuid, thirdparty_uuid;
        for (const auto& f : gen.solution.folders) {
            if (f.path == "Engine") engine_uuid = f.uuid;
            if (f.path == "Engine/ThirdParty") thirdparty_uuid = f.uuid;
        }
        REQUIRE(!engine_uuid.empty());
        REQUIRE(!thirdparty_uuid.empty());

        // Folder-to-folder nesting: ThirdParty -> Engine
        std::string folder_nesting = "{" + thirdparty_uuid + "} = {" + engine_uuid + "}";
        CHECK(sln_content.find(folder_nesting) != std::string::npos);

        // Project-to-folder nesting: ZLib -> ThirdParty
        std::string zlib_uuid;
        for (const auto& p : gen.solution.projects) {
            if (p.name == "ZLib") zlib_uuid = p.uuid;
        }
        REQUIRE(!zlib_uuid.empty());
        std::string proj_nesting = "{" + zlib_uuid + "} = {" + thirdparty_uuid + "}";
        CHECK(sln_content.find(proj_nesting) != std::string::npos);
    }
}

TEST_CASE("SLNX with nested solution folders has XML hierarchy", "[vcxproj_generator]") {
    // Construct solution directly to test .slnx generation
    Solution solution;
    solution.name = "NestedSlnxTest";
    solution.uuid = "00000000-0000-0000-0000-000000000000";
    solution.configurations = {"Debug"};
    solution.platforms = {"Win32"};

    Project zlib;
    zlib.name = "ZLib";
    zlib.uuid = "11111111-1111-1111-1111-111111111111";
    zlib.solution_folder = "Engine/ThirdParty";
    solution.projects.push_back(zlib);

    Project core;
    core.name = "Core";
    core.uuid = "22222222-2222-2222-2222-222222222222";
    core.solution_folder = "Engine";
    solution.projects.push_back(core);

    SolutionFolder engine_folder;
    engine_folder.name = "Engine";
    engine_folder.path = "Engine";
    engine_folder.parent = "";
    engine_folder.uuid = "AAAAAAAA-AAAA-AAAA-AAAA-AAAAAAAAAAAA";
    solution.folders.push_back(engine_folder);

    SolutionFolder tp_folder;
    tp_folder.name = "ThirdParty";
    tp_folder.path = "Engine/ThirdParty";
    tp_folder.parent = "Engine";
    tp_folder.uuid = "BBBBBBBB-BBBB-BBBB-BBBB-BBBBBBBBBBBB";
    solution.folders.push_back(tp_folder);

    // Generate .slnx
    fs::path temp_dir = fs::temp_directory_path() / "sighmake_test_slnx_nested";
    std::error_code ec;
    fs::remove_all(temp_dir, ec);
    fs::create_directories(temp_dir);

    fs::path slnx_path = temp_dir / "NestedSlnxTest.slnx";
    VcxprojGenerator generator;
    bool ok = generator.generate_slnx(solution, slnx_path.string());
    REQUIRE(ok);

    pugi::xml_document doc;
    auto result = doc.load_file(slnx_path.string().c_str());
    REQUIRE(result.status == pugi::status_ok);

    auto root = doc.child("Solution");
    REQUIRE(root);

    // .slnx format: ALL folders are direct children of <Solution> with full path names
    auto engine_node = root.find_child_by_attribute("Folder", "Name", "/Engine/");
    REQUIRE(engine_node);

    // ThirdParty folder uses full path "/Engine/ThirdParty/" and is a direct child of Solution
    auto tp_node = root.find_child_by_attribute("Folder", "Name", "/Engine/ThirdParty/");
    REQUIRE(tp_node);

    // ThirdParty should NOT be nested inside Engine as a child XML element
    auto tp_nested = engine_node.find_child_by_attribute("Folder", "Name", "/Engine/ThirdParty/");
    CHECK_FALSE(tp_nested);

    // ZLib project should be under the ThirdParty folder node
    bool zlib_found = false;
    for (auto child = tp_node.first_child(); child; child = child.next_sibling()) {
        if (std::string(child.name()) == "Project") {
            zlib_found = true;
        }
    }
    CHECK(zlib_found);

    // Core project should be under Engine folder node
    bool core_found = false;
    for (auto child = engine_node.first_child(); child; child = child.next_sibling()) {
        if (std::string(child.name()) == "Project") {
            core_found = true;
        }
    }
    CHECK(core_found);

    fs::remove_all(temp_dir, ec);
}

// Helper: find OutDir/IntDir for a given "Config|Platform" condition.
static std::string find_prop_group_value(const pugi::xml_document& doc,
                                         const std::string& element,
                                         const std::string& config_platform) {
    std::string want = "'$(Configuration)|$(Platform)'=='" + config_platform + "'";
    for (auto& pg : doc.child("Project").children("PropertyGroup")) {
        for (auto node : pg.children(element.c_str())) {
            if (std::string(node.attribute("Condition").as_string()) == want) {
                return node.text().as_string();
            }
        }
    }
    return {};
}

static std::string find_item_definition_value(const pugi::xml_document& doc,
                                              const std::string& tool,
                                              const std::string& element,
                                              const std::string& config_platform) {
    std::string want = "'$(Configuration)|$(Platform)'=='" + config_platform + "'";
    for (auto& idg : doc.child("Project").children("ItemDefinitionGroup")) {
        if (std::string(idg.attribute("Condition").as_string()) != want) {
            continue;
        }
        auto tool_node = idg.child(tool.c_str());
        if (!tool_node) {
            continue;
        }
        auto value_node = tool_node.child(element.c_str());
        if (value_node) {
            return value_node.text().as_string();
        }
    }
    return {};
}

TEST_CASE("VcxprojGenerator emits default OutDir/IntDir when unset", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug, Release
platforms = x64

[project:App]
type = exe
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    // Paths are relative to the .vcxproj's own directory (now the build/
    // subdirectory), so MSBuild resolves them to build/bin/... and build/obj/...
    CHECK(find_prop_group_value(doc, "OutDir", "Debug|x64")   == "bin\\x64\\Debug\\");
    CHECK(find_prop_group_value(doc, "OutDir", "Release|x64") == "bin\\x64\\Release\\");
    CHECK(find_prop_group_value(doc, "IntDir", "Debug|x64")   == "obj\\x64\\Debug\\App\\");
    CHECK(find_prop_group_value(doc, "IntDir", "Release|x64") == "obj\\x64\\Release\\App\\");
}

TEST_CASE("VcxprojGenerator lets explicit outdir override default", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = x64

[project:App]
type = exe
outdir[Debug|x64] = custom_out
intdir[Debug|x64] = custom_int
)");

    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    std::string out = find_prop_group_value(doc, "OutDir", "Debug|x64");
    std::string intd = find_prop_group_value(doc, "IntDir", "Debug|x64");
    CHECK(out.find("custom_out") != std::string::npos);
    CHECK(intd.find("custom_int") != std::string::npos);
    // Must not fall back to the default bin\...\Debug\ / obj\...\Debug\<Project>\ layout.
    CHECK(out != "bin\\x64\\Debug\\");
    CHECK(intd != "obj\\x64\\Debug\\App\\");
}

TEST_CASE("VcxprojGenerator passes $() MSBuild variables through unchanged", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = x64

[project:App]
type = exe
outdir[Debug|x64] = $(SolutionDir)out\$(Configuration)\
intdir[Debug|x64] = $(SolutionDir)obj\$(Configuration)\
includes[Debug|x64] = $(SolutionDir), $(ProjectDir)inc
libdirs[Debug|x64] = $(OutDir), $(SolutionDir)deps\lib
)");

    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    CHECK(find_prop_group_value(doc, "OutDir", "Debug|x64") == "$(SolutionDir)out\\$(Configuration)\\");
    CHECK(find_prop_group_value(doc, "IntDir", "Debug|x64") == "$(SolutionDir)obj\\$(Configuration)\\");
    CHECK(find_item_definition_value(doc, "ClCompile", "AdditionalIncludeDirectories", "Debug|x64") ==
          "$(SolutionDir);$(ProjectDir)inc");
    CHECK(find_item_definition_value(doc, "Link", "AdditionalLibraryDirectories", "Debug|x64") ==
          "$(OutDir);$(SolutionDir)deps\\lib");
}

TEST_CASE("VcxprojGenerator does not add contradictory default debug defines", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug, Release
platforms = x64

[project:App]
type = exe
defines[Debug|x64] = NDEBUG, NEPS_DEBUG
defines[Release|x64] = _DEBUG, CUSTOM_DEBUG
)");

    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    CHECK(find_item_definition_value(doc, "ClCompile", "PreprocessorDefinitions", "Debug|x64") ==
          "NDEBUG;NEPS_DEBUG");
    CHECK(find_item_definition_value(doc, "ClCompile", "PreprocessorDefinitions", "Release|x64") ==
          "_DEBUG;CUSTOM_DEBUG");
}

TEST_CASE("VcxprojGenerator applies Unicode charset defines to ClCompile", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32

[project:App]
type = exe
charset = Unicode
defines[Debug|Win32] = NDEBUG, WIN32
)");

    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    CHECK(find_item_definition_value(doc, "ClCompile", "PreprocessorDefinitions", "Debug|Win32") ==
          "NDEBUG;WIN32;_UNICODE;UNICODE");
}

TEST_CASE("VcxprojGenerator emits defaults for multiple platforms distinctly", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = Win32, x64

[project:App]
type = exe
)");

    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    CHECK(find_prop_group_value(doc, "OutDir", "Debug|Win32") == "bin\\Win32\\Debug\\");
    CHECK(find_prop_group_value(doc, "OutDir", "Debug|x64")   == "bin\\x64\\Debug\\");
    CHECK(find_prop_group_value(doc, "IntDir", "Debug|Win32") == "obj\\Win32\\Debug\\App\\");
    CHECK(find_prop_group_value(doc, "IntDir", "Debug|x64")   == "obj\\x64\\Debug\\App\\");
}

TEST_CASE("VcxprojGenerator writes files into build/ by default", "[vcxproj_generator]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = x64

[project:App]
type = exe
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    CHECK(gen.vcxproj_path.parent_path().filename() == "build");
    REQUIRE(fs::exists(gen.sln_path));
    CHECK(gen.sln_path.parent_path().filename() == "build");
    // Nothing should have been written at the temp_dir root itself.
    CHECK_FALSE(fs::exists(gen.temp_dir / "App_.vcxproj"));
    CHECK_FALSE(fs::exists(gen.temp_dir / "App.vcxproj"));
}

TEST_CASE("VcxprojGenerator honors set_build_dir override", "[vcxproj_generator]") {
    fs::path temp_dir = fs::temp_directory_path() / "sighmake_test_vcxproj_B";
    std::error_code ec;
    fs::remove_all(temp_dir, ec);
    fs::create_directories(temp_dir);

    BuildscriptParser parser;
    auto solution = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = x64

[project:App]
type = exe
)", temp_dir.string());

    VcxprojGenerator generator;
    generator.set_build_dir("out/ide");
    REQUIRE(generator.generate(solution, temp_dir.string()));

    CHECK(fs::exists(temp_dir / "out" / "ide" / "App_.vcxproj"));
    CHECK_FALSE(fs::exists(temp_dir / "build" / "App_.vcxproj"));
    CHECK_FALSE(fs::exists(temp_dir / "App_.vcxproj"));

    fs::remove_all(temp_dir, ec);
}

TEST_CASE("VcxprojGenerator empty build_dir writes directly into output_dir", "[vcxproj_generator]") {
    fs::path temp_dir = fs::temp_directory_path() / "sighmake_test_vcxproj_noB";
    std::error_code ec;
    fs::remove_all(temp_dir, ec);
    fs::create_directories(temp_dir);

    BuildscriptParser parser;
    auto solution = parser.parse_string(R"(
[solution]
name = Test
configurations = Debug
platforms = x64

[project:App]
type = exe
)", temp_dir.string());

    VcxprojGenerator generator;
    generator.set_build_dir("");
    REQUIRE(generator.generate(solution, temp_dir.string()));

    CHECK(fs::exists(temp_dir / "App_.vcxproj"));
    CHECK_FALSE(fs::exists(temp_dir / "build" / "App_.vcxproj"));

    fs::remove_all(temp_dir, ec);
}

TEST_CASE("VcxprojGenerator re-roots explicit relative outdir from buildscript", "[vcxproj_generator]") {
    // When a buildscript sets a relative outdir, it is interpreted relative to
    // the buildscript file. Since the .vcxproj now lives one level deeper
    // (in build/), the emitted OutDir should include a ..\ prefix.
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = x64

[project:App]
type = exe
outdir[Debug|x64] = bin/Debug
intdir[Debug|x64] = obj/Debug
)");

    pugi::xml_document doc;
    doc.load_file(gen.vcxproj_path.string().c_str());

    std::string out = find_prop_group_value(doc, "OutDir", "Debug|x64");
    std::string intd = find_prop_group_value(doc, "IntDir", "Debug|x64");
    // Expect the path to climb out of build/ and point back at bin/Debug.
    CHECK(out == "..\\bin\\Debug\\");
    CHECK(intd == "..\\obj\\Debug\\");
}

// ============================================================================
// Android platform skipping
// ============================================================================

TEST_CASE("VcxprojGenerator skips Android configurations", "[vcxproj_generator][android]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Debug
platforms = x64, Android

[project:App]
type = exe
sources = main.cpp
)");
    REQUIRE(!gen.vcxproj_path.empty());
    std::string vcxproj = read_file(gen.vcxproj_path);
    CHECK(vcxproj.find("Debug|x64") != std::string::npos);
    CHECK(vcxproj.find("Android") == std::string::npos);

    if (!gen.sln_path.empty()) {
        std::string sln = read_file(gen.sln_path);
        CHECK(sln.find("Android") == std::string::npos);
    }

    auto cache = BuildCache::read(gen.temp_dir.string());
    REQUIRE(cache);
    CHECK(cache->platforms == std::vector<std::string>{"x64"});
}

TEST_CASE("VcxprojGenerator emits target receipt metadata and build hook", "[vcxproj_generator][receipt]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Release
platforms = x64

[project:RuntimeBase]
type = interface
runtime_dependencies = Codec|thirdparty/codec.dll|Codec.dll|true

[project:App]
type = exe
target_link_libraries(PRIVATE RuntimeBase)
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    const fs::path generated = gen.vcxproj_path.parent_path();
    REQUIRE(fs::exists(generated / "Write-SighmakeTargetReceipt.ps1"));
    const std::string receipt_script = read_file(generated / "Write-SighmakeTargetReceipt.ps1");
    CHECK(receipt_script.find("Get-FileHash") == std::string::npos);
    CHECK(receipt_script.find("[IO.File]::OpenRead($Path)") != std::string::npos);
    CHECK(receipt_script.find("[uint64]$stream.Length") != std::string::npos);
    CHECK(receipt_script.find("$hash.ComputeHash($stream)") != std::string::npos);
    CHECK(receipt_script.find(".ToLowerInvariant()") != std::string::npos);
    CHECK(receipt_script.find("$stream.Dispose()") != std::string::npos);
    CHECK(receipt_script.find("$hash.Dispose()") != std::string::npos);
    CHECK(receipt_script.find("[string]::CompareOrdinal") != std::string::npos);
    CHECK(receipt_script.find("| Sort-Object") == std::string::npos);
    REQUIRE(fs::exists(generated / "App.runtime-dependencies.txt"));
    const std::string metadata = read_file(generated / "App.runtime-dependencies.txt");
    CHECK(metadata.find("Codec|") != std::string::npos);
    CHECK(metadata.find("|Codec.dll|1") != std::string::npos);

    pugi::xml_document doc;
    REQUIRE(doc.load_file(gen.vcxproj_path.string().c_str()));
    const auto target = doc.child("Project").find_child_by_attribute(
        "Target", "Name", "SighmakeWriteTargetReceipt");
    REQUIRE(target);
    CHECK(std::string(target.attribute("AfterTargets").value()) == "Build");
    const auto exec = target.child("Exec");
    REQUIRE(exec);
    CHECK(std::string(exec.attribute("Command").value()).find(
        "$(TargetName).targetreceipt.json") != std::string::npos);
}

TEST_CASE("Native executables stage their runtime dependencies beside themselves", "[vcxproj_generator][runtime-stage]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Release
platforms = x64

[project:RuntimeBase]
type = interface
runtime_dependencies = Codec|thirdparty/codec.dll|Codec.dll|true, Extras|thirdparty/extras.dll|Extras.dll|false

[project:App]
type = exe
target_link_libraries(PRIVATE RuntimeBase)
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    pugi::xml_document doc;
    REQUIRE(doc.load_file(gen.vcxproj_path.string().c_str()));
    const auto target = doc.child("Project").find_child_by_attribute(
        "Target", "Name", "SighmakeStageRuntimeDependencies");
    REQUIRE(target);
    CHECK(std::string(target.attribute("AfterTargets").value()) == "Build");
    CHECK(std::string(target.attribute("Condition").value()).find("'$(ConfigurationType)'=='Application'") != std::string::npos);

    // The required dependency is copied, and a missing file stops the build with a message naming it.
    const auto required_copy = target.find_child_by_attribute("Copy", "DestinationFiles", "$(OutDir)Codec.dll");
    REQUIRE(required_copy);
    // The item path is written relative to the project in the host's spelling (backslashes on Windows, as every other item path of a
    // vcxproj; MSBuild reads either), so the component names are compared with one separator.
    std::string codec_source = required_copy.attribute("SourceFiles").value();
    std::replace(codec_source.begin(), codec_source.end(), '\\', '/');
    CHECK(codec_source.find("thirdparty/codec.dll") != std::string::npos);
    CHECK(std::string(required_copy.attribute("SkipUnchangedFiles").value()) == "true");
    CHECK(std::string(required_copy.attribute("Condition").value()).empty());
    bool required_error = false;
    for (const auto& error : target.children("Error")) {
        if (std::string(error.attribute("Text").value()).find("Required runtime dependency is missing") != std::string::npos &&
            std::string(error.attribute("Condition").value()).find("!Exists(") != std::string::npos)
            required_error = true;
    }
    CHECK(required_error);

    // The optional dependency is staged only when it exists: no error for it, and its copy has an Exists condition.
    const auto optional_copy = target.find_child_by_attribute("Copy", "DestinationFiles", "$(OutDir)Extras.dll");
    REQUIRE(optional_copy);
    CHECK(std::string(optional_copy.attribute("Condition").value()).find("Exists(") != std::string::npos);
    for (const auto& error : target.children("Error")) {
        CHECK(std::string(error.attribute("Text").value()).find("Extras.dll") == std::string::npos);
    }
}

TEST_CASE("C# runtime content uses SDK build and publish copying", "[csharp][runtime-content]") {
    GeneratedProject gen;
    gen.temp_dir = fs::temp_directory_path() / ("sighmake_content_" + generate_uuid());
    fs::create_directories(gen.temp_dir / "build");
    BuildscriptParser parser;
    auto solution = parser.parse_string(R"(
[solution]
name = Content
configurations = Debug, Release
platforms = x64
[project:Host]
language = C#
type = exe
target_framework = net10.0
sources = Program.cs
runtime_dependencies = Replay|data/replay.json|fixtures/replay.json|true
runtime_dependencies = Optional|data/optional.json|optional.json|false
)", gen.temp_dir.string());
    REQUIRE(solution.projects.size() == 1);
    auto& project = solution.projects[0];
    VcxprojGenerator generator;
    const auto output = gen.temp_dir / "build/Host.csproj";
    REQUIRE(generator.generate_csproj(project, solution, output.string()));
    pugi::xml_document doc;
    REQUIRE(doc.load_file(output.string().c_str()));
    CHECK(doc.select_nodes("/Project/ItemGroup/Content").size() == 2);
    CHECK(doc.select_nodes("/Project/ItemGroup/_SighmakeRequiredRuntimeDependency").size() == 1);
    auto content = doc.select_node("/Project/ItemGroup/Content[TargetPath='fixtures/replay.json']").node();
    REQUIRE(content);
    CHECK(std::string(content.child_value("Link")) == "fixtures/replay.json");
    CHECK(std::string(content.child_value("CopyToOutputDirectory")) == "PreserveNewest");
    CHECK(std::string(content.child_value("CopyToPublishDirectory")) == "PreserveNewest");
    CHECK(std::string(content.attribute("Include").value()).find("..") == 0);
    CHECK_FALSE(content.attribute("Condition"));
    CHECK(std::string(doc.select_node("/Project/ItemGroup/Content[TargetPath='optional.json']").node().attribute("Condition").value()).find("Exists('") == 0);
    auto target = doc.select_node("/Project/Target[@Name='ValidateSighmakeRuntimeDependencies']").node();
    REQUIRE(target);
    CHECK(std::string(target.attribute("BeforeTargets").value()).find("ComputeFilesToPublish") != std::string::npos);
    CHECK(std::string(target.child("Error").attribute("Condition").value()).find("Identity") != std::string::npos);
    SECTION("unsafe stage paths reject") {
        for (const char* stage : {"../escape.json", "/absolute.json", "C:/absolute.json",
                                  "dir/../escape.json", "$(Configuration)/data.json", "data;other.json", "dir/"}) {
            project.runtime_dependencies[0].stage_path = stage;
            CHECK_FALSE(generator.generate_csproj(project, solution, output.string()));
        }
    }
    SECTION("case insensitive output collisions reject") {
        project.runtime_dependencies[1].stage_path = "Fixtures/Replay.json";
        CHECK_FALSE(generator.generate_csproj(project, solution, output.string()));
    }
    SECTION("equivalent separator output collisions reject") {
        project.runtime_dependencies[1].stage_path = "fixtures//replay.json";
        CHECK_FALSE(generator.generate_csproj(project, solution, output.string()));
    }
    SECTION("literal special source names are MSBuild escaped") {
        project.runtime_dependencies[0].source = (gen.temp_dir / "data/a'b;100%.json").string();
        REQUIRE(generator.generate_csproj(project, solution, output.string()));
        REQUIRE(doc.load_file(output.string().c_str()));
        auto escaped = doc.select_node("/Project/ItemGroup/Content").node();
        CHECK(std::string(escaped.attribute("Include").value()).find("a%27b%3B100%25.json") != std::string::npos);
    }
    SECTION("relative buildscript roots preserve runtime property source ownership") {
        auto relative = parser.parse_string("[project:Host]\nlanguage = C#\ntype = exe\ntarget_framework = net10.0\nsources = Program.cs\nruntime_dependencies = Generated|data/$(Configuration)/owner.dll|owner.dll|true\n", "relative-root");
        REQUIRE(relative.projects.size() == 1);
        REQUIRE(relative.projects[0].runtime_dependencies.size() == 1);
        CHECK(fs::path(relative.projects[0].runtime_dependencies[0].source).is_absolute());
        CHECK(relative.projects[0].runtime_dependencies[0].source.find("$(Configuration)") != std::string::npos);
    }
    SECTION("configuration expressions remain evaluable") {
        project.runtime_dependencies[0].source = (gen.temp_dir / "data/$(Configuration)/replay.json").string();
        REQUIRE(generator.generate_csproj(project, solution, output.string()));
        CHECK(read_file(output).find("$(Configuration)/replay.json") != std::string::npos);
    }
}

TEST_CASE("VcxprojGenerator emits /FS for shared-PDB debug info", "[vcxproj_generator][pdb]") {
    auto gen = generate_from_buildscript(
        "[solution]\nname = Fs\nconfigurations = Debug, Release\nplatforms = x64\n"
        "[project:Lib]\ntype = staticlib\n");
    pugi::xml_document doc;
    REQUIRE(doc.load_file(gen.vcxproj_path.string().c_str()));
    size_t checked = 0;
    for (auto group : doc.child("Project").children("ItemDefinitionGroup")) {
        const auto cl = group.child("ClCompile");
        const std::string dif = cl.child("DebugInformationFormat").text().get();
        if (dif == "ProgramDatabase" || dif == "EditAndContinue") {
            CHECK(std::string(cl.child("AdditionalOptions").text().get()).find("/FS") != std::string::npos);
            ++checked;
        }
    }
    CHECK(checked >= 1);
}

TEST_CASE("VcxprojGenerator does not duplicate user /FS", "[vcxproj_generator][pdb]") {
    auto gen = generate_from_buildscript(
        "[solution]\nname = Fs2\nconfigurations = Release\nplatforms = x64\n"
        "[project:Lib]\ntype = staticlib\ncflags = /FS /W3\n");
    pugi::xml_document doc;
    REQUIRE(doc.load_file(gen.vcxproj_path.string().c_str()));
    const std::string opts = doc.select_node("//ClCompile/AdditionalOptions").node().text().get();
    size_t count = 0;
    for (size_t p = opts.find("/FS"); p != std::string::npos; p = opts.find("/FS", p + 1)) ++count;
    CHECK(count == 1);
    CHECK(opts.find("/W3") != std::string::npos);
}

TEST_CASE("Solution and project files list a dependency reached through several declarations once",
          "[vcxproj_generator][dependencies]") {
    // App links Runtime through target_link_libraries and also lists it as a build-order
    // dependency twice (once unconditionally, once in a platform block). MSBuild rejects a .slnx
    // that repeats a BuildDependency, so every generated file must name Runtime exactly once.
    auto gen = generate_from_buildscript(R"(
[solution]
name = DupDeps
configurations = Debug, Release
platforms = x64

[project:Runtime]
type = lib
sources = runtime.cpp

[project:Other]
type = lib
sources = other.cpp

[project:App]
type = exe
sources = main.cpp
target_link_libraries(PRIVATE Runtime)
dependencies = Runtime
if(Windows)
{
    dependencies = Runtime, Other
}
)");
    auto count = [](const std::string& text, const std::string& needle) {
        size_t n = 0;
        for (size_t p = text.find(needle); p != std::string::npos; p = text.find(needle, p + 1)) ++n;
        return n;
    };
    const Project* app = nullptr;
    const Project* runtime = nullptr;
    for (const auto& p : gen.solution.projects) {
        if (p.name == "App") app = &p;
        if (p.name == "Runtime") runtime = &p;
    }
    REQUIRE(app != nullptr);
    REQUIRE(runtime != nullptr);

    VcxprojGenerator generator;
    REQUIRE(generator.generate_slnx(gen.solution, (gen.temp_dir / "DupDeps.slnx").string()));
    REQUIRE(generator.generate_sln(gen.solution, (gen.temp_dir / "DupDeps.sln").string()));
    REQUIRE(generator.generate_vcxproj(*app, gen.solution, (gen.temp_dir / "build/App_dup.vcxproj").string()));

    const std::string slnx = read_file(gen.temp_dir / "DupDeps.slnx");
    CHECK(count(slnx, "<BuildDependency Project=\"Runtime_.vcxproj\"") == 1);
    CHECK(count(slnx, "<BuildDependency Project=\"Other_.vcxproj\"") == 1);
    // First-seen order is kept.
    CHECK(slnx.find("Runtime_.vcxproj\"") < slnx.find("<BuildDependency Project=\"Other_.vcxproj\""));
    pugi::xml_document slnx_doc;
    REQUIRE(slnx_doc.load_string(slnx.c_str()));

    const std::string sln = read_file(gen.temp_dir / "DupDeps.sln");
    const std::string runtime_dep = "{" + runtime->uuid + "} = {" + runtime->uuid + "}";
    CHECK(count(sln, runtime_dep) == 1);

    pugi::xml_document vcx;
    REQUIRE(vcx.load_file((gen.temp_dir / "build/App_dup.vcxproj").string().c_str()));
    size_t runtime_refs = 0;
    for (auto node : vcx.select_nodes("//ProjectReference")) {
        const std::string include = node.node().attribute("Include").value();
        if (include == "Runtime_.vcxproj") {
            ++runtime_refs;
            // The link from target_link_libraries survives the merge with build-order entries.
            CHECK(std::string(node.node().child_value("LinkLibraryDependencies")) != "false");
        }
    }
    CHECK(runtime_refs == 1);
}

TEST_CASE("Target receipt metadata carries optional dependency Profiles", "[vcxproj_generator][receipt]") {
    auto gen = generate_from_buildscript(R"(
[solution]
name = Test
configurations = Release
platforms = x64

[project:App]
type = exe
runtime_dependencies = Plain|thirdparty/plain.dll|plain.dll|true
runtime_dependencies = Loader|thirdparty/loader.dll|loader.dll||DedicatedServer
)");

    REQUIRE(fs::exists(gen.vcxproj_path));
    const fs::path generated = gen.vcxproj_path.parent_path();
    const std::string metadata = read_file(generated / "App.runtime-dependencies.txt");
    // A dependency without Profiles keeps the 4-field record (existing receipts stay byte-identical); one with Profiles gets a 5th field.
    CHECK(metadata.find("|plain.dll|1\n") != std::string::npos);
    CHECK(metadata.find("|loader.dll|1|DedicatedServer\n") != std::string::npos);
    const std::string script = read_file(generated / "Write-SighmakeTargetReceipt.ps1");
    CHECK(script.find("$parts.Count -ne 4 -and $parts.Count -ne 5") != std::string::npos);
    CHECK(script.find("$entry['Profiles']") != std::string::npos);
    CHECK(script.find("$parts[4].Split(',')") != std::string::npos);
}

TEST_CASE("C# platform_target overrides the derived PlatformTarget", "[csharp]") {
    GeneratedProject gen;
    gen.temp_dir = fs::temp_directory_path() / ("sighmake_csharp_target_" + generate_uuid());
    fs::create_directories(gen.temp_dir / "build");
    BuildscriptParser parser;
    auto solution = parser.parse_string(R"(
[solution]
name = Targets
configurations = Debug, Release
platforms = x64
[project:Derived]
language = C#
type = dll
target_framework = net10.0
sources = Derived.cs
[project:Neutral]
language = C#
type = dll
target_framework = net10.0
platform_target = anycpu
sources = Neutral.cs
[project:Arm]
language = C#
type = dll
target_framework = net10.0
platform_target = ARM64
sources = Arm.cs
[project:Bogus]
language = C#
type = dll
target_framework = net10.0
platform_target = sparc
sources = Bogus.cs
)", gen.temp_dir.string());
    REQUIRE(solution.projects.size() == 4);
    CHECK(solution.projects[0].platform_target.empty());
    CHECK(solution.projects[1].platform_target == "AnyCPU");
    CHECK(solution.projects[2].platform_target == "ARM64");
    CHECK(solution.projects[3].platform_target.empty());

    VcxprojGenerator generator;
    auto target_of = [&](size_t index) {
        auto path = gen.temp_dir / "build" / (solution.projects[index].name + ".csproj");
        REQUIRE(generator.generate_csproj(solution.projects[index], solution, path.string()));
        pugi::xml_document doc;
        REQUIRE(doc.load_file(path.string().c_str()));
        auto nodes = doc.select_nodes("/Project/PropertyGroup/PlatformTarget");
        REQUIRE(nodes.size() == 2);  // Debug|x64 and Release|x64
        std::string first = nodes[0].node().child_value();
        CHECK(first == std::string(nodes[1].node().child_value()));
        return first;
    };
    CHECK(target_of(0) == "x64");     // unchanged default: the platform name
    CHECK(target_of(1) == "AnyCPU");  // override, case-insensitive
    CHECK(target_of(2) == "ARM64");
    CHECK(target_of(3) == "x64");     // invalid value is ignored

    BuildscriptWriter writer;
    REQUIRE(writer.write_buildscript(solution.projects[1], (gen.temp_dir / "Neutral.buildscript").string()));
    auto roundtrip = parser.parse((gen.temp_dir / "Neutral.buildscript").string());
    REQUIRE(roundtrip.projects.size() == 1);
    CHECK(roundtrip.projects[0].platform_target == "AnyCPU");
}

// Issue #9: with a `-B` folder that holds `..` segments (neither build/ nor the script folder), every item
// path must resolve, from the generated project's folder, to the file the buildscript names. Items under the
// buildscript folder (literal or glob) used to come out short by the `..` levels, because the build root was
// not normalized before lexically_relative(): `.../proj/../out/gen` and `.../proj/x.cpp` share `.../proj`.
namespace {
fs::path write_file_for_b_test(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
    return path;
}

// Every Include / AdditionalIncludeDirectories entry, resolved from the project's folder, must exist.
void check_project_items_resolve(const fs::path& project_path, size_t expected_items) {
    INFO("project: " << project_path.string());
    pugi::xml_document doc;
    REQUIRE(doc.load_file(project_path.string().c_str()));
    const fs::path dir = project_path.parent_path();
    size_t items = 0;
    for (const char* name : {"ClCompile", "ClInclude", "ResourceCompile", "None", "Compile", "Content",
                             "EmbeddedResource"}) {
        for (auto node : doc.select_nodes((std::string("//ItemGroup/") + name + "[@Include]").c_str())) {
            std::string include = node.node().attribute("Include").as_string();
            std::replace(include.begin(), include.end(), '\\', '/');
            INFO(name << " Include=" << include);
            CHECK(fs::path(include).is_relative());
            CHECK(fs::exists(dir / include));
            ++items;
        }
    }
    CHECK(items == expected_items);
    for (auto node : doc.select_nodes("//AdditionalIncludeDirectories")) {
        std::string value = node.node().text().as_string();
        std::replace(value.begin(), value.end(), '\\', '/');
        std::stringstream parts(value);
        std::string part;
        while (std::getline(parts, part, ';')) {
            if (part.empty() || part.find("%(") != std::string::npos || part.find("$(") != std::string::npos) continue;
            INFO("include dir " << part);
            CHECK(fs::is_directory(fs::path(part).is_absolute() ? fs::path(part) : dir / part));
        }
    }
}
}  // namespace

TEST_CASE("VcxprojGenerator -B with .. rebases literal and glob items alike (issue #9)", "[vcxproj_generator]") {
    // canonical(): CI temp dirs can be 8.3 short names (RUNNER~1). Start from the long spelling so the
    // "8.3 short-name cwd" case below is the only one that exercises the short spelling, on any host.
    const fs::path root = fs::canonical(fs::temp_directory_path()) / "sighmake_test_vcxproj_B_dotdot";
    std::error_code ec;
    fs::remove_all(root, ec);
    const fs::path script_dir = root / "tools" / "proj";
    write_file_for_b_test(script_dir / "lit.cpp", "int lit() { return 1; }\n");
    write_file_for_b_test(script_dir / "sub" / "glob.cpp", "int glob() { return 2; }\n");
    write_file_for_b_test(script_dir / "lit.h", "#pragma once\n");
    write_file_for_b_test(script_dir / "app.rc", "\n");
    write_file_for_b_test(script_dir / "notes.txt", "notes\n");
    fs::create_directories(script_dir / "inc");
    write_file_for_b_test(script_dir / "Program.cs", "class P { static void Main() {} }\n");
    write_file_for_b_test(script_dir / "cs" / "Extra.cs", "class E {}\n");
    write_file_for_b_test(root / "shared" / "Shared.cs", "class S {}\n");
    write_file_for_b_test(root / "shared" / "shared.cpp", "int shared_fn() { return 3; }\n");

    const std::string buildscript = R"(
[solution]
name = BTest
configurations = Debug, Release
platforms = x64

[project:Native]
type = lib
sources = lit.cpp, sub/*.cpp, ../../shared/*.cpp, app.rc, notes.txt
headers = lit.h
includes = inc, sub, ../../shared

[project:Managed]
language = C#
type = exe
target_framework = net8.0
sources = Program.cs, cs/*.cs, ../../shared/*.cs
)";

    const fs::path original_cwd = fs::current_path();
    struct RestoreCwd {
        fs::path path;
        ~RestoreCwd() { std::error_code e; fs::current_path(path, e); }
    } restore{original_cwd};

    // Absolute output dir (the build root keeps `..` lexically on every host) and the CLI's relative
    // spelling `cd <script dir> && sighmake ... -B ../../out/gen` (POSIX fs::absolute keeps the `..`).
    // On Windows also from the 8.3 spelling of the script dir (C:\Users\RUNNER~1\... on CI runners):
    // the parser stores long canonical item paths, the build root keeps the short spelling.
    std::vector<std::pair<std::string, fs::path>> spellings = {{"absolute", fs::path()},
                                                               {"relative CLI", script_dir}};
#ifdef _WIN32
    {
        std::wstring short_dir(32768, L'\0');
        const DWORD length = GetShortPathNameW(script_dir.wstring().c_str(), short_dir.data(),
                                               static_cast<DWORD>(short_dir.size()));
        short_dir.resize(length > 0 && length < short_dir.size() ? length : 0);
        if (!short_dir.empty() && fs::path(short_dir) != script_dir) {
            spellings.push_back({"8.3 short-name cwd", fs::path(short_dir)});
        } else {
            WARN("8.3 short names are not available on this volume; short-name spelling not exercised");
        }
    }
#endif
    for (const auto& [spelling, working_dir] : spellings) {
        INFO("spelling: " << spelling << " " << working_dir.string());
        fs::remove_all(root / "out", ec);
        BuildscriptParser parser;
        std::string output_dir = script_dir.string();
        if (!working_dir.empty()) {
            fs::current_path(working_dir);
            output_dir = ".";
        }
        auto solution = parser.parse_string(buildscript, output_dir);
        VcxprojGenerator generator;
        generator.set_build_dir("../../out/gen");
        REQUIRE(generator.generate(solution, output_dir));
        fs::current_path(original_cwd);

        const fs::path gen = root / "out" / "gen";
        REQUIRE(fs::exists(gen / "Native_.vcxproj"));
        REQUIRE(fs::exists(gen / "Managed_.csproj"));
        CHECK_FALSE(fs::exists(script_dir / "build"));
        // Native: lit.cpp, sub/glob.cpp, shared.cpp, app.rc, notes.txt, lit.h. Managed: three .cs files.
        check_project_items_resolve(gen / "Native_.vcxproj", 6);
        check_project_items_resolve(gen / "Managed_.csproj", 3);

        pugi::xml_document doc;
        REQUIRE(doc.load_file((gen / "Managed_.csproj").string().c_str()));
        CHECK(doc.select_node("//Compile[@Include='..\\..\\tools\\proj\\Program.cs']"));
        CHECK(doc.select_node("//Compile[@Include='..\\..\\tools\\proj\\cs\\Extra.cs']"));
        CHECK(doc.select_node("//Compile[@Include='..\\..\\shared\\Shared.cs']"));
        pugi::xml_document native;
        REQUIRE(native.load_file((gen / "Native_.vcxproj").string().c_str()));
        CHECK(native.select_node("//ClCompile[@Include='..\\..\\tools\\proj\\lit.cpp']"));
        CHECK(native.select_node("//ClCompile[@Include='..\\..\\tools\\proj\\sub\\glob.cpp']"));
        CHECK(native.select_node("//ClInclude[@Include='..\\..\\tools\\proj\\lit.h']"));
    }

    fs::remove_all(root, ec);
}
