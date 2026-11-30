#pragma once

#include "string_utils.hpp"
#include "file_types.hpp"
#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace vcxproj {

// Result from package finding operations
struct PackageFindResult {
    bool found = false;
    std::string include_dirs;      // Semicolon-separated list
    std::string libraries;         // Semicolon-separated list
    std::string library_dirs;      // Semicolon-separated list (default/x86)
    std::string library_dirs_x64;  // x64 library path (optional, for DX9/DX10)
    std::string version;           // Package version if detectable
    std::string error_message;     // Error message if not found
};

// Constant for "all configurations"
constexpr const char* ALL_CONFIGS = "*";

// File types in Visual Studio projects
enum class FileType {
    CSharpCompile,  // .cs files
    CSharpXaml,     // .xaml files (WPF Page / ApplicationDefinition)
    CSharpResource, // .resx files (EmbeddedResource) and C# content assets
    ClCompile,      // .cpp files
    ClInclude,      // .h, .hpp files
    CustomBuild,    // Files with custom build rules
    MASM,           // .asm, .masm files
    MessageCompile, // .mc files (Message Compiler)
    Midl,           // .idl files (MIDL compiler)
    NASM,           // .nasm files (or .asm via nasm key)
    None,           // Other files
    ObjCxx,         // .mm, .m files (Objective-C/C++)
    ResourceCompile // .rc files
};

// Precompiled header settings
struct PrecompiledHeader {
    std::string mode;    // "Use", "Create", "NotUsing"
    std::string header;  // Header file name
    std::string output;  // Output file path
};

// File-specific settings
struct FileSettings {
    std::map<std::string, std::vector<std::string>> additional_includes;  // Per-config
    std::map<std::string, std::vector<std::string>> preprocessor_defines; // Per-config
    std::map<std::string, std::vector<std::string>> additional_options;   // Per-config
    std::map<std::string, PrecompiledHeader> pch;                         // Per-config
    std::map<std::string, bool> excluded;                                 // Per-config
    std::map<std::string, std::string> object_file;                       // Per-config
    std::map<std::string, std::string> compile_as;                        // Per-config
    std::map<std::string, std::string> optimization;                       // Per-config
};

// Source file entry
struct SourceFile {
    std::string path;
    FileType type = FileType::ClCompile;
    std::string filter;  // Visual Studio file filter path (empty = project root)
    FileSettings settings;

    // Custom build tool settings
    std::map<std::string, std::string> custom_command;  // Per-config
    std::map<std::string, std::string> custom_message;  // Per-config
    std::map<std::string, std::string> custom_outputs;  // Per-config
    std::map<std::string, std::string> custom_inputs;   // Per-config
    // Platforms the file belongs to, from a platform-conditional block (`if(Android) { sources = ... }`)
    // or an `[android]` tag. Empty means every platform. A `!` prefix excludes a platform.
    std::vector<std::string> platforms;
};

// Library file reference
struct LibraryFile {
    std::string path;
    std::map<std::string, bool> excluded;  // Per-config
};

// Compiler settings
struct ClCompileSettings {
    std::string optimization;                           // "Disabled", "MaxSpeed", "MinSpace", "Full"
    std::string inline_function_expansion;              // "Default", "Disabled", "OnlyExplicitInline", "AnySuitable"
    std::optional<bool> intrinsic_functions;
    std::string favor_size_or_speed;                    // "Neither", "Speed", "Size"
    std::vector<std::string> additional_include_directories;
    std::vector<std::string> preprocessor_definitions;
    std::vector<std::string> forced_include_files;          // ForcedIncludeFiles
    bool string_pooling = false;
    bool minimal_rebuild = false;
    std::string exception_handling;                     // "false", "Sync", "Async"
    std::string basic_runtime_checks;                   // "Default", "StackFrameRuntimeCheck", "UninitVariables", "EnableFastChecks"
    std::string runtime_library;                        // "MultiThreaded", "MultiThreadedDebug", etc.
    bool buffer_security_check = true;
    std::optional<bool> function_level_linking;
    std::string enhanced_instruction_set;               // "NotSet", "StreamingSIMDExtensions2", "AdvancedVectorExtensions2"
    std::string floating_point_model;                   // "Precise", "Fast", "Strict"
    bool force_conformance_in_for_loop_scope = true;
    bool runtime_type_info = true;
    std::optional<bool> support_just_my_code;           // Unset preserves MSBuild defaults
    PrecompiledHeader pch;
    std::string assembler_listing_location;
    std::string object_file_name;
    std::string program_database_file_name;
    bool generate_xml_documentation_files = false;
    bool browse_information = false;
    std::string browse_information_file;
    std::string warning_level;                          // "Level0" to "Level4"
    std::string debug_information_format;               // "EditAndContinue", "ProgramDatabase", etc.
    std::string compile_as;                             // "Default", "CompileAsC", "CompileAsCpp"
    std::vector<std::string> disable_specific_warnings;
    bool multi_processor_compilation = false;
    std::string error_reporting;                        // "None", "Prompt", "Queue", "Send"
    std::string additional_options;
    std::string objcxx_flags;                           // Additional flags for Objective-C++ (.mm) files
    std::string language_standard;                      // "stdcpp14", "stdcpp17", "stdcpp20"
    bool treat_wchar_t_as_built_in_type = true;        // TreatWChar_tAsBuiltInType
    std::string assembler_output;                       // "NoListing", "AssemblyCode", "All", etc.
    bool expand_attributed_source = false;              // ExpandAttributedSource
    bool openmp_support = false;                        // OpenMPSupport
    bool treat_warning_as_error = false;                // TreatWarningAsError
    // Use UTF-8 for source and execution character sets (/utf-8). Unset inherits the [solution]
    // `utf8` default (off when that is unset too); an explicit false opts a project out of it.
    std::optional<bool> utf8_source;
};

// Linker settings
struct LinkSettings {
    std::string show_progress;                          // "NotSet", "LinkVerbose", "LinkVerboseLib"
    std::string output_file;                            // Custom output file path
    bool suppress_startup_banner = false;
    std::vector<std::string> additional_dependencies;
    std::vector<std::string> additional_library_directories;
    std::vector<std::string> ignore_specific_default_libraries;
    bool ignore_all_default_libraries = false;
    bool generate_debug_info = false;
    std::string program_database_file;                  // Custom .pdb file path
    std::string sub_system;                             // "Console", "Windows"
    std::optional<bool> optimize_references;
    std::optional<bool> enable_comdat_folding;
    std::string base_address;                           // DLL base address
    std::string module_definition_file;                 // .def file for DLL exports
    std::string target_machine;                         // "MachineX86", "MachineX64"
    std::string error_reporting;                        // "PromptImmediately", "QueueForNextLogin", "SendErrorReport", "NoErrorReport"
    bool image_has_safe_exception_handlers = false;
    std::string additional_options;
    std::string entry_point_symbol;                     // Entry point for executables (e.g., "mainCRTStartup")
    std::string version;                                // Version number (e.g., "1.1")
    bool generate_map_file = false;                     // Generate .map file
    std::string map_file_name;                          // Custom .map file path
    bool fixed_base_address = false;                    // FixedBaseAddress
    std::optional<bool> randomized_base_address;        // RandomizedBaseAddress (/DYNAMICBASE)
    bool large_address_aware = false;                   // LargeAddressAware
    // Makefile generator: strip linked executables and shared libraries, and compile without -g
    // (stripping would discard it). Unset means true for the "Release" configuration only.
    std::optional<bool> strip;
    std::string debug_symbols;                          // Makefile generator: embedded | separate | none (lower case; empty = unset, `strip` decides)
};

// Librarian settings (for static library projects)
struct LibrarianSettings {
    std::string output_file;                            // Custom output .lib file path
    bool suppress_startup_banner = false;
    bool use_unicode_response_files = false;
    std::string additional_options;
    std::vector<std::string> additional_dependencies;   // Additional libs to embed (e.g., Rpcrt4.lib)
};

// Build event
struct BuildEvent {
    std::string command;
    std::string message;
    bool use_in_build = true;
};

// One runtime file required beside a linked target after build. Source paths are resolved at
// generation time from the buildscript which declares them; stage_path is always the portable
// package-relative identity written to the target receipt.
struct RuntimeDependency {
    std::string name;
    std::string source;
    std::string stage_path;
    bool required = true;
    // Optional 5th field of runtime_dependencies: the package profiles this file is staged for (for example
    // "Client", "DedicatedServer"). Empty = every profile. sighmake only records the names in the target
    // receipt ("Profiles"); the packaging tool decides what a profile means.
    std::vector<std::string> profiles;
};

// Resource compiler settings
struct ResourceCompileSettings {
    std::vector<std::string> preprocessor_definitions;
    std::string culture;                                // "1033" for US English, etc.
    std::vector<std::string> additional_include_directories;
};

// NASM assembler settings
struct NasmSettings {
    std::string path;                               // Custom path to nasm executable
    std::string format;                             // "bin", "elf64", "elf32", "win32", "win64", "macho64", etc.
    std::string additional_options;                  // Additional NASM flags (e.g., "-w+all")
    std::vector<std::string> include_directories;    // NASM include search paths
    std::vector<std::string> preprocessor_definitions; // NASM defines (-D)
};

// Message Compiler settings
struct MessageCompileSettings {
    std::string header_file_path;                    // -h: header output directory
    std::string rc_file_path;                        // -r: rc output directory
    std::string additional_options;                   // Additional mc.exe flags
};

// MIDL compiler settings
struct MidlSettings {
    std::string output_directory;                    // /out: output directory
    std::string header_file_name;                    // /h: output header file
    std::string type_library_name;                   // /tlb: output type library
    std::string dlldata_file_name;                   // /dlldata: output dlldata file
    std::string interface_identifier_file_name;      // /iid: output IID file
    std::string proxy_file_name;                     // /proxy: output proxy file
    std::vector<std::string> preprocessor_definitions;
    std::string additional_options;
    std::string default_char_type;                   // "Signed", "Unsigned"
    std::string target_environment;                  // "Win32", "Win64"
};

// Manifest tool settings
struct ManifestSettings {
    bool suppress_startup_banner = false;
    std::string additional_manifest_files;              // Additional manifest files to merge
};

// XML Documentation settings
struct XdcmakeSettings {
    bool suppress_startup_banner = false;
};

// Browse Information Maintenance Utility settings
struct BscmakeSettings {
    bool suppress_startup_banner = false;
    std::string output_file;
};

// Project configuration (e.g., Debug|Win32, Release|x64)
struct Configuration {
    std::string config_type;                            // "Application", "StaticLibrary", "DynamicLibrary"
    std::string platform_toolset;                       // "v143", "v142", etc.
    std::string windows_target_platform_version;        // "10.0", "10.0.19041.0", etc.
    std::string character_set;                          // "MultiByte", "Unicode"
    bool use_debug_libraries = false;
    bool whole_program_optimization = false;
    std::string use_of_mfc;                             // "false", "Static", "Dynamic"
    std::string use_of_atl;                             // "false", "Static", "Dynamic"
    std::string out_dir;                                // Output directory
    std::string int_dir;                                // Intermediate directory
    std::string target_name;                            // Target file name (without extension)
    std::string target_ext;                             // Target extension (.exe, .dll, .lib)
    bool link_incremental = false;
    std::string executable_path;                        // Additional executable search paths
    bool generate_manifest = true;
    bool ignore_import_library = false;                 // IgnoreImportLibrary for DLLs
    std::string import_library;                         // Custom import library path

    ClCompileSettings cl_compile;
    LinkSettings link;
    LibrarianSettings lib;
    ResourceCompileSettings resource_compile;
    NasmSettings nasm;
    MessageCompileSettings mc;
    MidlSettings midl;

    BuildEvent pre_build_event;
    BuildEvent pre_link_event;
    BuildEvent post_build_event;

    ManifestSettings manifest;
    XdcmakeSettings xdcmake;
    BscmakeSettings bscmake;

    // Template inheritance
    std::string template_name;  // Name of template this config inherits from (e.g., "Release")
    bool is_template = false;   // Whether this is used as a template by other configs

    // Bool settings (see the parser's table) that a [config:...] section, selector or template
    // assigned explicitly, so an explicit false is not mistaken for "unset" when defaults merge.
    std::set<std::string> explicit_bools;

    // Settings of target-architecture blocks (if(x86_64) { ... }, if(arm64) { ... }) for the
    // Makefile outputs, keyed by canonical architecture (see canonical_target_arch). The target
    // architecture of a Makefile is only known when make runs (the compiler's target, or ANDROID_ABI),
    // so these are written under make conditionals. Visual Studio outputs route the same blocks to
    // the matching platform cells instead.
    struct ArchScopedSettings {
        std::string cflags;                 // Appended to the C and C++ flags
        std::string ldflags;                // Appended to the link flags
        std::vector<std::string> defines;   // Appended as -D flags
        bool empty() const { return cflags.empty() && ldflags.empty() && defines.empty(); }
    };
    std::map<std::string, ArchScopedSettings> arch_settings;
};

// Canonical target-architecture name of an architecture condition or alias (x86_64, x86, arm64,
// arm), or "" when `name` is not an architecture. amd64 -> x86_64; i386..i686 -> x86;
// aarch64 -> arm64; armv7 -> arm. Case-insensitive. (`x64` stays the Windows platform filter.)
inline std::string canonical_target_arch(const std::string& name) {
    std::string n;
    for (char c : name) n += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (n == "x86_64" || n == "amd64") return "x86_64";
    if (n == "x86" || n == "i386" || n == "i486" || n == "i586" || n == "i686") return "x86";
    if (n == "arm64" || n == "aarch64") return "arm64";
    if (n == "arm" || n == "armv7") return "arm";
    return "";
}

// Visual Studio platform of a canonical architecture (x86_64 -> x64, x86 -> Win32, arm64 -> ARM64,
// arm -> ARM).
inline std::string visual_studio_platform_for_arch(const std::string& arch) {
    if (arch == "x86_64") return "x64";
    if (arch == "x86") return "Win32";
    if (arch == "arm64") return "ARM64";
    if (arch == "arm") return "ARM";
    return "";
}

// GCC/Clang flags equivalent to an MSVC `simd` (EnableEnhancedInstructionSet) value, for an x86
// target of the given canonical architecture ("x86_64" or "x86"); "" for other architectures and
// for values without an equivalent. The sets follow what MSVC's /arch: lets the compiler use,
// except FMA: MSVC does not contract a*b+c into FMA under /fp:precise (the default), while GCC
// contracts by default (-ffp-contract=fast) once FMA is enabled, so -mfma would change floating
// point results between the Windows and the GCC/Clang builds. Projects that want FMA add -mfma to
// cflags. *known is set to false for a value sighmake does not recognise.
inline std::string gnu_simd_flags(const std::string& value, const std::string& arch, bool* known = nullptr) {
    if (known) *known = true;
    const bool x86_64 = arch == "x86_64";
    const bool x86 = arch == "x86";
    const std::string avx2 = "-mavx2 -mbmi -mbmi2 -mlzcnt -mf16c -mpopcnt";
    if (value.empty() || value == "NotSet") return "";
    if (value == "AdvancedVectorExtensions") return (x86_64 || x86) ? "-mavx -mpopcnt" : "";
    if (value == "AdvancedVectorExtensions2") return (x86_64 || x86) ? avx2 : "";
    if (value == "AdvancedVectorExtensions512")
        return (x86_64 || x86) ? avx2 + " -mavx512f -mavx512cd -mavx512bw -mavx512dq -mavx512vl" : "";
    // SSE, SSE2 and IA32 select the 32-bit x86 code generation; x64 always has SSE2 (MSVC
    // ignores /arch:SSE2 there and rejects /arch:SSE and /arch:IA32).
    if (value == "StreamingSIMDExtensions") return x86 ? "-msse -mfpmath=sse" : "";
    if (value == "StreamingSIMDExtensions2") return x86 ? "-msse2 -mfpmath=sse" : "";
    if (value == "NoExtensions") return x86 ? "-mno-sse -mfpmath=387" : "";
    if (known) *known = false;
    return "";
}

// Dependency visibility for transitive propagation (CMake-style)
enum class DependencyVisibility {
    PUBLIC,      // Affects target and all dependents (transitive)
    PRIVATE,     // Affects only the target (non-transitive)
    INTERFACE    // Affects dependents only, not the target itself
};

// Represents a dependency on another project with visibility information
struct ProjectDependency {
    std::string name;                          // Name of the dependent project
    DependencyVisibility visibility = DependencyVisibility::PUBLIC;  // Default for backward compat
    bool whole_archive = false;                // Link with whole-archive semantics (include all .obj files)
    bool link_library_dependencies = true;     // false for build-order-only references
    // Platforms the edge applies to, set by a platform-conditional block such as `if(Android) { ... }`.
    // Empty means every platform. Entries are platform names (see platform_filter_entry_matches()).
    std::vector<std::string> platforms;

    // Constructors for convenience
    ProjectDependency() = default;
    ProjectDependency(const std::string& n, DependencyVisibility v = DependencyVisibility::PUBLIC,
                      bool wa = false, bool link = true)
        : name(n), visibility(v), whole_archive(wa), link_library_dependencies(link) {}
};

// Helper to parse visibility keyword to enum
inline DependencyVisibility parse_visibility(const std::string& keyword) {
    if (keyword == "PRIVATE") return DependencyVisibility::PRIVATE;
    if (keyword == "INTERFACE") return DependencyVisibility::INTERFACE;
    return DependencyVisibility::PUBLIC;  // Default: PUBLIC
}

// Helper to convert visibility enum to string (for debugging/output)
inline std::string visibility_to_string(DependencyVisibility vis) {
    switch (vis) {
        case DependencyVisibility::PRIVATE: return "PRIVATE";
        case DependencyVisibility::INTERFACE: return "INTERFACE";
        case DependencyVisibility::PUBLIC: return "PUBLIC";
        default: return "PUBLIC";
    }
}

// Settings of a project of type `external_cmake`: a third-party CMake project that is configured and
// built by running cmake, not compiled from sources listed in the buildscript. Makefile generator only.
struct ExternalCMakeSettings {
    std::string source_dir;                 // Local CMake source tree (absolute, resolved at parse time)
    std::string git_url;                    // Git repository to clone when source_dir is not given
    std::string git_ref;                    // Tag, branch or commit to check out (pinned)
    std::string checkout_dir;               // Clone destination (absolute); default: <intdir>/source
    std::string source_subdir;              // Directory inside the source tree that holds CMakeLists.txt
    std::vector<std::string> options;       // Extra cmake arguments, usually -DNAME=VALUE
    std::vector<std::string> targets;       // --target list (empty = default target)
    std::vector<std::string> outputs;       // Produced files, relative to the cmake build directory
    std::string generator;                  // cmake -G value (empty = Ninja when available, else Unix Makefiles)
    std::string build_type;                 // CMAKE_BUILD_TYPE override (empty = the configuration name)
    bool build = true;                      // false: fetch and configure only (header-only trees)
    bool empty() const { return source_dir.empty() && git_url.empty(); }
};

// Settings of a project of type `android_apk`: an installable Android package assembled from the
// native libraries of its dependencies, optional Java code, resources and assets. Makefile generator
// (Android platform) only.
struct AndroidApkSettings {
    std::string package;                    // applicationId / manifest package (required unless android_manifest is set)
    std::string label;                      // Application label (default: the project name)
    std::string activity;                   // Launcher activity class (default android.app.NativeActivity)
    std::string native_lib = "main";        // NativeActivity android.app.lib_name (lib<name>.so)
    std::string min_sdk;                    // Default: ANDROID_API
    std::string target_sdk;                 // Default: the API level of the platform android.jar that is used
    std::string version_code = "1";
    std::string version_name = "1.0";
    std::string manifest;                   // Custom AndroidManifest.xml (absolute); skips manifest generation
    std::string res_dir;                    // Android resource directory (res/)
    std::string icon;                       // android:icon value, for example @mipmap/ic_launcher
    std::string activity_attrs;             // Raw extra attributes of the launcher <activity>
    std::string application_attrs;          // Raw extra attributes of <application>
    std::string cpp_shared = "auto";        // Bundle libc++_shared.so: auto, true, false
    std::vector<std::string> assets;        // Directories merged into assets/ (stored uncompressed)
    std::vector<std::string> java;          // Directories scanned for .java sources
    std::vector<std::string> jars;          // Extra jars compiled against and dexed
    std::vector<std::string> native_libs;   // Extra prebuilt .so files (may contain $(ANDROID_ABI) and $(Configuration))
    std::vector<std::string> optional_native_libs; // Same, but a missing file is skipped (entry tagged [optional])
    bool extract_native_libs = false;       // android:extractNativeLibs of the generated manifest (default false: libraries are mapped from the APK)
    bool aab = false;                       // Also produce an Android App Bundle (.aab) next to the .apk
    std::vector<std::string> permissions;   // uses-permission names (android.permission. prefix optional)
    std::vector<std::string> features;      // uses-feature entries: name, name:false, glEsVersion=0x00030000
};

// Project
struct Project {
    std::string name;
    std::string project_name;                           // Custom display name (ProjectName in vcxproj)
    std::string uuid;
    std::string root_namespace;

    // Language settings
    std::string language;                               // "C", "C++", "C#", or "" (auto-detect)
    std::string target_framework;                       // SDK target framework, e.g. net10.0
    std::string csharp_version;
    // C# <PlatformTarget> for every configuration (AnyCPU, x86, x64, ARM64, ARM or Itanium). Empty derives it from each
    // configuration's platform (x64 -> x64, Unix platforms -> AnyCPU). Set AnyCPU for assemblies that must load in a
    // native process on any CPU, e.g. an arm64-only host that a plain `dotnet build -p:Platform=x64` would otherwise
    // turn into an x86-64 binary.
    std::string platform_target;
    std::string nullable;
    std::string implicit_usings;
    bool allow_unsafe = false;
    bool generate_runtime_configuration_files = false;
    // Windowed/desktop C# apps (WPF / WinForms). Emitted as UseWPF /
    // UseWindowsForms SDK properties. Combine with subsystem = Windows
    // (OutputType WinExe) and a net*-windows target framework.
    bool use_wpf = false;
    bool use_windows_forms = false;
    bool enable_windows_targeting = false;              // EnableWindowsTargeting for cross-OS builds
    std::string application_icon;                       // .ico path, resolved like other asset paths
    std::string application_manifest;                   // app.manifest path, resolved like other asset paths
    // When false, emits <AppendTargetFrameworkToOutputPath>false</...> so `outdir`
    // is used exactly, without an SDK-appended net10.0/ subfolder. Default true
    // matches unmodified SDK behaviour.
    bool append_target_framework_to_output_path = true;
    // Prebuilt managed assembly paths, resolved like other asset paths. Emitted as
    // <Reference Include="stem"><HintPath>...</HintPath><Private>true</Private></Reference>.
    std::vector<std::string> assembly_references;
    std::string c_standard;                             // "89", "99", "11", "17", "23" (for C projects)

    bool ignore_warn_compile_duplicated_filename = false;
    std::string vcxproj_path;                           // Original .vcxproj file path (for reverse conversion)
    std::string buildscript_path;                       // Buildscript file path (for path resolution in custom commands)
    std::string solution_folder;                        // Solution folder name (empty = root level)

    std::vector<SourceFile> sources;
    std::vector<LibraryFile> libraries;
    std::vector<ProjectDependency> project_references;  // Structured dependencies with visibility
    std::vector<RuntimeDependency> runtime_dependencies; // Local declarations; propagated through link closure
    bool has_masm_files = false;                        // Track if project contains MASM files
    bool has_nasm_files = false;                        // Track if project contains NASM files
    bool has_mc_files = false;                          // Track if project contains MC files
    bool has_idl_files = false;                         // Track if project contains IDL files
    bool is_kernel_mode = false;                        // True for sys and sys_lib project types

    std::map<std::string, Configuration> configurations; // Key is "Config|Platform"

    // Project-level settings that apply to ALL configurations
    // These are stored separately and applied post-parsing to handle cases where
    // configurations are discovered after project settings are parsed (e.g., when
    // including multiple buildscripts, configs from later projects affect all projects)
    std::vector<std::string> project_level_preprocessor_definitions;

    // Project-level defaults for ALL non-defines settings (warning_level, charset, cflags, etc.)
    // Applied post-parse via "copy-if-empty" semantics so config-section values take precedence.
    // Fixes the case where custom configs are discovered after project-level settings run.
    Configuration project_level_defaults;

    // Public properties that propagate to dependent projects via target_link_libraries
    std::vector<std::string> public_includes;   // Include directories exposed to dependents (all configs)
    std::vector<std::string> public_libs;       // Libraries exposed to dependents (all configs)
    std::vector<std::string> public_ldflags;    // Linker options for the images that link this project
    std::vector<std::string> public_libdirs;    // Library directories exposed to dependents (all configs)
    std::vector<std::string> public_defines;    // Preprocessor definitions exposed to dependents (all configs)

    // Per-configuration public properties (for bracket notation like public_libs[Win32])
    std::map<std::string, std::vector<std::string>> public_includes_per_config;
    std::map<std::string, std::vector<std::string>> public_libs_per_config;
    std::map<std::string, std::vector<std::string>> public_ldflags_per_config;
    std::map<std::string, std::vector<std::string>> public_libdirs_per_config;
    std::map<std::string, std::vector<std::string>> public_defines_per_config;

    // True for synthetic projects created from find_package() results
    bool is_package_project = false;

    // Third-party CMake build (type = external_cmake)
    ExternalCMakeSettings external_cmake;

    // Android package (type = android_apk)
    AndroidApkSettings android_apk;

    // Optional per-project platform filter (the project-level `platforms` key). Empty means the
    // project is built for every platform in the solution matrix. See project_supports_platform().
    std::vector<std::string> platform_filter;

    // Position-independent code on GCC/Clang targets (`position_independent = auto|true|false`).
    // "auto": shared libraries always, static libraries only when a shared library of the solution
    // links them (directly or through other static libraries), executables never. "true" forces
    // -fPIC, "false" turns it off for static libraries and executables (shared libraries always
    // need it). See project_uses_position_independent_code().
    std::string position_independent = "auto";
    // `semantic_interposition = true` keeps the default ELF interposition model (needed when
    // symbols are replaced through LD_PRELOAD). The default (false) adds -fno-semantic-interposition
    // to every position-independent compile and links ELF shared libraries with
    // -Wl,-Bsymbolic-functions.
    bool semantic_interposition = false;
};

struct SolutionFolder {
    std::string name;    // Leaf name (e.g. "ThirdParty")
    std::string path;    // Full hierarchical path (e.g. "Engine/ThirdParty") — lookup key
    std::string parent;  // Parent folder path (e.g. "Engine"), empty = root
    std::string uuid;
};

// Solution
struct Solution {
    std::string name;
    std::string uuid;
    std::vector<std::string> configurations;            // ["Debug", "Release"]
    std::vector<std::string> platforms;                 // ["Win32", "x64"]
    std::vector<Project> projects;
    std::vector<SolutionFolder> folders;

    // Some project had an Android configuration before the per-project `platforms` filters ran (it
    // may have been filtered away by a desktop-only block). The Makefile generation of a desktop
    // target then evaluates the buildscript for Android too (see common/android_evaluation.hpp).
    bool android_configurations_declared = false;

    // Solution-level defines that apply to ALL projects in ALL configurations
    std::vector<std::string> solution_level_preprocessor_definitions;
    // Per-config solution-level defines (for bracket notation like defines[Win32])
    std::map<std::string, std::vector<std::string>> solution_level_preprocessor_definitions_per_config;
    // Solution-level `utf8 = true|false`: default for every project/configuration that does not
    // set utf8 itself (project, [config:...] or template). Unset leaves projects untouched.
    std::optional<bool> solution_level_utf8_source;

    // Solution-wide found packages (from find_package())
    // Used to create synthetic projects for automatic dependency propagation
    std::map<std::string, PackageFindResult> found_packages;

    // Target toolset for .sln/.vcxproj generation (e.g., "v110", "v143")
    // Populated from buildscript toolset or parsed from .sln VisualStudioVersion header
    std::string target_toolset;

    // Host compiler drivers for Makefile output (solution keys `cxx` / `cc`, or --cxx / --cc). Empty = platform default.
    std::string cxx_compiler;
    std::string c_compiler;
    // Makefile output on Apple hosts (solution key `macos_deployment_target`, e.g. "14.0"): every non-Android configuration
    // exports MACOSX_DEPLOYMENT_TARGET with this value, so clang compiles and links every Mach-O for that minimum macOS.
    // An explicit -mmacosx-version-min in a project's flags still wins. Empty = clang's default (the build host's SDK).
    std::string macos_deployment_target;

    // Buildscript variables (-D and find_package) in effect when the solution was parsed. Generators use them to
    // expand ${NAME} / ${NAME:-default} in files they copy, such as a custom android_manifest.
    std::map<std::string, std::string> variables;

    // Get all configuration keys (e.g., "Debug|Win32", "Release|x64")
    std::vector<std::string> get_config_keys() const {
        std::vector<std::string> keys;
        for (const auto& config : configurations) {
            for (const auto& platform : platforms) {
                keys.push_back(config + "|" + platform);
            }
        }
        return keys;
    }
};

// Generate a deterministic UUID for identities that must survive project regeneration.
// std::hash is intentionally avoided because its output is not portable across toolchains.
inline std::string generate_stable_uuid(const std::string& seed) {
    auto fnv1a64 = [](const std::string& value) {
        std::uint64_t hash = 14695981039346656037ull;
        for (unsigned char c : value) {
            hash ^= c;
            hash *= 1099511628211ull;
        }
        return hash;
    };

    const std::uint64_t high = fnv1a64(seed);
    const std::uint64_t low = fnv1a64(seed + "#uuid");
    const std::uint16_t time_hi_and_version =
        static_cast<std::uint16_t>((high & 0x0fffull) | 0x5000ull);
    const std::uint16_t clock_seq_and_variant =
        static_cast<std::uint16_t>(((low >> 48) & 0x3fffull) | 0x8000ull);

    std::stringstream ss;
    ss << std::uppercase << std::hex << std::setfill('0');
    ss << std::setw(8) << static_cast<std::uint32_t>(high >> 32) << "-";
    ss << std::setw(4) << static_cast<std::uint16_t>(high >> 16) << "-";
    ss << std::setw(4) << time_hi_and_version << "-";
    ss << std::setw(4) << clock_seq_and_variant << "-";
    ss << std::setw(12) << (low & 0x0000ffffffffffffull);
    return ss.str();
}

// Helper function to generate UUIDs for genuinely new imported identities.
inline std::string generate_uuid() {
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<> dis(0, 15);
    std::uniform_int_distribution<> dis2(8, 11);

    std::stringstream ss;
    ss << std::uppercase << std::hex;

    for (int i = 0; i < 8; i++) ss << dis(gen);
    ss << "-";
    for (int i = 0; i < 4; i++) ss << dis(gen);
    ss << "-4"; // Version 4
    for (int i = 0; i < 3; i++) ss << dis(gen);
    ss << "-";
    ss << dis2(gen); // Variant
    for (int i = 0; i < 3; i++) ss << dis(gen);
    ss << "-";
    for (int i = 0; i < 12; i++) ss << dis(gen);

    return ss.str();
}

// Well-known WPF asset extensions emitted as <Resource> in C# projects.
inline bool is_csharp_wpf_asset(const std::string& ext) {
    return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" ||
           ext == ".gif" || ext == ".ico" || ext == ".tiff" || ext == ".ttf" ||
           ext == ".otf" || ext == ".wav" || ext == ".mp3" || ext == ".cur";
}

// Helper function to get file type from extension
inline FileType get_file_type(const std::string& path) {
    std::string ext = file_types::lowercase_extension(path);

    if (ext == ".cs") return FileType::CSharpCompile;
    if (ext == ".xaml") return FileType::CSharpXaml;
    if (ext == ".resx" || ext == ".resw") return FileType::CSharpResource;

    if (file_types::is_c_or_cpp_source(ext)) {
        return FileType::ClCompile;
    } else if (file_types::is_header(ext)) {
        return FileType::ClInclude;
    } else if (ext == ".rc") {
        return FileType::ResourceCompile;
    } else if (ext == ".asm" || ext == ".masm") {
        return FileType::MASM;
    } else if (ext == ".nasm") {
        return FileType::NASM;
    } else if (ext == ".mc") {
        return FileType::MessageCompile;
    } else if (ext == ".idl") {
        return FileType::Midl;
    } else if (file_types::is_objcxx_source(ext)) {
        return FileType::ObjCxx;
    }

    return FileType::None;
}

// Helper function to parse config key "Debug|Win32" into (config, platform)
inline std::pair<std::string, std::string> parse_config_key(const std::string& key) {
    size_t pos = key.find('|');
    if (pos == std::string::npos) {
        return {key, "Win32"};
    }
    return {key.substr(0, pos), key.substr(pos + 1)};
}

// Normalize platform name (e.g., "x86" -> "Win32" for Visual Studio compatibility)
inline std::string normalize_platform(const std::string& platform) {
    if (to_lower(platform) == "x86") return "Win32";
    if (to_lower(platform) == "android") return "Android";
    return platform;
}

// Check if platform is a Windows platform (for vcxproj generator)
inline bool is_windows_platform(const std::string& platform) {
    std::string p = to_lower(platform);
    return p == "win32" || p == "x64" || p == "x86" || p == "arm" || p == "arm64";
}

// Check if platform is a Linux platform (for makefile generator)
inline bool is_linux_platform(const std::string& platform) {
    std::string p = to_lower(platform);
    return p == "linux";
}

// Check if platform targets Android (built via the NDK toolchain in the makefile generator)
inline bool is_android_platform(const std::string& platform) {
    return to_lower(platform) == "android";
}

// Check if platform is a Unix platform (Linux, macOS, or Android - for skipping in vcxproj generator)
inline bool is_unix_platform(const std::string& platform) {
    std::string p = to_lower(platform);
    return p == "linux" || p == "macos" || p == "darwin" || p == "osx" || p == "android";
}

// Expand ${NAME} and ${NAME:-default} references. An undefined or empty variable expands to its default,
// or to nothing when it has none. Text without "${" is returned unchanged.
inline std::string expand_variables(const std::string& text, const std::map<std::string, std::string>& variables) {
    std::string result = text;
    size_t pos = 0;
    while ((pos = result.find("${", pos)) != std::string::npos) {
        const size_t end = result.find('}', pos);
        if (end == std::string::npos) break;
        std::string name = result.substr(pos + 2, end - (pos + 2));
        std::string fallback;
        if (const size_t sep = name.find(":-"); sep != std::string::npos) {
            fallback = name.substr(sep + 2);
            name.resize(sep);
        }
        std::string value;
        const auto it = variables.find(name);
        if (it != variables.end()) value = it->second;
        if (value.empty()) value = fallback;
        result.replace(pos, end - pos + 1, value);
        pos += value.size();
    }
    return result;
}

// Does one entry of a project's `platforms` filter match a solution platform? Matching is
// case-insensitive. Besides exact names, the group names `windows` (Win32, x64, ARM, ARM64),
// `macos`/`osx`/`darwin`, `x86` (Win32) and `unix`/`posix` (Linux, macOS, Android, iOS) are accepted.
inline bool platform_filter_entry_matches(const std::string& entry, const std::string& platform) {
    const std::string e = to_lower(trim(entry));
    const std::string p = to_lower(platform);
    if (e.empty()) return false;
    if (e == p) return true;
    if (e == "windows" || e == "win") return is_windows_platform(p);
    if (e == "x86") return p == "win32";
    if (e == "macos" || e == "osx" || e == "darwin") return p == "macos" || p == "osx" || p == "darwin";
    if (e == "unix" || e == "posix") return is_unix_platform(p) || p == "ios";
    return false;
}

// Does a platform list select `platform`? Entries prefixed with `!` exclude platforms; when at
// least one positive entry exists a platform must match one of them. An empty list allows all.
inline bool platform_list_selects(const std::vector<std::string>& list, const std::string& platform) {
    if (list.empty()) return true;
    bool has_positive = false;
    bool matched = false;
    for (const auto& raw : list) {
        const std::string entry = trim(raw);
        if (entry.empty()) continue;
        if (entry[0] == '!') {
            if (platform_filter_entry_matches(entry.substr(1), platform)) return false;
        } else {
            has_positive = true;
            if (platform_filter_entry_matches(entry, platform)) matched = true;
        }
    }
    return !has_positive || matched;
}

// Can the project be built for `platform`? See platform_list_selects().
inline bool project_supports_platform(const Project& project, const std::string& platform) {
    return platform_list_selects(project.platform_filter, platform);
}

// Does a dependency edge apply to `platform`? Edges declared outside a platform-conditional block
// (empty `platforms`) apply everywhere.
inline bool dependency_applies_to_platform(const ProjectDependency& dep, const std::string& platform) {
    return platform_list_selects(dep.platforms, platform);
}

// Does a source file belong to `platform`? Files outside a platform scope belong to every platform.
inline bool source_applies_to_platform(const SourceFile& file, const std::string& platform) {
    return platform_list_selects(file.platforms, platform);
}

// Does the edge apply to the platform of a "Config|Platform" key?
inline bool dependency_applies_to_config(const ProjectDependency& dep, const std::string& config_key) {
    return dependency_applies_to_platform(dep, parse_config_key(config_key).second);
}

// Remove dependency edges and sources whose platform scope (`if(Android) { ... }`, `[android]`) selects
// none of the project's platforms that `keep_platform` accepts. Generators that only describe a subset
// of the platforms (Visual Studio: no Unix platforms, CMake: no Android) call this so the output is
// the same as if the scoped declarations had never been written.
inline void prune_platform_scoped_declarations(Solution& solution, bool (*keep_platform)(const std::string&)) {
    for (auto& project : solution.projects) {
        std::vector<std::string> platforms;
        for (const auto& [key, cfg] : project.configurations) {
            (void)cfg;
            const std::string platform = parse_config_key(key).second;
            if (keep_platform(platform)) platforms.push_back(platform);
        }
        if (platforms.empty()) continue;
        const auto selected = [&](const std::vector<std::string>& scope) {
            if (scope.empty()) return true;
            for (const auto& platform : platforms) {
                if (platform_list_selects(scope, platform)) return true;
            }
            return false;
        };
        auto& refs = project.project_references;
        refs.erase(std::remove_if(refs.begin(), refs.end(),
                                  [&](const ProjectDependency& dep) { return !selected(dep.platforms); }),
                   refs.end());
        auto& sources = project.sources;
        sources.erase(std::remove_if(sources.begin(), sources.end(),
                                     [&](const SourceFile& file) { return !selected(file.platforms); }),
                      sources.end());
    }
}

// A project with a platform filter and no remaining configuration for a Visual Studio platform is
// not part of the generated Visual Studio graph (it only builds with the Make generator).
inline bool project_excluded_from_visual_studio(const Project& project) {
    if (project.is_package_project) return false;
    const bool external_cmake = !project.configurations.empty() &&
        std::all_of(project.configurations.begin(), project.configurations.end(),
                    [](const auto& entry) { return entry.second.config_type == "ExternalCMake"; });
    if (external_cmake) return true;  // Built through cmake by the Makefile generator only
    if (project.platform_filter.empty()) return false;
    for (const auto& [key, cfg] : project.configurations) {
        (void)cfg;
        size_t pos = key.find('|');
        const std::string platform = pos == std::string::npos ? std::string() : key.substr(pos + 1);
        if (!is_unix_platform(platform)) return false;
    }
    return true;
}

// ConfigurationType of `project` for a "Config|Platform" key (project default when the key has none).
inline std::string project_config_type(const Project& project, const std::string& config_key) {
    const auto it = project.configurations.find(config_key);
    if (it != project.configurations.end() && !it->second.config_type.empty()) return it->second.config_type;
    return project.project_level_defaults.config_type;
}

// Names of the static libraries that a shared library of the solution links for `config_key`,
// directly or through other static (or interface) libraries. Build-order-only references and
// edges scoped to other platforms do not count. These objects end up inside a shared object and
// so must be position-independent; static libraries linked only into executables need not be.
inline std::set<std::string> static_libraries_linked_into_shared_libraries(const Solution& solution,
                                                                           const std::string& config_key) {
    const std::string platform = parse_config_key(config_key).second;
    std::map<std::string, const Project*> by_name;
    for (const auto& p : solution.projects) by_name.emplace(p.name, &p);

    std::set<std::string> result;
    for (const auto& root : solution.projects) {
        if (project_config_type(root, config_key) != "DynamicLibrary") continue;
        if (!project_supports_platform(root, platform)) continue;
        std::vector<const Project*> stack{&root};
        std::set<std::string> visited{root.name};
        while (!stack.empty()) {
            const Project* current = stack.back();
            stack.pop_back();
            for (const auto& dep : current->project_references) {
                if (!dep.link_library_dependencies || !dependency_applies_to_platform(dep, platform)) continue;
                if (!visited.insert(dep.name).second) continue;
                const auto found = by_name.find(dep.name);
                if (found == by_name.end()) continue;
                const std::string type = project_config_type(*found->second, config_key);
                // A shared library dependency is a root of its own; executables are never linked in.
                if (type == "StaticLibrary") {
                    result.insert(dep.name);
                    stack.push_back(found->second);
                } else if (type == "Utility") {
                    stack.push_back(found->second);  // interface library: its links pass through
                }
            }
        }
    }
    return result;
}

// Parsed `position_independent` value: 1 = true, 0 = false, -1 = auto (also for unknown values).
inline int position_independent_override(const Project& project) {
    const std::string v = to_lower(trim(project.position_independent));
    if (v == "true" || v == "yes" || v == "on" || v == "1") return 1;
    if (v == "false" || v == "no" || v == "off" || v == "0") return 0;
    return -1;
}

// Does `project` compile position-independent code (-fPIC) for `config_key` on GCC/Clang targets?
// Shared libraries always do. Executables and static libraries follow `position_independent`;
// in "auto" mode a static library does exactly when static_libraries_linked_into_shared_libraries()
// lists it, and an executable never does. `linked_into_shared` may pass that precomputed set.
inline bool project_uses_position_independent_code(const Solution& solution, const Project& project,
                                                   const std::string& config_key,
                                                   const std::set<std::string>* linked_into_shared = nullptr) {
    const std::string type = project_config_type(project, config_key);
    if (type == "DynamicLibrary") return true;
    if (type != "StaticLibrary" && type != "Application") return false;
    const int forced = position_independent_override(project);
    if (forced >= 0) return forced == 1;
    if (type != "StaticLibrary") return false;
    if (linked_into_shared) return linked_into_shared->count(project.name) != 0;
    return static_libraries_linked_into_shared_libraries(solution, config_key).count(project.name) != 0;
}

// Default output / intermediate directory layout when a buildscript does not
// set outdir/intdir explicitly. Used by the vcxproj generator (to emit OutDir /
// IntDir) and by the vcxproj reader (to suppress round-tripping these defaults
// back into a regenerated buildscript). Keep both sides in sync — changing one
// without the other will cause spurious `outdir`/`intdir` lines to appear.
//
// The paths are relative to the generated .vcxproj's own directory, which is
// itself inside the build-root subdirectory (e.g. "build/"). MSBuild therefore
// resolves OutDir to <build-root>/bin/<Platform>/<Config>/ and IntDir to
// <build-root>/obj/<Platform>/<Config>/<Project>/ — one build tree, no doubling.
inline std::string default_vcxproj_out_dir(const std::string& platform,
                                           const std::string& config) {
    return "bin\\" + platform + "\\" + config + "\\";
}

inline std::string default_vcxproj_int_dir(const std::string& platform,
                                           const std::string& config,
                                           const std::string& project_name) {
    return "obj\\" + platform + "\\" + config + "\\" + project_name + "\\";
}

// Detect project language based on source files
inline std::string detect_project_language(const Project& proj) {
    // If explicitly set, use it
    if (!proj.language.empty()) {
        return proj.language;
    }

    // Auto-detect based on file extensions
    bool has_cpp = false;
    bool has_c = false;

    for (const auto& src : proj.sources) {
        std::string ext = file_types::lowercase_extension(src.path);
        if (file_types::is_cpp_source(ext)) {
            has_cpp = true;
        } else if (file_types::is_c_source(ext)) {
            has_c = true;
        }
    }

    // Decision tree
    for (const auto& src : proj.sources) {
        if (src.type == FileType::CSharpCompile) return "C#";
    }
    if (has_cpp) return "C++";        // Any C++ files → C++ project
    if (has_c) return "C";            // Only C files → C project
    return "C++";                     // Default to C++ for empty projects
}

} // namespace vcxproj
