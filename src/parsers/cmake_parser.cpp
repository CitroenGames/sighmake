#include "pch.h"
#include "cmake_parser.hpp"
#include "common/string_utils.hpp"
#include "common/defaults.hpp"

namespace fs = std::filesystem;

namespace vcxproj {

namespace {
    // Sanitize CMake target names for use as filenames
    // Replaces :: (namespace separator) with _ for filesystem compatibility
    std::string sanitize_target_name(const std::string& name) {
        std::string result = name;
        size_t pos = 0;
        while ((pos = result.find("::", pos)) != std::string::npos) {
            result.replace(pos, 2, "_");
            pos += 1;
        }
        return result;
    }

    std::vector<std::string> split_semicolon_list(const std::string& value) {
        std::vector<std::string> result;
        std::stringstream ss(value);
        std::string item;
        while (std::getline(ss, item, ';')) {
            item = trim(item);
            if (!item.empty()) result.push_back(item);
        }
        return result;
    }

    // An unquoted argument whose value is a list becomes one argument per non-empty element.
    void append_unquoted_argument(std::vector<std::string>& args, const std::string& value) {
        if (value.find(';') == std::string::npos) {
            args.push_back(value);
            return;
        }
        std::string item;
        for (size_t k = 0; k < value.size(); ++k) {
            if (value[k] == ';' && (k == 0 || value[k - 1] != '\\')) {
                if (!item.empty()) args.push_back(item);
                item.clear();
            } else {
                item += value[k];
            }
        }
        if (!item.empty()) args.push_back(item);
    }

    void append_option(std::string& options, const std::string& option) {
        if (option.empty()) return;
        if (!options.empty()) options += " ";
        options += option;
    }

    class IntegerExpressionParser {
    public:
        explicit IntegerExpressionParser(const std::string& expression)
            : expr(expression) {}

        bool parse(long long& result) {
            pos = 0;
            if (!parse_expr(result)) return false;
            skip_ws();
            return pos == expr.size();
        }

    private:
        const std::string& expr;
        size_t pos = 0;

        void skip_ws() {
            while (pos < expr.size() && std::isspace(static_cast<unsigned char>(expr[pos]))) {
                ++pos;
            }
        }

        bool consume(char ch) {
            skip_ws();
            if (pos < expr.size() && expr[pos] == ch) {
                ++pos;
                return true;
            }
            return false;
        }

        bool parse_expr(long long& result) {
            if (!parse_term(result)) return false;
            while (true) {
                if (consume('+')) {
                    long long rhs = 0;
                    if (!parse_term(rhs)) return false;
                    result += rhs;
                } else if (consume('-')) {
                    long long rhs = 0;
                    if (!parse_term(rhs)) return false;
                    result -= rhs;
                } else {
                    return true;
                }
            }
        }

        bool parse_term(long long& result) {
            if (!parse_factor(result)) return false;
            while (true) {
                if (consume('*')) {
                    long long rhs = 0;
                    if (!parse_factor(rhs)) return false;
                    result *= rhs;
                } else if (consume('/')) {
                    long long rhs = 0;
                    if (!parse_factor(rhs) || rhs == 0) return false;
                    result /= rhs;
                } else if (consume('%')) {
                    long long rhs = 0;
                    if (!parse_factor(rhs) || rhs == 0) return false;
                    result %= rhs;
                } else {
                    return true;
                }
            }
        }

        bool parse_factor(long long& result) {
            skip_ws();
            if (consume('+')) return parse_factor(result);
            if (consume('-')) {
                if (!parse_factor(result)) return false;
                result = -result;
                return true;
            }
            if (consume('(')) {
                if (!parse_expr(result)) return false;
                return consume(')');
            }

            skip_ws();
            size_t start = pos;
            while (pos < expr.size() && std::isdigit(static_cast<unsigned char>(expr[pos]))) {
                ++pos;
            }
            if (start == pos) return false;

            try {
                result = std::stoll(expr.substr(start, pos - start));
                return true;
            } catch (...) {
                return false;
            }
        }
    };
}

Solution CMakeParser::parse(const std::string& filepath) {
    std::ifstream file(fsio::io(filepath));
    if (!file.is_open()) {
        throw std::runtime_error("Cannot open CMakeLists.txt: " + filepath);
    }

    std::stringstream buffer;
    buffer << file.rdbuf();

    fs::path base = fs::path(filepath).parent_path();
    return parse_string(buffer.str(), base.empty() ? "." : base.string());
}

Solution CMakeParser::parse_string(const std::string& content, const std::string& base_path) {
    Solution solution;
    solution.uuid = generate_uuid();
    // Default configurations
    solution.configurations = defaults::configurations();
    solution.platforms = defaults::platforms();

    ParseState state;
    state.solution = &solution;
    state.base_path = base_path;
    state.current_source_dir = base_path;
    state.current_binary_dir = base_path;
    
    // Initialize standard CMake variables
    state.variables["CMAKE_SOURCE_DIR"] = base_path;
    state.variables["CMAKE_CURRENT_SOURCE_DIR"] = base_path;
    state.variables["CMAKE_BINARY_DIR"] = base_path;
    state.variables["CMAKE_CURRENT_LIST_DIR"] = base_path;
    state.variables["CMAKE_CURRENT_BINARY_DIR"] = base_path;
    state.variables["PROJECT_SOURCE_DIR"] = base_path;
    state.variables["PROJECT_BINARY_DIR"] = base_path;
    state.variables["CMAKE_VERSION"] = "3.31.0";
#ifdef _WIN32
    state.variables["WIN32"] = "TRUE";
    state.variables["MSVC"] = "TRUE";
    state.variables["CMAKE_SYSTEM_NAME"] = "Windows";
    state.variables["CMAKE_C_COMPILER_ID"] = "MSVC";
    state.variables["CMAKE_CXX_COMPILER_ID"] = "MSVC";
#elif defined(__APPLE__)
    state.variables["APPLE"] = "TRUE";
    state.variables["UNIX"] = "TRUE";
    state.variables["CMAKE_SYSTEM_NAME"] = "Darwin";
    state.variables["CMAKE_C_COMPILER_ID"] = "AppleClang";
    state.variables["CMAKE_CXX_COMPILER_ID"] = "AppleClang";
#else
    state.variables["UNIX"] = "TRUE";
    state.variables["CMAKE_SYSTEM_NAME"] = "Linux";
    state.variables["CMAKE_C_COMPILER_ID"] = "GNU";
    state.variables["CMAKE_CXX_COMPILER_ID"] = "GNU";
#endif

    auto tokens = tokenize(content);

    size_t i = 0;
    execute_tokens(tokens, i, state);

    // Post-processing: ensure all projects have configurations
    for (auto& proj : solution.projects) {
        for (const auto& config_key : solution.get_config_keys()) {
            if (proj.configurations.find(config_key) == proj.configurations.end()) {
                auto& cfg = proj.configurations[config_key];
                // Apply sensible defaults
                auto [config, platform] = parse_config_key(config_key);

                cfg.windows_target_platform_version = defaults::kWindowsSdkVersion;
                cfg.character_set = defaults::kCharacterSet;

                if (config == "Debug") {
                    cfg.use_debug_libraries = true;
                    cfg.cl_compile.optimization = defaults::optimization(true);
                    cfg.cl_compile.runtime_library = defaults::runtime_library(true);
                    cfg.link.generate_debug_info = true;
                } else {
                    cfg.cl_compile.optimization = defaults::optimization(false);
                    cfg.cl_compile.runtime_library = defaults::runtime_library(false);
                    cfg.cl_compile.function_level_linking = true;
                    cfg.cl_compile.intrinsic_functions = true;
                    cfg.link.enable_comdat_folding = true;
                    cfg.link.optimize_references = true;
                }
            }
        }
    }

    // Post-process: Convert additional_dependencies to project_references if they match projects
    // This handles forward references where target_link_libraries is called before the library target is defined
    for (auto& proj : solution.projects) {
        for (auto& [config_key, cfg] : proj.configurations) {
            auto& deps = cfg.link.additional_dependencies;

            for (auto it = deps.begin(); it != deps.end(); ) {
                std::string dep_name = *it;

                // Remove .lib extension for comparison
                if (dep_name.size() > 4 && dep_name.substr(dep_name.size() - 4) == ".lib") {
                    dep_name = dep_name.substr(0, dep_name.size() - 4);
                }

                // Check if it matches a project name
                Project* dep_proj = nullptr;
                for (auto& p : solution.projects) {
                    if (p.name == dep_name) {
                        dep_proj = &p;
                        break;
                    }
                }

                if (dep_proj) {
                    // Move to project_references
                    auto ref_it = std::find_if(proj.project_references.begin(),
                                               proj.project_references.end(),
                                               [&](const ProjectDependency& d) {
                                                   return d.name == dep_name;
                                               });
                    if (ref_it == proj.project_references.end()) {
                        proj.project_references.push_back(ProjectDependency(dep_name));
                    }

                    // Remove from additional_dependencies
                    it = deps.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    // Definitions without a generator expression are recorded at project level; the generators
    // only read the per-configuration lists, so they are applied to every configuration here
    // (before the configuration specific ones, as the buildscript parser does).
    for (auto& proj : solution.projects) {
        if (proj.project_level_preprocessor_definitions.empty()) continue;
        for (const auto& config_key : solution.get_config_keys()) {
            auto& defines = proj.configurations[config_key].cl_compile.preprocessor_definitions;
            defines.insert(defines.begin(), proj.project_level_preprocessor_definitions.begin(),
                           proj.project_level_preprocessor_definitions.end());
        }
    }

    // Post-process: Propagate include directories from linked projects
    propagate_include_directories(solution);

    // If no project() command was found, use a default name
    if (solution.name.empty()) {
        solution.name = "CMakeProject";
    }

    return solution;
}

std::vector<CMakeParser::Token> CMakeParser::tokenize(const std::string& content) {
    std::vector<Token> tokens;
    size_t pos = 0;
    int line = 1;

    // Bracket opener "[" "="* "[" at `at`: returns the number of '=' or -1
    auto bracket_open = [&](size_t at) -> int {
        if (at >= content.size() || content[at] != '[') return -1;
        size_t k = at + 1;
        while (k < content.size() && content[k] == '=') k++;
        if (k < content.size() && content[k] == '[') return static_cast<int>(k - at - 1);
        return -1;
    };
    // Reads a bracket block starting at pos (which holds the opener); returns its content
    auto read_bracket = [&](int eq) {
        pos += eq + 2;
        if (pos < content.size() && content[pos] == '\n') { line++; pos++; }
        std::string closer = "]" + std::string(eq, '=') + "]";
        size_t end = content.find(closer, pos);
        if (end == std::string::npos) end = content.size();
        std::string value = content.substr(pos, end - pos);
        line += static_cast<int>(std::count(value.begin(), value.end(), '\n'));
        pos = std::min(content.size(), end + closer.size());
        return value;
    };

    while (pos < content.size()) {
        char c = content[pos];

        if (std::isspace(c)) {
            if (c == '\n') line++;
            pos++;
            continue;
        }

        if (c == '#') {
            int eq = bracket_open(pos + 1);
            if (eq >= 0) {
                // Bracket comment #[[ ... ]]
                pos++;
                read_bracket(eq);
                continue;
            }
            // Comment
            while (pos < content.size() && content[pos] != '\n') {
                pos++;
            }
            continue;
        }

        if (int eq = bracket_open(pos); eq >= 0) {
            // Bracket argument [[ ... ]]: verbatim, no escapes or variable references
            std::string value = read_bracket(eq);
            tokens.push_back({TokenType::Bracket, value, line});
            continue;
        }

        if (c == '(') {
            tokens.push_back({TokenType::OpenParen, "(", line});
            pos++;
        } else if (c == ')') {
            tokens.push_back({TokenType::CloseParen, ")", line});
            pos++;
        } else if (c == '"') {
            // String literal
            std::string value;
            pos++; // skip opening quote
            while (pos < content.size()) {
                if (content[pos] == '"') {
                    break;
                }
                if (content[pos] == '\\' && pos + 1 < content.size()) {
                    char next = content[pos + 1];
                    if (next == '\n') {
                        // Line continuation
                        line++;
                        pos += 2;
                        continue;
                    }
                    if (next == 'n' || next == 't' || next == 'r' || next == '\\' || next == '"' ||
                        next == '(' || next == ')' || next == '#' || next == ' ') {
                        value += next == 'n' ? '\n' : next == 't' ? '\t' : next == 'r' ? '\r' : next;
                        pos += 2;
                        continue;
                    }
                    // \; and \$ stay as written
                    value += content[pos++];
                }
                value += content[pos];
                if (content[pos] == '\n') line++;
                pos++;
            }
            if (pos < content.size()) pos++; // skip closing quote
            tokens.push_back({TokenType::String, value, line});
        } else {
            // Identifier or unquoted string
            std::string value;
            while (pos < content.size()) {
                char current = content[pos];
                if (std::isspace(current) || current == '(' || current == ')' || current == '#') {
                    break;
                }
                value += current;
                pos++;
            }
            tokens.push_back({TokenType::Identifier, value, line});
        }
    }

    return tokens;
}

std::string CMakeParser::resolve_variables(const std::string& str, const ParseState& state) {
    std::string result = str;
    size_t pos = 0;
    size_t replacements = 0;
    while ((pos = result.find("${", pos)) != std::string::npos && ++replacements < 10000) {
        size_t end = result.find('}', pos);
        if (end == std::string::npos) break; // Unclosed variable
        // Nested references (${${NAME}_DIR}) are evaluated innermost first
        size_t start = result.rfind("${", end);
        
        std::string var_name = result.substr(start + 2, end - (start + 2));
        
        std::string var_value;
        auto it = state.variables.find(var_name);
        if (it != state.variables.end()) {
            var_value = it->second;
        }
        
        result.replace(start, end - start + 1, var_value);
        // An inner reference completes the enclosing one: rescan it from pos
        if (start == pos) pos += var_value.length();
    }
    pos = 0;
    while ((pos = result.find("$ENV{", pos)) != std::string::npos) {
        size_t end = result.find('}', pos);
        if (end == std::string::npos) break;

        std::string var_name = result.substr(pos + 5, end - (pos + 5));
        std::string var_value;
        if (const char* env = std::getenv(var_name.c_str())) {
            var_value = env;
        }

        result.replace(pos, end - pos + 1, var_value);
        pos += var_value.length();
    }
    return result;
}

void CMakeParser::handle_project(const std::vector<std::string>& args, ParseState& state) {
    if (!args.empty()) {
        // Only set solution name from the first project() command (top-level)
        // Subdirectories can have their own project() calls, but those don't change the solution name
        if (state.solution->name.empty()) {
            state.solution->name = args[0];
        }
        state.variables["PROJECT_NAME"] = args[0];
        state.variables["PROJECT_SOURCE_DIR"] = state.current_source_dir.empty() ? state.base_path : state.current_source_dir;
        state.variables["PROJECT_BINARY_DIR"] = state.current_binary_dir.empty() ? state.base_path : state.current_binary_dir;
        state.variables[args[0] + "_SOURCE_DIR"] = state.variables["PROJECT_SOURCE_DIR"];
        state.variables[args[0] + "_BINARY_DIR"] = state.variables["PROJECT_BINARY_DIR"];
    }
}

void CMakeParser::handle_add_executable(const std::vector<std::string>& args, ParseState& state) {
    if (args.empty()) return;

    // Sanitize target name - replace :: with _ for filesystem compatibility
    std::string target_name = sanitize_target_name(args[0]);

    Project* proj = find_project(target_name, state);
    if (!proj) {
        state.solution->projects.emplace_back();
        proj = &state.solution->projects.back();
        proj->name = target_name;
        proj->project_name = target_name;
        proj->uuid = generate_uuid();
        proj->root_namespace = target_name;
        apply_directory_settings(*proj, state);
    }

    // Set type to Application for all configs
    for (const auto& config_key : state.solution->get_config_keys()) {
        proj->configurations[config_key].config_type = "Application";
    }

    // Apply CMAKE_CXX_STANDARD if set
    auto std_it = state.variables.find("CMAKE_CXX_STANDARD");
    if (std_it != state.variables.end() && !std_it->second.empty()) {
        std::string std_value = "stdcpp" + std_it->second;
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj->configurations[config_key].cl_compile.language_standard = std_value;
        }
    }

    // Add sources (remaining args)
    std::vector<std::string> sources;
    for (size_t i = 1; i < args.size(); ++i) {
        // Skip keywords if any (WIN32, MACOSX_BUNDLE, EXCLUDE_FROM_ALL)
        if (args[i] == "WIN32" || args[i] == "MACOSX_BUNDLE" || args[i] == "EXCLUDE_FROM_ALL") continue;
        sources.push_back(args[i]);
    }
    add_sources_to_project(proj, sources, state);
}

void CMakeParser::handle_add_library(const std::vector<std::string>& args, ParseState& state) {
    if (args.empty()) return;

    // Handle ALIAS targets - they don't create real build artifacts
    if (args.size() > 2 && args[1] == "ALIAS") {
        // No project for an ALIAS target: remember it so links to it reach the real target
        state.aliases[sanitize_target_name(args[0])] = resolve_alias(sanitize_target_name(args[2]), state);
        return;
    }

    // Handle IMPORTED targets - they're external libraries, not built by this project
    if (args.size() > 1 && args[1] == "IMPORTED") {
        // Don't create a project for IMPORTED targets
        return;
    }

    // Sanitize target name - replace :: with _ for filesystem compatibility
    std::string target_name = sanitize_target_name(args[0]);

    Project* proj = find_project(target_name, state);
    if (!proj) {
        state.solution->projects.emplace_back();
        proj = &state.solution->projects.back();
        proj->name = target_name;
        proj->project_name = target_name;
        proj->uuid = generate_uuid();
        proj->root_namespace = target_name;
        apply_directory_settings(*proj, state);
    }

    // Check for type
    std::string lib_type = "StaticLibrary";
    size_t source_start_idx = 1;

    if (args.size() > 1) {
        std::string type_arg = args[1];
        if (type_arg == "SHARED" || type_arg == "MODULE") {
            lib_type = "DynamicLibrary";
            source_start_idx = 2;
        } else if (type_arg == "STATIC") {
            lib_type = "StaticLibrary";
            source_start_idx = 2;
        } else if (type_arg == "INTERFACE") {
            // Interface libraries don't build anything, but we track them for includes
            // Use Utility type so no build artifact is generated
             lib_type = "Utility";
             source_start_idx = 2;
        }
    }

    // Set type for all configs
    for (const auto& config_key : state.solution->get_config_keys()) {
        proj->configurations[config_key].config_type = lib_type;
    }

    // Apply CMAKE_CXX_STANDARD if set
    auto std_it = state.variables.find("CMAKE_CXX_STANDARD");
    if (std_it != state.variables.end() && !std_it->second.empty()) {
        std::string std_value = "stdcpp" + std_it->second;
        for (const auto& config_key : state.solution->get_config_keys()) {
            proj->configurations[config_key].cl_compile.language_standard = std_value;
        }
    }

    // Add sources
    std::vector<std::string> sources;
    for (size_t i = source_start_idx; i < args.size(); ++i) {
        if (args[i] == "EXCLUDE_FROM_ALL") continue;
        sources.push_back(args[i]);
    }
    add_sources_to_project(proj, sources, state);
}

void CMakeParser::handle_add_subdirectory(const std::vector<std::string>& args, ParseState& state) {
    if (args.empty()) return;

    std::string subdir = args[0];
    // Resolve path relative to current source dir
    fs::path subdir_path(subdir);
    if (!subdir_path.is_absolute()) {
        subdir_path = fs::path(state.base_path) / subdir_path;
    }

    // Look for CMakeLists.txt in the subdirectory
    fs::path cmakelists_path = subdir_path / "CMakeLists.txt";
    if (!fsio::exists(cmakelists_path)) {
        std::cerr << "Warning: " << cmakelists_path << " not found in add_subdirectory call.\n";
        return;
    }

    fs::path binary_dir = subdir_path;
    if (args.size() > 1 && args[1] != "EXCLUDE_FROM_ALL") {
        binary_dir = fs::path(args[1]);
        if (!binary_dir.is_absolute()) {
            fs::path parent_binary = state.current_binary_dir.empty() ? fs::path(state.base_path) : fs::path(state.current_binary_dir);
            binary_dir = parent_binary / binary_dir;
        }
    }

    // Create a new scope
    // We create a copy of the state but share the solution pointer
    ParseState sub_state = state;
    sub_state.base_path = subdir_path.string();
    sub_state.current_source_dir = subdir_path.string();
    sub_state.current_binary_dir = binary_dir.string();
    
    // Update CMake variables for the new scope
    sub_state.variables["CMAKE_CURRENT_SOURCE_DIR"] = subdir_path.string();
    sub_state.variables["CMAKE_CURRENT_BINARY_DIR"] = binary_dir.string();
    sub_state.variables["CMAKE_CURRENT_LIST_DIR"] = subdir_path.string();
    
    // Clear parent-scope vars before parsing subdirectory
    sub_state.parent_scope_vars.clear();

    // Read and parse
    try {
        std::ifstream file(fsio::io(cmakelists_path));
        if (!file.is_open()) return;

        std::stringstream buffer;
        buffer << file.rdbuf();

        auto tokens = tokenize(buffer.str());
        size_t i = 0;
        execute_tokens(tokens, i, sub_state);

        // Apply parent-scope variables back to parent state
        for (const auto& [name, value] : sub_state.parent_scope_vars) {
            state.variables[name] = value;
        }

        // Note: Other variables modified in sub_state are discarded (proper scoping)
        // Targets added to state.solution are preserved because it's a pointer.
    } catch (const std::exception& e) {
        std::cerr << "[CMake] Error parsing subdirectory " << subdir << ": " << e.what() << "\n";
    }
}

void CMakeParser::handle_set(const std::vector<std::string>& args, ParseState& state) {
    if (args.empty()) return;

    std::string var_name = args[0];
    bool parent_scope = false;
    bool is_cache = false;

    // Check for PARENT_SCOPE and CACHE keywords
    size_t value_end = args.size();
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "PARENT_SCOPE") {
            parent_scope = true;
            value_end = i;
            break;
        }
        if (args[i] == "CACHE") {
            is_cache = true;
            value_end = i;
            // Note: CACHE has additional parameters (type, docstring) which we ignore for now
            break;
        }
    }

    // Collect value (skip variable name at index 0)
    std::string value;
    for (size_t i = 1; i < value_end; ++i) {
        if (i > 1) value += ";";
        value += args[i];
    }

    if (parent_scope) {
        // Set in parent scope (will be applied by caller)
        state.parent_scope_vars[var_name] = value;
    } else if (is_cache) {
        // For CACHE variables, set in current scope
        // In real CMake, CACHE variables persist across runs, but we simulate
        state.variables[var_name] = value;
    } else {
        // Normal variable set
        state.variables[var_name] = value;
    }

    // Handle special CMake variables
    if (var_name == "CMAKE_CXX_STANDARD" && !value.empty()) {
        // Apply C++ standard to all existing projects
        std::string std_value = "stdcpp" + value;
        for (auto& proj : state.solution->projects) {
            for (const auto& config_key : state.solution->get_config_keys()) {
                proj.configurations[config_key].cl_compile.language_standard = std_value;
            }
        }
    }
}

void CMakeParser::handle_option(const std::vector<std::string>& args, ParseState& state) {
    if (args.empty()) return;
    std::string opt_name = args[0];
    std::string opt_val = "OFF";
    
    if (args.size() > 2) {
        opt_val = args[2];
    }
    
    // Only set if not already set (cache behavior simulation)
    if (state.variables.find(opt_name) == state.variables.end()) {
        state.variables[opt_name] = opt_val;
    }
}

void CMakeParser::handle_cmake_dependent_option(const std::vector<std::string>& args, ParseState& state) {
    // cmake_dependent_option(VAR "doc" default condition force)
    if (args.size() < 5) return;

    std::vector<std::string> condition_args;
    for (const auto& clause : split_semicolon_list(args[3])) {
        std::istringstream clause_stream(clause);
        std::string token;
        if (!condition_args.empty()) condition_args.push_back("AND");
        while (clause_stream >> token) {
            condition_args.push_back(token);
        }
    }

    std::string value = evaluate_condition(condition_args, state) ? args[2] : args[4];
    if (state.variables.find(args[0]) == state.variables.end()) {
        state.variables[args[0]] = value;
    }
}

static void apply_cmake_target_property(Project* proj,
                                        const std::string& property,
                                        const std::string& value,
                                        const Solution& solution) {
    if (!proj) return;

    if (property == "CXX_STANDARD") {
        std::string std_value = "stdcpp" + value;
        for (const auto& config_key : solution.get_config_keys()) {
            proj->configurations[config_key].cl_compile.language_standard = std_value;
        }
    } else if (property == "C_STANDARD") {
        proj->language = "C";
        proj->c_standard = value;
    } else if (property == "FOLDER") {
        proj->solution_folder = value;
    } else if (property == "OUTPUT_NAME") {
        for (const auto& config_key : solution.get_config_keys()) {
            proj->configurations[config_key].target_name = value;
        }
    } else if (property == "LINK_FLAGS") {
        for (const auto& config_key : solution.get_config_keys()) {
            append_option(proj->configurations[config_key].link.additional_options, value);
        }
    }
}

void CMakeParser::handle_set_property(const std::vector<std::string>& args, ParseState& state) {
    if (args.size() < 5 || args[0] != "TARGET") return;

    auto prop_it = std::find(args.begin(), args.end(), "PROPERTY");
    if (prop_it == args.end() || prop_it + 2 >= args.end()) return;

    std::string property = *(prop_it + 1);
    std::string value = *(prop_it + 2);
    for (auto it = args.begin() + 1; it != prop_it; ++it) {
        for (const auto& target_name : split_semicolon_list(*it)) {
            apply_cmake_target_property(find_project(sanitize_target_name(target_name), state),
                                        property, value, *state.solution);
        }
    }
}

void CMakeParser::handle_set_target_properties(const std::vector<std::string>& args, ParseState& state) {
    auto props_it = std::find(args.begin(), args.end(), "PROPERTIES");
    if (props_it == args.end()) return;

    std::vector<std::string> targets;
    for (auto it = args.begin(); it != props_it; ++it) {
        auto split_targets = split_semicolon_list(*it);
        targets.insert(targets.end(), split_targets.begin(), split_targets.end());
    }

    for (auto it = props_it + 1; it + 1 < args.end(); it += 2) {
        const std::string& property = *it;
        const std::string& value = *(it + 1);
        for (const auto& target_name : targets) {
            apply_cmake_target_property(find_project(sanitize_target_name(target_name), state),
                                        property, value, *state.solution);
        }
    }
}

void CMakeParser::handle_list(const std::vector<std::string>& args, ParseState& state) {
    if (args.size() < 2) return;
    const std::string& subcmd = args[0];
    const std::string& list_name = args[1];

    auto split = [](const std::string& text) {
        std::vector<std::string> items;
        std::stringstream ss(text);
        std::string item;
        while (std::getline(ss, item, ';')) items.push_back(item);
        return items;
    };
    auto join = [](const std::vector<std::string>& items) {
        std::string joined;
        for (size_t k = 0; k < items.size(); ++k) {
            if (k > 0) joined += ";";
            joined += items[k];
        }
        return joined;
    };
    // A list index: negative values count from the end. Returns false when out of range.
    auto index_of = [](const std::string& text, size_t size, size_t& out) {
        try {
            long long value = std::stoll(text);
            if (value < 0) value += static_cast<long long>(size);
            if (value < 0 || value >= static_cast<long long>(size)) return false;
            out = static_cast<size_t>(value);
            return true;
        } catch (const std::exception&) {
            return false;
        }
    };

    std::vector<std::string> list = split(state.variables[list_name]);
    bool modified = false;

    if (subcmd == "APPEND") {
        for (size_t i = 2; i < args.size(); ++i) list.push_back(args[i]);
        modified = true;
    } else if (subcmd == "PREPEND") {
        list.insert(list.begin(), args.begin() + 2, args.end());
        modified = true;
    } else if (subcmd == "INSERT" && args.size() >= 3) {
        long long at = 0;
        try { at = std::stoll(args[2]); } catch (const std::exception&) { return; }
        if (at < 0) at += static_cast<long long>(list.size());
        if (at < 0 || at > static_cast<long long>(list.size())) return;
        list.insert(list.begin() + at, args.begin() + 3, args.end());
        modified = true;
    } else if (subcmd == "REMOVE_ITEM") {
        list.erase(std::remove_if(list.begin(), list.end(),
                                  [&](const std::string& item) {
                                      return std::find(args.begin() + 2, args.end(), item) != args.end();
                                  }),
                   list.end());
        modified = true;
    } else if (subcmd == "REMOVE_AT") {
        std::set<size_t> remove;
        for (size_t i = 2; i < args.size(); ++i) {
            size_t at = 0;
            if (index_of(args[i], list.size(), at)) remove.insert(at);
        }
        std::vector<std::string> kept;
        for (size_t k = 0; k < list.size(); ++k) {
            if (!remove.count(k)) kept.push_back(list[k]);
        }
        list.swap(kept);
        modified = true;
    } else if (subcmd == "REMOVE_DUPLICATES") {
        std::set<std::string> seen;
        std::vector<std::string> kept;
        for (const auto& item : list) {
            if (seen.insert(item).second) kept.push_back(item);
        }
        list.swap(kept);
        modified = true;
    } else if (subcmd == "SORT") {
        std::sort(list.begin(), list.end());
        for (size_t i = 2; i + 1 < args.size(); ++i) {
            if (args[i] == "ORDER" && args[i + 1] == "DESCENDING") std::reverse(list.begin(), list.end());
        }
        modified = true;
    } else if (subcmd == "REVERSE") {
        std::reverse(list.begin(), list.end());
        modified = true;
    } else if (subcmd == "POP_BACK" || subcmd == "POP_FRONT") {
        if (!list.empty()) {
            if (args.size() > 2) state.variables[args[2]] = subcmd == "POP_BACK" ? list.back() : list.front();
            if (subcmd == "POP_BACK") list.pop_back();
            else list.erase(list.begin());
        }
        modified = true;
    } else if (subcmd == "FILTER" && args.size() >= 5 && args[3] == "REGEX") {
        const bool include = args[2] == "INCLUDE";
        try {
            std::regex re(args[4]);
            std::vector<std::string> kept;
            for (const auto& item : list) {
                if (std::regex_search(item, re) == include) kept.push_back(item);
            }
            list.swap(kept);
            modified = true;
        } catch (const std::regex_error&) {
            return;
        }
    } else if (subcmd == "TRANSFORM" && args.size() >= 3) {
        const std::string& action = args[2];
        const std::string arg = args.size() > 3 ? args[3] : std::string();
        for (auto& item : list) {
            if (action == "APPEND") item += arg;
            else if (action == "PREPEND") item = arg + item;
            else if (action == "TOUPPER") item = to_upper(item);
            else if (action == "TOLOWER") item = to_lower(item);
            else if (action == "STRIP") {
                const size_t first = item.find_first_not_of(" \t");
                const size_t last = item.find_last_not_of(" \t");
                item = first == std::string::npos ? std::string() : item.substr(first, last - first + 1);
            }
        }
        modified = action == "APPEND" || action == "PREPEND" || action == "TOUPPER" || action == "TOLOWER" ||
                   action == "STRIP";
    } else if (subcmd == "LENGTH" && args.size() >= 3) {
        state.variables[args[2]] = std::to_string(list.size());
    } else if (subcmd == "GET" && args.size() >= 4) {
        std::vector<std::string> picked;
        bool ok = true;
        for (size_t i = 2; i + 1 < args.size(); ++i) {
            size_t at = 0;
            if (!index_of(args[i], list.size(), at)) { ok = false; break; }
            picked.push_back(list[at]);
        }
        state.variables[args.back()] = ok ? join(picked) : "NOTFOUND";
    } else if (subcmd == "FIND" && args.size() >= 4) {
        auto found = std::find(list.begin(), list.end(), args[2]);
        state.variables[args[3]] = found == list.end() ? "-1" : std::to_string(found - list.begin());
    } else if (subcmd == "JOIN" && args.size() >= 4) {
        std::string joined;
        for (size_t k = 0; k < list.size(); ++k) {
            if (k > 0) joined += args[2];
            joined += list[k];
        }
        state.variables[args[3]] = joined;
    } else if (subcmd == "SUBLIST" && args.size() >= 5) {
        try {
            const long long begin = std::stoll(args[2]);
            long long length = std::stoll(args[3]);
            std::vector<std::string> part;
            if (begin >= 0 && begin <= static_cast<long long>(list.size())) {
                if (length < 0 || begin + length > static_cast<long long>(list.size())) {
                    length = static_cast<long long>(list.size()) - begin;
                }
                part.assign(list.begin() + begin, list.begin() + begin + length);
            }
            state.variables[args[4]] = join(part);
        } catch (const std::exception&) {
        }
    }

    if (modified) state.variables[list_name] = join(list);
}

void CMakeParser::handle_target_compile_options(const std::vector<std::string>& args, ParseState& state) {
    if (args.size() < 2) return;
    std::string target_name = sanitize_target_name(args[0]);
    Project* proj = find_project(target_name, state);
    if (!proj) return;

    for (size_t i = 1; i < args.size(); ++i) {
        std::string opt = args[i];
        if (opt == "PRIVATE" || opt == "PUBLIC" || opt == "INTERFACE") continue;

        // Evaluate generator expressions if present
        if (is_generator_expression(opt)) {
            for (const auto& config_key : state.solution->get_config_keys()) {
                size_t pipe_pos = config_key.find('|');
                std::string config = config_key.substr(0, pipe_pos);
                std::string platform = (pipe_pos != std::string::npos) ? config_key.substr(pipe_pos + 1) : "";

                GenExprContext ctx;
                ctx.current_config = config;
                ctx.current_platform = platform;
                ctx.state = &state;
                ctx.project = proj;

                std::string evaluated = evaluate_generator_expression(opt, ctx);
                if (!evaluated.empty()) {
                    std::string& opts = proj->configurations[config_key].cl_compile.additional_options;
                    if (!opts.empty()) opts += " ";
                    opts += evaluated;
                }
            }
        } else {
            // Add to all configs
            for (const auto& config_key : state.solution->get_config_keys()) {
                std::string& opts = proj->configurations[config_key].cl_compile.additional_options;
                if (!opts.empty()) opts += " ";
                opts += opt;
            }
        }
    }
}

void CMakeParser::handle_find_library(const std::vector<std::string>& args, ParseState& state) {
    if (args.empty()) return;
    std::string var_name = args[0];
    
    // Simulation: check if NAMES are provided and just set variable to first name
    // Real implementation would search file system.
    std::string lib_name;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "NAMES" && i + 1 < args.size()) {
            lib_name = args[i+1];
            break;
        }
    }
    
    if (!lib_name.empty()) {
        // Just set it to the name (assuming it's in system path)
        // or relative path if we want to simulate finding it?
        state.variables[var_name] = lib_name + ".lib"; // Assume .lib on Windows
    }
}

void CMakeParser::handle_find_path(const std::vector<std::string>& args, ParseState& state) {
    if (args.empty()) return;
    std::string var_name = args[0];
    
    // Simulation: set to some dummy path or check HINTS
    std::string path;
    bool hints_next = false;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "HINTS") {
            hints_next = true;
            continue;
        }
        if (hints_next) {
            // Check if hint path exists
            // This list can be semicolon separated
            std::stringstream ss(args[i]);
            std::string hint;
            while(std::getline(ss, hint, ';')) {
                 fs::path p(hint);
                 if (p.is_relative()) p = fs::path(state.base_path) / p;
                 if (fsio::exists(p)) {
                     path = p.string();
                     break;
                 }
            }
            if (!path.empty()) break;
        }
    }
    
    if (!path.empty()) {
        state.variables[var_name] = path;
    }
}

void CMakeParser::handle_find_package(const std::vector<std::string>& args, ParseState& state) {
    if (args.empty()) return;

    std::string package_name = args[0];
    bool required = false;
    std::vector<std::string> components;

    // Parse arguments
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "REQUIRED") {
            required = true;
        } else if (args[i] == "COMPONENTS") {
            // Collect components
            for (size_t j = i + 1; j < args.size(); ++j) {
                if (args[j] == "REQUIRED" || args[j] == "QUIET" || args[j] == "CONFIG") break;
                components.push_back(args[j]);
            }
            break;
        }
    }

    // Set found variable
    state.variables[package_name + "_FOUND"] = "TRUE";
    state.variables[package_name + "_VERSION"] = "1.0.0";

    // Check for environment variable override
    std::string env_var = package_name + "_DIR";
    const char* env_path = std::getenv(env_var.c_str());

    if (env_path) {
        state.variables[package_name + "_DIR"] = env_path;
        state.variables[package_name + "_INCLUDE_DIRS"] = std::string(env_path) + "/include";
        state.variables[package_name + "_LIBRARIES"] = package_name;
        std::cout << "[CMake] Found package " << package_name << " at " << env_path << "\n";
    } else {
        // Hardcoded well-known packages
        if (package_name == "Boost") {
            state.variables["Boost_INCLUDE_DIRS"] = "C:/boost/include";
            state.variables["Boost_LIBRARY_DIRS"] = "C:/boost/lib";
            std::string libs;
            for (const auto& comp : components) {
                if (!libs.empty()) libs += ";";
                libs += "boost_" + comp;
            }
            state.variables["Boost_LIBRARIES"] = libs.empty() ? "boost_system" : libs;
        } else if (package_name == "OpenGL") {
            state.variables["OPENGL_FOUND"] = "TRUE";
            state.variables["OPENGL_INCLUDE_DIR"] = "";
            state.variables["OPENGL_LIBRARIES"] = "opengl32.lib";
        } else if (package_name == "Threads") {
            state.variables["CMAKE_THREAD_LIBS_INIT"] = "";
            state.variables["Threads_FOUND"] = "TRUE";
        } else if (package_name == "OpenCV") {
            state.variables["OpenCV_INCLUDE_DIRS"] = "C:/opencv/include";
            state.variables["OpenCV_LIBS"] = "opencv_core;opencv_imgproc;opencv_highgui";
        } else if (package_name == "Qt5" || package_name == "Qt6") {
            state.variables[package_name + "_FOUND"] = "TRUE";
            state.variables[package_name + "_INCLUDE_DIRS"] = "C:/" + package_name + "/include";
            for (const auto& comp : components) {
                state.variables[package_name + comp + "_FOUND"] = "TRUE";
                state.variables[package_name + comp + "_LIBRARIES"] = "Qt::" + comp;
            }
        } else if (package_name == "GTest" || package_name == "gtest") {
            state.variables["GTest_FOUND"] = "TRUE";
            state.variables["GTEST_INCLUDE_DIRS"] = "";
            state.variables["GTEST_LIBRARIES"] = "gtest;gtest_main";
            state.variables["GTEST_MAIN_LIBRARIES"] = "gtest_main";
        } else {
            // Generic simulation
            state.variables[package_name + "_INCLUDE_DIRS"] = "";
            state.variables[package_name + "_LIBRARIES"] = package_name;
        }

        std::cout << "[CMake] Simulated finding package " << package_name;
        if (!components.empty()) {
            std::cout << " (components: ";
            for (size_t i = 0; i < components.size(); ++i) {
                if (i > 0) std::cout << ", ";
                std::cout << components[i];
            }
            std::cout << ")";
        }
        std::cout << "\n";
    }
}

void CMakeParser::handle_cmake_minimum_required(const std::vector<std::string>& /*args*/, ParseState& /*state*/) {
    // No-op
}

void CMakeParser::handle_enable_testing(const std::vector<std::string>& /*args*/, ParseState& /*state*/) {
    // No-op
}

void CMakeParser::handle_add_test(const std::vector<std::string>& /*args*/, ParseState& /*state*/) {
    // No-op
}

void CMakeParser::handle_math(const std::vector<std::string>& args, ParseState& state) {
    if (args.size() < 3 || args[0] != "EXPR") return;

    std::string expression;
    for (size_t i = 2; i < args.size(); ++i) {
        if (!expression.empty()) expression += " ";
        expression += args[i];
    }

    long long result = 0;
    IntegerExpressionParser parser(expression);
    if (parser.parse(result)) {
        state.variables[args[1]] = std::to_string(result);
    } else {
        std::cerr << "[CMake] Warning: unsupported math(EXPR) expression: " << expression << "\n";
    }
}

void CMakeParser::handle_target_include_directories(const std::vector<std::string>& args, ParseState& state) {
    if (args.size() < 2) return;

    std::string target_name = sanitize_target_name(args[0]);
    Project* proj = find_project(target_name, state);
    if (!proj) return;

    // Iterate args, skipping PUBLIC/PRIVATE/INTERFACE keywords
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "PUBLIC" || arg == "PRIVATE" || arg == "INTERFACE") continue;

        // Evaluate generator expressions for each configuration
        for (const auto& config_key : state.solution->get_config_keys()) {
            // Parse config_key to get config and platform
            size_t pipe_pos = config_key.find('|');
            std::string config = config_key.substr(0, pipe_pos);
            std::string platform = (pipe_pos != std::string::npos) ? config_key.substr(pipe_pos + 1) : "";

            // Setup generator expression context
            GenExprContext ctx;
            ctx.current_config = config;
            ctx.current_platform = platform;
            ctx.state = &state;
            ctx.project = proj;

            // Evaluate generator expression
            std::string inc_dir = evaluate_generator_expression(arg, ctx);

            // Skip if expression evaluated to empty
            if (inc_dir.empty()) continue;

            // Resolve path relative to current source dir if relative
            fs::path p(inc_dir);
            if (!p.is_absolute()) {
                fs::path base_path_normalized = fs::path(state.base_path).lexically_normal();
                fs::path inc_dir_normalized = fs::path(inc_dir).lexically_normal();

                // Convert to strings with forward slashes for consistent comparison
                std::string base_str = base_path_normalized.string();
                std::string inc_str = inc_dir_normalized.string();
                std::replace(base_str.begin(), base_str.end(), '\\', '/');
                std::replace(inc_str.begin(), inc_str.end(), '\\', '/');

                // Check if inc_dir equals or starts with base_path
                // If so, it's already project-root-relative (from CMAKE_CURRENT_SOURCE_DIR)
                if (inc_str == base_str || inc_str.find(base_str + "/") == 0) {
                    // Already project-root-relative, use as-is
                    p = inc_dir_normalized;
                } else {
                    // Truly relative path (like "include" or "../other"), resolve it
                    p = base_path_normalized / inc_dir_normalized;
                }
            } else {
                p = fs::path(inc_dir).lexically_normal();
            }

            proj->configurations[config_key].cl_compile.additional_include_directories.push_back(p.string());
        }
    }
}

void CMakeParser::handle_target_link_libraries(const std::vector<std::string>& args, ParseState& state) {
    if (args.size() < 2) return;

    std::string target_name = sanitize_target_name(args[0]);
    Project* proj = find_project(target_name, state);
    if (!proj) return;

    // State machine: track current visibility (default PUBLIC for backward compat)
    DependencyVisibility current_visibility = DependencyVisibility::PUBLIC;

    // `debug` / `optimized` / `general` apply to the library that follows them
    enum class ConfigFilter { General, Debug, Optimized };
    ConfigFilter filter = ConfigFilter::General;
    auto applies_to = [&](const std::string& config_key) {
        if (filter == ConfigFilter::General) return true;
        const bool is_debug = to_lower(config_key.substr(0, config_key.find('|'))) == "debug";
        return (filter == ConfigFilter::Debug) == is_debug;
    };

    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];

        if (arg == "debug" || arg == "optimized" || arg == "general") {
            if (i + 1 < args.size()) {
                filter = arg == "debug" ? ConfigFilter::Debug
                       : arg == "optimized" ? ConfigFilter::Optimized : ConfigFilter::General;
                continue;
            }
        }
        struct FilterReset {
            ConfigFilter& f;
            ~FilterReset() { f = ConfigFilter::General; }
        } filter_reset{filter};

        // Check for visibility keywords (DON'T skip, track them!)
        if (arg == "PUBLIC") {
            current_visibility = DependencyVisibility::PUBLIC;
            continue;
        } else if (arg == "PRIVATE") {
            current_visibility = DependencyVisibility::PRIVATE;
            continue;
        } else if (arg == "INTERFACE") {
            current_visibility = DependencyVisibility::INTERFACE;
            continue;
        }

        // If there's a generator expression, evaluate it per-config
        if (is_generator_expression(arg)) {
            for (const auto& config_key : state.solution->get_config_keys()) {
                if (!applies_to(config_key)) continue;
                // Parse config_key to get config and platform
                size_t pipe_pos = config_key.find('|');
                std::string config = config_key.substr(0, pipe_pos);
                std::string platform = (pipe_pos != std::string::npos) ? config_key.substr(pipe_pos + 1) : "";

                // Setup generator expression context
                GenExprContext ctx;
                ctx.current_config = config;
                ctx.current_platform = platform;
                ctx.state = &state;
                ctx.project = proj;

                // Evaluate generator expression
                std::string evaluated = evaluate_generator_expression(arg, ctx);
                if (evaluated.empty()) continue;

                // Process the evaluated library for this config
                std::string sanitized_name = resolve_alias(sanitize_target_name(evaluated), state);

                // Check if it's an internal project reference
                Project* dep_proj = find_project(sanitized_name, state);
                if (dep_proj) {
                    // Add to project_references with visibility
                    auto it = std::find_if(proj->project_references.begin(),
                                           proj->project_references.end(),
                                           [&](const ProjectDependency& d) {
                                               return d.name == sanitized_name;
                                           });
                    if (it == proj->project_references.end()) {
                        proj->project_references.push_back(ProjectDependency(sanitized_name, current_visibility));
                    } else {
                        it->visibility = current_visibility;  // Update visibility
                    }
                    continue;
                }

                // System/external library for this config only
                std::string lib_name = sanitized_name;
                fs::path lib_path(sanitized_name);
                if (!lib_path.has_extension()) {
                    lib_name += ".lib";
                }

                auto& deps = proj->configurations[config_key].link.additional_dependencies;
                auto it = std::find(deps.begin(), deps.end(), lib_name);
                if (it == deps.end()) {
                    deps.push_back(lib_name);
                }
            }
            continue;
        }

        // No generator expression - original logic
        std::string sanitized_name = resolve_alias(sanitize_target_name(arg), state);

        // 1. Check if it's an internal project reference
        Project* dep_proj = find_project(sanitized_name, state);
        if (dep_proj) {
            // Internal project - add to project_references with visibility
            auto it = std::find_if(proj->project_references.begin(),
                                   proj->project_references.end(),
                                   [&](const ProjectDependency& d) {
                                       return d.name == sanitized_name;
                                   });
            if (it == proj->project_references.end()) {
                proj->project_references.push_back(ProjectDependency(sanitized_name, current_visibility));
            } else {
                it->visibility = current_visibility;  // Update visibility
            }
            continue;
        }

        // 2. Check if it's a file-based library (has path separators)
        if (arg.find('/') != std::string::npos || arg.find('\\') != std::string::npos) {
            // File-based library - resolve path and add to libraries
            fs::path lib_path(arg);
            if (!lib_path.is_absolute()) {
                lib_path = fs::path(state.base_path) / lib_path;
            }

            // Check if already in libraries
            auto it = std::find_if(proj->libraries.begin(), proj->libraries.end(),
                                  [&](const LibraryFile& lf) {
                                      return lf.path == lib_path.string();
                                  });
            if (it == proj->libraries.end()) {
                LibraryFile lf;
                lf.path = lib_path.string();
                proj->libraries.push_back(lf);
            }
            continue;
        }

        // 3. System/external library - add to additional_dependencies per-config
        std::string lib_name = sanitized_name;

        // Only add .lib extension if it doesn't already have an extension
        fs::path lib_path(sanitized_name);
        if (!lib_path.has_extension()) {
            lib_name += ".lib";
        }

        // Add to all configurations
        for (const auto& config_key : state.solution->get_config_keys()) {
            if (!applies_to(config_key)) continue;
            auto& deps = proj->configurations[config_key].link.additional_dependencies;

            // Avoid duplicates
            auto it = std::find(deps.begin(), deps.end(), lib_name);
            if (it == deps.end()) {
                deps.push_back(lib_name);
            }
        }
    }
}

void CMakeParser::handle_target_compile_definitions(const std::vector<std::string>& args, ParseState& state) {
    if (args.size() < 2) return;

    std::string target_name = sanitize_target_name(args[0]);
    Project* proj = find_project(target_name, state);
    if (!proj) return;

    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "PUBLIC" || arg == "PRIVATE" || arg == "INTERFACE") continue;

        // Evaluate generator expressions if present
        if (is_generator_expression(arg)) {
            // Evaluate for each configuration
            for (const auto& config_key : state.solution->get_config_keys()) {
                size_t pipe_pos = config_key.find('|');
                std::string config = config_key.substr(0, pipe_pos);
                std::string platform = (pipe_pos != std::string::npos) ? config_key.substr(pipe_pos + 1) : "";

                GenExprContext ctx;
                ctx.current_config = config;
                ctx.current_platform = platform;
                ctx.state = &state;
                ctx.project = proj;

                std::string evaluated = evaluate_generator_expression(arg, ctx);
                if (!evaluated.empty()) {
                    proj->configurations[config_key].cl_compile.preprocessor_definitions.push_back(evaluated);
                }
            }
        } else {
            // Add to project level definitions (applies to all configs)
            proj->project_level_preprocessor_definitions.push_back(arg);
        }
    }
}

void CMakeParser::handle_target_sources(const std::vector<std::string>& args, ParseState& state) {
    if (args.size() < 2) return;
    
    std::string target_name = sanitize_target_name(args[0]);
    Project* proj = find_project(target_name, state);
    if (!proj) return;

    std::vector<std::string> sources;
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "PUBLIC" || arg == "PRIVATE" || arg == "INTERFACE") continue;
        sources.push_back(arg);
    }
    add_sources_to_project(proj, sources, state);
}

void CMakeParser::handle_include_directories(const std::vector<std::string>& args, ParseState& state) {
    // Apply to ALL projects defined SO FAR? Or global?
    // CMake applies to targets defined in current scope and below.
    // For simplicity, we apply to all currently existing projects.
    for (size_t i = 0; i < args.size(); ++i) {
        std::string inc_dir = args[i];
        fs::path p(inc_dir);
        if (!p.is_absolute()) {
            p = fs::path(state.base_path) / p;
        }

        state.directory_include_dirs.push_back(p.string());
        for (auto& proj : state.solution->projects) {
            for (const auto& config_key : state.solution->get_config_keys()) {
                proj.configurations[config_key].cl_compile.additional_include_directories.push_back(p.string());
            }
        }
    }
}

void CMakeParser::handle_link_directories(const std::vector<std::string>& args, ParseState& state) {
    for (size_t i = 0; i < args.size(); ++i) {
        std::string lib_dir = args[i];
        fs::path p(lib_dir);
        if (!p.is_absolute()) {
            p = fs::path(state.base_path) / p;
        }

        state.directory_link_dirs.push_back(p.string());
        for (auto& proj : state.solution->projects) {
            for (const auto& config_key : state.solution->get_config_keys()) {
                proj.configurations[config_key].link.additional_library_directories.push_back(p.string());
            }
        }
    }
}

std::string CMakeParser::resolve_alias(const std::string& name, const ParseState& state) const {
    auto it = state.aliases.find(name);
    return it == state.aliases.end() ? name : it->second;
}

// Applies the directory-scope settings recorded so far to a target created in that scope.
void CMakeParser::apply_directory_settings(Project& project, const ParseState& state) {
    for (const auto& def : state.directory_definitions) project.project_level_preprocessor_definitions.push_back(def);
    for (const auto& config_key : state.solution->get_config_keys()) {
        auto& cfg = project.configurations[config_key];
        for (const auto& dir : state.directory_include_dirs) cfg.cl_compile.additional_include_directories.push_back(dir);
        for (const auto& dir : state.directory_link_dirs) cfg.link.additional_library_directories.push_back(dir);
        for (const auto& opt : state.directory_compile_options) {
            if (!cfg.cl_compile.additional_options.empty()) cfg.cl_compile.additional_options += " ";
            cfg.cl_compile.additional_options += opt;
        }
    }
}

void CMakeParser::handle_add_compile_definitions(const std::vector<std::string>& args, ParseState& state) {
    for (const auto& def : args) {
        if (def.empty()) continue;
        state.directory_definitions.push_back(def);
        for (auto& proj : state.solution->projects) proj.project_level_preprocessor_definitions.push_back(def);
    }
}

void CMakeParser::handle_add_definitions(const std::vector<std::string>& args, ParseState& state) {
    std::vector<std::string> definitions;
    for (const auto& arg : args) {
        if (arg.size() > 2 && arg.compare(0, 2, "-D") == 0) {
            definitions.push_back(arg.substr(2));
        } else if (!arg.empty()) {
            // Other flags go to the compiler command line unchanged
            handle_add_compile_options({arg}, state);
        }
    }
    handle_add_compile_definitions(definitions, state);
}

void CMakeParser::handle_add_compile_options(const std::vector<std::string>& args, ParseState& state) {
    for (const auto& opt : args) {
        if (opt.empty()) continue;
        state.directory_compile_options.push_back(opt);
        for (auto& proj : state.solution->projects) {
            for (const auto& config_key : state.solution->get_config_keys()) {
                std::string& opts = proj.configurations[config_key].cl_compile.additional_options;
                if (!opts.empty()) opts += " ";
                opts += opt;
            }
        }
    }
}

// include(<file|module> [OPTIONAL] [RESULT_VARIABLE <var>] [NO_POLICY_SCOPE]): runs the file in
// the current scope. Built-in modules (GNUInstallDirs, ...) are not available and are skipped.
void CMakeParser::handle_include(const std::vector<std::string>& args, ParseState& state) {
    if (args.empty()) return;
    static int depth = 0;
    if (depth >= 32) return;

    const std::string& name = args[0];
    fs::path file(name);
    const bool is_path = name.find('/') != std::string::npos || name.find('\\') != std::string::npos ||
                         fs::path(name).extension() == ".cmake";
    if (is_path) {
        if (file.is_relative()) {
            file = fs::path(state.current_source_dir.empty() ? state.base_path : state.current_source_dir) / file;
        }
    } else {
        file.clear();
        auto module_path = state.variables.find("CMAKE_MODULE_PATH");
        if (module_path != state.variables.end()) {
            std::stringstream dirs(module_path->second);
            std::string dir;
            while (std::getline(dirs, dir, ';')) {
                if (dir.empty()) continue;
                fs::path candidate = fs::path(dir) / (name + ".cmake");
                if (fsio::is_regular_file(candidate)) { file = candidate; break; }
            }
        }
    }
    std::error_code ec;
    if (file.empty() || !fsio::is_regular_file(file, ec)) {
        for (size_t i = 1; i + 1 < args.size(); ++i) {
            if (args[i] == "RESULT_VARIABLE") state.variables[args[i + 1]] = "NOTFOUND";
        }
        return;
    }
    std::ifstream in(fsio::io(file));
    if (!in) return;
    std::stringstream buffer;
    buffer << in.rdbuf();
    for (size_t i = 1; i + 1 < args.size(); ++i) {
        if (args[i] == "RESULT_VARIABLE") state.variables[args[i + 1]] = file.string();
    }

    const auto old_list_dir = state.variables.find("CMAKE_CURRENT_LIST_DIR");
    const bool had_list_dir = old_list_dir != state.variables.end();
    const std::string saved_list_dir = had_list_dir ? old_list_dir->second : std::string();
    state.variables["CMAKE_CURRENT_LIST_DIR"] = file.parent_path().string();
    state.variables["CMAKE_CURRENT_LIST_FILE"] = file.string();
    ++depth;
    auto tokens = tokenize(buffer.str());
    size_t i = 0;
    execute_tokens(tokens, i, state);
    --depth;
    if (had_list_dir) state.variables["CMAKE_CURRENT_LIST_DIR"] = saved_list_dir;
    else state.variables.erase("CMAKE_CURRENT_LIST_DIR");
}

void CMakeParser::handle_file(const std::vector<std::string>& args, ParseState& state) {
    if (args.size() < 3) return;

    std::string mode = args[0];
    if (mode == "GLOB" || mode == "GLOB_RECURSE") {
        std::string out_var = args[1];
        std::vector<std::string> patterns;
        std::string relative_to;
        for (size_t i = 2; i < args.size(); ++i) {
            if (args[i] == "CONFIGURE_DEPENDS" || args[i] == "FOLLOW_SYMLINKS") continue;
            if (args[i] == "LIST_DIRECTORIES" && i + 1 < args.size()) { ++i; continue; }
            if (args[i] == "RELATIVE" && i + 1 < args.size()) { relative_to = args[++i]; continue; }
            patterns.push_back(args[i]);
        }

        bool recursive = (mode == "GLOB_RECURSE");
        std::vector<std::string> found_files;

        for (const auto& pattern : patterns) {
            fs::path base_search_path = state.base_path;
            std::string filename_pattern = pattern;
            
            if (pattern.find('/') != std::string::npos || pattern.find('\\') != std::string::npos) {
                 fs::path p(pattern);
                 if (p.has_parent_path()) {
                     base_search_path /= p.parent_path();
                     filename_pattern = p.filename().string();
                 } else {
                     filename_pattern = p.string();
                 }
            }
            
            std::string regex_str = "^";
            // Wildcards: * and ? (and [...] classes, which pass through); everything else literal
            bool in_class = false;
            for (char c : filename_pattern) {
                if (in_class) {
                    regex_str += c;
                    if (c == ']') in_class = false;
                } else if (c == '[') { regex_str += c; in_class = true; }
                else if (c == '*') regex_str += "[^/]*";
                else if (c == '?') regex_str += "[^/]";
                else if (std::string(".+()^$|{}\\").find(c) != std::string::npos) { regex_str += '\\'; regex_str += c; }
                else regex_str += c;
            }
            regex_str += "$";

            try {
#if defined(_WIN32) || defined(__APPLE__)
                std::regex re(regex_str, std::regex::icase);
#else
                std::regex re(regex_str);
#endif
                if (fsio::exists(base_search_path)) {
                    if (recursive) {
                        for (const auto& entry : fs::recursive_directory_iterator(fsio::io(base_search_path))) {
                            if (entry.is_regular_file()) {
                                if (std::regex_match(entry.path().filename().string(), re)) {
                                    found_files.push_back(fsio::logical(entry.path()).string());
                                }
                            }
                        }
                    } else {
                         for (const auto& entry : fs::directory_iterator(fsio::io(base_search_path))) {
                            if (entry.is_regular_file()) {
                                if (std::regex_match(entry.path().filename().string(), re)) {
                                    found_files.push_back(fsio::logical(entry.path()).string());
                                }
                            }
                        }
                    }
                }
            } catch (...) {}
        }

        // CMake returns the matches in lexicographic order, without duplicates
        std::sort(found_files.begin(), found_files.end());
        found_files.erase(std::unique(found_files.begin(), found_files.end()), found_files.end());

        std::string result;
        for (const auto& f : found_files) {
            if (!result.empty()) result += ";";
            if (relative_to.empty()) {
                result += f;
            } else {
                fs::path base(relative_to);
                if (base.is_relative()) base = fs::path(state.base_path) / base;
                result += fsio::relative(fs::path(f), base).generic_string();
            }
        }
        state.variables[out_var] = result;
    }
}

Project* CMakeParser::find_project(const std::string& name, ParseState& state) {
    for (auto& proj : state.solution->projects) {
        if (proj.name == name) return &proj;
    }
    return nullptr;
}

void CMakeParser::add_sources_to_project(Project* project, const std::vector<std::string>& sources, ParseState& state) {
    for (const auto& src : sources) {
        // Handle list expansion (semicolon separated in one string)
        std::stringstream ss(src);
        std::string item;
        while (std::getline(ss, item, ';')) {
            if (item.empty()) continue;
            
            // Check for wildcards
            if (item.find('*') != std::string::npos) {
                 // Expand glob
                 auto expanded = expand_glob(item, state.base_path);
                 for (const auto& ex : expanded) {
                     project->sources.push_back({ex, get_file_type(ex)});
                 }
            } else {
                 // Normal file
                 fs::path p(item);
                 if (!p.is_absolute()) {
                     p = fs::path(state.base_path) / p;
                 }
                 project->sources.push_back({p.string(), get_file_type(p.string())});
            }
        }
    }
}

std::vector<std::string> CMakeParser::expand_glob(const std::string& pattern, const std::string& base_path) {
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
        fs::path full_pattern = fs::path(base_path) / pattern;
        dir = full_pattern.parent_path().string();
        file_pattern = full_pattern.filename().string();
    }

    if (dir.empty()) dir = ".";

    // Check if this is a wildcard pattern
    if (file_pattern.find('*') == std::string::npos && file_pattern.find('?') == std::string::npos) {
        // Not a wildcard, just return the path
        result.push_back(pattern);
        return result;
    }

    // Convert wildcard to regex
    std::string regex_pattern = file_pattern;
    // Escape special regex characters except * and ?
    for (size_t i = 0; i < regex_pattern.size(); ++i) {
        char c = regex_pattern[i];
        if (c == '.' || c == '+' || c == '[' || c == ']' ||
            c == '(' || c == ')' || c == '{' || c == '}' || c == '^' || c == '$') {
            regex_pattern.insert(i, "\\");
            ++i;
        } else if (c == '*') {
            regex_pattern.replace(i, 1, ".*");
            ++i;
        } else if (c == '?') {
            regex_pattern.replace(i, 1, ".");
        }
    }

    std::regex re(regex_pattern, std::regex::icase);

    try {
        fs::path search_dir = fs::path(base_path) / dir;
        if (fsio::exists(search_dir) && fsio::is_directory(search_dir)) {
            if (recursive) {
                for (const auto& entry : fs::recursive_directory_iterator(fsio::io(search_dir))) {
                    if (entry.is_regular_file()) {
                        std::string filename = entry.path().filename().string();
                        if (std::regex_match(filename, re)) {
                            // Make path relative to base_path
                            std::string rel_path = fsio::relative(fsio::logical(entry.path()), base_path).string();
                            // Normalize path separators to forward slashes (CMake convention)
                            std::replace(rel_path.begin(), rel_path.end(), '\\', '/');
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
                            // Normalize path separators to forward slashes (CMake convention)
                            std::replace(rel_path.begin(), rel_path.end(), '\\', '/');
                            result.push_back(rel_path);
                        }
                    }
                }
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "[CMake] Warning: Error expanding glob " << pattern << ": " << e.what() << "\n";
    }

    return result;
}

bool CMakeParser::is_generator_expression(const std::string& str) {
    return str.find("$<") != std::string::npos;
}

std::string CMakeParser::evaluate_generator_expression(const std::string& expr, const GenExprContext& ctx) {
    if (!is_generator_expression(expr)) return expr;

    std::string result = expr;
    size_t pos = 0;

    while ((pos = result.find("$<", pos)) != std::string::npos) {
        // Find matching >
        int depth = 1;
        size_t end = pos + 2;
        while (end < result.size() && depth > 0) {
            if (result[end] == '<' && end > 0 && result[end-1] == '$') depth++;
            if (result[end] == '>') depth--;
            end++;
        }

        if (depth != 0) {
            std::cerr << "[CMake] Warning: Unmatched generator expression: " << expr << "\n";
            return result;
        }

        // Extract expression content
        std::string gen_expr = result.substr(pos + 2, end - pos - 3);
        std::string replacement = evaluate_simple_gen_expr(gen_expr, ctx);

        result.replace(pos, end - pos, replacement);
        pos += replacement.size();
    }

    return result;
}

std::string CMakeParser::evaluate_simple_gen_expr(const std::string& expr, const GenExprContext& ctx) {
    // Parse expression type and arguments; the separating ':' is the first one outside nested $<...>
    size_t colon = std::string::npos;
    int nest = 0;
    for (size_t k = 0; k < expr.size(); ++k) {
        if (expr[k] == '<' && k > 0 && expr[k - 1] == '$') nest++;
        else if (expr[k] == '>' && nest > 0) nest--;
        else if (expr[k] == ':' && nest == 0) {
            colon = k;
            break;
        }
    }

    // Boolean expressions without colon
    if (colon == std::string::npos) {
        // $<0>, $<1> - literal boolean
        if (expr == "0") return "0";
        if (expr == "1") return "1";

        // Check for boolean prefix
        if (expr.find("BOOL:") == 0) {
            std::string val = expr.substr(5);
            // Recursively evaluate in case it's nested
            val = evaluate_generator_expression(val, ctx);
            return (val == "1" || val == "ON" || val == "TRUE" || val == "true") ? "1" : "0";
        }

        return "";
    }

    std::string type = expr.substr(0, colon);
    std::string args = expr.substr(colon + 1);

    // CONFIG expression: $<CONFIG:Debug>
    if (type == "CONFIG") {
        // Case-insensitive; CMake 3.19+ accepts a comma-separated list
        std::stringstream cfgs(args);
        std::string cfg;
        while (std::getline(cfgs, cfg, ',')) {
            if (to_lower(cfg) == to_lower(ctx.current_config)) return "1";
        }
        return "0";
    }

    // Platform/architecture checks
    if (type == "PLATFORM_ID") {
        #ifdef _WIN32
        return (args == "Windows") ? "1" : "0";
        #elif defined(__APPLE__)
        return (args == "Darwin" || args == "Apple") ? "1" : "0";
        #else
        return (args == "Linux") ? "1" : "0";
        #endif
    }

    // BUILD_INTERFACE: Always include (sighmake is build-time)
    if (type == "BUILD_INTERFACE") {
        return evaluate_generator_expression(args, ctx);
    }

    // INSTALL_INTERFACE: Never include (sighmake doesn't handle install)
    if (type == "INSTALL_INTERFACE") {
        return "";
    }

    // TARGET_PROPERTY: Access target properties
    if (type == "TARGET_PROPERTY") {
        // Format: TARGET_PROPERTY:target,property or TARGET_PROPERTY:property (for current target)
        // For now, return empty as we don't track all properties
        return "";
    }

    // Conditional: $<$<condition>:true_value>
    if (type.find("$<") == 0) {
        std::string condition = type;
        std::string true_value = args;
        std::string cond_result = evaluate_generator_expression(condition, ctx);
        if (cond_result == "1" || cond_result == "TRUE" || cond_result == "true") {
            return evaluate_generator_expression(true_value, ctx);
        }
        return "";
    }

    // Logical operators
    if (type == "AND") {
        // $<AND:expr1,expr2,...>
        std::vector<std::string> parts;
        std::string current;
        int depth = 0;
        for (char c : args) {
            if (c == '<' && current.size() > 0 && current.back() == '$') depth++;
            if (c == '>') depth--;
            if (c == ',' && depth == 0) {
                parts.push_back(current);
                current.clear();
            } else {
                current += c;
            }
        }
        if (!current.empty()) parts.push_back(current);

        for (const auto& part : parts) {
            std::string result = evaluate_generator_expression(part, ctx);
            if (result != "1") return "0";
        }
        return "1";
    }

    if (type == "OR") {
        // $<OR:expr1,expr2,...>
        std::vector<std::string> parts;
        std::string current;
        int depth = 0;
        for (char c : args) {
            if (c == '<' && current.size() > 0 && current.back() == '$') depth++;
            if (c == '>') depth--;
            if (c == ',' && depth == 0) {
                parts.push_back(current);
                current.clear();
            } else {
                current += c;
            }
        }
        if (!current.empty()) parts.push_back(current);

        for (const auto& part : parts) {
            std::string result = evaluate_generator_expression(part, ctx);
            if (result == "1") return "1";
        }
        return "0";
    }

    if (type == "NOT") {
        std::string result = evaluate_generator_expression(args, ctx);
        return (result == "1") ? "0" : "1";
    }

    // COMPILE_LANGUAGE: Language-specific expressions
    if (type == "COMPILE_LANGUAGE") {
        // For C++ projects, assume CXX
        return (args == "CXX" || args == "C") ? "1" : "0";
    }

    // Unknown expression - warn and return empty
    std::cerr << "[CMake] Warning: Unknown generator expression: $<" << expr << ">\n";
    return "";
}

std::vector<CMakeParser::Token> CMakeParser::capture_until(const std::string& end_keyword, size_t& i, const std::vector<Token>& tokens) {
    std::vector<Token> body;
    int depth = 1;

    while (i < tokens.size() && depth > 0) {
        if (tokens[i].type == TokenType::Identifier) {
            std::string cmd = to_lower(tokens[i].value);

            // Increase depth for nested control structures
            if (cmd == "foreach" || cmd == "while" || cmd == "if" ||
                cmd == "function" || cmd == "macro") {
                depth++;
            }
            // Decrease depth for matching end keywords
            if (cmd == end_keyword) {
                depth--;
                if (depth == 0) {
                    i++; // Skip the end keyword
                    break;
                }
            }
        }
        body.push_back(tokens[i]);
        i++;
    }

    return body;
}

void CMakeParser::handle_foreach(const std::vector<std::string>& args, size_t& i, const std::vector<Token>& tokens, ParseState& state) {
    if (args.empty()) {
        std::cerr << "[CMake] Error: foreach() requires at least 1 argument\n";
        return;
    }

    std::string loop_var = args[0];
    std::vector<std::string> items;

    // Parse foreach syntax
    if (args.size() > 2 && args[1] == "IN") {
        std::string mode = args[2];
        if (mode == "LISTS") {
            // foreach(var IN LISTS list1 list2 ...)
            for (size_t j = 3; j < args.size(); ++j) {
                std::string list_val = state.variables[args[j]];
                // Split by semicolon
                std::stringstream ss(list_val);
                std::string item;
                while (std::getline(ss, item, ';')) {
                    if (!item.empty()) items.push_back(item);
                }
            }
        } else if (mode == "ITEMS") {
            // foreach(var IN ITEMS item1 item2 ...)
            items.assign(args.begin() + 3, args.end());
        }
    } else if (args.size() > 2 && args[1] == "RANGE") {
        // foreach(var RANGE stop) or foreach(var RANGE start stop [step])
        int start = 0, stop = 0, step = 1;
        try {
            if (args.size() == 3) {
                stop = std::stoi(args[2]);
            } else if (args.size() >= 4) {
                start = std::stoi(args[2]);
                stop = std::stoi(args[3]);
                if (args.size() >= 5) step = std::stoi(args[4]);
            }
            if (step == 0) {
                std::cerr << "[CMake] Error: foreach() RANGE step cannot be 0\n";
                capture_until("endforeach", i, tokens);
                return;
            }
            if (step > 0) {
                for (int val = start; val <= stop; val += step) {
                    items.push_back(std::to_string(val));
                }
            } else {
                for (int val = start; val >= stop; val += step) {
                    items.push_back(std::to_string(val));
                }
            }
        } catch (const std::exception&) {
            std::cerr << "[CMake] Error: Invalid RANGE parameters in foreach()\n";
            // Skip the loop body
            capture_until("endforeach", i, tokens);
            return;
        }
    } else {
        // Simple: foreach(var item1 item2 ...)
        items.assign(args.begin() + 1, args.end());
    }

    // Capture loop body
    std::vector<Token> body = capture_until("endforeach", i, tokens);

    // Save old variable value
    auto old_it = state.variables.find(loop_var);
    std::string old_value;
    bool had_value = (old_it != state.variables.end());
    if (had_value) old_value = old_it->second;

    // Execute loop
    for (const auto& item : items) {
        state.variables[loop_var] = item;
        size_t body_i = 0;
        execute_tokens(body, body_i, state);
    }

    // Restore old variable value
    if (had_value) {
        state.variables[loop_var] = old_value;
    } else {
        state.variables.erase(loop_var);
    }
}

void CMakeParser::execute_tokens(const std::vector<Token>& tokens, size_t& i, ParseState& state) {
    while (i < tokens.size()) {
        if (tokens[i].type == TokenType::Identifier) {
            // Case-insensitive command matching
            std::string command = to_lower(tokens[i].value);
            
            i++; // Skip command
            
            if (i < tokens.size() && tokens[i].type == TokenType::OpenParen) {
                i++; // Skip (
                
                std::vector<std::string> args;
                // Nested parentheses are arguments of their own: if((A OR B) AND C)
                int paren_depth = 0;
                while (i < tokens.size() && (tokens[i].type != TokenType::CloseParen || paren_depth > 0)) {
                    if (tokens[i].type == TokenType::OpenParen) {
                        paren_depth++;
                        args.push_back("(");
                    } else if (tokens[i].type == TokenType::CloseParen) {
                        paren_depth--;
                        args.push_back(")");
                    } else if (tokens[i].type == TokenType::String) {
                        // Resolve variables in arguments
                        args.push_back(resolve_variables(tokens[i].value, state));
                    } else if (tokens[i].type == TokenType::Identifier) {
                        append_unquoted_argument(args, resolve_variables(tokens[i].value, state));
                    } else if (tokens[i].type == TokenType::Bracket) {
                        args.push_back(tokens[i].value);
                    }
                    i++;
                }
                
                if (i < tokens.size() && tokens[i].type == TokenType::CloseParen) {
                    i++; // Skip )
                    
                    // Dispatch command
                    if (command == "project") handle_project(args, state);
                    else if (command == "add_executable") handle_add_executable(args, state);
                    else if (command == "add_library") handle_add_library(args, state);
                    else if (command == "add_subdirectory") handle_add_subdirectory(args, state);
                    else if (command == "set") handle_set(args, state);
                    else if (command == "option") handle_option(args, state);
                    else if (command == "cmake_dependent_option") handle_cmake_dependent_option(args, state);
                    else if (command == "list") handle_list(args, state);
                    else if (command == "set_property") handle_set_property(args, state);
                    else if (command == "set_target_properties") handle_set_target_properties(args, state);
                    else if (command == "math") handle_math(args, state);
                    else if (command == "target_include_directories") handle_target_include_directories(args, state);
                    else if (command == "target_link_libraries") handle_target_link_libraries(args, state);
                    else if (command == "target_compile_definitions") handle_target_compile_definitions(args, state);
                    else if (command == "target_compile_options") handle_target_compile_options(args, state);
                    else if (command == "target_sources") handle_target_sources(args, state);
                    else if (command == "include_directories") handle_include_directories(args, state);
                    else if (command == "link_directories") handle_link_directories(args, state);
                    else if (command == "add_compile_definitions") handle_add_compile_definitions(args, state);
                    else if (command == "add_definitions") handle_add_definitions(args, state);
                    else if (command == "add_compile_options") handle_add_compile_options(args, state);
                    else if (command == "include") handle_include(args, state);
                    else if (command == "file") handle_file(args, state);
                    else if (command == "find_library") handle_find_library(args, state);
                    else if (command == "find_path") handle_find_path(args, state);
                    else if (command == "find_package") handle_find_package(args, state);
                    else if (command == "cmake_minimum_required") handle_cmake_minimum_required(args, state);
                    else if (command == "enable_testing") handle_enable_testing(args, state);
                    else if (command == "add_test") handle_add_test(args, state);
                    else if (command == "message") handle_message(args, state);
                    else if (command == "function") handle_function_def(args, i, tokens, state);
                    else if (command == "macro") handle_macro_def(args, i, tokens, state);
                    else if (command == "if") handle_if(args, i, tokens, state);
                    else if (command == "while") handle_while(args, i, tokens, state);
                    else if (command == "foreach") handle_foreach(args, i, tokens, state);
                    else if (command == "return") return; // Return from function/file
                    else {
                        // Check user-defined functions
                        auto it = state.functions.find(command);
                        if (it != state.functions.end()) {
                            // Execute function
                            ParseState func_state = state; // Copy global state
                            func_state.parent_scope_vars.clear();
                            
                            // Map arguments
                            for (size_t k = 0; k < it->second.params.size() && k < args.size(); ++k) {
                                func_state.variables[it->second.params[k]] = args[k];
                            }
                            
                            // ARGN support (simple version)
                            std::string argn;
                            for (size_t k = it->second.params.size(); k < args.size(); ++k) {
                                if (!argn.empty()) argn += ";";
                                argn += args[k];
                            }
                            func_state.variables["ARGN"] = argn;
                            
                            size_t func_i = 0;
                            execute_tokens(it->second.body, func_i, func_state);

                            // set(... PARENT_SCOPE) inside the function sets the caller's variable
                            for (const auto& [name, value] : func_state.parent_scope_vars) {
                                state.variables[name] = value;
                            }
                            
                            // Propagate changes back for parent scope variables if explicitly set?
                            // CMake functions have new scope, macros don't.
                            // This implementation copies state, so it behaves like a function scope.
                            // Modifications to `solution` (pointer) are persisted.
                        } else {
                             auto macro_it = state.macros.find(command);
                             if (macro_it != state.macros.end()) {
                                 // Execute macro (in current scope)
                                 // Arguments are replaced textually in real CMake, but here we can try binding variables
                                 // Map arguments
                                 std::map<std::string, std::string> old_vars;
                                 for (size_t k = 0; k < macro_it->second.params.size() && k < args.size(); ++k) {
                                     std::string param = macro_it->second.params[k];
                                     if (state.variables.count(param)) old_vars[param] = state.variables[param];
                                     state.variables[param] = args[k];
                                 }
                                 
                                 // ARGN
                                 std::string argn;
                                 for (size_t k = macro_it->second.params.size(); k < args.size(); ++k) {
                                     if (!argn.empty()) argn += ";";
                                     argn += args[k];
                                 }
                                 if (state.variables.count("ARGN")) old_vars["ARGN"] = state.variables["ARGN"];
                                 state.variables["ARGN"] = argn;

                                 size_t macro_i = 0;
                                 execute_tokens(macro_it->second.body, macro_i, state);
                                 
                                 // Restore variables? Macros typically overwrite.
                                 // Real macros don't have scope, so variables persist.
                             }
                        }
                    }
                }
            }
        } else {
            i++;
        }
    }
}

void CMakeParser::handle_message(const std::vector<std::string>& args, ParseState& /*state*/) {
    // Join args
    std::string msg;
    for (const auto& arg : args) {
        msg += arg;
    }
    std::cout << "[CMake] " << msg << "\n";
}

void CMakeParser::handle_function_def(const std::vector<std::string>& args, size_t& i, const std::vector<Token>& tokens, ParseState& state) {
    if (args.empty()) return;
    // Case-insensitive name
    std::string func_name = to_lower(args[0]);

    FunctionDef def;
    // Store params
    for (size_t k = 1; k < args.size(); ++k) {
        def.params.push_back(args[k]);
    }
    
    // Capture body until endfunction()
    int nesting = 1;
    while (i < tokens.size()) {
        if (tokens[i].type == TokenType::Identifier) {
            std::string cmd = to_lower(tokens[i].value);

            if (cmd == "function") nesting++;
            else if (cmd == "endfunction") nesting--;
            
            if (nesting == 0) {
                // Skip the endfunction(...) part
                i++; // Identifier
                if (i < tokens.size() && tokens[i].type == TokenType::OpenParen) {
                     i++;
                     while (i < tokens.size() && tokens[i].type != TokenType::CloseParen) i++;
                     if (i < tokens.size()) i++; // CloseParen
                }
                break; 
            }
        }
        def.body.push_back(tokens[i]);
        i++;
    }
    
    state.functions[func_name] = def;
}

void CMakeParser::handle_macro_def(const std::vector<std::string>& args, size_t& i, const std::vector<Token>& tokens, ParseState& state) {
    if (args.empty()) return;
    std::string macro_name = to_lower(args[0]);

    FunctionDef def;
    for (size_t k = 1; k < args.size(); ++k) {
        def.params.push_back(args[k]);
    }
    
    int nesting = 1;
    while (i < tokens.size()) {
        if (tokens[i].type == TokenType::Identifier) {
            std::string cmd = to_lower(tokens[i].value);

            if (cmd == "macro") nesting++;
            else if (cmd == "endmacro") nesting--;
            
            if (nesting == 0) {
                // Skip endmacro(...)
                i++; 
                if (i < tokens.size() && tokens[i].type == TokenType::OpenParen) {
                     i++;
                     while (i < tokens.size() && tokens[i].type != TokenType::CloseParen) i++;
                     if (i < tokens.size()) i++; 
                }
                break; 
            }
        }
        def.body.push_back(tokens[i]);
        i++;
    }
    
    state.macros[macro_name] = def;
}

void CMakeParser::handle_if(const std::vector<std::string>& args, size_t& i, const std::vector<Token>& tokens, ParseState& state) {
    // Structure to hold blocks: condition args -> body tokens
    struct IfBlock {
        std::vector<std::string> condition_args; // empty for 'else'
        std::vector<Token> body;
    };
    
    std::vector<IfBlock> blocks;
    blocks.push_back({args, {}}); // Initial 'if' block
    
    int nesting = 1;
    while (i < tokens.size()) {
        Token t = tokens[i];
        
        if (t.type == TokenType::Identifier) {
            std::string cmd = to_lower(t.value);

            if (cmd == "if") {
                nesting++;
            } else if (cmd == "endif") {
                nesting--;
                if (nesting == 0) {
                     // End of entire if structure
                     i++; // Skip 'endif'
                     if (i < tokens.size() && tokens[i].type == TokenType::OpenParen) {
                         i++;
                         while (i < tokens.size() && tokens[i].type != TokenType::CloseParen) i++;
                         if (i < tokens.size()) i++; 
                     }
                     break; 
                }
            } else if (nesting == 1) {
                if (cmd == "else") {
                     // Start 'else' block
                     blocks.push_back({{}, {}});
                     
                     // Skip 'else(...)'
                     i++;
                     if (i < tokens.size() && tokens[i].type == TokenType::OpenParen) {
                         i++;
                         while (i < tokens.size() && tokens[i].type != TokenType::CloseParen) i++;
                         if (i < tokens.size()) i++; 
                     }
                     continue;
                } else if (cmd == "elseif") {
                     // Start 'elseif' block
                     i++; // Skip 'elseif'
                     std::vector<std::string> elseif_args;
                     if (i < tokens.size() && tokens[i].type == TokenType::OpenParen) {
                         i++;
                         int paren_depth = 0;
                         while (i < tokens.size() && (tokens[i].type != TokenType::CloseParen || paren_depth > 0)) {
                            if (tokens[i].type == TokenType::OpenParen) {
                                paren_depth++;
                                elseif_args.push_back("(");
                            } else if (tokens[i].type == TokenType::CloseParen) {
                                paren_depth--;
                                elseif_args.push_back(")");
                            } else if (tokens[i].type == TokenType::String) {
                                elseif_args.push_back(resolve_variables(tokens[i].value, state));
                            } else if (tokens[i].type == TokenType::Identifier) {
                                append_unquoted_argument(elseif_args, resolve_variables(tokens[i].value, state));
                            } else if (tokens[i].type == TokenType::Bracket) {
                                elseif_args.push_back(tokens[i].value);
                            }
                            i++;
                         }
                         if (i < tokens.size()) i++;
                     }
                     
                     blocks.push_back({elseif_args, {}});
                     continue;
                }
            }
        }
        
        // Add token to current block
        blocks.back().body.push_back(t);
        i++;
    }
    
    // Execute first matching block
    for (const auto& block : blocks) {
        bool match = false;
        if (block.condition_args.empty()) {
            // 'else' block always matches if reached
            match = true;
        } else {
            match = evaluate_condition(block.condition_args, state);
        }
        
        if (match) {
            size_t block_i = 0;
            execute_tokens(block.body, block_i, state);
            return; // Only execute one block
        }
    }
}

void CMakeParser::handle_while(const std::vector<std::string>& args, size_t& i, const std::vector<Token>& tokens, ParseState& state) {
    // Capture body
    // size_t body_start = i;
    std::vector<Token> body;
    int nesting = 1;
    
    // Scan to find end of while loop
    size_t scan = i;
    while (scan < tokens.size()) {
        if (tokens[scan].type == TokenType::Identifier) {
             std::string cmd = to_lower(tokens[scan].value);
             if (cmd == "while") nesting++;
             else if (cmd == "endwhile") nesting--;
             
             if (nesting == 0) {
                 // Found end
                 break;
             }
        }
        body.push_back(tokens[scan]);
        scan++;
    }
    
    // Skip past endwhile(...)
    scan++; 
    if (scan < tokens.size() && tokens[scan].type == TokenType::OpenParen) {
         scan++;
         while (scan < tokens.size() && tokens[scan].type != TokenType::CloseParen) scan++;
         if (scan < tokens.size()) scan++; 
    }
    
    size_t end_i = scan;

    // Loop
    size_t iterations = 0;
    constexpr size_t max_iterations = 10000;
    while (evaluate_condition(args, state)) {
        if (++iterations > max_iterations) {
            std::cerr << "[CMake] Warning: while() exceeded " << max_iterations
                      << " iterations; aborting loop\n";
            break;
        }
        size_t loop_i = 0;
        execute_tokens(body, loop_i, state);
    }
    
    i = end_i;
}

bool CMakeParser::evaluate_condition(const std::vector<std::string>& args, ParseState& state) {
    if (args.empty()) return false;

    auto upper = [](const std::string& value) { return to_upper(value); };

    auto resolve_term = [&](const std::string& term) {
        auto it = state.variables.find(term);
        return it != state.variables.end() ? it->second : term;
    };

    auto is_false = [&](const std::string& value) {
        std::string v = upper(value);
        return v.empty() || v == "0" || v == "FALSE" || v == "OFF" ||
               v == "NO" || v == "N" || v == "IGNORE" ||
               v.size() >= 9 && v.substr(v.size() - 9) == "-NOTFOUND";
    };

    auto is_true_constant = [&](const std::string& value) {
        std::string v = upper(value);
        return v == "1" || v == "TRUE" || v == "ON" || v == "YES" || v == "Y";
    };

    auto parse_version = [](const std::string& version) {
        std::vector<int> parts;
        std::stringstream ss(version);
        std::string item;
        while (std::getline(ss, item, '.')) {
            try {
                parts.push_back(std::stoi(item));
            } catch (...) {
                parts.push_back(0);
            }
        }
        while (parts.size() < 4) parts.push_back(0);
        return parts;
    };

    auto compare_version = [&](const std::string& lhs, const std::string& rhs) {
        auto a = parse_version(lhs);
        auto b = parse_version(rhs);
        for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
            if (a[i] < b[i]) return -1;
            if (a[i] > b[i]) return 1;
        }
        return 0;
    };

    // Parenthesized groups bind tightest: reduce each top-level group to its truth value.
    if (std::find(args.begin(), args.end(), "(") != args.end()) {
        std::vector<std::string> reduced;
        for (size_t idx = 0; idx < args.size(); ++idx) {
            if (args[idx] != "(") {
                reduced.push_back(args[idx]);
                continue;
            }
            int depth = 1;
            size_t close = idx + 1;
            for (; close < args.size(); ++close) {
                if (args[close] == "(") depth++;
                else if (args[close] == ")" && --depth == 0) break;
            }
            bool group = evaluate_condition({args.begin() + idx + 1, args.begin() + std::min(close, args.size())}, state);
            reduced.push_back(group ? "TRUE" : "FALSE");
            idx = close;
        }
        return evaluate_condition(reduced, state);
    }

    // OR has the lowest precedence.
    for (size_t idx = 0; idx < args.size(); ++idx) {
        if (args[idx] == "OR") {
            return evaluate_condition({args.begin(), args.begin() + idx}, state) ||
                   evaluate_condition({args.begin() + idx + 1, args.end()}, state);
        }
    }

    for (size_t idx = 0; idx < args.size(); ++idx) {
        if (args[idx] == "AND") {
            return evaluate_condition({args.begin(), args.begin() + idx}, state) &&
                   evaluate_condition({args.begin() + idx + 1, args.end()}, state);
        }
    }

    if (args[0] == "NOT" && args.size() > 1) {
        return !evaluate_condition({args.begin() + 1, args.end()}, state);
    }

    if (args[0] == "DEFINED" && args.size() > 1) {
        return state.variables.find(args[1]) != state.variables.end();
    }

    if (args.size() >= 3) {
        std::string lhs = resolve_term(args[0]);
        const std::string& op = args[1];
        std::string rhs = resolve_term(args[2]);

        if (op == "STREQUAL") return lhs == rhs;
        if (op == "EQUAL") return lhs == rhs;
        if (op == "STRLESS") return lhs < rhs;
        if (op == "STRGREATER") return lhs > rhs;
        if (op == "STRLESS_EQUAL") return lhs <= rhs;
        if (op == "STRGREATER_EQUAL") return lhs >= rhs;
        if (op == "VERSION_GREATER") return compare_version(lhs, rhs) > 0;
        if (op == "VERSION_LESS") return compare_version(lhs, rhs) < 0;
        if (op == "VERSION_EQUAL") return compare_version(lhs, rhs) == 0;
        if (op == "VERSION_GREATER_EQUAL") return compare_version(lhs, rhs) >= 0;
        if (op == "VERSION_LESS_EQUAL") return compare_version(lhs, rhs) <= 0;
        if (op == "LESS" || op == "GREATER" || op == "LESS_EQUAL" || op == "GREATER_EQUAL") {
            try {
                int a = std::stoi(lhs);
                int b = std::stoi(rhs);
                if (op == "LESS") return a < b;
                if (op == "GREATER") return a > b;
                return op == "LESS_EQUAL" ? a <= b : a >= b;
            } catch (...) {
                return false;
            }
        }
    }

    const std::string& term = args[0];
    auto it = state.variables.find(term);
    if (it == state.variables.end()) {
        return is_true_constant(term);
    }

    const std::string& value = it->second;
    if (is_true_constant(value)) return true;
    return !is_false(value);
}

void CMakeParser::propagate_include_directories(Solution& solution) {
    // For each project, propagate include directories from its dependencies
    for (auto& proj : solution.projects) {
        // Now propagate from dependencies (recursively)
        std::vector<std::string> to_process;
        std::set<std::string> processed_deps; // Track which dependencies we've visited

        // Initialize with direct dependency names
        for (const auto& dep : proj.project_references) {
            to_process.push_back(dep.name);
        }

        while (!to_process.empty()) {
            std::string dep_name = to_process.back();
            to_process.pop_back();

            // Skip if we've already processed this dependency
            if (processed_deps.count(dep_name)) continue;
            processed_deps.insert(dep_name);

            // Find the dependency project
            Project* dep_proj = nullptr;
            for (auto& p : solution.projects) {
                if (p.name == dep_name) {
                    dep_proj = &p;
                    break;
                }
            }

            if (!dep_proj) continue;

            // Copy include directories from dependency to current project
            // Process EACH config separately to avoid cross-config pollution
            for (const auto& config_key : solution.get_config_keys()) {
                // Create per-config set for deduplication
                std::set<std::string> processed_includes;

                // Mark project's OWN includes for THIS config
                auto& proj_includes = proj.configurations[config_key].cl_compile.additional_include_directories;
                for (const auto& inc : proj_includes) {
                    processed_includes.insert(inc);
                }

                // Add dependency includes
                auto& dep_includes = dep_proj->configurations[config_key].cl_compile.additional_include_directories;
                for (const auto& inc : dep_includes) {
                    // Only add if not already present in THIS config
                    if (processed_includes.count(inc) == 0) {
                        proj_includes.push_back(inc);
                        processed_includes.insert(inc);
                    }
                }
            }

            // Add transitive dependencies (dependencies of dependencies)
            for (const auto& transitive_dep : dep_proj->project_references) {
                if (processed_deps.count(transitive_dep.name) == 0) {
                    to_process.push_back(transitive_dep.name);
                }
            }
        }
    }
}

} // namespace vcxproj
