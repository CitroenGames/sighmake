#pragma once

// Windows-specific headers (only on Windows)
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// Standard C++ Library - Most frequently used
#include <string>
#include <vector>
#include <map>
#include <set>
#include <algorithm>
#include <iostream>
#include <fstream>
#include <sstream>
#include <filesystem>
#include "common/long_path.hpp"
#include <regex>

// Additional commonly used headers
#include <memory>
#include <optional>
#include <tuple>
#include <functional>
#include <array>
#include <random>
#include <iomanip>
#include <cctype>
#include <cstring>
#include <stack>

// Core project types - used by almost every file
#include "common/project_types.hpp"
