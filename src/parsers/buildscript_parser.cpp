#include "pch.h"
#include "buildscript_parser.hpp"
#include "common/toolset_registry.hpp"
#include "common/target_os.hpp"
#include "common/android_sdk.hpp"
#include "common/string_utils.hpp"
#include "common/config_type_utils.hpp"
#include "common/defaults.hpp"

namespace fs = std::filesystem;

namespace vcxproj {

namespace {

struct BoolSettingDef {
    const char* id;
    std::vector<std::string> keys;
    bool& (*ref)(Configuration&);
    bool merge_from_template;  // false: the template merge keeps its own special rule
};

const std::vector<BoolSettingDef>& bool_setting_table() {
    static const std::vector<BoolSettingDef> table = {
        {"link_incremental", {"link_incremental"}, [](Configuration& c) -> bool& { return c.link_incremental; }, true},
        {"whole_program_optimization", {"whole_program_optimization", "wpo", "ltcg"}, [](Configuration& c) -> bool& { return c.whole_program_optimization; }, true},
        {"generate_manifest", {"generate_manifest"}, [](Configuration& c) -> bool& { return c.generate_manifest; }, false},
        {"ignore_import_library", {"ignore_import_library"}, [](Configuration& c) -> bool& { return c.ignore_import_library; }, true},
        {"cl.string_pooling", {"string_pooling"}, [](Configuration& c) -> bool& { return c.cl_compile.string_pooling; }, true},
        {"cl.minimal_rebuild", {"minimal_rebuild"}, [](Configuration& c) -> bool& { return c.cl_compile.minimal_rebuild; }, true},
        {"cl.buffer_security_check", {"buffer_security_check", "buffer_security"}, [](Configuration& c) -> bool& { return c.cl_compile.buffer_security_check; }, true},
        {"cl.force_conformance", {"force_conformance_in_for_loop_scope", "force_conformance"}, [](Configuration& c) -> bool& { return c.cl_compile.force_conformance_in_for_loop_scope; }, true},
        {"cl.runtime_type_info", {"runtime_type_info", "rtti"}, [](Configuration& c) -> bool& { return c.cl_compile.runtime_type_info; }, true},
        {"cl.multi_processor_compilation", {"multi_processor_compilation", "multiprocessor", "mp"}, [](Configuration& c) -> bool& { return c.cl_compile.multi_processor_compilation; }, true},
        {"cl.generate_xml_documentation_files", {"generate_xml_documentation_files", "xml_docs"}, [](Configuration& c) -> bool& { return c.cl_compile.generate_xml_documentation_files; }, true},
        {"cl.browse_information", {"browse_information"}, [](Configuration& c) -> bool& { return c.cl_compile.browse_information; }, true},
        {"cl.treat_wchar_t", {"treat_wchar_t_as_builtin", "treat_wchar_t_as_built_in_type"}, [](Configuration& c) -> bool& { return c.cl_compile.treat_wchar_t_as_built_in_type; }, true},
        {"cl.expand_attributed_source", {"expand_attributed_source"}, [](Configuration& c) -> bool& { return c.cl_compile.expand_attributed_source; }, true},
        {"cl.openmp_support", {"openmp", "openmp_support"}, [](Configuration& c) -> bool& { return c.cl_compile.openmp_support; }, true},
        {"cl.treat_warning_as_error", {"treat_warning_as_error"}, [](Configuration& c) -> bool& { return c.cl_compile.treat_warning_as_error; }, true},
        {"link.suppress_startup_banner", {"suppress_startup_banner", "link_suppress_startup_banner"}, [](Configuration& c) -> bool& { return c.link.suppress_startup_banner; }, true},
        {"link.generate_debug_info", {"generate_debug_info"}, [](Configuration& c) -> bool& { return c.link.generate_debug_info; }, true},
        {"link.image_has_safe_exception_handlers", {"image_has_safe_exception_handlers", "safe_seh"}, [](Configuration& c) -> bool& { return c.link.image_has_safe_exception_handlers; }, true},
        {"link.generate_map_file", {"generate_map_file"}, [](Configuration& c) -> bool& { return c.link.generate_map_file; }, true},
        {"link.ignore_all_default_libraries", {"ignore_all_default_libraries", "no_default_libs"}, [](Configuration& c) -> bool& { return c.link.ignore_all_default_libraries; }, true},
        {"link.fixed_base_address", {"fixed_base_address"}, [](Configuration& c) -> bool& { return c.link.fixed_base_address; }, true},
        {"lib.suppress_startup_banner", {"lib_suppress_startup_banner"}, [](Configuration& c) -> bool& { return c.lib.suppress_startup_banner; }, true},
        {"lib.use_unicode_response_files", {"lib_use_unicode_response_files"}, [](Configuration& c) -> bool& { return c.lib.use_unicode_response_files; }, true},
        {"manifest.suppress_startup_banner", {"manifest_suppress_startup_banner"}, [](Configuration& c) -> bool& { return c.manifest.suppress_startup_banner; }, true},
        {"xdcmake.suppress_startup_banner", {"xdcmake_suppress_startup_banner"}, [](Configuration& c) -> bool& { return c.xdcmake.suppress_startup_banner; }, true},
        {"bscmake.suppress_startup_banner", {"bscmake_suppress_startup_banner"}, [](Configuration& c) -> bool& { return c.bscmake.suppress_startup_banner; }, true},
    };
    return table;
}

const BoolSettingDef* find_bool_setting(const std::string& key) {
    for (const auto& def : bool_setting_table()) {
        if (std::find(def.keys.begin(), def.keys.end(), key) != def.keys.end()) return &def;
    }
    return nullptr;
}

void mark_explicit_bool(Configuration& cfg, const std::string& key) {
    if (const auto* def = find_bool_setting(key)) cfg.explicit_bools.insert(def->id);
}

// Merges bool settings from `src` into `dst`. A value the destination set explicitly always wins
// (including false); otherwise an explicit source value is copied, true or false. Without any explicit
// marks the former "copy a true over a false" rule applies when `legacy_true_wins` is set.
void merge_bool_settings(Configuration& dst, const Configuration& src, bool legacy_true_wins) {
    Configuration& src_mut = const_cast<Configuration&>(src);
    for (const auto& def : bool_setting_table()) {
        if (!def.merge_from_template) continue;
        if (dst.explicit_bools.count(def.id)) continue;
        bool& d = def.ref(dst);
        const bool s = def.ref(src_mut);
        if (src.explicit_bools.count(def.id)) {
            d = s;
            dst.explicit_bools.insert(def.id);
        } else if (legacy_true_wins && !d && s) {
            d = s;
        }
    }
}

}  // namespace

static bool parse_support_just_my_code(const std::string& value) {
    if (value == "true" || value == "yes" || value == "1") return true;
    if (value == "false" || value == "no" || value == "0") return false;
    throw std::runtime_error("Invalid Boolean value for support_just_my_code: '" + value +
                             "' (expected true/false, yes/no, or 1/0)");
}

// Helper function to normalize paths using std::filesystem
static std::string normalize_path(const std::string& path) {
    if (path.empty()) return path;

    try {
        // Use filesystem to normalize the path
        // lexically_normal() removes redundant . and .. and simplifies the path
        fs::path p(path);
        std::string normalized = p.lexically_normal().string();

        // Preserve trailing slash/backslash if original had one
        if (!path.empty() && (path.back() == '/' || path.back() == '\\')) {
            if (!normalized.empty() && normalized.back() != '/' && normalized.back() != '\\') {
                normalized += path.back();
            }
        }

        return normalized;
    } catch (...) {
        // If filesystem operation fails, return original path
        return path;
    }
}

static bool contains_msbuild_macro(const std::string& value) {
    return value.find("$(") != std::string::npos ||
           value.find("%(") != std::string::npos;
}

static std::optional<RuntimeDependency> parse_runtime_dependency(
    const std::string& encoded, const std::string& base_path) {
    std::vector<std::string> fields;
    std::stringstream stream(encoded);
    std::string field;
    while (std::getline(stream, field, '|')) {
        fields.push_back(field);
    }
    if (fields.size() < 3 || fields.size() > 5) {
        std::cerr << "Warning: runtime_dependencies entry requires "
                     "Name|Source|StagePath[|Required[|Profiles]]: " << encoded << "\n";
        return std::nullopt;
    }
    RuntimeDependency result;
    result.name = trim(fields[0]);
    const std::string source = trim(fields[1]);
    result.source = fs::path(source).is_absolute()
        ? fs::path(source).lexically_normal().string()
        : (fs::absolute(fs::path(base_path)) / source).lexically_normal().string();
    result.stage_path = trim(fields[2]);
    // An empty 4th field keeps the default (required), so a profile list can be given without restating it:
    // Name|Source|Stage||DedicatedServer
    if (fields.size() >= 4 && !trim(fields[3]).empty()) {
        const std::string required = to_lower(trim(fields[3]));
        result.required = required != "false" && required != "no" && required != "0" &&
            required != "optional";
    }
    if (fields.size() == 5) {
        // '+'-separated profile names (a comma would split the runtime_dependencies value into separate entries before this
        // function sees it): 1-32 characters of letters, digits, '_' and '-', at most 8, no duplicates.
        std::stringstream profile_stream(trim(fields[4]));
        std::string profile;
        while (std::getline(profile_stream, profile, '+')) {
            profile = trim(profile);
            const bool name_ok = !profile.empty() && profile.size() <= 32 &&
                std::all_of(profile.begin(), profile.end(), [](unsigned char c) {
                    return std::isalnum(c) || c == '_' || c == '-';
                });
            if (!name_ok || result.profiles.size() >= 8) {
                std::cerr << "Warning: runtime_dependencies entry has an invalid Profiles list "
                             "(1-32 letters, digits, '_' or '-' each, at most 8): " << encoded << "\n";
                return std::nullopt;
            }
            if (std::find(result.profiles.begin(), result.profiles.end(), profile) == result.profiles.end()) {
                result.profiles.push_back(profile);
            }
        }
    }
    if (result.name.empty() || source.empty() || result.stage_path.empty()) {
        std::cerr << "Warning: runtime_dependencies entry has an empty field: " << encoded << "\n";
        return std::nullopt;
    }
    return result;
}

std::string BuildscriptParser::trim(const std::string& str) {
    return vcxproj::trim(str);
}

// Check whether all parentheses outside quoted strings are balanced,
// used to detect when a multi-line function call is complete.
static bool parens_balanced(const std::string& str) {
    int paren_count = 0;
    bool in_string = false;
    for (size_t i = 0; i < str.size(); ++i) {
        char c = str[i];
        if (c == '"' && (i == 0 || str[i-1] != '\\')) {
            in_string = !in_string;
        } else if (!in_string) {
            if (c == '(') paren_count++;
            else if (c == ')') paren_count--;
        }
    }
    return paren_count == 0;
}

// Parse the parameter list of a complete target_link_libraries() call and
// record the dependencies on `project`. Tokens may be whitespace- or
// comma-separated; PUBLIC/PRIVATE/INTERFACE set the visibility of the
// following dependencies and WHOLE_ARCHIVE applies to the next one.
// Merge the platform scope of a repeated declaration: an unscoped declaration applies everywhere,
// two scoped ones apply to the union of their platforms.
static void merge_dependency_scope(ProjectDependency& dep, const std::vector<std::string>& scope) {
    if (dep.platforms.empty()) return;
    if (scope.empty()) {
        dep.platforms.clear();
        return;
    }
    for (const auto& platform : scope) {
        if (std::find(dep.platforms.begin(), dep.platforms.end(), platform) == dep.platforms.end()) {
            dep.platforms.push_back(platform);
        }
    }
}

static void apply_target_link_libraries(const std::string& call_text, Project& project,
                                        const std::vector<std::string>& scope = {}) {
    size_t start_paren = call_text.find('(');
    size_t end_paren = call_text.rfind(')');
    if (start_paren == std::string::npos || end_paren == std::string::npos || end_paren <= start_paren) {
        return;
    }
    std::string params = call_text.substr(start_paren + 1, end_paren - start_paren - 1);

    std::vector<std::string> tokens;
    std::istringstream iss(params);
    std::string token;
    while (iss >> token) {
        while (!token.empty() && token.back() == ',') {
            token.pop_back();
        }
        if (!token.empty()) {
            tokens.push_back(token);
        }
    }

    // State machine: track current visibility keyword (default PUBLIC for backward compat)
    DependencyVisibility current_visibility = DependencyVisibility::PUBLIC;
    bool next_is_whole_archive = false;

    for (const auto& t : tokens) {
        std::string trimmed_token = trim(t);
        if (trimmed_token.empty()) continue;

        if (trimmed_token == "PUBLIC") {
            current_visibility = DependencyVisibility::PUBLIC;
        } else if (trimmed_token == "PRIVATE") {
            current_visibility = DependencyVisibility::PRIVATE;
        } else if (trimmed_token == "INTERFACE") {
            current_visibility = DependencyVisibility::INTERFACE;
        } else if (trimmed_token == "WHOLE_ARCHIVE") {
            next_is_whole_archive = true;
        } else {
            // It's a dependency name - add with current visibility
            ProjectDependency dep(trimmed_token, current_visibility, next_is_whole_archive);
            dep.platforms = scope;
            next_is_whole_archive = false;  // Reset after consuming

            // Check for duplicates (last one wins)
            auto it = std::find_if(
                project.project_references.begin(),
                project.project_references.end(),
                [&](const ProjectDependency& d) { return d.name == dep.name; }
            );

            if (it == project.project_references.end()) {
                project.project_references.push_back(dep);
            } else {
                if (scope.empty() || !it->platforms.empty()) {
                    it->visibility = current_visibility;  // Update visibility
                    it->whole_archive = dep.whole_archive;  // Update whole_archive
                }
                merge_dependency_scope(*it, scope);
                it->link_library_dependencies = true;   // An earlier build-order-only entry now links
            }
        }
    }
}

// Platform scope of a source file tag: `[android]` keeps the file for Android cells only, `[!android]`
// for every platform but Android. Other tags are host-OS conditions evaluated while parsing.
static std::vector<std::string> source_tag_scope(const std::string& condition) {
    const std::string tag = to_lower(trim(condition));
    if (tag == "android") return {"Android"};
    if (tag == "!android") return {"!Android"};
    return {};
}

// Library entries that name a file by path (`../prebuilt/libfoo.a`, `libs\foo.lib`) are relative to the
// buildscript, like outdir and libdirs. Names (`m`, `foo.lib`), linker flags (`-framework Metal`) and
// entries holding macros (`$(Foo)/bar.a`) are left alone. `;`-separated lists are handled per entry.
static std::vector<std::string> split_on(const std::string& text, char delimiter) {
    std::vector<std::string> parts;
    std::string current;
    for (char c : text) {
        if (c == delimiter) {
            parts.push_back(current);
            current.clear();
        } else {
            current += c;
        }
    }
    parts.push_back(current);
    return parts;
}

static std::string rebase_library_entry(const std::string& raw, const std::string& base_path) {
    std::string result;
    for (const auto& part : split_on(raw, ';')) {
        std::string entry = trim(part);
        if (entry.empty()) continue;
        const bool is_path = entry[0] != '-' && (entry.find('/') != std::string::npos || entry.find('\\') != std::string::npos);
        if (is_path && entry.find("$(") == std::string::npos && entry.find("%(") == std::string::npos) {
            entry = BuildscriptParser::resolve_path(entry, base_path);
        }
        if (!result.empty()) result += ';';
        result += entry;
    }
    return result;
}

static std::string rebase_library_entries(const std::string& value, const std::string& base_path) {
    std::string result;
    for (const auto& part : split_on(value, ',')) {
        const std::string entry = rebase_library_entry(part, base_path);
        if (entry.empty()) continue;
        if (!result.empty()) result += ',';
        result += entry;
    }
    return result;
}

// True when the final '}' of `text` closes a ${VARIABLE} reference rather than a brace list.
static bool ends_with_variable_reference(const std::string& text) {
    int depth = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '$' && i + 1 < text.size() && text[i + 1] == '{') {
            ++depth;
            ++i;
        } else if (text[i] == '}' && depth > 0) {
            --depth;
            if (i + 1 == text.size()) return true;
        }
    }
    return false;
}

std::string preprocess_multiline(const std::string& content) {
    std::string processed_content;
    std::istringstream preprocess_stream(content);
    std::string line;
    
    bool in_multiline_quote = false; // """
    bool in_brace_block = false;     // { }
    
    std::string multiline_accumulator;
    std::string multiline_prefix;
    std::vector<std::string> brace_items;

    while (std::getline(preprocess_stream, line)) {
        if (in_multiline_quote) {
            // Check if this line contains the closing """
            size_t close_pos = line.find("\"\"\"");
            if (close_pos != std::string::npos) {
                // End of multiline value
                multiline_accumulator += line.substr(0, close_pos);
                // Write accumulated multiline as escaped single line
                processed_content += multiline_prefix;
                // Escape newlines in accumulated value
                for (char c : multiline_accumulator) {
                    if (c == '\n') {
                        processed_content += "\x01n";
                    } else if (c == '\\') {
                        processed_content += "\x01\\";
                    } else {
                        processed_content += c;
                    }
                }
                processed_content += "\n";
                in_multiline_quote = false;
                multiline_accumulator.clear();
                multiline_prefix.clear();
            } else {
                // Continue accumulating
                multiline_accumulator += line + "\n";
            }
            continue;
        }

        if (in_brace_block) {
            // Remove comments for checking }
            std::string no_comment = line;
            size_t comment_pos = line.find('#');
            if (comment_pos != std::string::npos) no_comment = line.substr(0, comment_pos);
            
            std::string trimmed = trim(no_comment);
            
            // Check for closing brace
            // We assume } is the last significant char or the only one
            if (trimmed == "}" || (trimmed.size() > 0 && trimmed.back() == '}' &&
                                   !ends_with_variable_reference(trimmed))) {
                 // If line is "file.cpp }", we should capture "file.cpp"
                 if (trimmed != "}") {
                     std::string item = trimmed.substr(0, trimmed.size() - 1);
                     item = trim(item);
                     if (!item.empty()) brace_items.push_back(item);
                 }
                 
                 // Join items
                 std::string joined;
                 for(size_t i=0; i<brace_items.size(); ++i) {
                     if (i > 0) joined += ",";
                     joined += brace_items[i];
                 }
                 
                 processed_content += multiline_prefix + joined + "\n";
                 in_brace_block = false;
                 brace_items.clear();
                 multiline_prefix.clear();
            } else {
                if (!trimmed.empty()) {
                    brace_items.push_back(trimmed);
                }
            }
            continue;
        }

        // Check for start of multiline value or brace block (a comment line never starts one)
        const std::string line_start = trim(line);
        const bool is_comment = !line_start.empty() && (line_start[0] == '#' || line_start[0] == ';');
        size_t eq_pos = line.find('=');
        if (eq_pos != std::string::npos && !is_comment) {
            std::string value_part = line.substr(eq_pos + 1);
            size_t first_nonspace = value_part.find_first_not_of(" \t");
            
            // Check for """
            if (first_nonspace != std::string::npos &&
                value_part.substr(first_nonspace, 3) == "\"\"\"") {
                // Start of multiline value
                in_multiline_quote = true;
                multiline_prefix = line.substr(0, eq_pos + 1) + " ";
                // Check if closing """ is on the same line
                size_t close_pos = value_part.find("\"\"\"", first_nonspace + 3);
                if (close_pos != std::string::npos) {
                    // Single line with """ ... """
                    multiline_accumulator = value_part.substr(first_nonspace + 3, close_pos - first_nonspace - 3);
                    processed_content += multiline_prefix;
                    for (char c : multiline_accumulator) {
                        if (c == '\n') {
                            processed_content += "\x01n";
                        } else if (c == '\\') {
                            processed_content += "\x01\\";
                        } else {
                            processed_content += c;
                        }
                    }
                    processed_content += "\n";
                    in_multiline_quote = false;
                    multiline_accumulator.clear();
                    multiline_prefix.clear();
                } else {
                    // Text after the opening quotes on the same line is the start of the value
                    const std::string first_line = value_part.substr(first_nonspace + 3);
                    if (!trim(first_line).empty()) multiline_accumulator = first_line + "\n";
                }
                continue;
            }
            
            // Check for {
            // Ignore comments in value part
            std::string no_comment = value_part;
            size_t comment_pos = value_part.find('#');
            if (comment_pos != std::string::npos) no_comment = value_part.substr(0, comment_pos);
            
            if (trim(no_comment) == "{") {
                in_brace_block = true;
                multiline_prefix = line.substr(0, eq_pos + 1) + " ";
                continue;
            }
        }
        
        // Normal line, pass through
        processed_content += line + "\n";
    }

    return processed_content;
}

std::vector<std::string> BuildscriptParser::split(const std::string& str, char delim) {
    std::vector<std::string> tokens;
    std::stringstream ss(str);
    std::string token;
    while (std::getline(ss, token, delim)) {
        std::string trimmed = trim(token);
        if (!trimmed.empty()) {
            tokens.push_back(trimmed);
        }
    }
    return tokens;
}

std::pair<std::string, bool> BuildscriptParser::parse_filename_with_condition(const std::string& entry) {
    std::string trimmed = trim(entry);
    if (trimmed.empty()) return {"", false};

    bool include = true;
    std::string path = trimmed;

    // Check for condition [condition] at the end
    if (trimmed.back() == ']') {
        size_t open_bracket = trimmed.find_last_of('[');
        if (open_bracket != std::string::npos) {
            std::string condition = trimmed.substr(open_bracket + 1, trimmed.size() - open_bracket - 2);
            path = trim(trimmed.substr(0, open_bracket));
            include = evaluate_condition(condition).should_execute;
        }
    }

    // Remove quotes if present
    if (path.size() >= 2 && path.front() == '"' && path.back() == '"') {
        path = path.substr(1, path.size() - 2);
    }

    return {path, include};
}

// Extended version that also returns the condition string (for override tracking)
std::tuple<std::string, std::string, bool>
BuildscriptParser::parse_filename_with_condition_extended(const std::string& entry) {
    std::string trimmed = trim(entry);
    if (trimmed.empty()) return {"", "", false};

    bool include = true;
    std::string path = trimmed;
    std::string condition;

    // Check for condition [condition] at the end
    if (trimmed.back() == ']') {
        size_t open_bracket = trimmed.find_last_of('[');
        if (open_bracket != std::string::npos) {
            condition = trimmed.substr(open_bracket + 1, trimmed.size() - open_bracket - 2);
            path = trim(trimmed.substr(0, open_bracket));
            include = evaluate_condition(condition).should_execute;
        }
    }

    // Remove quotes if present
    if (path.size() >= 2 && path.front() == '"' && path.back() == '"') {
        path = path.substr(1, path.size() - 2);
    }

    return {path, condition, include};
}

// Helper to check if a path contains wildcard characters
static bool is_wildcard_path(const std::string& path) {
    return path.find('*') != std::string::npos;
}

std::vector<std::string> BuildscriptParser::expand_wildcards(const std::string& pattern,
                                                              const std::string& base_path) {
    std::vector<std::string> result;

    // Check if pattern includes ** for recursive search
    bool recursive = pattern.find("**") != std::string::npos;

    std::string dir;
    std::string file_pattern;

    if (recursive) {
        // Extract the base directory (part before **)
        size_t star_pos = pattern.find("**");
        std::string prefix = pattern.substr(0, star_pos);

        // Remove trailing slash/backslash from prefix
        while (!prefix.empty() && (prefix.back() == '/' || prefix.back() == '\\')) {
            prefix.pop_back();
        }

        // Get the file pattern (part after **)
        std::string suffix = pattern.substr(star_pos + 2);
        // Remove leading slash/backslash from suffix
        while (!suffix.empty() && (suffix.front() == '/' || suffix.front() == '\\')) {
            suffix.erase(0, 1);
        }

        // Directory is the prefix, file pattern is the filename part of suffix
        dir = prefix.empty() ? "." : prefix;
        fs::path suffix_path(suffix);
        file_pattern = suffix_path.filename().string();
    } else {
        // Relative to base_path, which is joined below (as for the recursive case)
        fs::path pattern_path(pattern);
        dir = pattern_path.parent_path().string();
        file_pattern = pattern_path.filename().string();
    }

    if (dir.empty()) dir = ".";

    // Check if this is a wildcard pattern
    if (file_pattern.find('*') == std::string::npos) {
        // Not a wildcard, just return the path
        result.push_back(pattern);
        return result;
    }

    // Convert wildcard to regex
    std::string regex_pattern = file_pattern;
    // Escape special regex characters except *
    for (size_t i = 0; i < regex_pattern.size(); ++i) {
        char c = regex_pattern[i];
        if (c == '.' || c == '+' || c == '?' || c == '[' || c == ']' ||
            c == '(' || c == ')' || c == '{' || c == '}' || c == '^' || c == '$') {
            regex_pattern.insert(i, "\\");
            ++i;
        } else if (c == '*') {
            regex_pattern.replace(i, 1, ".*");
            ++i;
        }
    }

    std::regex re(regex_pattern, std::regex::icase);

    try {
        fs::path search_dir = fs::path(base_path) / dir;
        if (fsio::exists(search_dir)) {
            if (recursive) {
                for (const auto& entry : fs::recursive_directory_iterator(fsio::io(search_dir))) {
                    if (entry.is_regular_file()) {
                        std::string filename = entry.path().filename().string();
                        if (std::regex_match(filename, re)) {
                            // Make path relative to base_path
                            std::string rel_path = fsio::relative(fsio::logical(entry.path()), base_path).string();
                            result.push_back(rel_path);
                        }
                    }
                }
            } else {
                for (const auto& entry : fs::directory_iterator(fsio::io(search_dir))) {
                    if (entry.is_regular_file()) {
                        std::string filename = entry.path().filename().string();
                        if (std::regex_match(filename, re)) {
                            // Make path relative to base_path
                            std::string rel_path = fsio::relative(fsio::logical(entry.path()), base_path).string();
                            result.push_back(rel_path);
                        }
                    }
                }
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "Warning: Error expanding wildcard " << pattern << ": " << e.what() << "\n";
    }
    
    return result;
}

std::string BuildscriptParser::resolve_path(const std::string& path, const std::string& base_path) {
    if (contains_msbuild_macro(path)) {
        return path;
    }

    // Check if original path has trailing slash/backslash
    bool has_trailing_slash = !path.empty() && (path.back() == '/' || path.back() == '\\');

#ifdef _WIN32
    // Preserve Unix absolute paths in cross-platform buildscripts instead of
    // interpreting them as drive-relative Windows paths.
    if (!path.empty() && path[0] == '/' && (path.size() == 1 || path[1] != '/')) {
        return path;
    }
#endif

    // Resolve path relative to base_path to get absolute path
    fs::path abs_path;
    if (fs::path(path).is_absolute()) {
        abs_path = path;
    } else {
        abs_path = fs::path(base_path) / path;
    }

    // Normalize the path
    try {
        abs_path = fsio::canonical(abs_path);
    } catch (...) {
        // If canonical fails (file doesn't exist yet), use absolute path
        abs_path = fs::absolute(abs_path).lexically_normal();
    }

    std::string result = abs_path.string();

    // Preserve trailing slash if original had one
    if (has_trailing_slash && !result.empty() && result.back() != '\\' && result.back() != '/') {
        result += '\\';
    }

    return result;
}

SourceFile* BuildscriptParser::find_or_create_source(const std::string& path, ParseState& state) {
    if (!state.current_project) return nullptr;

    return find_or_create_resolved_source(resolve_path(path, state.base_path), state);
}

SourceFile* BuildscriptParser::find_or_create_resolved_source(const std::string& abs_path_str, ParseState& state) {
    auto& projects = state.solution->projects;
    if (state.source_indices.size() < projects.size()) state.source_indices.resize(projects.size());
    auto& index = state.source_indices[state.current_project - projects.data()];
    auto& sources = state.current_project->sources;
    auto [entry, inserted] = index.try_emplace(abs_path_str, sources.size());
    std::string active_filter = state.get_current_file_filter_path();
    if (!inserted) {
        auto& src = sources[entry->second];
        if (!active_filter.empty()) src.filter = active_filter;
        return &src;
    }

    // Create new entry with absolute path
    auto& src = sources.emplace_back();
    src.path = abs_path_str;
    src.type = get_file_type(abs_path_str);
    src.filter = active_filter;
    return &src;
}

void BuildscriptParser::set_variables(const std::map<std::string, std::string>& vars) {
    initial_variables_ = vars;
}

Solution BuildscriptParser::parse(const std::string& filepath) {
    std::ifstream file(fsio::io(filepath));
    if (!file.is_open()) {
        throw std::runtime_error("Cannot open buildscript: " + filepath);
    }

    std::stringstream buffer;
    buffer << file.rdbuf();

    fs::path base = fs::path(filepath).parent_path();

    Solution solution = parse_string(buffer.str(), base.empty() ? "." : base.string());

    // Track the initial file as included
    solution.name = solution.name.empty() && !solution.projects.empty()
                    ? solution.projects[0].name
                    : solution.name;

    return solution;
}

// Insert the entries of `defaults` that `target` lacks at the front of `target`, keeping their order.
static void merge_missing_entries_front(std::vector<std::string>& target, const std::vector<std::string>& defaults) {
    std::vector<std::string> missing;
    for (const auto& entry : defaults) {
        if (std::find(target.begin(), target.end(), entry) == target.end()) missing.push_back(entry);
    }
    target.insert(target.begin(), missing.begin(), missing.end());
}

Solution BuildscriptParser::parse_string(const std::string& content, const std::string& base_path) {
    Solution solution;
    solution.uuid = generate_uuid();
    // Initialize with defaults - these will be updated if [config:...] sections are discovered
    solution.configurations = defaults::configurations();
    solution.platforms = defaults::platforms();

    ParseState state;
    state.solution = &solution;
    state.base_path = base_path;
    state.variables = initial_variables_;

    // Pre-process content to handle multiline values (""")
    std::string processed_content = preprocess_multiline(content);

    // Parse the processed content
    std::istringstream stream(processed_content);
    std::string line;

    while (std::getline(stream, line)) {
        state.line_number++;
        parse_line(line, state);
    }

    // Update configurations from discovered [config:...] sections
    // (this is redundant if configs were discovered, since they're updated immediately,
    // but ensures the final state is correct)
    if (state.user_defined_config_sections &&
        !state.discovered_configs.empty() && !state.discovered_platforms.empty()) {
        solution.configurations = std::vector<std::string>(
            state.discovered_configs.begin(),
            state.discovered_configs.end()
        );
        solution.platforms = std::vector<std::string>(
            state.discovered_platforms.begin(),
            state.discovered_platforms.end()
        );
    }
    // If no configs were discovered, defaults (set at initialization) remain

    // Set default solution name if not specified
    if (solution.name.empty() && !solution.projects.empty()) {
        solution.name = solution.projects[0].name;
    }

    // Collect solution folders from projects (including intermediate parents for nesting)
    std::set<std::string> folder_paths;
    for (const auto& project : solution.projects) {
        if (!project.solution_folder.empty()) {
            std::string path = project.solution_folder;
            while (!path.empty()) {
                folder_paths.insert(path);
                size_t last_slash = path.rfind('/');
                if (last_slash == std::string::npos) break;
                path = path.substr(0, last_slash);
            }
        }
    }
    for (const auto& path : folder_paths) {
        SolutionFolder sf;
        size_t last_slash = path.rfind('/');
        sf.name = (last_slash == std::string::npos) ? path : path.substr(last_slash + 1);
        sf.path = path;
        sf.parent = (last_slash == std::string::npos) ? std::string() : path.substr(0, last_slash);
        sf.uuid = generate_stable_uuid("solution-folder:" + path);
        solution.folders.push_back(sf);
    }

    // Phase 1: Apply template inheritance
    for (auto& project : solution.projects) {
        // First pass: Mark configurations that are used as templates
        for (const auto& [derived_key, template_name] : state.config_templates) {
            // Check if this template is used as a base for any derived config
            // Mark all matching template config keys as templates
            for (auto& [config_key, cfg] : project.configurations) {
                auto [config_name, platform] = parse_config_key(config_key);

                // Check if this config matches the template name
                if (config_name == template_name || config_key == template_name) {
                    cfg.is_template = true;
                }
            }
        }

        // Second pass: Apply template inheritance to derived configurations
        for (const auto& pending_config : state.pending_template_applications) {
            // Determine if this is a config-only or config|platform key
            size_t pipe_pos = pending_config.find('|');

            if (pipe_pos == std::string::npos) {
                // Template applies to all platforms (e.g., [config:Test] : Template:Release)
                std::string config_name = pending_config;
                std::string template_name = state.config_templates[config_name];

                // Apply to each platform
                for (const auto& platform : solution.platforms) {
                    std::string derived_key = config_name + "|" + platform;
                    std::string template_key = template_name.find('|') != std::string::npos
                        ? template_name : template_name + "|" + platform;

                    // Fallback: if platform-specific template isn't explicitly defined, try any platform
                    if (!state.explicitly_defined_config_keys.count(template_key)) {
                        // Prefer explicitly-defined configs (not auto-created stubs)
                        bool found = false;
                        for (const auto& [cfg_key, cfg_val] : project.configurations) {
                            auto [cname, cplatform] = parse_config_key(cfg_key);
                            if (cname == template_name && state.explicitly_defined_config_keys.count(cfg_key)) {
                                template_key = cfg_key; found = true; break;
                            }
                        }
                        // Fall back to any matching config if no explicitly-defined one found
                        if (!found && project.configurations.find(template_key) == project.configurations.end()) {
                            for (const auto& [cfg_key, cfg_val] : project.configurations) {
                                auto [cname, cplatform] = parse_config_key(cfg_key);
                                if (cname == template_name) { template_key = cfg_key; break; }
                            }
                        }
                    }

                    apply_template(project, derived_key, template_key, state);
                }
            } else {
                // Template applies to specific config|platform (e.g., [config:Test|Win32] : Template:Release)
                std::string template_name = state.config_templates[pending_config];

                // Find matching template key - need to extract platform from pending_config
                auto [config, platform] = parse_config_key(pending_config);
                // A template written as Config|Platform (Template:Release|x64) names the exact cell
                // to copy, which allows a different platform than the derived configuration.
                std::string template_key = template_name.find('|') != std::string::npos
                    ? template_name : template_name + "|" + platform;

                // Fallback: if platform-specific template isn't explicitly defined, try any platform
                if (!state.explicitly_defined_config_keys.count(template_key)) {
                    // Prefer explicitly-defined configs (not auto-created stubs)
                    bool found = false;
                    for (const auto& [cfg_key, cfg_val] : project.configurations) {
                        auto [cname, cplatform] = parse_config_key(cfg_key);
                        if (cname == template_name && state.explicitly_defined_config_keys.count(cfg_key)) {
                            template_key = cfg_key; found = true; break;
                        }
                    }
                    // Fall back to any matching config if no explicitly-defined one found
                    if (!found && project.configurations.find(template_key) == project.configurations.end()) {
                        for (const auto& [cfg_key, cfg_val] : project.configurations) {
                            auto [cname, cplatform] = parse_config_key(cfg_key);
                            if (cname == template_name) { template_key = cfg_key; break; }
                        }
                    }
                }

                apply_template(project, pending_config, template_key, state);
            }
        }
    }

    // Phase 1.7: Apply project-level defaults to configs that were discovered after
    // project-level settings were parsed (e.g., custom config names not pre-declared
    // in [solution]). Uses "copy-if-empty" semantics so config-section values take precedence.
    for (auto& project : solution.projects) {
        const Configuration& defs = project.project_level_defaults;
        for (const auto& config_key : solution.get_config_keys()) {
            auto& cfg = project.configurations[config_key];
            auto& cl = cfg.cl_compile;
            const auto& d = defs.cl_compile;

            // Scalar settings: copy if not already set by eager project-level or config-section
            if (cfg.character_set.empty() && !defs.character_set.empty())
                cfg.character_set = defs.character_set;
            if (cfg.platform_toolset.empty() && !defs.platform_toolset.empty())
                cfg.platform_toolset = defs.platform_toolset;
            if (cfg.windows_target_platform_version.empty() && !defs.windows_target_platform_version.empty())
                cfg.windows_target_platform_version = defs.windows_target_platform_version;
            if (cfg.target_name.empty() && !defs.target_name.empty())
                cfg.target_name = defs.target_name;
            if (cfg.target_ext.empty() && !defs.target_ext.empty())
                cfg.target_ext = defs.target_ext;
            if (cfg.out_dir.empty() && !defs.out_dir.empty())
                cfg.out_dir = defs.out_dir;
            if (cfg.int_dir.empty() && !defs.int_dir.empty())
                cfg.int_dir = defs.int_dir;
            if (cfg.config_type.empty() && !defs.config_type.empty())
                cfg.config_type = defs.config_type;

            if (cl.warning_level.empty() && !d.warning_level.empty())
                cl.warning_level = d.warning_level;
            if (cl.exception_handling.empty() && !d.exception_handling.empty())
                cl.exception_handling = d.exception_handling;
            if (cl.language_standard.empty() && !d.language_standard.empty())
                cl.language_standard = d.language_standard;
            if (cl.error_reporting.empty() && !d.error_reporting.empty())
                cl.error_reporting = d.error_reporting;
            if (cl.additional_options.empty() && !d.additional_options.empty())
                cl.additional_options = d.additional_options;
            if (cl.objcxx_flags.empty() && !d.objcxx_flags.empty())
                cl.objcxx_flags = d.objcxx_flags;
            merge_bool_settings(cfg, defs, false);
            if (!cl.support_just_my_code.has_value())
                cl.support_just_my_code = d.support_just_my_code;
            if (!cl.utf8_source.has_value() && d.utf8_source.has_value())
                cl.utf8_source = d.utf8_source;

            // Vector settings: copy if empty. Lists that accumulate (includes, libs, libdirs) get the
            // project-level entries they are missing in front, so a [config:...] section that adds its
            // own entries to a configuration discovered after the project settings still keeps them.
            merge_missing_entries_front(cl.additional_include_directories, d.additional_include_directories);
            if (cl.forced_include_files.empty() && !d.forced_include_files.empty())
                cl.forced_include_files = d.forced_include_files;
            if (cl.disable_specific_warnings.empty() && !d.disable_specific_warnings.empty())
                cl.disable_specific_warnings = d.disable_specific_warnings;

            merge_missing_entries_front(cfg.link.additional_dependencies, defs.link.additional_dependencies);
            merge_missing_entries_front(cfg.link.additional_library_directories, defs.link.additional_library_directories);
            if (cfg.link.additional_options.empty() && !defs.link.additional_options.empty())
                cfg.link.additional_options = defs.link.additional_options;
            if (!cfg.link.randomized_base_address.has_value() && defs.link.randomized_base_address.has_value())
                cfg.link.randomized_base_address = defs.link.randomized_base_address;
            if (!cfg.link.strip.has_value() && defs.link.strip.has_value())
                cfg.link.strip = defs.link.strip;
            if (cfg.link.debug_symbols.empty() && !defs.link.debug_symbols.empty())
                cfg.link.debug_symbols = defs.link.debug_symbols;
            // Architecture blocks of the project body also reach cells declared after them (e.g. by a
            // [config:*|Android] section); never Visual Studio cells, which take if(x64)-style routing.
            if (cfg.arch_settings.empty() && !defs.arch_settings.empty() &&
                !is_windows_platform(parse_config_key(config_key).second))
                cfg.arch_settings = defs.arch_settings;
            // Likewise the project's `simd` (Visual Studio cells keep "cells that exist when the line is read").
            if (cl.enhanced_instruction_set.empty() && !d.enhanced_instruction_set.empty() &&
                !is_windows_platform(parse_config_key(config_key).second))
                cl.enhanced_instruction_set = d.enhanced_instruction_set;
        }
    }

    // Phase 2: Ensure all projects have configurations set up and apply defaults.
    // These defaults depend only on the configuration name (Debug / Release / other),
    // never on whether the buildscript contains [config:...] sections.
    for (auto& project : solution.projects) {
        for (const auto& config_key : solution.get_config_keys()) {
            auto& cfg = project.configurations[config_key];
            auto [config, platform] = parse_config_key(config_key);

            // Set defaults if not already set
            // Note: platform_toolset is left empty if not specified - will be set by
            // generator based on detected Visual Studio installation
            if (cfg.windows_target_platform_version.empty()) {
                cfg.windows_target_platform_version = defaults::kWindowsSdkVersion;
            }
            if (cfg.character_set.empty()) {
                cfg.character_set = defaults::kCharacterSet;
            }

            // Set use_debug_libraries based on config name if not explicitly set
            bool is_debug = (config == "Debug");
            if (is_debug) {
                cfg.use_debug_libraries = true;
            }

            // Set default optimization and other settings if not already set
            if (cfg.cl_compile.optimization.empty()) {
                cfg.cl_compile.optimization = defaults::optimization(is_debug);
            }

            if (cfg.cl_compile.runtime_library.empty()) {
                cfg.cl_compile.runtime_library = defaults::runtime_library(is_debug);
            }

            if (cfg.cl_compile.debug_information_format.empty()) {
                cfg.cl_compile.debug_information_format =
                    defaults::debug_information_format(is_debug, platform);
            }

            if (config == "Debug") {
                if (!cfg.explicit_bools.count("link.generate_debug_info"))
                    cfg.link.generate_debug_info = true;
                if (!cfg.explicit_bools.count("link_incremental"))
                    cfg.link_incremental = true;
            } else {
                if (config == "Release" && !cfg.explicit_bools.count("link.generate_debug_info"))
                    cfg.link.generate_debug_info = true;  // Release keeps a .pdb like the VS template
                if (!cfg.cl_compile.function_level_linking.has_value())
                    cfg.cl_compile.function_level_linking = true;
                if (!cfg.cl_compile.intrinsic_functions.has_value())
                    cfg.cl_compile.intrinsic_functions = true;
                if (!cfg.link.enable_comdat_folding.has_value())
                    cfg.link.enable_comdat_folding = true;
                if (!cfg.link.optimize_references.has_value())
                    cfg.link.optimize_references = true;
            }

            // Don't automatically add library ignore lists - preserve what's in the buildscript
            // Users can manually specify ignore_libs if needed
        }

        // Apply solution-level preprocessor definitions to ALL projects and configurations
        if (!solution.solution_level_preprocessor_definitions.empty()) {
            for (const auto& config_key : solution.get_config_keys()) {
                auto& defines = project.configurations[config_key].cl_compile.preprocessor_definitions;
                defines.insert(defines.begin(),
                              solution.solution_level_preprocessor_definitions.begin(),
                              solution.solution_level_preprocessor_definitions.end());
            }
        }
        // Apply per-config solution-level defines (e.g., defines[Win32] in [solution])
        for (const auto& [cfg_key, defs] : solution.solution_level_preprocessor_definitions_per_config) {
            if (project.configurations.count(cfg_key)) {
                auto& defines = project.configurations[cfg_key].cl_compile.preprocessor_definitions;
                defines.insert(defines.end(), defs.begin(), defs.end());
            }
        }

        // Apply the solution-level utf8 default to every configuration that did not set utf8
        // itself (project-level, [config:...] and template values were resolved above and win).
        if (solution.solution_level_utf8_source.has_value()) {
            for (const auto& config_key : solution.get_config_keys()) {
                auto& utf8 = project.configurations[config_key].cl_compile.utf8_source;
                if (!utf8.has_value()) utf8 = solution.solution_level_utf8_source;
            }
        }

        // Apply project-level preprocessor definitions to ALL final configurations
        // This ensures defines are present even if configs were discovered after parsing project settings
        if (!project.project_level_preprocessor_definitions.empty()) {
            for (const auto& config_key : solution.get_config_keys()) {
                auto& defines = project.configurations[config_key].cl_compile.preprocessor_definitions;
                // Insert project-level defines at the beginning (they should come before config-specific ones)
                defines.insert(defines.begin(),
                              project.project_level_preprocessor_definitions.begin(),
                              project.project_level_preprocessor_definitions.end());
            }
        }

        // Ensure config_type is consistent across all configurations
        // This handles the case where project-level 'type' was set before all configs were discovered
        std::string project_type;
        for (const auto& [key, cfg] : project.configurations) {
            if (!cfg.config_type.empty()) {
                project_type = cfg.config_type;
                break;
            }
        }
        if (!project_type.empty()) {
            for (auto& [key, cfg] : project.configurations) {
                if (cfg.config_type.empty()) {
                    cfg.config_type = project_type;
                }
            }
        }
    }

    // Phase 2.5: Create synthetic projects for found packages
    // This allows target_link_libraries(PackageName) to automatically resolve
    // includes, libs, and libdirs from find_package() results
    for (const auto& [pkg_name, pkg_result] : solution.found_packages) {
        // Skip if a real project with this name already exists
        bool exists = false;
        for (const auto& p : solution.projects) {
            if (p.name == pkg_name) { exists = true; break; }
        }
        if (exists) continue;

        Project pkg_project;
        pkg_project.name = pkg_name;
        pkg_project.is_package_project = true;

        // Split semicolon-separated values into vectors
        if (!pkg_result.include_dirs.empty()) {
            pkg_project.public_includes = split(pkg_result.include_dirs, ';');
        }
        if (!pkg_result.libraries.empty()) {
            pkg_project.public_libs = split(pkg_result.libraries, ';');
        }

        // Handle per-platform library directories
        bool has_x86 = !pkg_result.library_dirs.empty();
        bool has_x64 = !pkg_result.library_dirs_x64.empty();

        if (has_x86 && has_x64) {
            // Both architectures: use per-config libdirs
            auto x86_dirs = split(pkg_result.library_dirs, ';');
            auto x64_dirs = split(pkg_result.library_dirs_x64, ';');
            for (const auto& config : solution.configurations) {
                pkg_project.public_libdirs_per_config[config + "|Win32"] = x86_dirs;
                pkg_project.public_libdirs_per_config[config + "|x64"] = x64_dirs;
            }
        } else if (has_x86) {
            // Single architecture: use all-config libdirs
            pkg_project.public_libdirs = split(pkg_result.library_dirs, ';');
        } else if (has_x64) {
            pkg_project.public_libdirs = split(pkg_result.library_dirs_x64, ';');
        }

        solution.projects.push_back(std::move(pkg_project));
    }

    // Phase 2.75: For interface/header-only projects, promote local libdirs to public_libdirs.
    // Interface projects don't build anything themselves — everything they define is for consumers.
    // Without this, libdirs set via find_package() in interface projects won't propagate.
    for (auto& proj : solution.projects) {
        bool is_interface = false;
        for (const auto& [key, cfg] : proj.configurations) {
            if (cfg.config_type == "Utility") {
                is_interface = true;
                break;
            }
        }
        if (!is_interface) continue;

        for (const auto& [config_key, cfg] : proj.configurations) {
            for (const auto& dir : cfg.link.additional_library_directories) {
                if (std::find(proj.public_libdirs.begin(), proj.public_libdirs.end(), dir)
                    == proj.public_libdirs.end()) {
                    proj.public_libdirs.push_back(dir);
                }
            }
        }
    }

    // Phase 3: Propagate public_includes, public_libs, and public_defines from dependencies
    // This must happen after all projects are parsed and defaults are applied
    propagate_target_link_libraries(solution);

    // A cloned external_cmake source defaults to <buildscript dir>/build/_external/<Name>/source, an
    // absolute location so that public_includes can name headers inside it.
    for (auto& project : solution.projects) {
        auto& ext = project.external_cmake;
        if (ext.git_url.empty() || !ext.checkout_dir.empty()) continue;
        ext.checkout_dir = (fs::absolute(fs::path(project.buildscript_path.empty() ? "." : project.buildscript_path)) /
                            "build" / "_external" / project.name / "source").lexically_normal().string();
    }

    // Phase 4: Apply per-project platform filters (the project-level `platforms` key). Done last
    // because earlier phases create a configuration for every cell of the solution matrix.
    for (const auto& project : solution.projects) {
        for (const auto& [key, cfg] : project.configurations) {
            (void)cfg;
            if (is_android_platform(parse_config_key(key).second)) solution.android_configurations_declared = true;
        }
    }
    for (auto& project : solution.projects) {
        // An APK only exists for Android.
        if (project.platform_filter.empty() && !project.configurations.empty() &&
            std::all_of(project.configurations.begin(), project.configurations.end(),
                        [](const auto& entry) { return entry.second.config_type == "AndroidApk"; })) {
            project.platform_filter = {"Android"};
        }
        if (project.platform_filter.empty()) continue;
        for (auto it = project.configurations.begin(); it != project.configurations.end();) {
            const std::string platform = parse_config_key(it->first).second;
            if (project_supports_platform(project, platform)) {
                ++it;
            } else {
                it = project.configurations.erase(it);
            }
        }
    }

    solution.variables = state.variables;
    return solution;
}

void BuildscriptParser::parse_line(const std::string& line, ParseState& state) {
    std::string trimmed = trim(line);

    // If we're accumulating a uses_pch() call, continue accumulating
    if (state.in_uses_pch) {
        state.uses_pch_accumulator += " " + trimmed;
        if (parens_balanced(state.uses_pch_accumulator)) {
            // Function call complete, parse it
            parse_uses_pch(state.uses_pch_accumulator, state);
            state.uses_pch_accumulator.clear();
            state.in_uses_pch = false;
        }
        return;
    }

    // If we're accumulating a target_link_libraries() call, continue accumulating
    if (state.in_target_link_libraries) {
        state.target_link_libraries_accumulator += " " + trimmed;
        if (parens_balanced(state.target_link_libraries_accumulator)) {
            // Function call complete, parse it
            apply_target_link_libraries(state.target_link_libraries_accumulator, *state.current_project,
                                        state.get_platform_scope());
            state.target_link_libraries_accumulator.clear();
            state.in_target_link_libraries = false;
        }
        return;
    }

    // Skip empty lines and comments
    if (trimmed.empty() || trimmed[0] == '#' || trimmed[0] == ';') {
        return;
    }

    // Check for if statement
    if (trimmed.rfind("if", 0) == 0) {
        size_t start_paren = trimmed.find('(');
        size_t end_paren = trimmed.rfind(')');
        size_t brace_pos = trimmed.rfind('{');

        if (start_paren != std::string::npos && end_paren != std::string::npos) {
            std::string condition = trimmed.substr(start_paren + 1, end_paren - start_paren - 1);
            auto result = evaluate_condition(condition);
            // An architecture block of a Windows target selects that platform's cells; it is skipped
            // when the solution has no such platform, so it never adds a platform to the projects.
            if (result.architecture && !result.platform_filter.empty() && state.solution) {
                const auto& platforms = state.solution->platforms;
                const bool listed = std::any_of(platforms.begin(), platforms.end(), [&](const std::string& p) {
                    return to_lower(normalize_platform(p)) == to_lower(result.platform_filter);
                });
                if (!listed) result.should_execute = false;
            }
            bool cond_met = result.should_execute;
            bool parent_exec = state.is_executing();

            if (brace_pos != std::string::npos && brace_pos > end_paren) {
                // Brace on same line: if(condition) {
                state.conditional_stack.push_back({parent_exec && cond_met, cond_met, 0, result.platform_filter,
                                                   result.arch_scope});
            } else {
                // No brace on this line: if(condition) - wait for { on next line
                state.pending_if_condition = true;
                state.pending_if_result = cond_met;
                state.pending_if_platform_filter = result.platform_filter;
                state.pending_if_arch_scope = result.arch_scope;
            }
            return;
        }
    }

    // Handle opening brace for pending if condition (brace on next line)
    if (trimmed == "{" && state.pending_if_condition) {
        bool parent_exec = state.is_executing();
        state.conditional_stack.push_back({parent_exec && state.pending_if_result, state.pending_if_result, 0,
                                           state.pending_if_platform_filter, state.pending_if_arch_scope});
        state.pending_if_condition = false;
        state.pending_if_platform_filter.clear();
        state.pending_if_arch_scope.clear();
        return;
    }

    // Handle opening brace for pending folder block (brace on next line)
    if (trimmed == "{" && state.pending_folder_brace) {
        state.push_folder(state.pending_folder_name, state.pending_folder_kind);
        state.pending_folder_brace = false;
        state.pending_folder_name.clear();
        state.pending_folder_kind = ParseState::FolderKind::Solution;
        return;
    }

    // Handle skipping (must be done before other checks)
    if (!state.is_executing()) {
        // Track nested braces to handle if blocks or other blocks inside skipped code
        if (trimmed.find('{') != std::string::npos) {
             state.conditional_stack.back().ignored_brace_depth++;
        }
        if (trimmed.find('}') != std::string::npos) {
             if (state.conditional_stack.back().ignored_brace_depth > 0) {
                 state.conditional_stack.back().ignored_brace_depth--;
             } else {
                 state.conditional_stack.pop_back();
             }
        }
        return;
    }

    // Check for folder() block
    if (trimmed.rfind("folder", 0) == 0 && trimmed.find('(') != std::string::npos) {
        size_t start_paren = trimmed.find('(');
        size_t end_paren = trimmed.rfind(')');
        if (start_paren != std::string::npos && end_paren != std::string::npos && end_paren > start_paren) {
            std::string folder_name = trim(trimmed.substr(start_paren + 1, end_paren - start_paren - 1));
            // Strip quotes
            if (folder_name.size() >= 2 && folder_name.front() == '"' && folder_name.back() == '"')
                folder_name = folder_name.substr(1, folder_name.size() - 2);

            ParseState::FolderKind folder_kind =
                state.current_section == ParseState::SectionContext::Project
                    ? ParseState::FolderKind::FileFilter
                    : ParseState::FolderKind::Solution;

            size_t brace_pos = trimmed.rfind('{');
            if (brace_pos != std::string::npos && brace_pos > end_paren) {
                state.push_folder(folder_name, folder_kind);
            } else {
                state.pending_folder_brace = true;
                state.pending_folder_name = folder_name;
                state.pending_folder_kind = folder_kind;
            }
            return;
        }
    }

    // Check for closing brace }
    if (trimmed == "}") {
        if (state.in_file_properties) {
             state.in_file_properties = false;
             state.file_properties_files.clear();
             return;
        }

        // Folder block closing (when the folder was opened inside the innermost if() block)
        if (state.innermost_block_is_folder()) {
            state.pop_folder();
            return;
        }

        if (!state.conditional_stack.empty()) {
             state.conditional_stack.pop_back();
             return;
        }
    }

    // Check for section headers (including template syntax like [config:X] : Template:Y)
    if (trimmed[0] == '[') {
        size_t bracket_end = trimmed.find(']');
        if (bracket_end != std::string::npos) {
            std::string after = trim(trimmed.substr(bracket_end + 1));
            if (after.empty() || after.find(": Template:") == 0 || after.find(":Template:") == 0) {
                parse_section(trimmed, state);
                return;
            }
        }
    }

    // Check for file_properties() function call
    if (trimmed.find("file_properties(") == 0) {
        if (!state.current_project) {
            std::cerr << "Warning: file_properties() outside of project context at line " << state.line_number << "\n";
            return;
        }

        // Extract file list between parentheses
        size_t start_paren = trimmed.find('(');
        size_t end_paren = trimmed.rfind(')');
        if (start_paren != std::string::npos && end_paren != std::string::npos && end_paren > start_paren) {
            std::string content = trimmed.substr(start_paren + 1, end_paren - start_paren - 1);
            auto file_paths = split(content, ',');

            state.file_properties_files.clear();
            for (const auto& file_path : file_paths) {
                std::string path = trim(file_path);
                if (!path.empty()) {
                    SourceFile* src = find_or_create_source(path, state);
                    if (src) state.file_properties_files.push_back(src->path);
                }
            }

            // Check if the line ends with {
            size_t brace_pos = trimmed.find('{', end_paren);
            if (brace_pos != std::string::npos) {
                state.in_file_properties = true;
                state.current_file = nullptr;  // Clear current file since we're setting multiple files
            }
        }
        return;
    }

    // Check for set_file_properties() function call
    if (trimmed.find("set_file_properties(") == 0) {
        if (!state.current_project) {
            std::cerr << "Warning: set_file_properties() outside of project context at line " << state.line_number << "\n";
            return;
        }

        // Extract file path (first argument before comma)
        size_t start_paren = trimmed.find('(');
        size_t comma_pos = trimmed.find(',', start_paren);
        if (start_paren != std::string::npos && comma_pos != std::string::npos) {
            std::string file_path = trim(trimmed.substr(start_paren + 1, comma_pos - start_paren - 1));
            if (!file_path.empty()) {
                state.set_file_properties_file = find_or_create_source(file_path, state);
                state.in_set_file_properties = true;
                state.current_file = nullptr;  // Clear current file context

                // Settings on the opening line, and the closing ')' of the single-line form
                std::string rest = trimmed.substr(comma_pos + 1);
                const bool single_line = parens_balanced(trimmed) && rest.rfind(')') != std::string::npos;
                if (single_line) rest = rest.substr(0, rest.rfind(')'));
                std::vector<std::pair<std::string, std::string>> settings;
                for (const auto& part : split(rest, ',')) {
                    const size_t eq = part.find('=');
                    if (eq != std::string::npos) {
                        settings.emplace_back(trim(part.substr(0, eq)), trim(part.substr(eq + 1)));
                    } else if (!settings.empty()) {
                        settings.back().second += ", " + part;  // a list value such as defines = A, B
                    }
                }
                for (const auto& [setting_key, setting_value] : settings) {
                    parse_key_value(setting_key, setting_value, state);
                }
                if (single_line) {
                    state.in_set_file_properties = false;
                    state.set_file_properties_file = nullptr;
                }
            }
        }
        return;
    }

    // Check for closing paren of set_file_properties() block
    if (state.in_set_file_properties && trimmed == ")") {
        state.in_set_file_properties = false;
        state.set_file_properties_file = nullptr;
        return;
    }

    // Handle lines inside custom_build() block
    if (state.in_custom_build && state.custom_build_file) {
        if (trimmed == ")") {
            state.in_custom_build = false;
            state.custom_build_file = nullptr;
            return;
        }
        // Parse key = value pairs inside the block
        size_t eq_pos = trimmed.find('=');
        if (eq_pos != std::string::npos) {
            std::string cb_key = trim(trimmed.substr(0, eq_pos));
            std::string cb_value = trim(trimmed.substr(eq_pos + 1));
            for (const auto& config_key : state.solution->get_config_keys()) {
                if (cb_key == "command") {
                    state.custom_build_file->custom_command[config_key] = cb_value;
                } else if (cb_key == "outputs") {
                    state.custom_build_file->custom_outputs[config_key] = cb_value;
                } else if (cb_key == "description" || cb_key == "message") {
                    state.custom_build_file->custom_message[config_key] = cb_value;
                } else if (cb_key == "inputs" || cb_key == "additional_inputs") {
                    state.custom_build_file->custom_inputs[config_key] = cb_value;
                }
            }
        }
        return;
    }

    // Check for custom_build() function call
    if (trimmed.find("custom_build(") == 0) {
        if (!state.current_project) {
            std::cerr << "Warning: custom_build() outside of project context at line " << state.line_number << "\n";
            return;
        }

        // Extract content between parentheses
        size_t start_paren = trimmed.find('(');
        size_t end_paren = trimmed.rfind(')');

        std::string content;
        bool is_single_line = (end_paren != std::string::npos && end_paren > start_paren);

        if (is_single_line) {
            content = trimmed.substr(start_paren + 1, end_paren - start_paren - 1);
        } else {
            // Multi-line: first arg is the file path (rest of this line after '(')
            content = trimmed.substr(start_paren + 1);
        }

        // Parse: first comma-separated token is the file path
        auto parts = split(content, ',');
        if (parts.empty()) return;

        std::string file_path = trim(parts[0]);
        if (file_path.empty()) return;

        SourceFile* file = find_or_create_source(file_path, state);
        if (!file) return;
        file->type = FileType::CustomBuild;

        // Parse remaining key=value pairs (single-line case)
        for (size_t i = 1; i < parts.size(); ++i) {
            std::string part = trim(parts[i]);
            size_t eq_pos = part.find('=');
            if (eq_pos == std::string::npos) continue;
            std::string cb_key = trim(part.substr(0, eq_pos));
            std::string cb_value = trim(part.substr(eq_pos + 1));
            for (const auto& config_key : state.solution->get_config_keys()) {
                if (cb_key == "command") {
                    file->custom_command[config_key] = cb_value;
                } else if (cb_key == "outputs") {
                    file->custom_outputs[config_key] = cb_value;
                } else if (cb_key == "description" || cb_key == "message") {
                    file->custom_message[config_key] = cb_value;
                } else if (cb_key == "inputs" || cb_key == "additional_inputs") {
                    file->custom_inputs[config_key] = cb_value;
                }
            }
        }

        // If multi-line, enter custom_build block mode
        if (!is_single_line) {
            state.in_custom_build = true;
            state.custom_build_file = file;
        }
        return;
    }

    // Check for target_link_libraries() function call
    if (trimmed.find("target_link_libraries(") == 0) {
        if (!state.current_project) {
            std::cerr << "Warning: target_link_libraries() outside of project context at line " << state.line_number << "\n";
            return;
        }

        if (parens_balanced(trimmed)) {
            // Single-line function call (all parens matched)
            apply_target_link_libraries(trimmed, *state.current_project, state.get_platform_scope());
        } else {
            // Multi-line function call, start accumulating
            state.in_target_link_libraries = true;
            state.target_link_libraries_accumulator = trimmed;
        }
        return;
    }

    // Check for uses_pch() function call
    if (trimmed.find("uses_pch(") == 0) {
        if (parens_balanced(trimmed)) {
            // Single-line function call (all parens matched)
            parse_uses_pch(trimmed, state);
        } else {
            // Multi-line function call, start accumulating
            state.in_uses_pch = true;
            state.uses_pch_accumulator = trimmed;
        }
        return;
    }

    // Check for find_package() function call
    if (trimmed.find("find_package(") == 0) {
        parse_find_package(trimmed, state);
        return;
    }

    // Parse key=value pairs
    size_t eq_pos = trimmed.find('=');
    if (eq_pos == std::string::npos) {
        std::cerr << "Warning: Invalid line " << state.line_number << ": " << trimmed << "\n";
        return;
    }

    std::string key = trim(trimmed.substr(0, eq_pos));
    std::string value = trim(trimmed.substr(eq_pos + 1));

    parse_key_value(key, value, state);
}

// Expand a configuration selector that may contain `*` wildcards ("*|Android", "Release|*", "*|*",
// "*") into concrete "Config|Platform" keys over the solution matrix declared so far. A literal
// platform that is not part of the matrix yet (for example Android after other platforms were
// discovered from explicit [config:...] sections) is added to it, so `*|Android` always yields
// one key per configuration.
static std::vector<std::string> expand_config_selector(const std::string& spec,
                                                       const Solution& solution) {
    std::string config_part = spec;
    std::string platform_part = "*";
    const size_t pipe = spec.find('|');
    if (pipe != std::string::npos) {
        config_part = spec.substr(0, pipe);
        platform_part = spec.substr(pipe + 1);
    }
    config_part = vcxproj::trim(config_part);
    platform_part = vcxproj::trim(platform_part);

    std::vector<std::string> configs;
    if (config_part == "*") {
        configs = solution.configurations;
        if (configs.empty()) configs = defaults::configurations();
    } else {
        configs.push_back(config_part);
    }

    std::vector<std::string> platforms;
    if (platform_part == "*") {
        platforms = solution.platforms;
        if (platforms.empty()) platforms = defaults::platforms();
    } else {
        platforms.push_back(normalize_platform(platform_part));
    }

    std::vector<std::string> keys;
    for (const auto& config : configs) {
        for (const auto& platform : platforms) {
            keys.push_back(config + "|" + platform);
        }
    }
    return keys;
}

// Normalize the platform of a `[Config|Platform]` or `[Platform]` selector the way the solution matrix
// normalizes its platforms (x86 -> Win32, android -> Android), so the selector names an existing cell.
static std::string normalize_selector(const std::string& selector) {
    const size_t pipe = selector.find('|');
    if (pipe == std::string::npos) {
        return selector == ALL_CONFIGS ? selector : normalize_platform(selector);
    }
    return selector.substr(0, pipe + 1) + normalize_platform(selector.substr(pipe + 1));
}

bool BuildscriptParser::parse_section(const std::string& line, ParseState& state) {
    // Extract content between [ and ], handling template suffix outside brackets
    // e.g., "[config:Release|x64] : Template:BankRelease" -> "config:Release|x64 : Template:BankRelease"
    size_t bracket_end = line.find(']');
    std::string section = line.substr(1, bracket_end - 1);
    std::string after_bracket = trim(line.substr(bracket_end + 1));
    if (!after_bracket.empty()) {
        section += " " + after_bracket;
    }
    
    state.current_config_targets.clear();

    if (section == "solution") {
        state.current_project = nullptr;
        state.current_file = nullptr;
        state.current_config.clear();
        state.current_section = ParseState::SectionContext::Solution;
        return true;
    }

    // [project:name]
    if (section.rfind("project:", 0) == 0) {
        state.promote_file_filters_to_solution_folders();
        state.solution->projects.emplace_back();
        state.current_project = &state.solution->projects.back();
        state.current_project->name = trim(section.substr(8));
        state.current_project->uuid = generate_stable_uuid("project:" + state.current_project->name);
        state.current_project->root_namespace = state.current_project->name;
        // Store the buildscript directory for path resolution in custom commands
        state.current_project->buildscript_path = state.base_path;
        state.current_project->solution_folder = state.get_current_folder_path();
        state.current_file = nullptr;
        state.current_config.clear();
        state.current_section = ParseState::SectionContext::Project;
        return true;
    }

    // [file:path] - for per-file settings block
    if (section.rfind("file:", 0) == 0) {
        std::string file_path = trim(section.substr(5));
        state.current_file = find_or_create_source(file_path, state);
        state.current_config.clear();
        state.current_section = ParseState::SectionContext::File;
        return true;
    }
    
    // [config:Debug|Win32] or [config:Test] : Template:Release - for config-specific settings
    if (section.rfind("config:", 0) == 0) {
        state.user_defined_config_sections = true;  // User defined a config section

        std::string config_spec = trim(section.substr(7));  // Extract config spec after "config:"
        state.current_file = nullptr;  // Leave file context

        // Parse template syntax: "Test|Win32 : Template:Release" or "Test : Template:Release"
        std::string template_name;
        size_t template_pos = config_spec.find(" : Template:");
        if (template_pos != std::string::npos) {
            template_name = trim(config_spec.substr(template_pos + 12));
            config_spec = trim(config_spec.substr(0, template_pos));
        }

        state.current_config = config_spec;
        state.current_section = ParseState::SectionContext::Config;
        state.current_config_targets.clear();

        // Wildcard sections ([config:*|Android], [config:Release|*], [config:*]) expand over the
        // solution matrix declared so far; every setting in the block applies to each cell, as if
        // the section had been written once per cell.
        if (config_spec.find('*') != std::string::npos) {
            std::vector<std::string> keys = expand_config_selector(config_spec, *state.solution);
            for (const auto& key : keys) {
                auto [cfg_name, cfg_platform] = parse_config_key(key);
                state.discovered_configs.insert(cfg_name);
                state.discovered_platforms.insert(normalize_platform(cfg_platform));
                state.explicitly_defined_config_keys.insert(key);
                if (!template_name.empty()) {
                    std::string resolved_template = template_name;
                    const size_t star = resolved_template.find('*');
                    if (star != std::string::npos) resolved_template.replace(star, 1, cfg_name);
                    state.config_templates[key] = resolved_template;
                    state.pending_template_applications.insert(key);
                }
            }
            state.solution->configurations = std::vector<std::string>(
                state.discovered_configs.begin(), state.discovered_configs.end());
            state.solution->platforms = std::vector<std::string>(
                state.discovered_platforms.begin(), state.discovered_platforms.end());
            state.current_config_targets = std::move(keys);
            return true;
        }

        // Parse config|platform and track them for solution-level configuration generation
        size_t pipe_pos = state.current_config.find('|');
        if (pipe_pos != std::string::npos) {
            // Platform specified (e.g., "Debug|Win32")
            std::string config = state.current_config.substr(0, pipe_pos);
            std::string platform = state.current_config.substr(pipe_pos + 1);
            if (!config.empty() && !platform.empty()) {
                state.discovered_configs.insert(config);
                platform = normalize_platform(platform);
                state.discovered_platforms.insert(platform);
                state.explicitly_defined_config_keys.insert(state.current_config);

                // Update solution configurations/platforms immediately so project-level settings
                // can be applied to all configs (including newly discovered ones)
                state.solution->configurations = std::vector<std::string>(
                    state.discovered_configs.begin(),
                    state.discovered_configs.end()
                );
                state.solution->platforms = std::vector<std::string>(
                    state.discovered_platforms.begin(),
                    state.discovered_platforms.end()
                );

                // Store template relationship if specified
                if (!template_name.empty()) {
                    state.config_templates[state.current_config] = template_name;
                    state.pending_template_applications.insert(state.current_config);
                }
            }
        } else {
            // No platform specified (e.g., "Debug" or "Test") - applies to all platforms
            std::string config_name = state.current_config;
            if (!config_name.empty()) {
                state.discovered_configs.insert(config_name);

                // Update solution configurations immediately
                state.solution->configurations = std::vector<std::string>(
                    state.discovered_configs.begin(),
                    state.discovered_configs.end()
                );

                // Store template relationship for all platforms
                if (!template_name.empty()) {
                    state.config_templates[config_name] = template_name;
                    state.pending_template_applications.insert(config_name);
                }
            }
        }

        return true;
    }
    
    std::cerr << "Warning: Unknown section '" << section << "' at line " << state.line_number << "\n";
    return false;
}

void BuildscriptParser::parse_key_value(const std::string& key, const std::string& value,
                                         ParseState& state) {
    // Resolve ${VARIABLE} references in the value
    std::string resolved_value = resolve_variables(value, state);

    // Check for per-file settings: file.cpp:setting = value
    // Or: file.cpp:setting[Debug|Win32] = value
    size_t colon_pos = key.find(':');
    // A Windows drive-letter colon ("C:/dir/file.cpp:setting") is part of the path, not the separator
    if (colon_pos == 1 && std::isalpha(static_cast<unsigned char>(key[0])) && key.size() > 2 &&
        (key[2] == '/' || key[2] == '\\')) {
        colon_pos = key.find(':', 2);
    }
    if (colon_pos != std::string::npos && colon_pos > 0) {
        std::string file_path = trim(key.substr(0, colon_pos));
        std::string rest = trim(key.substr(colon_pos + 1));
        
        // Check for config specifier
        std::string config_key = ALL_CONFIGS;
        size_t bracket_start = rest.find('[');
        size_t bracket_end = rest.find(']');
        std::string setting = rest;
        
        if (bracket_start != std::string::npos && bracket_end != std::string::npos) {
            config_key = normalize_selector(rest.substr(bracket_start + 1, bracket_end - bracket_start - 1));
            setting = trim(rest.substr(0, bracket_start));
        }
        
        if (config_key == ALL_CONFIGS && bracket_start == std::string::npos &&
            state.current_section == ParseState::SectionContext::Config && !state.current_config.empty()) {
            // Written inside a [config:...] section: applies to that configuration only
            std::vector<std::string> targets = state.current_config_targets;
            if (targets.empty()) {
                if (state.current_config.find('|') != std::string::npos) {
                    targets.push_back(normalize_selector(state.current_config));
                } else {
                    for (const auto& platform : state.solution->platforms) {
                        targets.push_back(state.current_config + "|" + platform);
                    }
                }
            }
            for (const auto& target : targets) {
                parse_file_setting(file_path, setting, target, resolved_value, state);
            }
            return;
        }

        parse_file_setting(file_path, setting, config_key, resolved_value, state);
        return;
    }

    // Check for config-specific setting: setting[Debug|Win32] = value
    // Also supports platform-only: setting[Linux] = value (applies to all configs for that platform)
    size_t bracket_start = key.find('[');
    size_t bracket_end = key.find(']');
    if (bracket_start != std::string::npos && bracket_end != std::string::npos) {
        std::string config_key = normalize_selector(key.substr(bracket_start + 1, bracket_end - bracket_start - 1));
        std::string setting = trim(key.substr(0, bracket_start));

        // Build list of config keys to apply setting to
        std::vector<std::string> config_keys_to_apply;

        // Check for full wildcard first (applies to all configs)
        if (config_key == ALL_CONFIGS) {
            // [*] syntax - expand to all config|platform combinations
            if (state.solution) {
                for (const auto& config : state.solution->configurations) {
                    for (const auto& platform : state.solution->platforms) {
                        config_keys_to_apply.push_back(config + "|" + platform);
                    }
                }
            }
            // Fallback if no configurations defined yet
            if (config_keys_to_apply.empty()) {
                config_keys_to_apply.push_back("Debug|Win32");
                config_keys_to_apply.push_back("Release|Win32");
            }
        } else if (config_key.find('|') == std::string::npos) {
            // Platform-only syntax (e.g., [Linux], [Win32])
            // Expand to all configurations for this platform
            std::string platform = config_key;
            if (state.solution) {
                for (const auto& config : state.solution->configurations) {
                    config_keys_to_apply.push_back(config + "|" + platform);
                }
            }
            // Fallback if no configurations defined yet
            if (config_keys_to_apply.empty()) {
                config_keys_to_apply.push_back("Debug|" + platform);
                config_keys_to_apply.push_back("Release|" + platform);
            }
        } else if (config_key.find('*') != std::string::npos && state.solution) {
            // Partial wildcard (e.g., [*|Android], [Release|*])
            config_keys_to_apply = expand_config_selector(config_key, *state.solution);
        } else {
            // Full config|platform syntax (e.g., [Debug|Win32])
            config_keys_to_apply.push_back(config_key);
        }

        // Special handling for MASM files with platform specifier
        // e.g., masm[x64] = file.masm should exclude other platforms
        if ((setting == "masm" || setting == "asm_sources" || setting == "assembly") &&
            state.current_project != nullptr && config_key.find('|') == std::string::npos) {

            Project& proj = *state.current_project;
            proj.has_masm_files = true;
            std::string specified_platform = config_key;

            auto entries = split(resolved_value, ',');
            for (const auto& src : entries) {
                auto [path, include] = parse_filename_with_condition(src);
                if (path.empty() || !include) continue;

                auto* file = find_or_create_source(path, state);
                if (file) {
                    file->type = FileType::MASM;

                    // Mark all platforms OTHER than the specified one as excluded
                    if (state.solution) {
                        for (const auto& cfg_key : state.solution->get_config_keys()) {
                            auto [cfg_config, cfg_platform] = parse_config_key(cfg_key);
                            if (to_lower(cfg_platform) != to_lower(specified_platform)) {
                                file->settings.excluded[cfg_key] = true;
                            }
                        }
                    }
                }
            }
            return;
        }

        // Special handling for NASM files with platform specifier
        // e.g., nasm[x64] = file.asm should exclude other platforms
        if ((setting == "nasm" || setting == "nasm_sources") &&
            state.current_project != nullptr && config_key.find('|') == std::string::npos) {

            Project& proj = *state.current_project;
            proj.has_nasm_files = true;
            std::string specified_platform = config_key;

            auto entries = split(resolved_value, ',');
            for (const auto& src : entries) {
                auto [path, include] = parse_filename_with_condition(src);
                if (path.empty() || !include) continue;

                auto* file = find_or_create_source(path, state);
                if (file) {
                    file->type = FileType::NASM;

                    // Mark all platforms OTHER than the specified one as excluded
                    if (state.solution) {
                        for (const auto& cfg_key : state.solution->get_config_keys()) {
                            auto [cfg_config, cfg_platform] = parse_config_key(cfg_key);
                            if (to_lower(cfg_platform) != to_lower(specified_platform)) {
                                file->settings.excluded[cfg_key] = true;
                            }
                        }
                    }
                }
            }
            return;
        }

        // Apply setting to all matching config keys
        for (const auto& cfg_key : config_keys_to_apply) {
            // If we're in a file_properties() block, apply to all files in the group
            if (state.in_file_properties && !state.file_properties_files.empty()) {
                for (const auto& file_path : state.file_properties_files) {
                    parse_file_setting(file_path, setting, cfg_key, resolved_value, state);
                }
            }
            // If we're in a set_file_properties() block, apply to that file
            else if (state.in_set_file_properties && state.set_file_properties_file != nullptr) {
                parse_file_setting(state.set_file_properties_file->path, setting, cfg_key, resolved_value, state);
            }
            // If we're in a file context, treat as per-file setting
            else if (state.current_file != nullptr) {
                parse_file_setting(state.current_file->path, setting, cfg_key, resolved_value, state);
            }
            // If no project context, route defines to solution-level per-config storage
            else if (state.current_project == nullptr &&
                     (setting == "defines" || setting == "preprocessor" || setting == "preprocessor_definitions")) {
                auto defs = split(resolved_value, ',');
                state.solution->solution_level_preprocessor_definitions_per_config[cfg_key].insert(
                    state.solution->solution_level_preprocessor_definitions_per_config[cfg_key].end(),
                    defs.begin(), defs.end()
                );
            } else {
                parse_config_setting(setting, resolved_value, cfg_key, state);
            }
        }
        return;
    }

    // Regular key=value
    if (state.current_project == nullptr) {
        parse_solution_setting(key, resolved_value, state);
    } else if (key == "include") {
        // Included in the current context, also inside [config:...] and [file:...] sections
        process_include(resolved_value, state);
    } else if (const std::string arch = state.get_arch_scope(); !arch.empty()) {
        apply_arch_scoped_setting(key, resolved_value, arch, state);
    } else if (state.in_file_properties && !state.file_properties_files.empty()) {
        // If we're in a file_properties() block, apply to all files in the group
        for (const auto& file_path : state.file_properties_files) {
            parse_file_setting(file_path, key, ALL_CONFIGS, resolved_value, state);
        }
    } else if (state.in_set_file_properties && state.set_file_properties_file != nullptr) {
        // If we're in a set_file_properties() block, apply to that file
        parse_file_setting(state.set_file_properties_file->path, key, ALL_CONFIGS, resolved_value, state);
    } else if (state.current_file != nullptr) {
        parse_file_setting(state.current_file->path, key, ALL_CONFIGS, resolved_value, state);
    } else if (!state.current_config.empty()) {
        // We're in a [config:...] section (a wildcard section applies to every expanded cell)
        bool handled = false;
        if (state.current_config_targets.empty()) {
            handled = parse_config_setting(key, resolved_value, state.current_config, state);
        } else {
            for (const auto& target : state.current_config_targets) {
                handled = parse_config_setting(key, resolved_value, target, state) || handled;
            }
        }
        if (!handled) {
            std::cerr << "Warning: '" << key << "' is not a configuration setting; ignored in [config:"
                      << state.current_config << "] at line " << state.line_number << "\n";
        }
    } else {
        // Check for active platform filter from if(Win32)/if(x64) blocks
        std::string pf = state.get_platform_filter();
        if (!pf.empty() && state.solution) {
            // Route through config-specific path for matching platform configs only
            bool handled = false;
            for (const auto& config : state.solution->configurations) {
                handled = parse_config_setting(key, resolved_value, config + "|" + pf, state);
            }
            if (!handled) {
                // Key not recognized as config-specific — fall back to project-level
                parse_project_setting(key, resolved_value, state);
            }
        } else {
            parse_project_setting(key, resolved_value, state);
        }
    }
}

void BuildscriptParser::process_include(const std::string& include_path, ParseState& state) {
    // Resolve include path relative to base_path
    fs::path full_path = fs::path(state.base_path) / include_path;
    std::string canonical_path;

    try {
        canonical_path = fsio::canonical(full_path).string();
    } catch (const std::exception&) {
        // If canonical fails, try with absolute path
        canonical_path = fs::absolute(full_path).string();
    }

    // A file that is including itself, directly or through other files, is a real cycle.
    if (std::find(state.include_stack.begin(), state.include_stack.end(), canonical_path) != state.include_stack.end()) {
        std::cerr << "Warning: Circular include detected: " << include_path << "\n";
        return;
    }

    // Check if file exists
    if (!fsio::exists(canonical_path)) {
        std::cerr << "Warning: Include file not found: " << include_path << "\n";
        return;
    }

    // Read and parse the included file
    std::ifstream file(fsio::io(canonical_path));
    if (!file.is_open()) {
        std::cerr << "Warning: Cannot open include file: " << include_path << "\n";
        return;
    }

    std::stringstream buffer;
    buffer << file.rdbuf();

    // Pre-process content to handle multiline values (""")
    std::string processed_content = preprocess_multiline(buffer.str());

    // A file that declares projects (or the solution) is included once: a second include would
    // declare its projects again. A settings-only fragment (keys, [config:...] sections, if()
    // blocks) is applied again every time, so several projects can share one fragment.
    const bool already_included = std::find(state.included_files.begin(), state.included_files.end(),
                                            canonical_path) != state.included_files.end();
    if (already_included) {
        bool declares_projects = false;
        std::istringstream scan(processed_content);
        std::string scan_line;
        while (std::getline(scan, scan_line)) {
            const std::string t = trim(scan_line);
            if (t.rfind("[project:", 0) == 0 || t.rfind("[solution", 0) == 0) {
                declares_projects = true;
                break;
            }
        }
        if (declares_projects) {
            std::cerr << "Warning: Circular include detected: " << include_path << "\n";
            return;
        }
    } else {
        state.included_files.push_back(canonical_path);
    }
    state.include_stack.push_back(canonical_path);

    // Parse the included content with the same state
    std::istringstream stream(processed_content);
    std::string line;
    int saved_line_number = state.line_number;
    state.line_number = 0;

    // Get base path for the included file
    fs::path include_base = fs::path(canonical_path).parent_path();
    std::string saved_base_path = state.base_path;
    state.base_path = include_base.string();

    // Save and restore current_project and current_file to prevent included files from affecting parent context.
    // They are saved as an index and a path: projects declared by the included file can reallocate the
    // project list, which would leave saved pointers dangling.
    const size_t saved_project_index = state.current_project
        ? static_cast<size_t>(state.current_project - state.solution->projects.data())
        : state.solution->projects.size();
    const bool had_current_project = state.current_project != nullptr;
    const std::string saved_current_file_path = state.current_file ? state.current_file->path : std::string();
    std::string saved_current_config = state.current_config;
    auto saved_current_targets = state.current_config_targets;
    auto saved_current_section = state.current_section;

    while (std::getline(stream, line)) {
        state.line_number++;
        parse_line(line, state);
    }

    // Restore original state
    state.include_stack.pop_back();
    state.line_number = saved_line_number;
    state.base_path = saved_base_path;
    state.current_project = had_current_project ? &state.solution->projects[saved_project_index] : nullptr;
    state.current_file = nullptr;
    if (state.current_project && !saved_current_file_path.empty()) {
        for (auto& src : state.current_project->sources) {
            if (src.path == saved_current_file_path) {
                state.current_file = &src;
                break;
            }
        }
    }
    state.current_config = saved_current_config;
    state.current_config_targets = saved_current_targets;
    state.current_section = saved_current_section;
}

void BuildscriptParser::parse_solution_setting(const std::string& key, const std::string& value,
                                                ParseState& state) {
    if (key == "name") {
        state.solution->name = value;
    } else if (key == "configurations" || key == "configs") {
        state.solution->configurations = split(value, ',');
        state.discovered_configs.insert(state.solution->configurations.begin(), state.solution->configurations.end());
    } else if (key == "platforms") {
        state.solution->platforms = split(value, ',');
        for (auto& p : state.solution->platforms) {
            p = normalize_platform(p);
        }
        state.discovered_platforms.insert(state.solution->platforms.begin(), state.solution->platforms.end());
    } else if (key == "defines" || key == "preprocessor" || key == "preprocessor_definitions") {
        auto defs = split(value, ',');
        state.solution->solution_level_preprocessor_definitions.insert(
            state.solution->solution_level_preprocessor_definitions.end(),
            defs.begin(), defs.end()
        );
    } else if (key == "utf8" || key == "utf8_source") {
        state.solution->solution_level_utf8_source =
            (value == "true" || value == "yes" || value == "1");
    } else if (key == "cxx" || key == "cxx_compiler") {
        state.solution->cxx_compiler = value;
    } else if (key == "cc" || key == "c_compiler") {
        state.solution->c_compiler = value;
    } else if (key == "macos_deployment_target") {
        state.solution->macos_deployment_target = value;
    } else if (key == "include") {
        process_include(value, state);
    }
}

void BuildscriptParser::parse_project_setting(const std::string& key, const std::string& value,
                                               ParseState& state) {
    if (!state.current_project) return;

    // Include directive within project context
    if (key == "include") {
        process_include(value, state);
        return;
    }

    if (parse_project_basic_setting(key, value, state)) return;
    if (parse_project_source_setting(key, value, state)) return;
    if (parse_project_compiler_setting(key, value, state)) return;
    if (parse_project_linker_setting(key, value, state)) return;
    parse_project_misc_setting(key, value, state);
}

static std::string parse_buildscript_config_type_value(const std::string& value, bool& kernel_mode) {
    return config_type::from_buildscript(value, kernel_mode);
}

bool BuildscriptParser::parse_project_basic_setting(const std::string& key, const std::string& value,
                                                     ParseState& state) {
    Project& proj = *state.current_project;

    if (key == "name") {
        proj.name = value;
    } else if (key == "project_name") {
        proj.project_name = value;
    } else if (key == "cmake_source" || key == "cmake_source_dir") {
        // Local CMake source tree of an external_cmake project
        proj.external_cmake.source_dir = resolve_path(value, state.base_path);
    } else if (key == "cmake_git" || key == "cmake_git_url") {
        proj.external_cmake.git_url = value;
    } else if (key == "cmake_git_tag" || key == "cmake_tag" || key == "cmake_ref") {
        proj.external_cmake.git_ref = value;
    } else if (key == "cmake_checkout_dir") {
        proj.external_cmake.checkout_dir = resolve_path(value, state.base_path);
    } else if (key == "cmake_source_subdir") {
        proj.external_cmake.source_subdir = value;
    } else if (key == "cmake_generator") {
        proj.external_cmake.generator = value;
    } else if (key == "cmake_build_type") {
        proj.external_cmake.build_type = value;
    } else if (key == "cmake_build") {
        // false: configure (and fetch) only, for header-only trees or generated-header projects
        const std::string v = to_lower(trim(value));
        proj.external_cmake.build = !(v == "false" || v == "no" || v == "0" || v == "off");
    } else if (key == "cmake_options" || key == "cmake_targets" || key == "cmake_outputs") {
        auto& list = key == "cmake_options" ? proj.external_cmake.options
                   : key == "cmake_targets" ? proj.external_cmake.targets
                                            : proj.external_cmake.outputs;
        for (const auto& entry : split(value, ',')) {
            const std::string t = trim(entry);
            if (!t.empty()) list.push_back(t);
        }
    } else if (key.rfind("android_", 0) == 0 && parse_android_apk_setting(key, value, state)) {
        // handled
    } else if (key == "platforms" || key == "supported_platforms") {
        // Per-project platform filter: configurations for other platforms are dropped after parsing.
        proj.platform_filter.clear();
        for (const auto& entry : split(value, ',')) {
            const std::string t = trim(entry);
            if (!t.empty()) proj.platform_filter.push_back(t);
        }
    } else if (key == "uuid" || key == "guid") {
        proj.uuid = value;
    } else if (key == "root_namespace") {
        proj.root_namespace = value;
    } else if (key == "ignore_warn_duplicated_filename") {
        proj.ignore_warn_compile_duplicated_filename = (value == "true" || value == "yes" || value == "1");
    } else if (key == "type") {
        bool kernel_mode = false;
        std::string config_type = parse_buildscript_config_type_value(value, kernel_mode);
        if (kernel_mode) {
            proj.is_kernel_mode = true;
        }
        // Apply to all configurations that no platform-conditional `type` has claimed
        const std::string cell_prefix = std::to_string(&proj - state.solution->projects.data()) + "|";
        auto specific = [&](const std::string& key) {
            return state.config_specific_type_cells.count(cell_prefix + key) > 0;
        };
        for (auto& [key, cfg] : proj.configurations) {
            if (!specific(key)) cfg.config_type = config_type;
        }
        // Also set default for new configs
        for (const auto& config_key : state.solution->get_config_keys()) {
            if (!specific(config_key)) proj.configurations[config_key].config_type = config_type;
        }
        proj.project_level_defaults.config_type = config_type;

        // Auto-apply kernel-mode defaults for sys_lib
        if (proj.is_kernel_mode && config_type == "StaticLibrary") {
            for (auto& [_, cfg] : proj.configurations) {
                cfg.cl_compile.exception_handling = "false";
                cfg.cl_compile.runtime_type_info = false;
                cfg.cl_compile.buffer_security_check = false;
            }
            proj.project_level_defaults.cl_compile.exception_handling = "false";
            proj.project_level_defaults.cl_compile.runtime_type_info = false;
            proj.project_level_defaults.cl_compile.buffer_security_check = false;
        }
    } else if (key == "toolset" || key == "platform_toolset") {
        auto& registry = ToolsetRegistry::instance();
        auto resolved = registry.resolve(value);
        
        if (resolved) {
            std::string toolset_id = *resolved;
            
            // Warn if unknown (but still allow for forward compatibility)
            if (!registry.is_known(toolset_id)) {
                std::cerr << "Warning: Unknown toolset '" << toolset_id << "'\n";
            }
            
            for (const auto& config_key : state.solution->get_config_keys()) {
                proj.configurations[config_key].platform_toolset = toolset_id;
            }
            proj.project_level_defaults.platform_toolset = toolset_id;

            // Set solution-level target_toolset if not already set
            if (state.solution->target_toolset.empty()) {
                state.solution->target_toolset = toolset_id;
            }
        }
    } else if (key == "windows_sdk" || key == "windows_sdk_version" || key == "windows_target_platform_version") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].windows_target_platform_version = value;
        }
        proj.project_level_defaults.windows_target_platform_version = value;
    } else if (key == "charset" || key == "character_set") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].character_set = value;
        }
        proj.project_level_defaults.character_set = value;
    } else if (key == "target_name" || key == "targetname") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].target_name = value;
        }
        proj.project_level_defaults.target_name = value;
    } else if (key == "target_ext" || key == "targetext") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].target_ext = value;
        }
        proj.project_level_defaults.target_ext = value;
    } else if (key == "outdir" || key == "output_dir") {
        // Skip resolve_path for values containing MSBuild variables - they must be preserved as-is
        std::string resolved_dir = (value.find("$(") != std::string::npos)
            ? value : resolve_path(value, state.base_path);
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].out_dir = resolved_dir;
        }
        proj.project_level_defaults.out_dir = resolved_dir;
    } else if (key == "intdir" || key == "intermediate_dir") {
        std::string resolved_dir = (value.find("$(") != std::string::npos)
            ? value : resolve_path(value, state.base_path);
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].int_dir = resolved_dir;
        }
        proj.project_level_defaults.int_dir = resolved_dir;
    } else {
        return false;
    }
    return true;
}

// Add a source file to the project with a platform scope. A file listed several times keeps the
// widest scope: unscoped wins, two scopes are merged.
void BuildscriptParser::add_scoped_source(const std::string& path, const std::vector<std::string>& scope,
                                          ParseState& state) {
    if (!state.current_project) return;
    const auto previous_size = state.current_project->sources.size();
    SourceFile* file = find_or_create_resolved_source(path, state);
    if (state.current_project->sources.size() != previous_size) {
        file->platforms = scope;
    } else if (!file->platforms.empty()) {
        if (scope.empty()) {
            file->platforms.clear();
        } else {
            for (const auto& entry : scope) {
                if (std::find(file->platforms.begin(), file->platforms.end(), entry) == file->platforms.end()) {
                    file->platforms.push_back(entry);
                }
            }
        }
    }
}

bool BuildscriptParser::parse_project_source_setting(const std::string& key, const std::string& value,
                                                      ParseState& state) {
    Project& proj = *state.current_project;

    // Source files - with platform-conditional override support
    if (key == "sources" || key == "src" || key == "files") {
        auto entries = split(value, ',');
        // `[android]` / `[!android]` tags and `if(Android) { sources = ... }` blocks scope a file to a platform.
        const auto scope_for = [&](const std::string& condition) {
            auto tag = source_tag_scope(condition);
            return tag.empty() ? state.get_platform_scope() : tag;
        };

        // Pass 1: Collect explicit files with conditions (non-wildcards with conditions)
        // Map: absolute_path -> condition_matched (true if should include)
        std::map<std::string, bool> explicit_overrides;

        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;

            // Only track non-wildcard entries that have a condition
            if (!is_wildcard_path(path) && !condition.empty()) {
                std::string abs_path = resolve_path(path, state.base_path);
                explicit_overrides[abs_path] = include;

                // If condition matches, add the file now
                if (include) {
                    add_scoped_source(abs_path, scope_for(condition), state);
                }
            }
        }

        // Pass 2: Process all entries, respecting overrides
        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;

            // Non-wildcard with condition was already handled in pass 1
            if (!is_wildcard_path(path) && !condition.empty()) {
                continue;
            }

            // Non-wildcard without condition: add unconditionally
            if (!is_wildcard_path(path)) {
                add_scoped_source(resolve_path(path, state.base_path), scope_for(condition), state);
                continue;
            }

            // Wildcard entry: expand and filter
            if (!include) continue;  // Wildcard with condition that doesn't match

            auto expanded = expand_wildcards(path, state.base_path);
            for (const auto& expanded_path : expanded) {
                std::string abs_path = resolve_path(expanded_path, state.base_path);

                // Check if this file has an explicit override
                auto it = explicit_overrides.find(abs_path);
                if (it != explicit_overrides.end()) {
                    // File has explicit condition - skip from wildcard
                    // (it was either added in pass 1 if matched, or excluded if not)
                    continue;
                }

                // No override, add from wildcard
                add_scoped_source(abs_path, scope_for(condition), state);
            }
        }
    } else if (key == "headers" || key == "includes_files") {
        auto entries = split(value, ',');

        // Pass 1: Collect explicit files with conditions
        std::map<std::string, bool> explicit_overrides;

        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;

            if (!is_wildcard_path(path) && !condition.empty()) {
                std::string abs_path = resolve_path(path, state.base_path);
                explicit_overrides[abs_path] = include;

                if (include) {
                    auto* file = find_or_create_source(path, state);
                    if (file) file->type = FileType::ClInclude;
                }
            }
        }

        // Pass 2: Process all entries
        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;

            if (!is_wildcard_path(path) && !condition.empty()) continue;

            if (!is_wildcard_path(path)) {
                auto* file = find_or_create_source(path, state);
                if (file) file->type = FileType::ClInclude;
                continue;
            }

            if (!include) continue;

            auto expanded = expand_wildcards(path, state.base_path);
            for (const auto& expanded_path : expanded) {
                std::string abs_path = resolve_path(expanded_path, state.base_path);

                auto it = explicit_overrides.find(abs_path);
                if (it != explicit_overrides.end()) continue;

                auto* file = find_or_create_source(expanded_path, state);
                if (file) file->type = FileType::ClInclude;
            }
        }
    } else if (key == "resources" || key == "resource_files") {
        auto entries = split(value, ',');

        // Pass 1: Collect explicit files with conditions
        std::map<std::string, bool> explicit_overrides;

        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;

            if (!is_wildcard_path(path) && !condition.empty()) {
                std::string abs_path = resolve_path(path, state.base_path);
                explicit_overrides[abs_path] = include;

                if (include) {
                    auto* file = find_or_create_source(path, state);
                    if (file) file->type = FileType::ResourceCompile;
                }
            }
        }

        // Pass 2: Process all entries
        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;

            if (!is_wildcard_path(path) && !condition.empty()) continue;

            if (!is_wildcard_path(path)) {
                auto* file = find_or_create_source(path, state);
                if (file) file->type = FileType::ResourceCompile;
                continue;
            }

            if (!include) continue;

            auto expanded = expand_wildcards(path, state.base_path);
            for (const auto& expanded_path : expanded) {
                std::string abs_path = resolve_path(expanded_path, state.base_path);

                auto it = explicit_overrides.find(abs_path);
                if (it != explicit_overrides.end()) continue;

                auto* file = find_or_create_source(expanded_path, state);
                if (file) file->type = FileType::ResourceCompile;
            }
        }
    }
    // MASM assembly files
    else if (key == "masm" || key == "asm_sources" || key == "assembly") {
        auto entries = split(value, ',');

        // Mark project as having MASM files
        proj.has_masm_files = true;

        // Pass 1: Collect explicit files with conditions
        std::map<std::string, bool> explicit_overrides;

        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;

            if (!is_wildcard_path(path) && !condition.empty()) {
                std::string abs_path = resolve_path(path, state.base_path);
                explicit_overrides[abs_path] = include;

                if (include) {
                    auto* file = find_or_create_source(path, state);
                    if (file) file->type = FileType::MASM;
                }
            }
        }

        // Pass 2: Process all entries
        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;

            if (!is_wildcard_path(path) && !condition.empty()) continue;

            if (!is_wildcard_path(path)) {
                auto* file = find_or_create_source(path, state);
                if (file) file->type = FileType::MASM;
                continue;
            }

            if (!include) continue;

            auto expanded = expand_wildcards(path, state.base_path);
            for (const auto& expanded_path : expanded) {
                std::string abs_path = resolve_path(expanded_path, state.base_path);

                auto it = explicit_overrides.find(abs_path);
                if (it != explicit_overrides.end()) continue;

                auto* file = find_or_create_source(expanded_path, state);
                if (file) file->type = FileType::MASM;
            }
        }
    }
    // NASM assembly files
    else if (key == "nasm" || key == "nasm_sources") {
        auto entries = split(value, ',');

        // Mark project as having NASM files
        proj.has_nasm_files = true;

        // Pass 1: Collect explicit files with conditions
        std::map<std::string, bool> explicit_overrides;

        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;

            if (!is_wildcard_path(path) && !condition.empty()) {
                std::string abs_path = resolve_path(path, state.base_path);
                explicit_overrides[abs_path] = include;

                if (include) {
                    auto* file = find_or_create_source(path, state);
                    if (file) file->type = FileType::NASM;
                }
            }
        }

        // Pass 2: Process all entries
        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;

            if (!is_wildcard_path(path) && !condition.empty()) continue;

            if (!is_wildcard_path(path)) {
                auto* file = find_or_create_source(path, state);
                if (file) file->type = FileType::NASM;
                continue;
            }

            if (!include) continue;

            auto expanded = expand_wildcards(path, state.base_path);
            for (const auto& expanded_path : expanded) {
                std::string abs_path = resolve_path(expanded_path, state.base_path);

                auto it = explicit_overrides.find(abs_path);
                if (it != explicit_overrides.end()) continue;

                auto* file = find_or_create_source(expanded_path, state);
                if (file) file->type = FileType::NASM;
            }
        }
    }
    // Message Compiler (.mc) files
    else if (key == "mc" || key == "mc_sources" || key == "message_compile") {
        auto entries = split(value, ',');
        proj.has_mc_files = true;

        std::map<std::string, bool> explicit_overrides;
        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;
            if (!is_wildcard_path(path) && !condition.empty()) {
                std::string abs_path = resolve_path(path, state.base_path);
                explicit_overrides[abs_path] = include;
                if (include) {
                    auto* file = find_or_create_source(path, state);
                    if (file) file->type = FileType::MessageCompile;
                }
            }
        }
        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;
            if (!is_wildcard_path(path) && !condition.empty()) continue;
            if (!is_wildcard_path(path)) {
                auto* file = find_or_create_source(path, state);
                if (file) file->type = FileType::MessageCompile;
                continue;
            }
            if (!include) continue;
            auto expanded = expand_wildcards(path, state.base_path);
            for (const auto& expanded_path : expanded) {
                std::string abs_path = resolve_path(expanded_path, state.base_path);
                auto it = explicit_overrides.find(abs_path);
                if (it != explicit_overrides.end()) continue;
                auto* file = find_or_create_source(expanded_path, state);
                if (file) file->type = FileType::MessageCompile;
            }
        }
    }
    // IDL/MIDL (.idl) files
    else if (key == "idl" || key == "idl_sources" || key == "midl_sources") {
        auto entries = split(value, ',');
        proj.has_idl_files = true;

        std::map<std::string, bool> explicit_overrides;
        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;
            if (!is_wildcard_path(path) && !condition.empty()) {
                std::string abs_path = resolve_path(path, state.base_path);
                explicit_overrides[abs_path] = include;
                if (include) {
                    auto* file = find_or_create_source(path, state);
                    if (file) file->type = FileType::Midl;
                }
            }
        }
        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;
            if (!is_wildcard_path(path) && !condition.empty()) continue;
            if (!is_wildcard_path(path)) {
                auto* file = find_or_create_source(path, state);
                if (file) file->type = FileType::Midl;
                continue;
            }
            if (!include) continue;
            auto expanded = expand_wildcards(path, state.base_path);
            for (const auto& expanded_path : expanded) {
                std::string abs_path = resolve_path(expanded_path, state.base_path);
                auto it = explicit_overrides.find(abs_path);
                if (it != explicit_overrides.end()) continue;
                auto* file = find_or_create_source(expanded_path, state);
                if (file) file->type = FileType::Midl;
            }
        }
    }
    // WPF XAML files (.xaml). Also auto-detected when listed under `sources`.
    else if (key == "xaml" || key == "xaml_sources" || key == "xaml_files") {
        auto entries = split(value, ',');
        std::map<std::string, bool> explicit_overrides;
        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;
            if (!is_wildcard_path(path) && !condition.empty()) {
                std::string abs_path = resolve_path(path, state.base_path);
                explicit_overrides[abs_path] = include;
                if (include) {
                    auto* file = find_or_create_source(path, state);
                    if (file) file->type = FileType::CSharpXaml;
                }
            }
        }
        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;
            if (!is_wildcard_path(path) && !condition.empty()) continue;
            if (!is_wildcard_path(path)) {
                auto* file = find_or_create_source(path, state);
                if (file) file->type = FileType::CSharpXaml;
                continue;
            }
            if (!include) continue;
            auto expanded = expand_wildcards(path, state.base_path);
            for (const auto& expanded_path : expanded) {
                std::string abs_path = resolve_path(expanded_path, state.base_path);
                auto it = explicit_overrides.find(abs_path);
                if (it != explicit_overrides.end()) continue;
                auto* file = find_or_create_source(expanded_path, state);
                if (file) file->type = FileType::CSharpXaml;
            }
        }
    // .NET embedded resources (.resx/.resw). Also auto-detected under `sources`.
    } else if (key == "embedded_resources" || key == "resx" || key == "resx_sources") {
        auto entries = split(value, ',');
        std::map<std::string, bool> explicit_overrides;
        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;
            if (!is_wildcard_path(path) && !condition.empty()) {
                std::string abs_path = resolve_path(path, state.base_path);
                explicit_overrides[abs_path] = include;
                if (include) {
                    auto* file = find_or_create_source(path, state);
                    if (file) file->type = FileType::CSharpResource;
                }
            }
        }
        for (const auto& src : entries) {
            auto [path, condition, include] = parse_filename_with_condition_extended(src);
            if (path.empty()) continue;
            if (!is_wildcard_path(path) && !condition.empty()) continue;
            if (!is_wildcard_path(path)) {
                auto* file = find_or_create_source(path, state);
                if (file) file->type = FileType::CSharpResource;
                continue;
            }
            if (!include) continue;
            auto expanded = expand_wildcards(path, state.base_path);
            for (const auto& expanded_path : expanded) {
                std::string abs_path = resolve_path(expanded_path, state.base_path);
                auto it = explicit_overrides.find(abs_path);
                if (it != explicit_overrides.end()) continue;
                auto* file = find_or_create_source(expanded_path, state);
                if (file) file->type = FileType::CSharpResource;
            }
        }
    } else if (key == "libs" || key == "libraries") {
        auto libs = split(value, ',');

        // Split libraries into file paths vs system libraries
        for (const auto& lib : libs) {
            auto [path, include] = parse_filename_with_condition(lib);
            if (!include) continue;

            // If the library has a path separator, it's a file path → use <Library> element
            if (path.find('/') != std::string::npos || path.find('\\') != std::string::npos) {
                // Same storage as the config-level `libs`: per-config link dependencies (read by the
                // Makefile, CMake and vcxproj generators), rebased onto the buildscript directory
                const std::string rebased = rebase_library_entry(path, state.base_path);
                for (const auto& config_key : state.solution->get_config_keys()) {
                    proj.configurations[config_key].link.additional_dependencies.push_back(rebased);
                }
                proj.project_level_defaults.link.additional_dependencies.push_back(rebased);
            } else {
                // System library (e.g., shell32.lib) → use <AdditionalDependencies>
                for (const auto& config_key : state.solution->get_config_keys()) {
                    auto& deps = proj.configurations[config_key].link.additional_dependencies;
                    deps.push_back(path);
                }
                proj.project_level_defaults.link.additional_dependencies.push_back(path);
            }
        }
    } else {
        return false;
    }
    return true;
}

bool BuildscriptParser::parse_project_compiler_setting(const std::string& key, const std::string& value,
                                                        ParseState& state) {
    Project& proj = *state.current_project;

    // Compiler settings (apply to all configs)
    if (key == "includes" || key == "include_dirs" || key == "additional_include_directories") {
        auto dirs = split(value, ',');
        std::vector<std::string> resolved_dirs;
        for (const auto& dir : dirs) {
            resolved_dirs.push_back(resolve_path(dir, state.base_path));
        }
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& includes = proj.configurations[config_key].cl_compile.additional_include_directories;
            includes.insert(includes.end(), resolved_dirs.begin(), resolved_dirs.end());
        }
        auto& def_includes = proj.project_level_defaults.cl_compile.additional_include_directories;
        def_includes.insert(def_includes.end(), resolved_dirs.begin(), resolved_dirs.end());
    } else if (key == "public_includes" || key == "public_include_dirs") {
        // Public includes that propagate to dependent projects via target_link_libraries
        auto dirs = split(value, ',');
        for (const auto& dir : dirs) {
            proj.public_includes.push_back(resolve_path(dir, state.base_path));
        }
    } else if (key == "public_libs" || key == "public_libraries") {
        // Public libraries that propagate to dependent projects via target_link_libraries
        auto libs = split(value, ',');
        for (const auto& lib : libs) {
            // If the library has a path separator, it's a file path - resolve it
            // Otherwise it's a system library name (e.g. vulkan-1.lib) - keep as-is
            if (lib.find('/') != std::string::npos || lib.find('\\') != std::string::npos) {
                proj.public_libs.push_back(resolve_path(lib, state.base_path));
            } else {
                proj.public_libs.push_back(lib);
            }
        }
    } else if (key == "public_ldflags" || key == "public_linker_flags" || key == "public_link_options") {
        // Linker options that propagate to the linked images that depend on this project. One value is
        // one option string, as for ldflags.
        proj.public_ldflags.push_back(value);
    } else if (key == "public_libdirs" || key == "public_lib_dirs" || key == "public_library_directories") {
        // Public library directories that propagate to dependent projects via target_link_libraries
        auto dirs = split(value, ',');
        for (const auto& dir : dirs) {
            proj.public_libdirs.push_back(resolve_path(dir, state.base_path));
        }
    } else if (key == "public_defines" || key == "public_preprocessor_definitions") {
        // Public defines that propagate to dependent projects via target_link_libraries
        auto defs = split(value, ',');
        proj.public_defines.insert(proj.public_defines.end(), defs.begin(), defs.end());
    } else if (key == "forced_includes" || key == "forced_include_files") {
        auto files = split(value, ',');
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& forced = proj.configurations[config_key].cl_compile.forced_include_files;
            forced.insert(forced.end(), files.begin(), files.end());
        }
        auto& def_forced = proj.project_level_defaults.cl_compile.forced_include_files;
        def_forced.insert(def_forced.end(), files.begin(), files.end());
    } else if (key == "defines" || key == "preprocessor" || key == "preprocessor_definitions") {
        auto defs = split(value, ',');
        // Store as project-level defines that will be applied to all final configs
        // Note: Unlike other settings, defines use deferred application (post-parsing) to ensure
        // they appear in ALL configurations, even those discovered later from other buildscripts
        proj.project_level_preprocessor_definitions.insert(
            proj.project_level_preprocessor_definitions.end(),
            defs.begin(), defs.end()
        );
    } else if (key == "std" || key == "cpp_standard" || key == "language_standard") {
        std::string std_value = "stdcpp" + value;
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.language_standard = std_value;
        }
        proj.project_level_defaults.cl_compile.language_standard = std_value;
    } else if (key == "language" || key == "lang") {
        // Validate language value
        if (value != "C" && value != "C++" && value != "C#" && value != "CSharp" && !value.empty()) {
            std::cerr << "Warning: Invalid language '" << value
                      << "' at line " << state.line_number
                      << ". Use 'C', 'C++', or 'C#'.\n";
        }
        proj.language = value == "CSharp" ? "C#" : value;
    } else if (key == "target_framework") {
        proj.target_framework = value;
    } else if (key == "csharp_version") {
        proj.csharp_version = value;
    } else if (key == "platform_target") {
        // C# PlatformTarget override. Accept the MSBuild spellings in any case; an unknown value is ignored.
        const std::string v = to_lower(trim(value));
        if (v == "anycpu" || v == "any cpu") proj.platform_target = "AnyCPU";
        else if (v == "x86") proj.platform_target = "x86";
        else if (v == "x64") proj.platform_target = "x64";
        else if (v == "arm64") proj.platform_target = "ARM64";
        else if (v == "arm") proj.platform_target = "ARM";
        else if (v == "itanium") proj.platform_target = "Itanium";
        else if (v.empty()) proj.platform_target.clear();
        else {
            std::cerr << "Warning: Invalid platform_target '" << value << "' at line " << state.line_number
                      << ". Use AnyCPU, x86, x64, ARM64, ARM or Itanium; using the platform's default.\n";
            proj.platform_target.clear();
        }
    } else if (key == "nullable") {
        proj.nullable = value;
    } else if (key == "implicit_usings") {
        proj.implicit_usings = value;
    } else if (key == "position_independent" || key == "pic") {
        // GCC/Clang -fPIC: auto (default; shared libraries and the static libraries linked into
        // them), true (always), false (never for static libraries and executables).
        proj.position_independent = to_lower(trim(value));
        if (position_independent_override(proj) < 0 && proj.position_independent != "auto") {
            std::cerr << "Warning: Invalid position_independent value '" << value << "' at line "
                      << state.line_number << ". Use auto, true or false; using auto.\n";
            proj.position_independent = "auto";
        }
    } else if (key == "semantic_interposition") {
        // true: keep the default ELF interposition model (LD_PRELOAD-replaceable symbols) instead
        // of compiling position-independent code with -fno-semantic-interposition and linking
        // shared libraries with -Wl,-Bsymbolic-functions.
        const std::string v = to_lower(trim(value));
        proj.semantic_interposition = (v == "true" || v == "yes" || v == "on" || v == "1");
    } else if (key == "allow_unsafe") {
        proj.allow_unsafe = value == "true";
    } else if (key == "generate_runtime_configuration_files") {
        proj.generate_runtime_configuration_files = value == "true";
    } else if (key == "use_wpf" || key == "usewpf") {
        proj.use_wpf = (value == "true" || value == "yes" || value == "1");
    } else if (key == "use_windows_forms" || key == "use_winforms" || key == "usewindowsforms") {
        proj.use_windows_forms = (value == "true" || value == "yes" || value == "1");
    } else if (key == "enable_windows_targeting") {
        proj.enable_windows_targeting = (value == "true" || value == "yes" || value == "1");
    } else if (key == "application_icon" || key == "app_icon" || key == "icon") {
        proj.application_icon = value.find("$(") != std::string::npos
            ? value : resolve_path(value, state.base_path);
    } else if (key == "application_manifest" || key == "app_manifest" || key == "manifest") {
        proj.application_manifest = value.find("$(") != std::string::npos
            ? value : resolve_path(value, state.base_path);
    } else if (key == "append_target_framework_to_output_path") {
        proj.append_target_framework_to_output_path = (value == "true" || value == "yes" || value == "1");
    } else if (key == "assembly_references" || key == "assembly_reference" || key == "references") {
        // Prebuilt managed assembly paths. Resolved relative to the declaring
        // buildscript, like outdir; $(...) MSBuild expressions are preserved.
        auto refs = split(value, ',');
        for (const auto& ref : refs) {
            proj.assembly_references.push_back(
                ref.find("$(") != std::string::npos ? ref : resolve_path(ref, state.base_path));
        }
    } else if (key == "c_standard" || key == "cstd") {
        // Store as-is: "89", "99", "11", "17", "23"
        proj.c_standard = value;
    } else if (key == "cflags" || key == "compiler_flags" || key == "additional_options") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& opts = proj.configurations[config_key].cl_compile.additional_options;
            if (!opts.empty()) opts += " ";
            opts += value;
        }
        auto& def_opts = proj.project_level_defaults.cl_compile.additional_options;
        if (!def_opts.empty()) def_opts += " ";
        def_opts += value;
    } else if (key == "objcflags" || key == "objc_flags" || key == "objcxxflags") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& opts = proj.configurations[config_key].cl_compile.objcxx_flags;
            if (!opts.empty()) opts += " ";
            opts += value;
        }
        auto& def_opts = proj.project_level_defaults.cl_compile.objcxx_flags;
        if (!def_opts.empty()) def_opts += " ";
        def_opts += value;
    } else if (key == "warning_level") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.warning_level = value;
        }
        proj.project_level_defaults.cl_compile.warning_level = value;
    } else if (key == "disable_warnings" || key == "disable_specific_warnings") {
        auto warnings = split(value, ',');
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& disabled = proj.configurations[config_key].cl_compile.disable_specific_warnings;
            disabled.insert(disabled.end(), warnings.begin(), warnings.end());
        }
        auto& def_disabled = proj.project_level_defaults.cl_compile.disable_specific_warnings;
        def_disabled.insert(def_disabled.end(), warnings.begin(), warnings.end());
    } else if (key == "error_reporting") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.error_reporting = value;
        }
        proj.project_level_defaults.cl_compile.error_reporting = value;
    } else if (key == "assembler_listing" || key == "assembler_listing_location") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.assembler_listing_location = value;
        }
    } else if (key == "object_file_name") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.object_file_name = value;
        }
    } else if (key == "program_database_file" || key == "program_database_file_name") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.program_database_file_name = value;
        }
    } else if (key == "browse_information_file") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.browse_information_file = value;
        }
    } else if (key == "basic_runtime_checks") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.basic_runtime_checks = value;
        }
    } else if (key == "exception_handling" || key == "exceptions") {
        std::string eh_value = value;
        if (value == "false" || value == "no" || value == "0") eh_value = "false";
        else if (value == "true" || value == "yes" || value == "sync") eh_value = "Sync";
        else if (value == "async") eh_value = "Async";
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.exception_handling = eh_value;
        }
        proj.project_level_defaults.cl_compile.exception_handling = eh_value;
    } else if (key == "support_just_my_code") {
        const bool enabled = parse_support_just_my_code(value);
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.support_just_my_code = enabled;
        }
        proj.project_level_defaults.cl_compile.support_just_my_code = enabled;
    } else if (key == "rtti" || key == "runtime_type_info") {
        bool rtti = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.runtime_type_info = rtti;
        }
        proj.project_level_defaults.cl_compile.runtime_type_info = rtti;
        proj.project_level_defaults.explicit_bools.insert("cl.runtime_type_info");
    } else if (key == "multiprocessor" || key == "mp" || key == "multi_processor_compilation") {
        bool mp = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.multi_processor_compilation = mp;
        }
        proj.project_level_defaults.cl_compile.multi_processor_compilation = mp;
        proj.project_level_defaults.explicit_bools.insert("cl.multi_processor_compilation");
    } else if (key == "simd" || key == "enhanced_instruction_set") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.enhanced_instruction_set = value;
        }
        // Makefile cells declared later (e.g. by [config:*|Android]) take it too, see Phase 1.7.
        proj.project_level_defaults.cl_compile.enhanced_instruction_set = value;
    } else if (key == "floating_point" || key == "fp_model" || key == "floating_point_model") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.floating_point_model = value;
        }
    } else if (key == "inline_function_expansion" || key == "inline_expansion") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.inline_function_expansion = value;
        }
    } else if (key == "favor_size_or_speed" || key == "favor") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.favor_size_or_speed = value;
        }
    } else if (key == "string_pooling") {
        bool sp = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.string_pooling = sp;
        }
    } else if (key == "minimal_rebuild") {
        bool mr = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.minimal_rebuild = mr;
        }
    } else if (key == "basic_runtime_checks" || key == "runtime_checks") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.basic_runtime_checks = value;
        }
    } else if (key == "buffer_security_check" || key == "buffer_security") {
        bool bsc = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.buffer_security_check = bsc;
        }
    } else if (key == "force_conformance_in_for_loop_scope" || key == "force_conformance") {
        bool fc = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.force_conformance_in_for_loop_scope = fc;
        }
    } else if (key == "assembler_listing_location") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.assembler_listing_location = value;
        }
    } else if (key == "object_file_name") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.object_file_name = value;
        }
    } else if (key == "program_database_file_name" || key == "pdb_file") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.program_database_file_name = value;
        }
    } else if (key == "generate_xml_documentation_files" || key == "xml_docs") {
        bool xml = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.generate_xml_documentation_files = xml;
        }
    } else if (key == "browse_information") {
        bool bi = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.browse_information = bi;
        }
    } else if (key == "browse_information_file") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.browse_information_file = value;
        }
    } else if (key == "compile_as") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.compile_as = value;
        }
    } else if (key == "error_reporting") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.error_reporting = value;
        }
    } else if (key == "treat_wchar_t_as_builtin" || key == "treat_wchar_t_as_built_in_type") {
        bool val = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.treat_wchar_t_as_built_in_type = val;
        }
    } else if (key == "assembler_output") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.assembler_output = value;
        }
    } else if (key == "expand_attributed_source") {
        bool val = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.expand_attributed_source = val;
        }
    } else if (key == "openmp" || key == "openmp_support") {
        bool val = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.openmp_support = val;
        }
    } else if (key == "treat_warning_as_error") {
        bool val = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.treat_warning_as_error = val;
        }
    } else if (key == "utf8" || key == "utf8_source") {
        bool val = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.utf8_source = val;
        }
        proj.project_level_defaults.cl_compile.utf8_source = val;
    }
    // PCH settings
    else if (key == "pch" || key == "precompiled_header") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.pch.mode = value;
        }
    } else if (key == "pch_header" || key == "precompiled_header_file") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.pch.header = value;
        }
    } else if (key == "pch_output" || key == "precompiled_header_output_file") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].cl_compile.pch.output = value;
        }
    } else {
        return false;
    }
    return true;
}

bool BuildscriptParser::parse_project_linker_setting(const std::string& key, const std::string& value,
                                                      ParseState& state) {
    Project& proj = *state.current_project;

    // Linker settings
    if (key == "ldflags" || key == "linker_flags" || key == "link_options") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& opts = proj.configurations[config_key].link.additional_options;
            if (!opts.empty()) opts += " ";
            opts += value;
        }
        auto& def_link_opts = proj.project_level_defaults.link.additional_options;
        if (!def_link_opts.empty()) def_link_opts += " ";
        def_link_opts += value;
    } else if (key == "libdirs" || key == "lib_dirs" || key == "additional_library_directories") {
        auto dirs = split(value, ',');
        std::vector<std::string> resolved_dirs;
        for (const auto& dir : dirs) {
            resolved_dirs.push_back(resolve_path(dir, state.base_path));
        }
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& libdirs = proj.configurations[config_key].link.additional_library_directories;
            libdirs.insert(libdirs.end(), resolved_dirs.begin(), resolved_dirs.end());
        }
        auto& def_libdirs = proj.project_level_defaults.link.additional_library_directories;
        def_libdirs.insert(def_libdirs.end(), resolved_dirs.begin(), resolved_dirs.end());
    } else if (key == "libs") {
        // Project-level libs should become Library elements
        auto libs = split(value, ',');
        for (const auto& lib_path : libs) {
            LibraryFile lf;
            lf.path = trim(lib_path);
            proj.libraries.push_back(lf);
        }
    } else if (key == "link_libs" || key == "additional_dependencies") {
        auto libs = split(rebase_library_entries(value, state.base_path), ',');
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& deps = proj.configurations[config_key].link.additional_dependencies;
            deps.insert(deps.end(), libs.begin(), libs.end());
        }
        auto& def_deps = proj.project_level_defaults.link.additional_dependencies;
        def_deps.insert(def_deps.end(), libs.begin(), libs.end());
    } else if (key == "subsystem" || key == "sub_system") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.sub_system = value;
        }
    } else if (key == "ignore_libs" || key == "ignore_specific_default_libraries") {
        auto libs = split(value, ',');
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& ignored = proj.configurations[config_key].link.ignore_specific_default_libraries;
            ignored.insert(ignored.end(), libs.begin(), libs.end());
        }
    } else if (key == "ignore_all_default_libraries" || key == "no_default_libs") {
        bool val = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.ignore_all_default_libraries = val;
        }
    } else if (key == "module_def" || key == "module_definition_file" || key == "def_file") {
        std::string module_def = (value.find("$(") != std::string::npos || value.find("%(") != std::string::npos)
            ? value
            : resolve_path(value, state.base_path);
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.module_definition_file = module_def;
        }
    } else if (key == "show_progress" || key == "link_show_progress") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.show_progress = value;
        }
    } else if (key == "output_file" || key == "link_output_file") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.output_file = value;
        }
    } else if (key == "suppress_startup_banner" || key == "link_suppress_startup_banner") {
        bool ssb = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.suppress_startup_banner = ssb;
        }
    } else if (key == "program_database_file" || key == "link_pdb_file") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.program_database_file = value;
        }
    } else if (key == "base_address") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.base_address = value;
        }
    } else if (key == "target_machine") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.target_machine = value;
        }
    } else if (key == "link_error_reporting") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.error_reporting = value;
        }
    } else if (key == "image_has_safe_exception_handlers" || key == "safe_seh") {
        bool seh = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.image_has_safe_exception_handlers = seh;
        }
    } else if (key == "ldflags" || key == "linker_flags" || key == "link_additional_options") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& opts = proj.configurations[config_key].link.additional_options;
            if (!opts.empty()) opts += " ";
            opts += value;
        }
    } else if (key == "suppress_startup_banner") {
        bool suppress = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.suppress_startup_banner = suppress;
        }
    } else if (key == "show_progress") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.show_progress = value;
        }
    } else if (key == "entry_point" || key == "entry_point_symbol") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.entry_point_symbol = value;
        }
    } else if (key == "link_version" || key == "version") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.version = value;
        }
    } else if (key == "link_output_file") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.output_file = value;
        }
    } else if (key == "link_program_database_file" || key == "link_pdb") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.program_database_file = value;
        }
    } else if (key == "generate_map_file") {
        bool val = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.generate_map_file = val;
        }
    } else if (key == "map_file_name") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.map_file_name = value;
        }
    } else if (key == "fixed_base_address") {
        bool val = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.fixed_base_address = val;
        }
        proj.project_level_defaults.link.fixed_base_address = val;
        proj.project_level_defaults.explicit_bools.insert("link.fixed_base_address");
    } else if (key == "randomized_base_address" || key == "dynamic_base") {
        bool val = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.randomized_base_address = val;
        }
        proj.project_level_defaults.link.randomized_base_address = val;
    } else if (key == "strip") {
        bool val = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.strip = val;
        }
        proj.project_level_defaults.link.strip = val;
    } else if (key == "debug_symbols") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.debug_symbols = to_lower(value);
        }
        proj.project_level_defaults.link.debug_symbols = to_lower(value);
    } else if (key == "large_address_aware") {
        bool val = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].link.large_address_aware = val;
        }
    }
    // Librarian settings (for static libraries)
    else if (key == "lib_output_file") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].lib.output_file = normalize_path(value);
        }
    } else if (key == "lib_suppress_startup_banner") {
        bool ssb = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].lib.suppress_startup_banner = ssb;
        }
    } else if (key == "lib_use_unicode_response_files") {
        bool unicode = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].lib.use_unicode_response_files = unicode;
        }
    } else if (key == "libflags" || key == "lib_options" || key == "lib_additional_options") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& opts = proj.configurations[config_key].lib.additional_options;
            if (!opts.empty()) opts += " ";
            opts += value;
        }
    } else if (key == "lib_additional_dependencies" || key == "lib_deps") {
        auto deps = split(value, ',');
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& lib_deps = proj.configurations[config_key].lib.additional_dependencies;
            lib_deps.insert(lib_deps.end(), deps.begin(), deps.end());
        }
    } else {
        return false;
    }
    return true;
}

bool BuildscriptParser::parse_project_misc_setting(const std::string& key, const std::string& value,
                                                    ParseState& state) {
    Project& proj = *state.current_project;

    // ResourceCompile settings
    if (key == "rc_culture" || key == "resource_culture") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].resource_compile.culture = value;
        }
    } else if (key == "rc_defines" || key == "rc_preprocessor" || key == "resource_defines") {
        auto defs = split(value, ',');
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& defines = proj.configurations[config_key].resource_compile.preprocessor_definitions;
            defines.insert(defines.end(), defs.begin(), defs.end());
        }
    } else if (key == "rc_includes" || key == "resource_includes") {
        auto dirs = split(value, ',');
        std::vector<std::string> resolved_dirs;
        for (const auto& dir : dirs) {
            resolved_dirs.push_back(resolve_path(dir, state.base_path));
        }
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& includes = proj.configurations[config_key].resource_compile.additional_include_directories;
            includes.insert(includes.end(), resolved_dirs.begin(), resolved_dirs.end());
        }
    }
    // Configuration-level properties
    else if (key == "executable_path") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].executable_path = value;
        }
    } else if (key == "generate_manifest") {
        bool gm = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].generate_manifest = gm;
        }
    }
    // NASM assembler settings (project-level → apply to all configs)
    else if (key == "nasm_path") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].nasm.path = value;
        }
        proj.project_level_defaults.nasm.path = value;
    } else if (key == "nasm_format" || key == "nasm_output_format") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].nasm.format = value;
        }
        proj.project_level_defaults.nasm.format = value;
    } else if (key == "nasm_flags" || key == "nasm_options" || key == "nasm_additional_options") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& opts = proj.configurations[config_key].nasm.additional_options;
            if (!opts.empty()) opts += " ";
            opts += value;
        }
        auto& def_opts = proj.project_level_defaults.nasm.additional_options;
        if (!def_opts.empty()) def_opts += " ";
        def_opts += value;
    } else if (key == "nasm_includes" || key == "nasm_include_directories") {
        auto dirs = split(value, ',');
        std::vector<std::string> resolved_dirs;
        for (const auto& dir : dirs) {
            resolved_dirs.push_back(resolve_path(dir, state.base_path));
        }
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& inc = proj.configurations[config_key].nasm.include_directories;
            inc.insert(inc.end(), resolved_dirs.begin(), resolved_dirs.end());
        }
        proj.project_level_defaults.nasm.include_directories.insert(
            proj.project_level_defaults.nasm.include_directories.end(),
            resolved_dirs.begin(), resolved_dirs.end());
    } else if (key == "nasm_defines" || key == "nasm_preprocessor_definitions") {
        auto defs = split(value, ',');
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& nd = proj.configurations[config_key].nasm.preprocessor_definitions;
            nd.insert(nd.end(), defs.begin(), defs.end());
        }
        proj.project_level_defaults.nasm.preprocessor_definitions.insert(
            proj.project_level_defaults.nasm.preprocessor_definitions.end(),
            defs.begin(), defs.end());
    }
    // Message Compiler settings (project-level → apply to all configs)
    else if (key == "mc_header_dir" || key == "mc_header_file_path") {
        std::string resolved = resolve_path(value, state.base_path);
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].mc.header_file_path = resolved;
        }
        proj.project_level_defaults.mc.header_file_path = resolved;
    } else if (key == "mc_rc_dir" || key == "mc_rc_file_path") {
        std::string resolved = resolve_path(value, state.base_path);
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].mc.rc_file_path = resolved;
        }
        proj.project_level_defaults.mc.rc_file_path = resolved;
    } else if (key == "mc_flags" || key == "mc_options" || key == "mc_additional_options") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& opts = proj.configurations[config_key].mc.additional_options;
            if (!opts.empty()) opts += " ";
            opts += value;
        }
        auto& def_opts = proj.project_level_defaults.mc.additional_options;
        if (!def_opts.empty()) def_opts += " ";
        def_opts += value;
    }
    // MIDL compiler settings (project-level → apply to all configs)
    else if (key == "midl_output_dir" || key == "midl_output_directory") {
        std::string resolved = resolve_path(value, state.base_path);
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].midl.output_directory = resolved;
        }
        proj.project_level_defaults.midl.output_directory = resolved;
    } else if (key == "midl_header" || key == "midl_header_file_name") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].midl.header_file_name = value;
        }
        proj.project_level_defaults.midl.header_file_name = value;
    } else if (key == "midl_type_library" || key == "midl_type_library_name") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].midl.type_library_name = value;
        }
        proj.project_level_defaults.midl.type_library_name = value;
    } else if (key == "midl_dlldata" || key == "midl_dlldata_file_name") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].midl.dlldata_file_name = value;
        }
        proj.project_level_defaults.midl.dlldata_file_name = value;
    } else if (key == "midl_iid" || key == "midl_interface_identifier_file_name") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].midl.interface_identifier_file_name = value;
        }
        proj.project_level_defaults.midl.interface_identifier_file_name = value;
    } else if (key == "midl_proxy" || key == "midl_proxy_file_name") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].midl.proxy_file_name = value;
        }
        proj.project_level_defaults.midl.proxy_file_name = value;
    } else if (key == "midl_flags" || key == "midl_options" || key == "midl_additional_options") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& opts = proj.configurations[config_key].midl.additional_options;
            if (!opts.empty()) opts += " ";
            opts += value;
        }
        auto& def_opts = proj.project_level_defaults.midl.additional_options;
        if (!def_opts.empty()) def_opts += " ";
        def_opts += value;
    } else if (key == "midl_defines" || key == "midl_preprocessor_definitions") {
        auto defs = split(value, ',');
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& md = proj.configurations[config_key].midl.preprocessor_definitions;
            md.insert(md.end(), defs.begin(), defs.end());
        }
        proj.project_level_defaults.midl.preprocessor_definitions.insert(
            proj.project_level_defaults.midl.preprocessor_definitions.end(),
            defs.begin(), defs.end());
    } else if (key == "midl_default_char_type") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].midl.default_char_type = value;
        }
        proj.project_level_defaults.midl.default_char_type = value;
    } else if (key == "midl_target_environment") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].midl.target_environment = value;
        }
        proj.project_level_defaults.midl.target_environment = value;
    }
    // Resource compile settings
    else if (key == "resource_defines" || key == "resource_preprocessor_definitions") {
        auto defs = split(value, ',');
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& res_defines = proj.configurations[config_key].resource_compile.preprocessor_definitions;
            res_defines.insert(res_defines.end(), defs.begin(), defs.end());
        }
    } else if (key == "resource_culture") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].resource_compile.culture = value;
        }
    } else if (key == "resource_includes" || key == "resource_additional_include_directories") {
        auto dirs = split(value, ',');
        for (const auto& config_key : state.solution->get_config_keys()) {
            auto& res_includes = proj.configurations[config_key].resource_compile.additional_include_directories;
            res_includes.insert(res_includes.end(), dirs.begin(), dirs.end());
        }
    }
    // Project-level properties
    else if (key == "ignore_warn_duplicated_filename") {
        proj.ignore_warn_compile_duplicated_filename = (value == "true" || value == "yes" || value == "1");
    }
    // Build events
    else if (key == "prebuild" || key == "pre_build_event") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].pre_build_event.command = unescape_newlines(value);
        }
    } else if (key == "prelink" || key == "pre_link_event") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].pre_link_event.command = unescape_newlines(value);
        }
    } else if (key == "postbuild" || key == "post_build_event") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].post_build_event.command = unescape_newlines(value);
        }
    } else if (key == "prebuild_message" || key == "pre_build_event_message") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].pre_build_event.message = unescape_newlines(value);
        }
    } else if (key == "prelink_message" || key == "pre_link_event_message") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].pre_link_event.message = unescape_newlines(value);
        }
    } else if (key == "postbuild_message" || key == "post_build_event_message") {
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].post_build_event.message = unescape_newlines(value);
        }
    } else if (key == "prebuild_use_in_build" || key == "pre_build_event_use_in_build") {
        bool use = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].pre_build_event.use_in_build = use;
        }
    } else if (key == "prelink_use_in_build" || key == "pre_link_event_use_in_build") {
        bool use = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].pre_link_event.use_in_build = use;
        }
    } else if (key == "postbuild_use_in_build" || key == "post_build_event_use_in_build") {
        bool use = (value == "true" || value == "yes" || value == "1");
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj.configurations[config_key].post_build_event.use_in_build = use;
        }
    }
    // Project references
    else if (key == "runtime_dependencies") {
        for (const auto& encoded : split(value, ',')) {
            if (const auto dependency = parse_runtime_dependency(encoded, state.base_path)) {
                proj.runtime_dependencies.push_back(*dependency);
            }
        }
    }
    else if (key == "depends" || key == "dependencies" || key == "project_references") {
        auto deps = split(value, ',');
        const bool link_dependency = (key == "project_references");
        for (const auto& dep_name : deps) {
            std::string trimmed_name = trim(dep_name);
            if (trimmed_name.empty()) continue;
            // The same project may already be referenced (a target_link_libraries entry, or this
            // key repeated in a platform block). Keep one entry: it links if any declaration links.
            auto existing = std::find_if(
                proj.project_references.begin(), proj.project_references.end(),
                [&](const ProjectDependency& d) { return d.name == trimmed_name; });
            if (existing != proj.project_references.end()) {
                existing->link_library_dependencies = existing->link_library_dependencies || link_dependency;
                merge_dependency_scope(*existing, state.get_platform_scope());
                continue;
            }
            ProjectDependency added(trimmed_name, DependencyVisibility::PUBLIC, false, link_dependency);
            added.platforms = state.get_platform_scope();
            proj.project_references.push_back(added);
        }
    } else {
        return false;
    }
    return true;
}

void BuildscriptParser::parse_file_setting(const std::string& file_path, const std::string& setting,
                                           const std::string& config_key, const std::string& value,
                                           ParseState& state) {
    SourceFile* file = find_or_create_source(file_path, state);
    if (!file) return;
    
    if (setting == "includes" || setting == "include_dirs" || setting == "additional_include_directories") {
        auto dirs = split(value, ',');
        std::vector<std::string> resolved_dirs;
        for (const auto& dir : dirs) {
            resolved_dirs.push_back(resolve_path(dir, state.base_path));
        }
        auto& target = file->settings.additional_includes[config_key];
        target.insert(target.end(), resolved_dirs.begin(), resolved_dirs.end());
    } else if (setting == "defines" || setting == "preprocessor" || setting == "preprocessor_definitions") {
        auto defs = split(value, ',');
        auto& target = file->settings.preprocessor_defines[config_key];
        target.insert(target.end(), defs.begin(), defs.end());
    } else if (setting == "flags" || setting == "cflags" || setting == "additional_options") {
        auto flags = split(value, ',');
        auto& target = file->settings.additional_options[config_key];
        target.insert(target.end(), flags.begin(), flags.end());
    } else if (setting == "pch" || setting == "precompiled_header") {
        file->settings.pch[config_key].mode = value;
    } else if (setting == "pch_header" || setting == "precompiled_header_file") {
        file->settings.pch[config_key].header = value;
    } else if (setting == "pch_output" || setting == "precompiled_header_output_file") {
        file->settings.pch[config_key].output = value;
    } else if (setting == "exclude" || setting == "excluded" || setting == "excluded_from_build") {
        bool excluded = (value == "true" || value == "yes" || value == "1");
        file->settings.excluded[config_key] = excluded;
    } else if (setting == "object_file" || setting == "object_file_name") {
        file->settings.object_file[config_key] = value;
    } else if (setting == "compile_as") {
        file->settings.compile_as[config_key] = value;
    } else if (setting == "optimization") {
        file->settings.optimization[config_key] = value;
    }
    // Custom build settings
    else if (setting == "custom_command" || setting == "command") {
        file->custom_command[config_key] = value;
        // Any file with a custom command should be treated as CustomBuild
        if (file->type != FileType::ResourceCompile) {
            file->type = FileType::CustomBuild;
        }
    } else if (setting == "custom_message" || setting == "message") {
        file->custom_message[config_key] = value;
    } else if (setting == "custom_outputs" || setting == "outputs") {
        file->custom_outputs[config_key] = value;
    } else if (setting == "custom_inputs" || setting == "inputs" || setting == "additional_inputs") {
        file->custom_inputs[config_key] = value;
    }
}

bool BuildscriptParser::parse_config_setting(const std::string& key, const std::string& value,
                                              const std::string& config_key, ParseState& state) {
    if (!state.current_project) return false;
    
    auto& cfg = state.current_project->configurations[config_key];
    mark_explicit_bool(cfg, key);
    
    // Configuration-specific settings
    if (key == "type" || key == "configuration_type") {
        bool kernel_mode = false;
        cfg.config_type = parse_buildscript_config_type_value(value, kernel_mode);
        state.config_specific_type_cells.insert(
            std::to_string(state.current_project - state.solution->projects.data()) + "|" + config_key);
        if (kernel_mode) {
            state.current_project->is_kernel_mode = true;
        }
    } else if (key == "optimization") {
        cfg.cl_compile.optimization = value;
    } else if (key == "runtime_library") {
        cfg.cl_compile.runtime_library = value;
    } else if (key == "debug_info" || key == "debug_information_format") {
        cfg.cl_compile.debug_information_format = value;
    } else if (key == "toolset" || key == "platform_toolset") {
        auto& registry = ToolsetRegistry::instance();
        auto resolved = registry.resolve(value);
        
        if (resolved) {
            cfg.platform_toolset = *resolved;
            
            if (!registry.is_known(*resolved)) {
                std::cerr << "Warning: Unknown toolset '" << *resolved << "'\n";
            }
        }
    } else if (key == "windows_sdk" || key == "windows_sdk_version" || key == "windows_target_platform_version") {
        cfg.windows_target_platform_version = value;
    } else if (key == "charset" || key == "character_set") {
        cfg.character_set = value;
    } else if (key == "outdir" || key == "output_dir") {
        // Skip resolve_path for values containing MSBuild variables - they must be preserved as-is
        cfg.out_dir = (value.find("$(") != std::string::npos)
            ? value : resolve_path(value, state.base_path);
    } else if (key == "intdir" || key == "intermediate_dir") {
        cfg.int_dir = (value.find("$(") != std::string::npos)
            ? value : resolve_path(value, state.base_path);
    } else if (key == "includes" || key == "include_dirs" || key == "additional_include_directories") {
        auto dirs = split(value, ',');
        std::vector<std::string> resolved_dirs;
        for (const auto& dir : dirs) {
            resolved_dirs.push_back(resolve_path(dir, state.base_path));
        }
        cfg.cl_compile.additional_include_directories.insert(
            cfg.cl_compile.additional_include_directories.end(), resolved_dirs.begin(), resolved_dirs.end());
    } else if (key == "forced_includes" || key == "forced_include_files") {
        auto files = split(value, ',');
        cfg.cl_compile.forced_include_files = files;
    } else if (key == "defines" || key == "preprocessor" || key == "preprocessor_definitions") {
        auto defs = split(value, ',');
        cfg.cl_compile.preprocessor_definitions.insert(
            cfg.cl_compile.preprocessor_definitions.end(), defs.begin(), defs.end());
    } else if (key == "libs" || key == "link_libs" || key == "additional_dependencies") {
        // Config-level libs should go into AdditionalDependencies
        auto libs = split(rebase_library_entries(value, state.base_path), ',');
        // For static libraries, use lib.additional_dependencies (Librarian)
        // For applications/DLLs, use link.additional_dependencies (Linker)
        if (cfg.config_type == "StaticLibrary") {
            cfg.lib.additional_dependencies.insert(
                cfg.lib.additional_dependencies.end(), libs.begin(), libs.end());
        } else {
            cfg.link.additional_dependencies.insert(
                cfg.link.additional_dependencies.end(), libs.begin(), libs.end());
        }
    } else if (key == "libdirs" || key == "lib_dirs" || key == "additional_library_directories") {
        auto dirs = split(value, ',');
        std::vector<std::string> resolved_dirs;
        for (const auto& dir : dirs) {
            resolved_dirs.push_back(dir.find("$(") != std::string::npos ? dir : resolve_path(dir, state.base_path));
        }
        cfg.link.additional_library_directories.insert(
            cfg.link.additional_library_directories.end(), resolved_dirs.begin(), resolved_dirs.end());
    } else if (key == "ignore_libs" || key == "ignore_specific_default_libraries") {
        auto libs = split(value, ',');
        cfg.link.ignore_specific_default_libraries.insert(
            cfg.link.ignore_specific_default_libraries.end(), libs.begin(), libs.end());
    } else if (key == "link_incremental") {
        cfg.link_incremental = (value == "true" || value == "yes" || value == "1");
    } else if (key == "whole_program_optimization" || key == "wpo" || key == "ltcg") {
        cfg.whole_program_optimization = (value == "true" || value == "yes" || value == "1");
    } else if (key == "generate_debug_info") {
        cfg.link.generate_debug_info = (value == "true" || value == "yes" || value == "1");
    }
    // New compiler settings
    else if (key == "inline_function_expansion" || key == "inline_expansion") {
        cfg.cl_compile.inline_function_expansion = value;
    } else if (key == "favor_size_or_speed" || key == "favor") {
        cfg.cl_compile.favor_size_or_speed = value;
    } else if (key == "string_pooling") {
        cfg.cl_compile.string_pooling = (value == "true" || value == "yes" || value == "1");
    } else if (key == "minimal_rebuild") {
        cfg.cl_compile.minimal_rebuild = (value == "true" || value == "yes" || value == "1");
    } else if (key == "basic_runtime_checks" || key == "runtime_checks") {
        cfg.cl_compile.basic_runtime_checks = value;
    } else if (key == "buffer_security_check" || key == "buffer_security") {
        cfg.cl_compile.buffer_security_check = (value == "true" || value == "yes" || value == "1");
    } else if (key == "force_conformance_in_for_loop_scope" || key == "force_conformance") {
        cfg.cl_compile.force_conformance_in_for_loop_scope = (value == "true" || value == "yes" || value == "1");
    } else if (key == "function_level_linking") {
        cfg.cl_compile.function_level_linking = (value == "true" || value == "yes" || value == "1");
    } else if (key == "intrinsic_functions") {
        cfg.cl_compile.intrinsic_functions = (value == "true" || value == "yes" || value == "1");
    } else if (key == "assembler_listing_location") {
        cfg.cl_compile.assembler_listing_location = value;
    } else if (key == "object_file_name") {
        cfg.cl_compile.object_file_name = value;
    } else if (key == "program_database_file_name" || key == "pdb_file") {
        cfg.cl_compile.program_database_file_name = value;
    } else if (key == "generate_xml_documentation_files" || key == "xml_docs") {
        cfg.cl_compile.generate_xml_documentation_files = (value == "true" || value == "yes" || value == "1");
    } else if (key == "browse_information") {
        cfg.cl_compile.browse_information = (value == "true" || value == "yes" || value == "1");
    } else if (key == "browse_information_file") {
        cfg.cl_compile.browse_information_file = value;
    } else if (key == "warning_level") {
        cfg.cl_compile.warning_level = value;
    } else if (key == "compile_as") {
        cfg.cl_compile.compile_as = value;
    } else if (key == "error_reporting" || key == "compiler_error_reporting") {
        cfg.cl_compile.error_reporting = value;
    } else if (key == "treat_wchar_t_as_builtin" || key == "treat_wchar_t_as_built_in_type") {
        cfg.cl_compile.treat_wchar_t_as_built_in_type = (value == "true" || value == "yes" || value == "1");
    } else if (key == "assembler_output") {
        cfg.cl_compile.assembler_output = value;
    } else if (key == "expand_attributed_source") {
        cfg.cl_compile.expand_attributed_source = (value == "true" || value == "yes" || value == "1");
    } else if (key == "openmp" || key == "openmp_support") {
        cfg.cl_compile.openmp_support = (value == "true" || value == "yes" || value == "1");
    } else if (key == "treat_warning_as_error") {
        cfg.cl_compile.treat_warning_as_error = (value == "true" || value == "yes" || value == "1");
    } else if (key == "utf8" || key == "utf8_source") {
        cfg.cl_compile.utf8_source = (value == "true" || value == "yes" || value == "1");
    } else if (key == "exception_handling" || key == "exceptions") {
        std::string eh_value = value;
        if (value == "false" || value == "no" || value == "0") eh_value = "false";
        else if (value == "true" || value == "yes" || value == "sync") eh_value = "Sync";
        else if (value == "async") eh_value = "Async";
        cfg.cl_compile.exception_handling = eh_value;
    } else if (key == "support_just_my_code") {
        cfg.cl_compile.support_just_my_code = parse_support_just_my_code(value);
    } else if (key == "runtime_type_info" || key == "rtti") {
        cfg.cl_compile.runtime_type_info = (value == "true" || value == "yes" || value == "1");
    } else if (key == "multi_processor_compilation" || key == "multiprocessor" || key == "mp") {
        cfg.cl_compile.multi_processor_compilation = (value == "true" || value == "yes" || value == "1");
    } else if (key == "enhanced_instruction_set" || key == "simd") {
        cfg.cl_compile.enhanced_instruction_set = value;
    } else if (key == "floating_point_model" || key == "floating_point" || key == "fp_model") {
        cfg.cl_compile.floating_point_model = value;
    } else if (key == "language_standard" || key == "std" || key == "cpp_standard") {
        cfg.cl_compile.language_standard = (value.find("stdcpp") == 0) ? value : ("stdcpp" + value);
    } else if (key == "cflags" || key == "compiler_flags" || key == "additional_options") {
        cfg.cl_compile.additional_options = value;
    } else if (key == "objcflags" || key == "objc_flags" || key == "objcxxflags") {
        cfg.cl_compile.objcxx_flags = value;
    } else if (key == "ldflags" || key == "linker_flags" || key == "link_additional_options") {
        cfg.link.additional_options = value;
    }
    // New linker settings
    else if (key == "show_progress" || key == "link_show_progress") {
        cfg.link.show_progress = value;
    } else if (key == "output_file" || key == "link_output_file") {
        cfg.link.output_file = normalize_path(value);
    } else if (key == "suppress_startup_banner" || key == "link_suppress_startup_banner") {
        cfg.link.suppress_startup_banner = (value == "true" || value == "yes" || value == "1");
    } else if (key == "program_database_file" || key == "link_pdb_file") {
        cfg.link.program_database_file = value;
    } else if (key == "subsystem" || key == "sub_system") {
        cfg.link.sub_system = value;
    } else if (key == "optimize_references") {
        cfg.link.optimize_references = (value == "true" || value == "yes" || value == "1");
    } else if (key == "enable_comdat_folding") {
        cfg.link.enable_comdat_folding = (value == "true" || value == "yes" || value == "1");
    } else if (key == "base_address") {
        cfg.link.base_address = value;
    } else if (key == "target_machine") {
        cfg.link.target_machine = value;
    } else if (key == "link_error_reporting") {
        cfg.link.error_reporting = value;
    } else if (key == "image_has_safe_exception_handlers" || key == "safe_seh") {
        cfg.link.image_has_safe_exception_handlers = (value == "true" || value == "yes" || value == "1");
    } else if (key == "link_output_file" || key == "output_file") {
        cfg.link.output_file = value;
    } else if (key == "link_program_database_file" || key == "link_pdb" || key == "program_database_file") {
        cfg.link.program_database_file = value;
    } else if (key == "generate_map_file") {
        cfg.link.generate_map_file = (value == "true" || value == "yes" || value == "1");
    } else if (key == "map_file_name") {
        cfg.link.map_file_name = value;
    } else if (key == "ignore_all_default_libraries" || key == "no_default_libs") {
        cfg.link.ignore_all_default_libraries = (value == "true" || value == "yes" || value == "1");
    } else if (key == "module_def" || key == "module_definition_file" || key == "def_file") {
        cfg.link.module_definition_file = (value.find("$(") != std::string::npos || value.find("%(") != std::string::npos)
            ? value
            : resolve_path(value, state.base_path);
    } else if (key == "fixed_base_address") {
        cfg.link.fixed_base_address = (value == "true" || value == "yes" || value == "1");
    } else if (key == "randomized_base_address" || key == "dynamic_base") {
        cfg.link.randomized_base_address = (value == "true" || value == "yes" || value == "1");
    } else if (key == "strip") {
        cfg.link.strip = (value == "true" || value == "yes" || value == "1");
    } else if (key == "debug_symbols") {
        cfg.link.debug_symbols = to_lower(value);
    } else if (key == "disable_warnings" || key == "disable_specific_warnings") {
        cfg.cl_compile.disable_specific_warnings = split(value, ',');
    } else if (key == "large_address_aware") {
        cfg.link.large_address_aware = (value == "true" || value == "yes" || value == "1");
    } else {
        return parse_config_setting_aux(key, value, config_key, state);
    }
    return true;
}

bool BuildscriptParser::parse_config_setting_aux(const std::string& key, const std::string& value,
                                                  const std::string& config_key, ParseState& state) {
    if (!state.current_project) return false;

    auto& cfg = state.current_project->configurations[config_key];

    // Librarian settings (for static libraries)
    if (key == "lib_output_file") {
        cfg.lib.output_file = normalize_path(value);
    } else if (key == "lib_suppress_startup_banner") {
        cfg.lib.suppress_startup_banner = (value == "true" || value == "yes" || value == "1");
    } else if (key == "lib_use_unicode_response_files") {
        cfg.lib.use_unicode_response_files = (value == "true" || value == "yes" || value == "1");
    } else if (key == "libflags" || key == "lib_options" || key == "lib_additional_options") {
        if (!cfg.lib.additional_options.empty()) cfg.lib.additional_options += " ";
        cfg.lib.additional_options += value;
    }
    // Configuration properties
    else if (key == "executable_path") {
        cfg.executable_path = value;
    } else if (key == "generate_manifest") {
        cfg.generate_manifest = (value == "true" || value == "yes" || value == "1");
    } else if (key == "ignore_import_library") {
        cfg.ignore_import_library = (value == "true" || value == "yes" || value == "1");
    } else if (key == "import_library") {
        cfg.import_library = value;
    } else if (key == "target_name") {
        cfg.target_name = value;
    } else if (key == "target_ext" || key == "target_extension") {
        cfg.target_ext = value;
    }
    // Resource compile settings
    else if (key == "resource_defines" || key == "resource_preprocessor_definitions" || key == "rc_defines" || key == "rc_preprocessor") {
        auto defs = split(value, ',');
        cfg.resource_compile.preprocessor_definitions.insert(
            cfg.resource_compile.preprocessor_definitions.end(), defs.begin(), defs.end());
    } else if (key == "resource_culture" || key == "rc_culture") {
        cfg.resource_compile.culture = value;
    } else if (key == "resource_includes" || key == "resource_additional_include_directories" || key == "rc_includes") {
        auto dirs = split(value, ',');
        std::vector<std::string> resolved_dirs;
        for (const auto& dir : dirs) {
            resolved_dirs.push_back(resolve_path(dir, state.base_path));
        }
        cfg.resource_compile.additional_include_directories.insert(
            cfg.resource_compile.additional_include_directories.end(), resolved_dirs.begin(), resolved_dirs.end());
    }
    // NASM assembler settings
    else if (key == "nasm_path") {
        cfg.nasm.path = value;
    } else if (key == "nasm_format" || key == "nasm_output_format") {
        cfg.nasm.format = value;
    } else if (key == "nasm_flags" || key == "nasm_options" || key == "nasm_additional_options") {
        if (!cfg.nasm.additional_options.empty()) cfg.nasm.additional_options += " ";
        cfg.nasm.additional_options += value;
    } else if (key == "nasm_includes" || key == "nasm_include_directories") {
        auto dirs = split(value, ',');
        for (const auto& dir : dirs) {
            cfg.nasm.include_directories.push_back(resolve_path(dir, state.base_path));
        }
    } else if (key == "nasm_defines" || key == "nasm_preprocessor_definitions") {
        auto defs = split(value, ',');
        cfg.nasm.preprocessor_definitions.insert(
            cfg.nasm.preprocessor_definitions.end(), defs.begin(), defs.end());
    }
    // Message Compiler settings
    else if (key == "mc_header_dir" || key == "mc_header_file_path") {
        cfg.mc.header_file_path = resolve_path(value, state.base_path);
    } else if (key == "mc_rc_dir" || key == "mc_rc_file_path") {
        cfg.mc.rc_file_path = resolve_path(value, state.base_path);
    } else if (key == "mc_flags" || key == "mc_options" || key == "mc_additional_options") {
        if (!cfg.mc.additional_options.empty()) cfg.mc.additional_options += " ";
        cfg.mc.additional_options += value;
    }
    // MIDL compiler settings
    else if (key == "midl_output_dir" || key == "midl_output_directory") {
        cfg.midl.output_directory = resolve_path(value, state.base_path);
    } else if (key == "midl_header" || key == "midl_header_file_name") {
        cfg.midl.header_file_name = value;
    } else if (key == "midl_type_library" || key == "midl_type_library_name") {
        cfg.midl.type_library_name = value;
    } else if (key == "midl_dlldata" || key == "midl_dlldata_file_name") {
        cfg.midl.dlldata_file_name = value;
    } else if (key == "midl_iid" || key == "midl_interface_identifier_file_name") {
        cfg.midl.interface_identifier_file_name = value;
    } else if (key == "midl_proxy" || key == "midl_proxy_file_name") {
        cfg.midl.proxy_file_name = value;
    } else if (key == "midl_flags" || key == "midl_options" || key == "midl_additional_options") {
        if (!cfg.midl.additional_options.empty()) cfg.midl.additional_options += " ";
        cfg.midl.additional_options += value;
    } else if (key == "midl_defines" || key == "midl_preprocessor_definitions") {
        auto defs = split(value, ',');
        cfg.midl.preprocessor_definitions.insert(
            cfg.midl.preprocessor_definitions.end(), defs.begin(), defs.end());
    } else if (key == "midl_default_char_type") {
        cfg.midl.default_char_type = value;
    } else if (key == "midl_target_environment") {
        cfg.midl.target_environment = value;
    }
    // Xdcmake/Bscmake settings
    else if (key == "xdcmake_suppress_startup_banner") {
        cfg.xdcmake.suppress_startup_banner = (value == "true" || value == "yes" || value == "1");
    } else if (key == "bscmake_suppress_startup_banner") {
        cfg.bscmake.suppress_startup_banner = (value == "true" || value == "yes" || value == "1");
    } else if (key == "bscmake_output_file") {
        cfg.bscmake.output_file = value;
    }
    // Manifest settings
    else if (key == "manifest_suppress_startup_banner") {
        cfg.manifest.suppress_startup_banner = (value == "true" || value == "yes" || value == "1");
    } else if (key == "manifest_additional_files") {
        cfg.manifest.additional_manifest_files = value;
    }
    // Build events
    else if (key == "prebuild" || key == "pre_build_event") {
        cfg.pre_build_event.command = unescape_newlines(value);
    } else if (key == "prelink" || key == "pre_link_event") {
        cfg.pre_link_event.command = unescape_newlines(value);
    } else if (key == "postbuild" || key == "post_build_event") {
        cfg.post_build_event.command = unescape_newlines(value);
    } else if (key == "prebuild_message" || key == "pre_build_event_message") {
        cfg.pre_build_event.message = unescape_newlines(value);
    } else if (key == "prelink_message" || key == "pre_link_event_message") {
        cfg.pre_link_event.message = unescape_newlines(value);
    } else if (key == "postbuild_message" || key == "post_build_event_message") {
        cfg.post_build_event.message = unescape_newlines(value);
    } else if (key == "prebuild_use_in_build" || key == "pre_build_event_use_in_build") {
        cfg.pre_build_event.use_in_build = (value == "true" || value == "yes" || value == "1");
    } else if (key == "prelink_use_in_build" || key == "pre_link_event_use_in_build") {
        cfg.pre_link_event.use_in_build = (value == "true" || value == "yes" || value == "1");
    } else if (key == "postbuild_use_in_build" || key == "post_build_event_use_in_build") {
        cfg.post_build_event.use_in_build = (value == "true" || value == "yes" || value == "1");
    }
    // PCH settings
    else if (key == "pch" || key == "precompiled_header") {
        cfg.cl_compile.pch.mode = value;
    } else if (key == "pch_header" || key == "precompiled_header_file") {
        cfg.cl_compile.pch.header = value;
    } else if (key == "pch_output" || key == "precompiled_header_output_file") {
        cfg.cl_compile.pch.output = value;
    } else if (key == "excluded_library") {
        // Handle excluded_library[Config] = path
        // This creates a Library element that is NOT excluded from this config
        auto& proj = *state.current_project;
        std::string lib_path = trim(value);

        // Find or create this library entry
        LibraryFile* found_lib = nullptr;
        for (auto& lib : proj.libraries) {
            if (lib.path == lib_path) {
                found_lib = &lib;
                break;
            }
        }

        if (!found_lib) {
            // Create new library entry, excluded from all configs except this one
            LibraryFile lf;
            lf.path = lib_path;
            for (const auto& [other_config_key, other_cfg] : proj.configurations) {
                if (other_config_key != config_key) {
                    lf.excluded[other_config_key] = true;
                }
            }
            proj.libraries.push_back(lf);
        } else {
            // Library already exists - just ensure this config is NOT excluded
            // and all others ARE excluded
            for (const auto& [other_config_key, other_cfg] : proj.configurations) {
                if (other_config_key != config_key) {
                    found_lib->excluded[other_config_key] = true;
                }
            }
        }
    }
    // Per-config public properties (for bracket notation like public_libs[Win32])
    else if (key == "public_libs" || key == "public_libraries") {
        auto libs = split(value, ',');
        for (const auto& lib : libs) {
            auto trimmed = trim(lib);
            if (trimmed.find('/') != std::string::npos || trimmed.find('\\') != std::string::npos) {
                state.current_project->public_libs_per_config[config_key].push_back(
                    resolve_path(trimmed, state.base_path));
            } else {
                state.current_project->public_libs_per_config[config_key].push_back(trimmed);
            }
        }
    } else if (key == "public_ldflags" || key == "public_linker_flags" || key == "public_link_options") {
        state.current_project->public_ldflags_per_config[config_key].push_back(value);
    } else if (key == "public_libdirs" || key == "public_lib_dirs" || key == "public_library_directories") {
        auto dirs = split(value, ',');
        for (const auto& dir : dirs) {
            state.current_project->public_libdirs_per_config[config_key].push_back(
                resolve_path(trim(dir), state.base_path));
        }
    } else if (key == "public_includes" || key == "public_include_dirs") {
        auto dirs = split(value, ',');
        for (const auto& dir : dirs) {
            state.current_project->public_includes_per_config[config_key].push_back(
                resolve_path(trim(dir), state.base_path));
        }
    } else if (key == "public_defines" || key == "public_preprocessor_definitions") {
        auto defs = split(value, ',');
        auto& v = state.current_project->public_defines_per_config[config_key];
        v.insert(v.end(), defs.begin(), defs.end());
    } else {
        return false;  // Key not recognized as a config-specific setting
    }
    return true;
}

void BuildscriptParser::apply_template(Project& project, const std::string& derived_key,
                                        const std::string& template_key, ParseState& state) {
    // Validate template exists
    auto template_it = project.configurations.find(template_key);
    if (template_it == project.configurations.end()) {
        std::cerr << "Warning: Template configuration '" << template_key
                  << "' not found for derived config '" << derived_key << "'\n";
        return;
    }

    // Check for circular reference
    if (derived_key == template_key) {
        std::cerr << "Error: Circular template reference detected: '"
                  << derived_key << "' references itself\n";
        return;
    }

    // Get or create derived configuration
    Configuration& derived = project.configurations[derived_key];
    const Configuration& tmpl = template_it->second;

    // Mark template relationship
    derived.template_name = template_key;

    // Copy all settings from template, but ONLY if not already set in derived
    // This allows override behavior

    // Configuration-level settings
    if (derived.config_type.empty()) derived.config_type = tmpl.config_type;
    if (derived.platform_toolset.empty()) derived.platform_toolset = tmpl.platform_toolset;
    if (derived.windows_target_platform_version.empty())
        derived.windows_target_platform_version = tmpl.windows_target_platform_version;
    if (derived.character_set.empty()) derived.character_set = tmpl.character_set;
    if (!derived.use_debug_libraries && tmpl.use_debug_libraries)
        derived.use_debug_libraries = tmpl.use_debug_libraries;
    if (!derived.link.large_address_aware && tmpl.link.large_address_aware)
        derived.link.large_address_aware = tmpl.link.large_address_aware;
    merge_bool_settings(derived, tmpl, true);
    if (derived.use_of_mfc.empty()) derived.use_of_mfc = tmpl.use_of_mfc;
    if (derived.use_of_atl.empty()) derived.use_of_atl = tmpl.use_of_atl;
    if (derived.out_dir.empty()) derived.out_dir = tmpl.out_dir;
    if (derived.int_dir.empty()) derived.int_dir = tmpl.int_dir;
    if (derived.target_name.empty()) derived.target_name = tmpl.target_name;
    if (derived.target_ext.empty()) derived.target_ext = tmpl.target_ext;
    if (derived.executable_path.empty()) derived.executable_path = tmpl.executable_path;
    if (!derived.explicit_bools.count("generate_manifest") &&
        (tmpl.explicit_bools.count("generate_manifest") || (derived.generate_manifest && !tmpl.generate_manifest))) {
        derived.generate_manifest = tmpl.generate_manifest;
        if (tmpl.explicit_bools.count("generate_manifest")) derived.explicit_bools.insert("generate_manifest");
    }
    if (derived.import_library.empty()) derived.import_library = tmpl.import_library;

    // Compiler settings - copy if derived hasn't set them
    auto& d_cl = derived.cl_compile;
    const auto& t_cl = tmpl.cl_compile;

    if (d_cl.optimization.empty()) d_cl.optimization = t_cl.optimization;
    if (d_cl.inline_function_expansion.empty())
        d_cl.inline_function_expansion = t_cl.inline_function_expansion;
    if (!d_cl.intrinsic_functions.has_value() && t_cl.intrinsic_functions.has_value())
        d_cl.intrinsic_functions = t_cl.intrinsic_functions;
    if (d_cl.favor_size_or_speed.empty()) d_cl.favor_size_or_speed = t_cl.favor_size_or_speed;

    // Vector settings - copy if derived is empty
    if (d_cl.additional_include_directories.empty())
        d_cl.additional_include_directories = t_cl.additional_include_directories;
    if (d_cl.preprocessor_definitions.empty())
        d_cl.preprocessor_definitions = t_cl.preprocessor_definitions;
    if (d_cl.forced_include_files.empty())
        d_cl.forced_include_files = t_cl.forced_include_files;
    if (d_cl.disable_specific_warnings.empty())
        d_cl.disable_specific_warnings = t_cl.disable_specific_warnings;

    if (d_cl.exception_handling.empty()) d_cl.exception_handling = t_cl.exception_handling;
    if (d_cl.basic_runtime_checks.empty()) d_cl.basic_runtime_checks = t_cl.basic_runtime_checks;
    if (d_cl.runtime_library.empty()) d_cl.runtime_library = t_cl.runtime_library;
    if (!d_cl.function_level_linking.has_value() && t_cl.function_level_linking.has_value())
        d_cl.function_level_linking = t_cl.function_level_linking;
    if (d_cl.enhanced_instruction_set.empty())
        d_cl.enhanced_instruction_set = t_cl.enhanced_instruction_set;
    if (d_cl.floating_point_model.empty()) d_cl.floating_point_model = t_cl.floating_point_model;
    if (!d_cl.support_just_my_code.has_value())
        d_cl.support_just_my_code = t_cl.support_just_my_code;
    if (!d_cl.utf8_source.has_value() && t_cl.utf8_source.has_value())
        d_cl.utf8_source = t_cl.utf8_source;

    // PCH settings
    if (d_cl.pch.mode.empty()) d_cl.pch = t_cl.pch;

    if (d_cl.assembler_listing_location.empty())
        d_cl.assembler_listing_location = t_cl.assembler_listing_location;
    if (d_cl.object_file_name.empty()) d_cl.object_file_name = t_cl.object_file_name;
    if (d_cl.program_database_file_name.empty())
        d_cl.program_database_file_name = t_cl.program_database_file_name;
    if (d_cl.browse_information_file.empty())
        d_cl.browse_information_file = t_cl.browse_information_file;
    if (d_cl.warning_level.empty()) d_cl.warning_level = t_cl.warning_level;
    if (d_cl.debug_information_format.empty())
        d_cl.debug_information_format = t_cl.debug_information_format;
    if (d_cl.compile_as.empty()) d_cl.compile_as = t_cl.compile_as;
    if (d_cl.error_reporting.empty()) d_cl.error_reporting = t_cl.error_reporting;
    if (d_cl.additional_options.empty()) d_cl.additional_options = t_cl.additional_options;
    if (d_cl.language_standard.empty()) d_cl.language_standard = t_cl.language_standard;
    if (d_cl.assembler_output.empty()) d_cl.assembler_output = t_cl.assembler_output;

    // Linker settings
    auto& d_link = derived.link;
    const auto& t_link = tmpl.link;

    if (d_link.show_progress.empty()) d_link.show_progress = t_link.show_progress;
    if (d_link.output_file.empty()) d_link.output_file = t_link.output_file;
    if (d_link.additional_dependencies.empty())
        d_link.additional_dependencies = t_link.additional_dependencies;
    if (d_link.additional_library_directories.empty())
        d_link.additional_library_directories = t_link.additional_library_directories;
    if (d_link.ignore_specific_default_libraries.empty())
        d_link.ignore_specific_default_libraries = t_link.ignore_specific_default_libraries;
    if (d_link.program_database_file.empty())
        d_link.program_database_file = t_link.program_database_file;
    if (d_link.sub_system.empty()) d_link.sub_system = t_link.sub_system;
    if (!d_link.optimize_references.has_value() && t_link.optimize_references.has_value())
        d_link.optimize_references = t_link.optimize_references;
    if (!d_link.enable_comdat_folding.has_value() && t_link.enable_comdat_folding.has_value())
        d_link.enable_comdat_folding = t_link.enable_comdat_folding;
    if (d_link.base_address.empty()) d_link.base_address = t_link.base_address;
    if (d_link.target_machine.empty()) d_link.target_machine = t_link.target_machine;
    if (d_link.error_reporting.empty()) d_link.error_reporting = t_link.error_reporting;
    if (d_link.additional_options.empty()) d_link.additional_options = t_link.additional_options;
    if (d_link.entry_point_symbol.empty()) d_link.entry_point_symbol = t_link.entry_point_symbol;
    if (d_link.version.empty()) d_link.version = t_link.version;
    if (d_link.map_file_name.empty()) d_link.map_file_name = t_link.map_file_name;
    if (!d_link.randomized_base_address.has_value() && t_link.randomized_base_address.has_value())
        d_link.randomized_base_address = t_link.randomized_base_address;
    if (!d_link.strip.has_value() && t_link.strip.has_value())
        d_link.strip = t_link.strip;
    if (d_link.module_definition_file.empty())
        d_link.module_definition_file = t_link.module_definition_file;

    // Librarian settings
    auto& d_lib = derived.lib;
    const auto& t_lib = tmpl.lib;

    if (d_lib.output_file.empty()) d_lib.output_file = t_lib.output_file;
    if (d_lib.additional_options.empty()) d_lib.additional_options = t_lib.additional_options;
    if (d_lib.additional_dependencies.empty())
        d_lib.additional_dependencies = t_lib.additional_dependencies;

    // Resource compiler settings
    auto& d_rc = derived.resource_compile;
    const auto& t_rc = tmpl.resource_compile;

    if (d_rc.preprocessor_definitions.empty())
        d_rc.preprocessor_definitions = t_rc.preprocessor_definitions;
    if (d_rc.culture.empty()) d_rc.culture = t_rc.culture;
    if (d_rc.additional_include_directories.empty())
        d_rc.additional_include_directories = t_rc.additional_include_directories;

    // NASM settings
    if (derived.nasm.path.empty()) derived.nasm.path = tmpl.nasm.path;
    if (derived.nasm.format.empty()) derived.nasm.format = tmpl.nasm.format;
    if (derived.nasm.additional_options.empty()) derived.nasm.additional_options = tmpl.nasm.additional_options;
    if (derived.nasm.include_directories.empty()) derived.nasm.include_directories = tmpl.nasm.include_directories;
    if (derived.nasm.preprocessor_definitions.empty()) derived.nasm.preprocessor_definitions = tmpl.nasm.preprocessor_definitions;

    // Message Compiler settings
    if (derived.mc.header_file_path.empty()) derived.mc.header_file_path = tmpl.mc.header_file_path;
    if (derived.mc.rc_file_path.empty()) derived.mc.rc_file_path = tmpl.mc.rc_file_path;
    if (derived.mc.additional_options.empty()) derived.mc.additional_options = tmpl.mc.additional_options;

    // MIDL settings
    if (derived.midl.output_directory.empty()) derived.midl.output_directory = tmpl.midl.output_directory;
    if (derived.midl.header_file_name.empty()) derived.midl.header_file_name = tmpl.midl.header_file_name;
    if (derived.midl.type_library_name.empty()) derived.midl.type_library_name = tmpl.midl.type_library_name;
    if (derived.midl.dlldata_file_name.empty()) derived.midl.dlldata_file_name = tmpl.midl.dlldata_file_name;
    if (derived.midl.interface_identifier_file_name.empty()) derived.midl.interface_identifier_file_name = tmpl.midl.interface_identifier_file_name;
    if (derived.midl.proxy_file_name.empty()) derived.midl.proxy_file_name = tmpl.midl.proxy_file_name;
    if (derived.midl.preprocessor_definitions.empty()) derived.midl.preprocessor_definitions = tmpl.midl.preprocessor_definitions;
    if (derived.midl.additional_options.empty()) derived.midl.additional_options = tmpl.midl.additional_options;
    if (derived.midl.default_char_type.empty()) derived.midl.default_char_type = tmpl.midl.default_char_type;
    if (derived.midl.target_environment.empty()) derived.midl.target_environment = tmpl.midl.target_environment;

    // Build events
    if (derived.pre_build_event.command.empty())
        derived.pre_build_event = tmpl.pre_build_event;
    if (derived.pre_link_event.command.empty())
        derived.pre_link_event = tmpl.pre_link_event;
    if (derived.post_build_event.command.empty())
        derived.post_build_event = tmpl.post_build_event;

    // Manifest settings
    if (derived.manifest.additional_manifest_files.empty())
        derived.manifest.additional_manifest_files = tmpl.manifest.additional_manifest_files;

    // XDC settings

    // BSC settings
    if (derived.bscmake.output_file.empty())
        derived.bscmake.output_file = tmpl.bscmake.output_file;
}

void BuildscriptParser::parse_uses_pch(const std::string& line, ParseState& state) {
    if (!state.current_project) {
        std::cerr << "Warning: uses_pch() outside of project context at line " << state.line_number << "\n";
        return;
    }

    // Extract content between uses_pch( and )
    size_t start_paren = line.find('(');
    size_t end_paren = line.rfind(')');
    if (start_paren == std::string::npos || end_paren == std::string::npos) {
        std::cerr << "Warning: Malformed uses_pch() at line " << state.line_number << "\n";
        return;
    }

    std::string content = line.substr(start_paren + 1, end_paren - start_paren - 1);

    // Parse parameters: mode, header, [optional output], file_list
    // Expected format: "Mode", "header.h", ["file1.cpp", "file2.cpp"]
    // Or: "Mode", "header.h", "output.pch", ["file1.cpp", "file2.cpp"]

    std::vector<std::string> params;
    bool in_string = false;
    bool in_array = false;
    std::string current_param;

    for (size_t i = 0; i < content.size(); ++i) {
        char c = content[i];

        if (c == '"' && (i == 0 || content[i-1] != '\\')) {
            in_string = !in_string;
            if (!in_string && !current_param.empty()) {
                // End of a string parameter
                params.push_back(trim(current_param));
                current_param.clear();
            }
        } else if (c == '[' && !in_string) {
            in_array = true;
            current_param += c;
        } else if (c == ']' && !in_string) {
            in_array = false;
            current_param += c;
            // End of array parameter
            params.push_back(trim(current_param));
            current_param.clear();
        } else if (c == ',' && !in_string && !in_array) {
            // Parameter separator (skip)
            continue;
        } else if (in_string || in_array) {
            current_param += c;
        }
    }

    // We should have 3 or 4 parameters: mode, header, [output], file_list
    if (params.size() < 3) {
        std::cerr << "Warning: uses_pch() requires at least 3 parameters at line " << state.line_number << "\n";
        return;
    }

    std::string pch_mode = params[0];
    std::string pch_header = params[1];
    std::string pch_output;
    std::string file_list_str;

    if (params.size() == 3) {
        // No output specified
        file_list_str = params[2];
    } else {
        // Output specified
        pch_output = params[2];
        file_list_str = params[3];
    }

    // Parse file list from array format: ["file1.cpp", "file2.cpp"]
    std::vector<std::string> files;
    if (file_list_str.size() >= 2 && file_list_str.front() == '[' && file_list_str.back() == ']') {
        std::string list_content = file_list_str.substr(1, file_list_str.size() - 2);

        // Split by commas, handling quoted strings
        in_string = false;
        std::string current_file;
        for (size_t i = 0; i < list_content.size(); ++i) {
            char c = list_content[i];

            if (c == '"' && (i == 0 || list_content[i-1] != '\\')) {
                in_string = !in_string;
                if (!in_string && !current_file.empty()) {
                    files.push_back(trim(current_file));
                    current_file.clear();
                }
            } else if (c == ',' && !in_string) {
                // Skip comma separators
                continue;
            } else if (in_string) {
                current_file += c;
            }
        }
    }

    // Apply PCH settings to all files in the list
    for (const auto& file_path : files) {
        SourceFile* file = find_or_create_source(file_path, state);
        if (file) {
            // Apply to all configurations using the [*] wildcard
            file->settings.pch[ALL_CONFIGS].mode = pch_mode;
            file->settings.pch[ALL_CONFIGS].header = pch_header;
            if (!pch_output.empty()) {
                file->settings.pch[ALL_CONFIGS].output = pch_output;
            }
        }
    }
}

// Settings of android_apk projects (android_package, android_assets, ...). Returns false for keys that
// are not APK settings so other android_* spellings can still be handled elsewhere.
bool BuildscriptParser::parse_android_apk_setting(const std::string& key, const std::string& value,
                                                  ParseState& state) {
    auto& apk = state.current_project->android_apk;
    auto add_list = [&](std::vector<std::string>& list, bool resolve) {
        for (const auto& entry : split(value, ',')) {
            const std::string t = trim(entry);
            if (!t.empty()) list.push_back(resolve ? resolve_path(t, state.base_path) : t);
        }
    };
    if (key == "android_package") apk.package = value;
    else if (key == "android_label") apk.label = value;
    else if (key == "android_activity") apk.activity = value;
    else if (key == "android_native_lib") apk.native_lib = value;
    else if (key == "android_min_sdk") apk.min_sdk = value;
    else if (key == "android_target_sdk") apk.target_sdk = value;
    else if (key == "android_version_code") apk.version_code = value;
    else if (key == "android_version_name") apk.version_name = value;
    else if (key == "android_manifest") apk.manifest = resolve_path(value, state.base_path);
    else if (key == "android_res") apk.res_dir = resolve_path(value, state.base_path);
    else if (key == "android_icon") apk.icon = value;
    else if (key == "android_activity_attrs") apk.activity_attrs = value;
    else if (key == "android_application_attrs") apk.application_attrs = value;
    else if (key == "android_cpp_shared") apk.cpp_shared = to_lower(value);
    else if (key == "android_assets") add_list(apk.assets, true);
    else if (key == "android_java" || key == "android_jars") {
        // Prebuilt Java: a .jar entry (or a wildcard such as sdk/java/*.jar) is an extra jar that is compiled
        // against and dexed; any other entry of android_java is a source directory.
        for (const auto& entry : split(value, ',')) {
            const std::string t = trim(entry);
            if (t.empty()) continue;
            const bool jar_entry = key == "android_jars" || to_lower(t).size() >= 4 && to_lower(t).compare(to_lower(t).size() - 4, 4, ".jar") == 0;
            if (jar_entry && is_wildcard_path(t)) {
                auto expanded = expand_wildcards(t, state.base_path);
                std::sort(expanded.begin(), expanded.end());
                for (const auto& jar : expanded) apk.jars.push_back(resolve_path(jar, state.base_path));
                continue;
            }
            (jar_entry ? apk.jars : apk.java).push_back(resolve_path(t, state.base_path));
        }
    }
    else if (key == "android_native_libs") {
        // `path/libfoo.so [optional]` marks a library that is skipped when the file does not exist.
        for (const auto& entry : split(value, ',')) {
            std::string t = trim(entry);
            bool optional = false;
            const size_t tag = t.rfind('[');
            if (tag != std::string::npos && t.back() == ']' && to_lower(trim(t.substr(tag + 1, t.size() - tag - 2))) == "optional") {
                optional = true;
                t = trim(t.substr(0, tag));
            }
            if (t.empty()) continue;
            (optional ? apk.optional_native_libs : apk.native_libs).push_back(resolve_path(t, state.base_path));
        }
    }
    else if (key == "android_extract_native_libs") {
        const std::string v = to_lower(trim(value));
        apk.extract_native_libs = v == "true" || v == "yes" || v == "1" || v == "on";
    }
    else if (key == "android_aab") {
        const std::string v = to_lower(trim(value));
        apk.aab = v == "true" || v == "yes" || v == "1" || v == "on";
    }
    else if (key == "android_permissions") add_list(apk.permissions, false);
    else if (key == "android_features") add_list(apk.features, false);
    else return false;
    return true;
}

// A `key = value` line inside a target-architecture block of a non-Windows target (see
// evaluate_condition). cflags, ldflags and defines are stored per architecture on the configuration
// cells (and the project defaults, for cells declared later); the Makefile generator writes them
// under a make conditional. Other keys have no per-architecture form in the Makefile outputs.
void BuildscriptParser::apply_arch_scoped_setting(const std::string& key, const std::string& value,
                                                  const std::string& arch, ParseState& state) {
    enum class Kind { CFlags, LdFlags, Defines, Other };
    Kind kind = Kind::Other;
    if (key == "cflags" || key == "compiler_flags" || key == "additional_options") kind = Kind::CFlags;
    else if (key == "ldflags" || key == "linker_flags" || key == "link_additional_options") kind = Kind::LdFlags;
    else if (key == "defines" || key == "preprocessor" || key == "preprocessor_definitions") kind = Kind::Defines;

    const bool file_context = state.current_file != nullptr || state.in_set_file_properties ||
                              (state.in_file_properties && !state.file_properties_files.empty());
    if (kind == Kind::Other || file_context || state.current_project == nullptr) {
        std::cerr << "Warning: '" << key << "' inside an architecture block (" << arch
                  << ") is not supported for this target; only project or configuration cflags, ldflags and defines are."
                  << " Ignored at line " << state.line_number << "\n";
        return;
    }

    auto add = [&](Configuration& cfg) {
        auto& entry = cfg.arch_settings[arch];
        auto append = [](std::string& target, const std::string& text) {
            if (text.empty()) return;
            if (!target.empty()) target += " ";
            target += text;
        };
        if (kind == Kind::CFlags) append(entry.cflags, value);
        else if (kind == Kind::LdFlags) append(entry.ldflags, value);
        else {
            for (const auto& def : split(value, ',')) {
                const std::string d = trim(def);
                if (!d.empty()) entry.defines.push_back(d);
            }
        }
    };

    Project& proj = *state.current_project;
    if (!state.current_config.empty()) {
        if (state.current_config_targets.empty()) {
            add(proj.configurations[state.current_config]);
        } else {
            for (const auto& target : state.current_config_targets) add(proj.configurations[target]);
        }
        return;
    }
    for (const auto& config_key : state.solution->get_config_keys()) {
        if (is_windows_platform(parse_config_key(config_key).second)) continue;
        add(proj.configurations[config_key]);
    }
    add(proj.project_level_defaults);
}

BuildscriptParser::ConditionResult BuildscriptParser::evaluate_condition(const std::string& condition) {
    // Convert to lowercase for case-insensitive matching
    std::string cond = to_lower(trim(condition));

    // Conditions evaluate against the target OS (--target-os / SIGHMAKE_TARGET_OS), which defaults to
    // the machine running sighmake. Android and iOS are POSIX targets that are not a desktop Linux
    // or macOS, so unix/posix are true while windows/linux/osx are false for them.
    const TargetOS os = target_os();
    const bool is_windows = os == TargetOS::Windows;
    const bool is_linux = os == TargetOS::Linux;
    const bool is_osx = os == TargetOS::MacOS;
    const bool is_ios = os == TargetOS::IOS;
    const bool is_android = os == TargetOS::Android;

    // OS-level conditions: settings apply to ALL configurations
    bool is_unix = !is_windows;

    // Host conditions describe the machine running the build (where prebuild/postbuild commands
    // execute), regardless of --target-os. They are what command blocks should branch on.
    const TargetOS host = host_os();
    const bool host_is_windows = host == TargetOS::Windows;
    const bool host_is_linux = host == TargetOS::Linux;
    const bool host_is_osx = host == TargetOS::MacOS;
    if (cond == "host_windows") return {host_is_windows, ""};
    if (cond == "host_linux") return {host_is_linux, ""};
    if (cond == "host_osx" || cond == "host_macos" || cond == "host_darwin") return {host_is_osx, ""};
    if (cond == "host_posix" || cond == "host_unix") return {!host_is_windows, ""};

    if (cond == "windows") return {is_windows, ""};
    if (cond == "linux") return {is_linux, ""};
    if (cond == "osx" || cond == "macos" || cond == "darwin") return {is_osx, ""};
    if (cond == "unix" || cond == "posix") return {is_unix, ""};

    // env(NAME): true when the environment variable is set to something other than "", "0", "false", "no"
    // or "off" at generation time; !env(NAME) negates. Use it to switch a pre-build step or a block on and off.
    {
        const std::string original = trim(condition);
        const bool negated = !original.empty() && original[0] == '!';
        const std::string body = negated ? trim(original.substr(1)) : original;
        if (to_lower(body).rfind("env(", 0) == 0 && body.back() == ')') {
            const std::string name = trim(body.substr(4, body.size() - 5));
            const char* raw = name.empty() ? nullptr : std::getenv(name.c_str());
            const std::string value = to_lower(trim(raw ? raw : ""));
            const bool set = !(value.empty() || value == "0" || value == "false" || value == "no" || value == "off");
            return {negated ? !set : set, ""};
        }
    }

    // Platform-level conditions: settings apply only to matching platform configurations
    if (cond == "win32") return {is_windows, "Win32"};
    if (cond == "x64") return {is_windows, "x64"};
    // Android is a cross-compile target, so the block executes on every host OS;
    // the platform filter restricts the settings to Android configurations.
    if (cond == "android") return {true, "Android"};
    if (cond == "ios") return {is_ios, ""};

    // Target-architecture conditions: x86_64 (amd64), x86 (i386..i686), arm64 (aarch64), arm (armv7).
    // A Windows target routes the block to the matching Visual Studio platform cells (x64, Win32,
    // ARM64, ARM), like if(x64). Other targets execute the block and scope its cflags, ldflags and
    // defines to that architecture: the Makefile generator writes them under a make conditional on
    // the compiler's target (desktop) or ANDROID_ABI (Android), so one generation serves every
    // architecture. Negated architecture conditions are not supported.
    if (const std::string arch = canonical_target_arch(cond); !arch.empty()) {
        if (is_windows) return {true, visual_studio_platform_for_arch(arch), "", true};
        return {true, "", arch, true};
    }

    // Check for negation
    if (cond.size() > 1 && cond[0] == '!') {
         std::string sub = cond.substr(1);
         if (sub == "host_windows") return {!host_is_windows, ""};
         if (sub == "host_linux") return {!host_is_linux, ""};
         if (sub == "host_osx" || sub == "host_macos" || sub == "host_darwin") return {!host_is_osx, ""};
         if (sub == "host_posix" || sub == "host_unix") return {host_is_windows, ""};
         if (sub == "windows") return {!is_windows, ""};
         if (sub == "linux") return {!is_linux, ""};
         if (sub == "osx" || sub == "macos" || sub == "darwin") return {!is_osx, ""};
         if (sub == "unix" || sub == "posix") return {!is_unix, ""};
         if (sub == "ios") return {!is_ios, ""};
         if (sub == "android") return {!is_android, ""};
         if (sub == "win32") return {is_windows, "x64"};
         if (sub == "x64") return {is_windows, "Win32"};
         if (!canonical_target_arch(sub).empty()) {
             std::cerr << "Warning: negated architecture condition '" << condition
                       << "' is not supported; use the positive architecture blocks instead\n";
             return {false, ""};
         }
    }

    std::cerr << "Warning: Unknown condition '" << condition << "'\n";
    return {false, ""};
}

void BuildscriptParser::propagate_target_link_libraries(Solution& solution) {
    // For each project, propagate public_includes, public_libs, and public_defines
    // from all projects it depends on via target_link_libraries (project_references)
    // Respects CMake-style visibility: PUBLIC, PRIVATE, INTERFACE
    for (auto& proj : solution.projects) {
        // Runtime dependencies follow the complete physical link graph. Visibility controls
        // compile/link usage propagation, not whether a load-time DLL remains required by the
        // final image through a private static-library implementation detail.
        std::vector<std::string> runtime_queue;
        std::set<std::string> runtime_processed;
        for (const auto& direct : proj.project_references) {
            if (direct.link_library_dependencies) runtime_queue.push_back(direct.name);
        }
        while (!runtime_queue.empty()) {
            const std::string dependency_name = runtime_queue.back();
            runtime_queue.pop_back();
            if (!runtime_processed.insert(dependency_name).second) continue;
            Project* runtime_project = nullptr;
            for (auto& candidate : solution.projects) {
                if (candidate.name == dependency_name) {
                    runtime_project = &candidate;
                    break;
                }
            }
            if (!runtime_project) continue;
            for (const RuntimeDependency& runtime : runtime_project->runtime_dependencies) {
                const auto duplicate = std::find_if(
                    proj.runtime_dependencies.begin(), proj.runtime_dependencies.end(),
                    [&](const RuntimeDependency& existing) {
                        return existing.name == runtime.name && existing.source == runtime.source &&
                            existing.stage_path == runtime.stage_path &&
                            existing.required == runtime.required;
                    });
                if (duplicate == proj.runtime_dependencies.end()) {
                    proj.runtime_dependencies.push_back(runtime);
                }
            }
            for (const auto& transitive : runtime_project->project_references) {
                if (transitive.link_library_dependencies) runtime_queue.push_back(transitive.name);
            }
        }

        // Edges declared inside a platform-conditional block (`if(Android) { ... }`) only apply to
        // that platform, so the usage requirements are propagated once per platform.
        for (const auto& platform : solution.platforms) {
        std::vector<std::string> platform_config_keys;
        for (const auto& config : solution.configurations) platform_config_keys.push_back(config + "|" + platform);

        // Work queue: (dependency_name, effective_visibility)
        std::vector<std::pair<std::string, DependencyVisibility>> to_process;
        // Dependencies already handled, mapped to whether they were added to this project. One reached
        // first only through an INTERFACE edge is handled again when it is also reached through a
        // PUBLIC or PRIVATE edge, so the order of the edges does not decide what the project receives.
        std::map<std::string, bool> processed;

        // Initialize with direct dependencies
        for (const auto& dep : proj.project_references) {
            if (!dep.link_library_dependencies || !dependency_applies_to_platform(dep, platform)) {
                continue;
            }
            to_process.push_back({dep.name, dep.visibility});
        }

        while (!to_process.empty()) {
            auto [dep_name, visibility] = to_process.back();
            to_process.pop_back();

            const bool adds_locally = visibility != DependencyVisibility::INTERFACE;
            auto seen = processed.find(dep_name);
            if (seen != processed.end() && (seen->second || !adds_locally)) continue;
            processed[dep_name] = adds_locally;

            // Find the dependency project
            Project* dep = nullptr;
            for (auto& p : solution.projects) {
                if (p.name == dep_name) {
                    dep = &p;
                    break;
                }
            }
            if (!dep) continue;

            // Determine what to do based on visibility
            // Two independent decisions: local addition vs transitive propagation
            // should_add_locally: Add to current project's configuration (PUBLIC or PRIVATE)
            // should_propagate_transitively: Add to processing queue for dependents (PUBLIC or INTERFACE)
            bool should_add_locally =
                (visibility == DependencyVisibility::PUBLIC ||
                 visibility == DependencyVisibility::PRIVATE);

            bool should_propagate_transitively =
                (visibility == DependencyVisibility::PUBLIC ||
                 visibility == DependencyVisibility::INTERFACE);

            // Propagate to all configurations
            for (const auto& config_key : platform_config_keys) {
                // Add locally if visibility permits (PUBLIC or PRIVATE)
                if (should_add_locally) {
                    // Propagate public_includes (all-config)
                    auto& proj_includes = proj.configurations[config_key]
                        .cl_compile.additional_include_directories;
                    for (const auto& inc : dep->public_includes) {
                        if (std::find(proj_includes.begin(), proj_includes.end(), inc)
                            == proj_includes.end()) {
                            proj_includes.push_back(inc);
                        }
                    }
                    // Propagate public_includes (per-config)
                    auto inc_it = dep->public_includes_per_config.find(config_key);
                    if (inc_it != dep->public_includes_per_config.end()) {
                        for (const auto& inc : inc_it->second) {
                            if (std::find(proj_includes.begin(), proj_includes.end(), inc)
                                == proj_includes.end()) {
                                proj_includes.push_back(inc);
                            }
                        }
                    }

                    // Propagate public_libs (all-config)
                    auto& proj_libs = proj.configurations[config_key]
                        .link.additional_dependencies;
                    for (const auto& lib : dep->public_libs) {
                        if (std::find(proj_libs.begin(), proj_libs.end(), lib)
                            == proj_libs.end()) {
                            proj_libs.push_back(lib);
                        }
                    }
                    // Propagate public_libs (per-config)
                    auto lib_it = dep->public_libs_per_config.find(config_key);
                    if (lib_it != dep->public_libs_per_config.end()) {
                        for (const auto& lib : lib_it->second) {
                            if (std::find(proj_libs.begin(), proj_libs.end(), lib)
                                == proj_libs.end()) {
                                proj_libs.push_back(lib);
                            }
                        }
                    }

                    // Propagate public_ldflags. A static library is not linked, so it takes none; the images
                    // that link it receive them through the same PUBLIC / INTERFACE edges.
                    auto& proj_link = proj.configurations[config_key];
                    if (proj_link.config_type != "StaticLibrary") {
                        auto& options = proj_link.link.additional_options;
                        const auto append_option = [&options](const std::string& option) {
                            // Whole-token match: "/X:a" is present in "/Y /X:a", not in "/X:ab".
                            if ((" " + options + " ").find(" " + option + " ") != std::string::npos) return;
                            if (!options.empty()) options += " ";
                            options += option;
                        };
                        for (const auto& option : dep->public_ldflags) append_option(option);
                        auto flags_it = dep->public_ldflags_per_config.find(config_key);
                        if (flags_it != dep->public_ldflags_per_config.end()) {
                            for (const auto& option : flags_it->second) append_option(option);
                        }
                    }

                    // Propagate public_libdirs (all-config)
                    auto& proj_libdirs = proj.configurations[config_key]
                        .link.additional_library_directories;
                    for (const auto& dir : dep->public_libdirs) {
                        if (std::find(proj_libdirs.begin(), proj_libdirs.end(), dir)
                            == proj_libdirs.end()) {
                            proj_libdirs.push_back(dir);
                        }
                    }
                    // Propagate public_libdirs (per-config)
                    auto libdir_it = dep->public_libdirs_per_config.find(config_key);
                    if (libdir_it != dep->public_libdirs_per_config.end()) {
                        for (const auto& dir : libdir_it->second) {
                            if (std::find(proj_libdirs.begin(), proj_libdirs.end(), dir)
                                == proj_libdirs.end()) {
                                proj_libdirs.push_back(dir);
                            }
                        }
                    }

                    // Propagate public_defines (all-config)
                    auto& proj_defines = proj.configurations[config_key]
                        .cl_compile.preprocessor_definitions;
                    for (const auto& def : dep->public_defines) {
                        if (std::find(proj_defines.begin(), proj_defines.end(), def)
                            == proj_defines.end()) {
                            proj_defines.push_back(def);
                        }
                    }
                    // Propagate public_defines (per-config)
                    auto def_it = dep->public_defines_per_config.find(config_key);
                    if (def_it != dep->public_defines_per_config.end()) {
                        for (const auto& def : def_it->second) {
                            if (std::find(proj_defines.begin(), proj_defines.end(), def)
                                == proj_defines.end()) {
                                proj_defines.push_back(def);
                            }
                        }
                    }
                }
            }

            // Handle transitive dependencies (dependencies of dependencies)
            for (const auto& trans_dep : dep->project_references) {
                if (!trans_dep.link_library_dependencies || !dependency_applies_to_platform(trans_dep, platform)) {
                    continue;
                }
                auto trans_seen = processed.find(trans_dep.name);
                if (trans_seen == processed.end() || !trans_seen->second) {
                    // Determine effective visibility for transitive dependency
                    DependencyVisibility effective_vis;

                    if (trans_dep.visibility == DependencyVisibility::PRIVATE) {
                        // PRIVATE doesn't propagate - skip it
                        continue;
                    } else if (trans_dep.visibility == DependencyVisibility::PUBLIC) {
                        // PUBLIC propagates based on current visibility
                        if (visibility == DependencyVisibility::PRIVATE) {
                            // PRIVATE boundary: add to current project but don't propagate further
                            effective_vis = DependencyVisibility::PRIVATE;
                        } else {
                            effective_vis = visibility;  // Inherit current visibility
                        }
                    } else {  // INTERFACE
                        // INTERFACE means "propagate to consumers" - inherit current visibility
                        // PUBLIC + INTERFACE → PUBLIC (consumer gets it and propagates)
                        // PRIVATE + INTERFACE → PRIVATE (consumer gets it locally only)
                        // INTERFACE + INTERFACE → INTERFACE (consumer doesn't get it, passes through)
                        effective_vis = visibility;
                    }

                    to_process.push_back({trans_dep.name, effective_vis});
                }
            }
        }
        }
    }
}

// Resolve ${VARIABLE} references in a string
std::string BuildscriptParser::resolve_variables(const std::string& str, const ParseState& state) {
    std::string result = str;
    size_t pos = 0;

    while ((pos = result.find("${", pos)) != std::string::npos) {
        size_t end = result.find('}', pos);
        if (end == std::string::npos) break;  // Unclosed variable

        std::string var_name = result.substr(pos + 2, end - (pos + 2));

        // ${NAME:-default} supplies an explicit fallback for a variable that is undefined or empty
        // (for example a value a game's data normally fills in through -D NAME=VALUE).
        std::string fallback;
        bool has_fallback = false;
        if (const size_t sep = var_name.find(":-"); sep != std::string::npos) {
            fallback = var_name.substr(sep + 2);
            var_name.resize(sep);
            has_fallback = true;
        }

        std::string var_value;
        auto it = state.variables.find(var_name);
        if (it != state.variables.end()) {
            var_value = it->second;
        }
        if (has_fallback && var_value.empty()) {
            var_value = fallback;
        }
        // If variable not found, replace with empty string

        result.replace(pos, end - pos + 1, var_value);
        pos += var_value.length();
    }

    return result;
}

// Parse find_package() function call
void BuildscriptParser::parse_find_package(const std::string& line, ParseState& state) {
    // Extract content between parentheses
    size_t start_paren = line.find('(');
    size_t end_paren = line.rfind(')');
    if (start_paren == std::string::npos || end_paren == std::string::npos) {
        std::cerr << "Warning: Malformed find_package() at line " << state.line_number << "\n";
        return;
    }

    std::string content = line.substr(start_paren + 1, end_paren - start_paren - 1);
    auto tokens = split(content, ' ');

    // Also split by comma for flexibility
    if (tokens.size() == 1 && tokens[0].find(',') != std::string::npos) {
        tokens = split(content, ',');
    }

    if (tokens.empty()) {
        std::cerr << "Warning: find_package() requires at least a package name at line "
                  << state.line_number << "\n";
        return;
    }

    std::string package_name = trim(tokens[0]);
    bool required = false;
    bool no_propagate = false;

    // Check for REQUIRED and NO_PROPAGATE keywords
    for (size_t i = 1; i < tokens.size(); ++i) {
        std::string t = trim(tokens[i]);
        if (t == "REQUIRED") {
            required = true;
        } else if (t == "NO_PROPAGATE") {
            no_propagate = true;
        }
    }

    // Normalize package name for comparison
    std::string package_lower = to_lower(package_name);

    // Call appropriate package finder
    PackageFindResult result;

    if (package_lower == "vulkan") {
        result = find_vulkan();
    } else if (package_lower == "opengl") {
        result = find_opengl();
    } else if (package_lower == "sdl2") {
        result = find_sdl2();
    } else if (package_lower == "sdl3") {
        result = find_sdl3();
    } else if (package_lower == "directx11") {
        result = find_directx11();
    } else if (package_lower == "directx12") {
        result = find_directx12();
    } else if (package_lower == "directx9" || package_lower == "dx9") {
        result = find_directx9();
    } else if (package_lower == "directx10" || package_lower == "dx10") {
        result = find_directx10();
    } else {
        std::cerr << "Warning: Unknown package '" << package_name << "' at line "
                  << state.line_number << "\n";
        result.found = false;
        result.error_message = "Unknown package: " + package_name;
    }

    if (result.found) {
        // Set variables
        state.variables[package_name + "_FOUND"] = "TRUE";
        state.variables[package_name + "_INCLUDE_DIRS"] = result.include_dirs;
        state.variables[package_name + "_LIBRARIES"] = result.libraries;
        if (!result.library_dirs.empty()) {
            state.variables[package_name + "_LIBRARY_DIRS"] = result.library_dirs;
            // Also set as _LIBRARY_DIRS_X86 for packages that provide both architectures
            state.variables[package_name + "_LIBRARY_DIRS_X86"] = result.library_dirs;
        }
        if (!result.library_dirs_x64.empty()) {
            state.variables[package_name + "_LIBRARY_DIRS_X64"] = result.library_dirs_x64;
        }
        if (!result.version.empty()) {
            state.variables[package_name + "_VERSION"] = result.version;
        }
        state.found_packages.insert(package_name);

        // Store in solution for automatic propagation via target_link_libraries
        if (!no_propagate && state.solution) {
            state.solution->found_packages[package_name] = result;
        }

        std::cout << "[find_package] Found " << package_name;
        if (!result.version.empty()) {
            std::cout << " version " << result.version;
        }
        std::cout << "\n";
        std::cout << "  Include dirs: " << result.include_dirs << "\n";
        std::cout << "  Libraries: " << result.libraries << "\n";
        if (!result.library_dirs.empty()) {
            std::cout << "  Library dirs (x86): " << result.library_dirs << "\n";
        }
        if (!result.library_dirs_x64.empty()) {
            std::cout << "  Library dirs (x64): " << result.library_dirs_x64 << "\n";
        }
    } else {
        state.variables[package_name + "_FOUND"] = "FALSE";

        if (required) {
            throw std::runtime_error("Required package '" + package_name +
                                     "' not found: " + result.error_message);
        } else {
            std::cerr << "[find_package] Package " << package_name << " not found: "
                      << result.error_message << "\n";
        }
    }
}

#if defined(__linux__) || defined(__APPLE__)
// Unix pkg-config helper (Linux and macOS)
PackageFindResult BuildscriptParser::try_pkg_config(const std::string& package_name) {
    PackageFindResult result;

    // Check if pkg-config can find the package
    std::string check_cmd = "pkg-config --exists " + package_name + " 2>/dev/null";
    int ret = std::system(check_cmd.c_str());

    if (ret != 0) {
        result.error_message = "pkg-config cannot find " + package_name;
        return result;
    }

    // Get cflags (includes)
    std::string cflags_cmd = "pkg-config --cflags " + package_name + " 2>/dev/null";
    FILE* pipe = popen(cflags_cmd.c_str(), "r");
    if (pipe) {
        char buffer[1024];
        std::string cflags;
        while (fgets(buffer, sizeof(buffer), pipe) != nullptr) {
            cflags += buffer;
        }
        pclose(pipe);

        // Parse -I flags
        std::istringstream iss(cflags);
        std::string token;
        std::vector<std::string> includes;
        while (iss >> token) {
            if (token.substr(0, 2) == "-I") {
                includes.push_back(token.substr(2));
            }
        }
        for (size_t i = 0; i < includes.size(); ++i) {
            if (i > 0) result.include_dirs += ";";
            result.include_dirs += includes[i];
        }
    }

    // Get libs
    std::string libs_cmd = "pkg-config --libs " + package_name + " 2>/dev/null";
    pipe = popen(libs_cmd.c_str(), "r");
    if (pipe) {
        char buffer[1024];
        std::string libs;
        while (fgets(buffer, sizeof(buffer), pipe) != nullptr) {
            libs += buffer;
        }
        pclose(pipe);

        // Parse -l and -L flags
        std::istringstream iss(libs);
        std::string token;
        std::vector<std::string> lib_names;
        std::vector<std::string> lib_dirs;
        while (iss >> token) {
            if (token.substr(0, 2) == "-l") {
                lib_names.push_back(token.substr(2));
            } else if (token.substr(0, 2) == "-L") {
                lib_dirs.push_back(token.substr(2));
            }
        }
        for (size_t i = 0; i < lib_names.size(); ++i) {
            if (i > 0) result.libraries += ";";
            result.libraries += lib_names[i];
        }
        for (size_t i = 0; i < lib_dirs.size(); ++i) {
            if (i > 0) result.library_dirs += ";";
            result.library_dirs += lib_dirs[i];
        }
    }

    // Get version
    std::string version_cmd = "pkg-config --modversion " + package_name + " 2>/dev/null";
    pipe = popen(version_cmd.c_str(), "r");
    if (pipe) {
        char buffer[128];
        if (fgets(buffer, sizeof(buffer), pipe) != nullptr) {
            result.version = trim(buffer);
        }
        pclose(pipe);
    }

    result.found = true;
    return result;
}
#endif // defined(__linux__) || defined(__APPLE__)

// Package finder: Vulkan
PackageFindResult BuildscriptParser::find_vulkan() {
    PackageFindResult result;

    // Android: Vulkan comes from the NDK sysroot (headers plus libvulkan.so stubs), never from the
    // host's Vulkan SDK. No include directory is added: clang already searches the sysroot, and
    // an explicit -I of the sysroot include directory would reorder C++ standard library headers.
    if (target_os() == TargetOS::Android) {
        auto ndk = android_sdk::find_ndk();
        if (!ndk) {
            result.error_message = "Android NDK not found. Set ANDROID_NDK_HOME or ANDROID_HOME.";
            return result;
        }
        if (!fsio::exists(android_sdk::ndk_sysroot(*ndk) / "usr" / "include" / "vulkan" / "vulkan.h")) {
            result.error_message = "vulkan/vulkan.h not found in the NDK sysroot (" + ndk->string() + ")";
            return result;
        }
        result.found = true;
        result.libraries = "vulkan";
        return result;
    }

#if defined(_WIN32)
    // Windows: Check VULKAN_SDK environment variable
    const char* vulkan_sdk = std::getenv("VULKAN_SDK");
    if (vulkan_sdk) {
        fs::path sdk_path(vulkan_sdk);
        fs::path include_path = sdk_path / "Include";
        fs::path lib_path = sdk_path / "Lib";

        if (fsio::exists(include_path) && fsio::exists(lib_path)) {
            result.found = true;
            result.include_dirs = include_path.string();
            result.library_dirs = lib_path.string();
            result.libraries = "vulkan-1.lib";
        } else {
            result.error_message = "VULKAN_SDK found but Include/Lib directories missing";
        }
    } else {
        result.error_message = "VULKAN_SDK environment variable not set";
    }

#elif defined(__linux__) || defined(__APPLE__)
    // Linux/macOS: Try pkg-config first, then fallback to standard paths
    result = try_pkg_config("vulkan");

    if (result.found && result.include_dirs.empty()) {
        // pkg-config found Vulkan but no -I flags (system include path)
        // Set default include path for vulkan/vulkan.h
        if (fsio::exists("/usr/include/vulkan/vulkan.h")) {
            result.include_dirs = "/usr/include";
        }
    }

    if (!result.found) {
        // Fallback: Check standard paths
        if (fsio::exists("/usr/include/vulkan/vulkan.h")) {
            result.found = true;
            result.include_dirs = "/usr/include";
            result.libraries = "vulkan";
        } else {
            result.error_message = "Vulkan SDK not found. Install libvulkan-dev or set VULKAN_SDK.";
        }
    }
#else
    result.error_message = "Platform not supported for Vulkan detection";
#endif

    return result;
}

// Package finder: OpenGL
PackageFindResult BuildscriptParser::find_opengl() {
    PackageFindResult result;

    // Android: OpenGL ES and EGL come from the NDK sysroot (see find_vulkan).
    if (target_os() == TargetOS::Android) {
        auto ndk = android_sdk::find_ndk();
        if (!ndk) {
            result.error_message = "Android NDK not found. Set ANDROID_NDK_HOME or ANDROID_HOME.";
            return result;
        }
        if (!fsio::exists(android_sdk::ndk_sysroot(*ndk) / "usr" / "include" / "GLES3" / "gl3.h")) {
            result.error_message = "GLES3/gl3.h not found in the NDK sysroot (" + ndk->string() + ")";
            return result;
        }
        result.found = true;
        result.libraries = "GLESv3;EGL";
        return result;
    }

#if defined(_WIN32)
    // Windows: OpenGL is always available via Windows SDK
    result.found = true;
    result.include_dirs = "";  // System include path
    result.libraries = "opengl32.lib";

#elif defined(__linux__) || defined(__APPLE__)
    // Linux/macOS: Try pkg-config first
    result = try_pkg_config("gl");

    if (!result.found) {
        // Fallback: Check standard paths
        if (fsio::exists("/usr/include/GL/gl.h")) {
            result.found = true;
            result.include_dirs = "/usr/include";
            result.libraries = "GL";
        } else {
            result.error_message = "OpenGL development headers not found. Install libgl1-mesa-dev.";
        }
    }
#else
    result.error_message = "Platform not supported for OpenGL detection";
#endif

    return result;
}

// Package finder: SDL2
PackageFindResult BuildscriptParser::find_sdl2() {
    PackageFindResult result;

#if defined(_WIN32)
    // Windows: Check SDL2_DIR environment variable
    const char* sdl2_dir = std::getenv("SDL2_DIR");
    if (!sdl2_dir) {
        sdl2_dir = std::getenv("SDL2");
    }

    if (sdl2_dir) {
        fs::path sdk_path(sdl2_dir);
        fs::path include_path = sdk_path / "include";
        fs::path lib_path = sdk_path / "lib" / "x64";

        // Try alternate paths
        if (!fsio::exists(lib_path)) {
            lib_path = sdk_path / "lib";
        }

        if (fsio::exists(include_path / "SDL.h") ||
            fsio::exists(include_path / "SDL2" / "SDL.h")) {
            result.found = true;
            result.include_dirs = include_path.string();
            result.library_dirs = lib_path.string();
            result.libraries = "SDL2.lib;SDL2main.lib";
        } else {
            result.error_message = "SDL2_DIR found but SDL.h not in expected location";
        }
    } else {
        // Try common installation paths
        std::vector<std::string> search_paths = {
            "C:/SDL2",
            "C:/Libraries/SDL2",
            "C:/Program Files/SDL2",
            "C:/Program Files (x86)/SDL2"
        };

        for (const auto& path : search_paths) {
            fs::path sdk_path(path);
            if (fsio::exists(sdk_path / "include" / "SDL.h") ||
                fsio::exists(sdk_path / "include" / "SDL2" / "SDL.h")) {
                result.found = true;
                result.include_dirs = (sdk_path / "include").string();
                fs::path lib_path = sdk_path / "lib" / "x64";
                if (!fsio::exists(lib_path)) {
                    lib_path = sdk_path / "lib";
                }
                result.library_dirs = lib_path.string();
                result.libraries = "SDL2.lib;SDL2main.lib";
                break;
            }
        }

        if (!result.found) {
            result.error_message = "SDL2_DIR not set and SDL2 not found in common paths";
        }
    }

#elif defined(__linux__) || defined(__APPLE__)
    // Linux/macOS: Use pkg-config
    result = try_pkg_config("sdl2");

    if (!result.found) {
        // Fallback
        if (fsio::exists("/usr/include/SDL2/SDL.h")) {
            result.found = true;
            result.include_dirs = "/usr/include/SDL2";
            result.libraries = "SDL2";
        } else {
            result.error_message = "SDL2 not found. Install libsdl2-dev.";
        }
    }
#else
    result.error_message = "Platform not supported for SDL2 detection";
#endif

    return result;
}

// Package finder: SDL3
PackageFindResult BuildscriptParser::find_sdl3() {
    PackageFindResult result;

#if defined(_WIN32)
    // Windows: Check SDL3_DIR environment variable
    const char* sdl3_dir = std::getenv("SDL3_DIR");
    if (!sdl3_dir) {
        sdl3_dir = std::getenv("SDL3");
    }

    if (sdl3_dir) {
        fs::path sdk_path(sdl3_dir);
        fs::path include_path = sdk_path / "include";
        fs::path lib_path = sdk_path / "lib" / "x64";

        if (!fsio::exists(lib_path)) {
            lib_path = sdk_path / "lib";
        }

        if (fsio::exists(include_path / "SDL3" / "SDL.h")) {
            result.found = true;
            result.include_dirs = include_path.string();
            result.library_dirs = lib_path.string();
            result.libraries = "SDL3.lib";
        } else {
            result.error_message = "SDL3_DIR found but SDL.h not in expected location";
        }
    } else {
        // Try common installation paths
        std::vector<std::string> search_paths = {
            "C:/SDL3",
            "C:/Libraries/SDL3",
            "C:/Program Files/SDL3",
            "C:/Program Files (x86)/SDL3"
        };

        for (const auto& path : search_paths) {
            fs::path sdk_path(path);
            if (fsio::exists(sdk_path / "include" / "SDL3" / "SDL.h")) {
                result.found = true;
                result.include_dirs = (sdk_path / "include").string();
                fs::path lib_path = sdk_path / "lib" / "x64";
                if (!fsio::exists(lib_path)) {
                    lib_path = sdk_path / "lib";
                }
                result.library_dirs = lib_path.string();
                result.libraries = "SDL3.lib";
                break;
            }
        }

        if (!result.found) {
            result.error_message = "SDL3_DIR not set and SDL3 not found in common paths";
        }
    }

#elif defined(__linux__) || defined(__APPLE__)
    // Linux/macOS: Use pkg-config
    result = try_pkg_config("sdl3");

    if (!result.found) {
        // Fallback
        if (fsio::exists("/usr/include/SDL3/SDL.h")) {
            result.found = true;
            result.include_dirs = "/usr/include/SDL3";
            result.libraries = "SDL3";
        } else {
            result.error_message = "SDL3 not found. Install libsdl3-dev.";
        }
    }
#else
    result.error_message = "Platform not supported for SDL3 detection";
#endif

    return result;
}

// Package finder: DirectX11
PackageFindResult BuildscriptParser::find_directx11() {
    PackageFindResult result;

#if defined(_WIN32)
    // Windows: DirectX 11 is available via Windows SDK
    result.found = true;
    result.include_dirs = "";  // System include path
    result.libraries = "d3d11.lib;dxgi.lib;d3dcompiler.lib";
#else
    result.error_message = "DirectX 11 is only available on Windows";
#endif

    return result;
}

// Package finder: DirectX12
PackageFindResult BuildscriptParser::find_directx12() {
    PackageFindResult result;

#if defined(_WIN32)
    // Windows: DirectX 12 is available via Windows 10+ SDK
    result.found = true;
    result.include_dirs = "";  // System include path
    result.libraries = "d3d12.lib;dxgi.lib;d3dcompiler.lib";
#else
    result.error_message = "DirectX 12 is only available on Windows";
#endif

    return result;
}

// Package finder: DirectX 9 (Legacy DirectX SDK June 2010)
PackageFindResult BuildscriptParser::find_directx9() {
    PackageFindResult result;

#if defined(_WIN32)
    // First, check DXSDK_DIR environment variable (set by DirectX SDK installer)
    const char* dxsdk_dir = std::getenv("DXSDK_DIR");

    fs::path sdk_path;
    bool found_sdk = false;

    if (dxsdk_dir) {
        sdk_path = fs::path(dxsdk_dir);
        if (fsio::exists(sdk_path / "Include" / "d3d9.h")) {
            found_sdk = true;
        }
    }

    // Fall back to common installation paths if env var not set or invalid
    if (!found_sdk) {
        std::vector<std::string> search_paths = {
            "C:/Program Files (x86)/Microsoft DirectX SDK (June 2010)",
            "C:/Program Files/Microsoft DirectX SDK (June 2010)",
            "C:/DXSDK",
            "D:/Program Files (x86)/Microsoft DirectX SDK (June 2010)"
        };

        for (const auto& path : search_paths) {
            fs::path candidate(path);
            if (fsio::exists(candidate / "Include" / "d3d9.h")) {
                sdk_path = candidate;
                found_sdk = true;
                break;
            }
        }
    }

    if (found_sdk) {
        fs::path include_path = sdk_path / "Include";
        fs::path lib_path_x86 = sdk_path / "Lib" / "x86";
        fs::path lib_path_x64 = sdk_path / "Lib" / "x64";

        if (fsio::exists(include_path) && (fsio::exists(lib_path_x86) || fsio::exists(lib_path_x64))) {
            result.found = true;
            result.include_dirs = include_path.string();
            // Default to x86 for legacy/Source Engine compatibility
            if (fsio::exists(lib_path_x86)) {
                result.library_dirs = lib_path_x86.string();
            }
            if (fsio::exists(lib_path_x64)) {
                result.library_dirs_x64 = lib_path_x64.string();
            }
            result.libraries = "d3d9.lib;d3dx9.lib;dinput8.lib;dxguid.lib";
            result.version = "June 2010";
        } else {
            result.error_message = "DirectX SDK found but Include/Lib directories missing";
        }
    } else {
        result.error_message = "DirectX SDK (June 2010) not found. "
                              "Install from DXSDK_Jun10.exe or set DXSDK_DIR environment variable.";
    }
#else
    result.error_message = "DirectX 9 is only available on Windows";
#endif

    return result;
}

// Package finder: DirectX 10 (Legacy DirectX SDK June 2010)
PackageFindResult BuildscriptParser::find_directx10() {
    PackageFindResult result;

#if defined(_WIN32)
    // First, check DXSDK_DIR environment variable (set by DirectX SDK installer)
    const char* dxsdk_dir = std::getenv("DXSDK_DIR");

    fs::path sdk_path;
    bool found_sdk = false;

    if (dxsdk_dir) {
        sdk_path = fs::path(dxsdk_dir);
        if (fsio::exists(sdk_path / "Include" / "d3d10.h")) {
            found_sdk = true;
        }
    }

    // Fall back to common installation paths if env var not set or invalid
    if (!found_sdk) {
        std::vector<std::string> search_paths = {
            "C:/Program Files (x86)/Microsoft DirectX SDK (June 2010)",
            "C:/Program Files/Microsoft DirectX SDK (June 2010)",
            "C:/DXSDK",
            "D:/Program Files (x86)/Microsoft DirectX SDK (June 2010)"
        };

        for (const auto& path : search_paths) {
            fs::path candidate(path);
            if (fsio::exists(candidate / "Include" / "d3d10.h")) {
                sdk_path = candidate;
                found_sdk = true;
                break;
            }
        }
    }

    if (found_sdk) {
        fs::path include_path = sdk_path / "Include";
        fs::path lib_path_x86 = sdk_path / "Lib" / "x86";
        fs::path lib_path_x64 = sdk_path / "Lib" / "x64";

        if (fsio::exists(include_path) && (fsio::exists(lib_path_x86) || fsio::exists(lib_path_x64))) {
            result.found = true;
            result.include_dirs = include_path.string();
            // Default to x86 for legacy/Source Engine compatibility
            if (fsio::exists(lib_path_x86)) {
                result.library_dirs = lib_path_x86.string();
            }
            if (fsio::exists(lib_path_x64)) {
                result.library_dirs_x64 = lib_path_x64.string();
            }
            result.libraries = "d3d10.lib;d3dx10.lib;dxgi.lib";
            result.version = "June 2010";
        } else {
            result.error_message = "DirectX SDK found but Include/Lib directories missing";
        }
    } else {
        result.error_message = "DirectX SDK (June 2010) not found. "
                              "Install from DXSDK_Jun10.exe or set DXSDK_DIR environment variable.";
    }
#else
    result.error_message = "DirectX 10 is only available on Windows";
#endif

    return result;
}

} // namespace vcxproj
