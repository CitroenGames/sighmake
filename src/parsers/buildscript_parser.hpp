#pragma once

#include "common/project_types.hpp"
#include <unordered_map>

namespace vcxproj {

// Parser for buildscript files
class BuildscriptParser {
public:
    BuildscriptParser() = default;

    // Set variables from command-line -D definitions (before calling parse())
    void set_variables(const std::map<std::string, std::string>& vars);

    // Parse a buildscript file and return a Solution
    Solution parse(const std::string& filepath);

    // Parse from string content
    Solution parse_string(const std::string& content, const std::string& base_path = ".");
    
public:
    // Helper to resolve a path relative to base_path and return absolute path
    static std::string resolve_path(const std::string& path, const std::string& base_path);

private:
    // Current parsing state
    struct ParseState {
        Solution* solution = nullptr;
        Project* current_project = nullptr;
        // Includes can switch projects and reallocate both vectors. Store indices, not pointers.
        std::vector<std::unordered_map<std::string, size_t>> source_indices;
        SourceFile* current_file = nullptr;
        std::string current_config;  // Track current [config:...] section
        std::vector<std::string> current_config_targets;  // Expanded cells of a wildcard [config:*|...] section
        std::string base_path;
        int line_number = 0;
        std::vector<std::string> included_files;  // Every file included so far (files declaring projects are included once)
        std::vector<std::string> include_stack;   // Files being included right now (circular include detection)
        std::string uses_pch_accumulator;  // Accumulate multi-line uses_pch() calls
        bool in_uses_pch = false;  // Track if we're inside a uses_pch() call
        std::string target_link_libraries_accumulator;  // Accumulate multi-line target_link_libraries() calls
        bool in_target_link_libraries = false;  // Track if we're inside a target_link_libraries() call
        std::vector<std::string> file_properties_files;  // Paths of files in file_properties() block
        bool in_file_properties = false;  // Track if we're inside a file_properties() block
        SourceFile* set_file_properties_file = nullptr;  // File being set in set_file_properties() block
        bool in_set_file_properties = false;  // Track if we're inside a set_file_properties() block
        SourceFile* custom_build_file = nullptr;  // File being configured in custom_build() block
        bool in_custom_build = false;  // Track if we're inside a custom_build() block
        // Configs and platforms declared in [solution] plus those discovered from [config:...] sections.
        // Sections add to the declared matrix rather than replace it, so a declared configuration
        // without a section of its own stays in the solution and gets its defaults.
        std::set<std::string> discovered_configs;
        std::set<std::string> discovered_platforms;
        // "<project index>|<Config|Platform>" cells whose type was set config-specifically (platform
        // block, selector or [config:] section); a later unconditional `type` leaves them alone.
        std::set<std::string> config_specific_type_cells;
        std::set<std::string> explicitly_defined_config_keys;  // Full "Config|Platform" keys with explicit [config:] sections

        // Template inheritance tracking
        std::map<std::string, std::string> config_templates;  // Maps "Config" or "Config|Platform" -> "TemplateName"
        std::set<std::string> pending_template_applications;  // Configs needing template resolution

        // Auto-population tracking
        bool user_defined_config_sections = false;  // Track if user defined any [config:...] sections

        // Variables storage for find_package() results
        std::map<std::string, std::string> variables;
        std::set<std::string> found_packages;

        // Pending if condition (when { is on next line)
        bool pending_if_condition = false;  // True if we saw if() without { on same line
        bool pending_if_result = false;     // Result of evaluate_condition() for pending if
        std::string pending_if_platform_filter;  // Platform filter for pending if (e.g., "Win32", "x64")
        std::string pending_if_arch_scope;       // Target-architecture scope for pending if (e.g., "x86_64")

        enum class SectionContext {
            None,
            Solution,
            Project,
            File,
            Config
        };

        enum class FolderKind {
            Solution,
            FileFilter
        };

        SectionContext current_section = SectionContext::None;

        // Folder block tracking (solution folders and project-local file filters)
        std::vector<std::string> solution_folder_stack;
        std::vector<std::string> file_filter_stack;
        std::vector<FolderKind> folder_kind_stack;
        std::vector<size_t> folder_conditional_depth;  // conditional_stack size when each folder was opened
        bool pending_folder_brace = false;
        std::string pending_folder_name;
        FolderKind pending_folder_kind = FolderKind::Solution;

        static std::string join_folder_path(const std::vector<std::string>& stack) {
            std::string result;
            for (size_t i = 0; i < stack.size(); ++i) {
                if (i > 0) result += '/';
                result += stack[i];
            }
            return result;
        }

        std::string get_current_folder_path() const {
            return join_folder_path(solution_folder_stack);
        }

        std::string get_current_file_filter_path() const {
            return join_folder_path(file_filter_stack);
        }

        void push_folder(const std::string& name, FolderKind kind) {
            if (kind == FolderKind::FileFilter) {
                file_filter_stack.push_back(name);
            } else {
                solution_folder_stack.push_back(name);
            }
            folder_kind_stack.push_back(kind);
            folder_conditional_depth.push_back(conditional_stack.size());
        }

        // True when the innermost open block is a folder (not an if() block opened inside it).
        bool innermost_block_is_folder() const {
            return !folder_conditional_depth.empty() &&
                   folder_conditional_depth.back() == conditional_stack.size();
        }

        // A project declared inside folders opened as file filters (a folder() following another
        // project's settings) means those folders group projects: turn them into solution folders.
        void promote_file_filters_to_solution_folders() {
            if (file_filter_stack.empty()) return;
            solution_folder_stack.insert(solution_folder_stack.end(), file_filter_stack.begin(), file_filter_stack.end());
            file_filter_stack.clear();
            for (auto& kind : folder_kind_stack) kind = FolderKind::Solution;
        }

        bool pop_folder() {
            if (folder_kind_stack.empty()) return false;
            FolderKind kind = folder_kind_stack.back();
            folder_kind_stack.pop_back();
            folder_conditional_depth.pop_back();
            if (kind == FolderKind::FileFilter) {
                if (!file_filter_stack.empty()) file_filter_stack.pop_back();
            } else {
                if (!solution_folder_stack.empty()) solution_folder_stack.pop_back();
            }
            return true;
        }

        struct ScopeState {
            bool executing;
            bool condition_met;
            int ignored_brace_depth = 0;
            std::string platform_filter;  // "Win32", "x64", or "" (OS-level condition)
            std::string arch_scope;       // "x86_64", "arm64", ... for a target-architecture block of a non-Windows target
        };
        std::vector<ScopeState> conditional_stack;

        bool is_executing() const {
            for (const auto& scope : conditional_stack) {
                if (!scope.executing) return false;
            }
            return true;
        }

        // Get the active platform filter from the innermost conditional scope
        std::string get_platform_filter() const {
            for (auto it = conditional_stack.rbegin(); it != conditional_stack.rend(); ++it) {
                if (it->executing && !it->platform_filter.empty()) {
                    return it->platform_filter;
                }
            }
            return "";
        }

        // The target architecture of the innermost executing architecture block ("" outside one).
        std::string get_arch_scope() const {
            for (auto it = conditional_stack.rbegin(); it != conditional_stack.rend(); ++it) {
                if (it->executing && !it->arch_scope.empty()) {
                    return it->arch_scope;
                }
            }
            return "";
        }

        // The platform scope of the innermost platform-conditional block as a list (empty outside one).
        std::vector<std::string> get_platform_scope() const {
            const std::string filter = get_platform_filter();
            if (filter.empty()) return {};
            return {filter};
        }
    };
    
    void add_scoped_source(const std::string& path, const std::vector<std::string>& scope, ParseState& state);

    // Parse a single line
    void parse_line(const std::string& line, ParseState& state);
    
    // Result of evaluating an if() condition
    struct ConditionResult {
        bool should_execute;           // Whether the block should execute at all
        std::string platform_filter;   // Non-empty for platform conditions (e.g., "Win32", "x64")
        std::string arch_scope = {};   // Non-empty for target-architecture conditions of non-Windows targets
        bool architecture = false;     // An if(x86_64)/if(arm64)/... condition
    };

    // Evaluate if condition
    ConditionResult evaluate_condition(const std::string& condition);
    // A key = value line inside a target-architecture block of a non-Windows target
    void apply_arch_scoped_setting(const std::string& key, const std::string& value, const std::string& arch,
                                   ParseState& state);

    // Parse section header [section] or [project:name]
    bool parse_section(const std::string& line, ParseState& state);
    
    // Parse key=value pair
    void parse_key_value(const std::string& key, const std::string& value, ParseState& state);
    
    // Parse solution-level settings
    void parse_solution_setting(const std::string& key, const std::string& value, ParseState& state);
    
    // Parse project-level settings
    void parse_project_setting(const std::string& key, const std::string& value, ParseState& state);
    bool parse_project_basic_setting(const std::string& key, const std::string& value, ParseState& state);
    bool parse_project_source_setting(const std::string& key, const std::string& value, ParseState& state);
    bool parse_project_compiler_setting(const std::string& key, const std::string& value, ParseState& state);
    bool parse_project_linker_setting(const std::string& key, const std::string& value, ParseState& state);
    bool parse_android_apk_setting(const std::string& key, const std::string& value, ParseState& state);
    bool parse_project_misc_setting(const std::string& key, const std::string& value, ParseState& state);
    
    // Parse file-level settings (file.cpp:setting = value)
    void parse_file_setting(const std::string& file_path, const std::string& setting, 
                           const std::string& config_key, const std::string& value, 
                           ParseState& state);
    
    // Parse configuration-specific settings (returns true if key was handled)
    bool parse_config_setting(const std::string& key, const std::string& value,
                              const std::string& config_key, ParseState& state);
    bool parse_config_setting_aux(const std::string& key, const std::string& value,
                                  const std::string& config_key, ParseState& state);

    // Apply template configuration settings to derived configuration
    void apply_template(Project& project, const std::string& derived_key,
                       const std::string& template_key, ParseState& state);

    // Propagate public_includes, public_libs, and public_defines from dependencies
    void propagate_target_link_libraries(Solution& solution);

    // Parse uses_pch() function call
    void parse_uses_pch(const std::string& line, ParseState& state);

    // Parse find_package() function call
    void parse_find_package(const std::string& line, ParseState& state);

    // Resolve ${VARIABLE} references in a string
    std::string resolve_variables(const std::string& str, const ParseState& state);

    // Package finders
    PackageFindResult find_vulkan();
    PackageFindResult find_opengl();
    PackageFindResult find_sdl2();
    PackageFindResult find_sdl3();
    PackageFindResult find_directx11();
    PackageFindResult find_directx12();
    PackageFindResult find_directx9();
    PackageFindResult find_directx10();

#if defined(__linux__) || defined(__APPLE__)
    // Unix pkg-config helper (Linux and macOS)
    PackageFindResult try_pkg_config(const std::string& package_name);
#endif

    // Helper to split string by delimiter
    static std::vector<std::string> split(const std::string& str, char delim);
    
    // Helper to trim whitespace
    static std::string trim(const std::string& str);
    
    // Helper to expand wildcards in source paths
    std::vector<std::string> expand_wildcards(const std::string& pattern, const std::string& base_path);
    
    // Helper to find or create a source file entry
    SourceFile* find_or_create_source(const std::string& path, ParseState& state);
    SourceFile* find_or_create_resolved_source(const std::string& absolute_path, ParseState& state);

    // Helper to process include directive
    void process_include(const std::string& include_path, ParseState& state);

    // Helper to parse filename with optional condition: "file.cpp" [!linux]
    // Returns pair of {clean_path, should_include}
    std::pair<std::string, bool> parse_filename_with_condition(const std::string& entry);

    // Extended helper that also returns the condition string (for override tracking)
    // Returns tuple of {clean_path, condition_string, should_include}
    std::tuple<std::string, std::string, bool> parse_filename_with_condition_extended(const std::string& entry);

    // Variables provided via set_variables() before parsing
    std::map<std::string, std::string> initial_variables_;
};

} // namespace vcxproj
