#include "pch.h"
#include "catch_amalgamated.hpp"
#include "parsers/buildscript_parser.hpp"
#include "generators/vcxproj_generator.hpp"
#include "pugixml.hpp"

using namespace vcxproj;
namespace fs = std::filesystem;

// Issue #936: sighmake must read buildscripts and write generated files whose paths exceed
// MAX_PATH (260) on Windows without the LongPathsEnabled policy. fsio::io() turns long paths into
// the extended-length form; fsio::logical() strips it again.

namespace {

void write_long_path_file(const fs::path& path, const std::string& content) {
    std::error_code ec;
    fsio::create_directories(path.parent_path(), ec);
    REQUIRE(fsio::is_directory(path.parent_path()));
    std::ofstream out(fsio::io(path), std::ios::binary | std::ios::trunc);
    REQUIRE(out);
    out << content;
    REQUIRE(static_cast<bool>(out));
}

std::string read_long_path_file(const fs::path& path) {
    std::ifstream in(fsio::io(path), std::ios::binary);
    REQUIRE(in);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// Appends numbered segments to `base` while the result stays at or below `max_length` characters.
fs::path deepen(fs::path base, std::size_t max_length) {
    for (int i = 0;; ++i) {
        const fs::path next = base / ("deep_directory_segment_" + std::to_string(i));
        if (next.native().size() > max_length) return base;
        base = next;
    }
}

// Generated file of `dir` with the given extension (".vcxproj", ".csproj", ".sln" / ".slnx").
fs::path find_generated(const fs::path& dir, const std::string& extension) {
    std::error_code ec;
    for (fs::directory_iterator it(fsio::io(dir), ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path path = fsio::logical(it->path());
        if (path.extension() == extension) return path;
    }
    return {};
}

std::string long_probe_buildscript(const std::string& native_name, const std::string& managed_name) {
    return "[solution]\n"
           "name = LongProbe\n"
           "configurations = Debug, Release\n"
           "platforms = x64\n"
           "\n"
           "[project:" + native_name + "]\n"
           "type = lib\n"
           "sources = src/*.cpp\n"
           "\n"
           "[project:" + managed_name + "]\n"
           "language = C#\n"
           "type = exe\n"
           "target_framework = net8.0\n"
           "sources = Program.cs\n";
}

void check_generated_outputs(const fs::path& build_dir, const std::string& source_name) {
    const fs::path vcxproj_path = find_generated(build_dir, ".vcxproj");
    const fs::path csproj_path = find_generated(build_dir, ".csproj");
    fs::path sln_path = find_generated(build_dir, ".slnx");
    if (sln_path.empty()) sln_path = find_generated(build_dir, ".sln");
    REQUIRE_FALSE(vcxproj_path.empty());
    REQUIRE_FALSE(csproj_path.empty());
    REQUIRE_FALSE(sln_path.empty());
    REQUIRE(fsio::exists(vcxproj_path));
    fs::path filters_path = vcxproj_path;
    filters_path += ".filters";
    REQUIRE(fsio::exists(filters_path));
    REQUIRE(fsio::exists(csproj_path));
    REQUIRE(fsio::exists(sln_path));
    CHECK(vcxproj_path.native().size() >= 260);

    pugi::xml_document doc;
    REQUIRE(doc.load_file(fsio::io(vcxproj_path).c_str()));
    std::size_t items = 0;
    for (auto node : doc.select_nodes("//ClCompile[@Include]")) {
        const std::string include = node.node().attribute("Include").as_string();
        INFO("ClCompile " << include);
        CHECK_FALSE(fs::path(include).is_absolute());
        ++items;
    }
    CHECK(items == 1);
    const std::string expected = "..\\src\\" + source_name;
    CHECK(doc.select_node(("//ClCompile[@Include='" + expected + "']").c_str()));

    for (const auto& file : {vcxproj_path, csproj_path, sln_path}) {
        INFO("generated file " << file.string());
        const std::string text = read_long_path_file(file);
        CHECK(text.find("\\\\?\\") == std::string::npos);
    }
}

}  // namespace

TEST_CASE("fsio::io adds the extended-length prefix only to long paths", "[long_paths]") {
    const fs::path base = fs::canonical(fs::temp_directory_path());
#ifdef _WIN32
    SECTION("short absolute path is unchanged") {
        const fs::path p = base / "short.txt";
        CHECK(fsio::io(p).native() == p.native());
        CHECK(fsio::logical(p).native() == p.native());
    }
    SECTION("long absolute path gets the prefix and round-trips") {
        fs::path p = base;
        while (p.native().size() < 300) p /= "a_long_directory_name_segment";
        p /= "file.txt";
        const fs::path prefixed = fsio::io(p);
        CHECK(prefixed.native().rfind(L"\\\\?\\", 0) == 0);
        CHECK(fsio::logical(prefixed).native() == p.lexically_normal().native());
        CHECK(fsio::io(prefixed).native() == prefixed.native());
    }
    SECTION("long path with '/' and '..' is normalized") {
        fs::path p = base;
        while (p.native().size() < 300) p /= "a_long_directory_name_segment";
        const fs::path messy = fs::path(p.native() + L"/x/../file.txt");
        const std::wstring prefixed = fsio::io(messy).native();
        CHECK(prefixed.rfind(L"\\\\?\\", 0) == 0);
        CHECK(prefixed.find(L'/') == std::wstring::npos);
        CHECK(prefixed.find(L"..") == std::wstring::npos);
        CHECK(fsio::logical(fs::path(prefixed)).native() == (p / "file.txt").native());
    }
    SECTION("relative path whose absolute form is long gets the prefix") {
        fs::path rel;
        while (rel.native().size() < 300) rel /= "a_long_relative_segment_name";
        const fs::path prefixed = fsio::io(rel);
        CHECK(prefixed.native().rfind(L"\\\\?\\", 0) == 0);
        CHECK(fsio::logical(prefixed).native() == fs::absolute(rel).lexically_normal().native());
    }
    SECTION("long UNC path uses the UNC form") {
        fs::path p(L"\\\\server\\share");
        while (p.native().size() < 300) p /= "a_long_directory_name_segment";
        const fs::path prefixed = fsio::io(p);
        CHECK(prefixed.native().rfind(L"\\\\?\\UNC\\server\\share\\", 0) == 0);
        CHECK(fsio::logical(prefixed).native() == p.native());
    }
#else
    fs::path p = base;
    while (p.native().size() < 300) p /= "a_long_directory_name_segment";
    CHECK(fsio::io(p) == p);
    CHECK(fsio::io(base / "short.txt") == base / "short.txt");
    CHECK(fsio::logical(p) == p);
#endif
}

TEST_CASE("fsio::io_tree prefixes every fully qualified path without '..' and leaves the others alone", "[long_paths]") {
    const fs::path base = fs::canonical(fs::temp_directory_path());
#ifdef _WIN32
    SECTION("a short absolute path gets the prefix, where io() keeps it") {
        const fs::path p = base / "short_tree";
        CHECK(fsio::io(p).native() == p.native());
        CHECK(fsio::io_tree(p).native().rfind(L"\\\\?\\", 0) == 0);
        CHECK(fsio::logical(fsio::io_tree(p)).native() == p.lexically_normal().native());
    }
    SECTION("a path with '..' stays unprefixed (the OS resolves it)") {
        const fs::path p = base / "a" / ".." / "b";
        CHECK(fsio::io_tree(p).native() == p.native());
    }
    SECTION("a drive-relative path stays as it is") {
        const wchar_t cwd_drive = fs::current_path().native()[0];
        const wchar_t other = (cwd_drive == L'Z' || cwd_drive == L'z') ? L'Y' : L'Z';
        const fs::path p(std::wstring(1, other) + L":foo");
        CHECK(fsio::io_tree(p).native() == p.native());
    }
#else
    const fs::path p = base / "short_tree";
    CHECK(fsio::io_tree(p) == p);
#endif
}

TEST_CASE("Buildscript under a directory deeper than MAX_PATH parses and generates (issue #936)",
          "[long_paths][vcxproj_generator]") {
    const fs::path root = fs::canonical(fs::temp_directory_path()) / "sighmake_test_long_paths";
    std::error_code ec;
    fsio::remove_all(root, ec);

    // D itself is longer than MAX_PATH: every file below it needs the extended-length form.
    const fs::path deep_dir = deepen(root / "deep", 320);
    REQUIRE(deep_dir.native().size() >= 290);
    fsio::create_directories(deep_dir, ec);
    REQUIRE(fsio::is_directory(deep_dir));

    const std::string source_name = "long_probe_source.cpp";
    write_long_path_file(deep_dir / "src" / source_name, "int long_probe() { return 1; }\n");
    write_long_path_file(deep_dir / "Program.cs", "class P { static void Main() {} }\n");
    const fs::path buildscript_path = deep_dir / "LongProbe.buildscript";
    write_long_path_file(buildscript_path, long_probe_buildscript("LongProbeNative", "LongProbeManaged"));
    REQUIRE(fsio::exists(buildscript_path));
    REQUIRE(fsio::is_regular_file(buildscript_path));

    BuildscriptParser parser;
    Solution solution = parser.parse(buildscript_path.string());
    REQUIRE(solution.projects.size() == 2);

    VcxprojGenerator generator;
    REQUIRE(generator.generate(solution, deep_dir.string()));
    check_generated_outputs(deep_dir / "build", source_name);

    fsio::remove_all(root, ec);
    INFO("remove_all(" << root.string() << "): " << ec.message());
    CHECK(!ec);
    CHECK_FALSE(fsio::exists(root));
}

TEST_CASE("Relative buildscript in a working directory whose files exceed MAX_PATH (issue #936)",
          "[long_paths][vcxproj_generator]") {
    const fs::path root = fs::canonical(fs::temp_directory_path()) / "sighmake_test_long_paths";
    std::error_code ec;
    fsio::remove_all(root, ec);

    // The working directory itself stays below 248 characters (the limit for a current directory),
    // the file names below it push every file past MAX_PATH, as FerriteCLI's probe folder does.
    const fs::path cwd_dir = deepen(root / "cwd", 230);
    REQUIRE(cwd_dir.native().size() < 248);
    fsio::create_directories(cwd_dir, ec);
    REQUIRE(fsio::is_directory(cwd_dir));

    const std::string padding(64, 'x');
    const std::string buildscript_name = "ManagedProbe_" + padding + ".buildscript";
    const std::string source_name = "probe_source_" + padding + ".cpp";
    const std::string native_name = "ProbeNative_" + padding;
    write_long_path_file(cwd_dir / "src" / source_name, "int probe() { return 1; }\n");
    write_long_path_file(cwd_dir / "Program.cs", "class P { static void Main() {} }\n");
    write_long_path_file(cwd_dir / buildscript_name, long_probe_buildscript(native_name, "ProbeManaged"));
    REQUIRE((cwd_dir / buildscript_name).native().size() >= 260);

    const fs::path original_cwd = fs::current_path();
    struct RestoreCwd {
        fs::path path;
        ~RestoreCwd() { std::error_code e; fs::current_path(path, e); }
    } restore{original_cwd};

    std::error_code cwd_ec;
    fs::current_path(cwd_dir, cwd_ec);
    if (cwd_ec) {
        WARN("Cannot use " << cwd_dir.string() << " as the working directory (" << cwd_ec.message()
             << "); relative CLI case not exercised");
        fsio::remove_all(root, ec);
        return;
    }

    // The CLI's checks and calls, with the relative file name.
    REQUIRE(fsio::exists(buildscript_name));
    REQUIRE_FALSE(fsio::is_directory(buildscript_name));
    BuildscriptParser parser;
    Solution solution = parser.parse(buildscript_name);
    REQUIRE(solution.projects.size() == 2);
    VcxprojGenerator generator;
    REQUIRE(generator.generate(solution, "."));
    fs::current_path(original_cwd);

    check_generated_outputs(cwd_dir / "build", source_name);

    fsio::remove_all(root, ec);
    INFO("remove_all(" << root.string() << "): " << ec.message());
    CHECK(!ec);
    CHECK_FALSE(fsio::exists(root));
}
