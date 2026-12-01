#pragma once

// Long-path aware filesystem helpers.
//
// Win32 file APIs reject paths of MAX_PATH (260) characters or more unless the
// path uses the extended-length form "\\?\C:\..." (or the machine enables the
// LongPathsEnabled policy AND the executable is longPathAware). sighmake must
// not depend on the registry, so every filesystem call that touches the disk
// goes through fsio::io(), which returns the extended-length form for long
// absolute paths and the original path unchanged for short ones.
//
// fsio::logical() strips the prefix again; use it on any path that comes back
// from the filesystem (directory iteration, canonical) before storing it,
// comparing it or writing it into generated files.
//
// fsio::io_tree() is io() for an operation that walks a whole tree below the path (remove_all): the tree can hold paths beyond
// MAX_PATH even when the root is short, so every fully qualified path without ".." gets the extended-length form.

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>

namespace fsio {

namespace fs = std::filesystem;

// Paths whose absolute form is at least this long get the extended-length
// prefix. MAX_PATH - 12 is the CreateDirectoryW limit (room for an 8.3 name).
constexpr std::size_t kLongPathThreshold = 260 - 12;

// `always_extended`: use the extended-length form for every absolute path, however short. A recursive operation on a short root
// (remove_all) appends the names of its children, and a descendant beyond MAX_PATH is only reachable through the prefix.
inline fs::path io_impl(const fs::path& p, bool always_extended) {
#ifdef _WIN32
    if (p.empty()) return p;
    const std::wstring& native = p.native();
    // Already extended-length ("\\?\") or a device path ("\\.\"): leave it alone.
    if (native.rfind(L"\\\\?\\", 0) == 0 || native.rfind(L"\\\\.\\", 0) == 0 ||
        native.rfind(L"//?/", 0) == 0 || native.rfind(L"//./", 0) == 0) {
        return p;
    }
    if (always_extended) {
        // Judged on the path as given (fs::absolute resolves "D:foo" against the per-drive working directory and removes ".." through
        // GetFullPathName, so neither is visible afterwards). A drive-relative path (a root name without a root directory) stays as it
        // is, and so does a path with a ".." component: the OS resolves ".." after following a link, the prefix turns that resolution
        // off, and a lexical normalization could name another directory.
        if (p.has_root_name() && !p.has_root_directory()) return p;
        for (const fs::path& part : p) {
            if (part == "..") return p;
        }
    }
    std::error_code ec;
    const fs::path absolute_path = fs::absolute(p, ec);
    if (ec) return p;
    // The extended-length form is not normalized by Win32: no '/', '.' or '..' allowed.
    std::wstring text = absolute_path.lexically_normal().native();
    std::replace(text.begin(), text.end(), L'/', L'\\');
    if (!always_extended && text.size() < kLongPathThreshold) return p;
    if (text.rfind(L"\\\\", 0) == 0) {
        // UNC share: \\server\share\... -> \\?\UNC\server\share\...
        return fs::path(L"\\\\?\\UNC\\" + text.substr(2));
    }
    return fs::path(L"\\\\?\\" + text);
#else
    (void)always_extended;
    return p;
#endif
}

inline fs::path io(const fs::path& p) { return io_impl(p, false); }

// For operations that walk a whole tree below `p`: the tree may hold paths beyond MAX_PATH even when `p` itself is short.
inline fs::path io_tree(const fs::path& p) { return io_impl(p, true); }

inline fs::path logical(const fs::path& p) {
#ifdef _WIN32
    const std::wstring& native = p.native();
    if (native.rfind(L"\\\\?\\UNC\\", 0) == 0) {
        return fs::path(L"\\\\" + native.substr(8));
    }
    if (native.rfind(L"\\\\?\\", 0) == 0) {
        return fs::path(native.substr(4));
    }
#endif
    return p;
}

inline bool exists(const fs::path& p) { return fs::exists(io(p)); }
inline bool exists(const fs::path& p, std::error_code& ec) { return fs::exists(io(p), ec); }

inline bool is_directory(const fs::path& p) { return fs::is_directory(io(p)); }
inline bool is_directory(const fs::path& p, std::error_code& ec) { return fs::is_directory(io(p), ec); }

inline bool is_regular_file(const fs::path& p) { return fs::is_regular_file(io(p)); }
inline bool is_regular_file(const fs::path& p, std::error_code& ec) { return fs::is_regular_file(io(p), ec); }

inline bool create_directories(const fs::path& p) { return fs::create_directories(io(p)); }
inline bool create_directories(const fs::path& p, std::error_code& ec) { return fs::create_directories(io(p), ec); }

inline bool remove(const fs::path& p) { return fs::remove(io(p)); }
inline bool remove(const fs::path& p, std::error_code& ec) { return fs::remove(io(p), ec); }

// A short root can hold a tree deeper than MAX_PATH (every file below it needs the extended-length form), so the whole walk uses it.
inline std::uintmax_t remove_all(const fs::path& p) { return fs::remove_all(io_tree(p)); }
inline std::uintmax_t remove_all(const fs::path& p, std::error_code& ec) { return fs::remove_all(io_tree(p), ec); }

inline fs::file_status symlink_status(const fs::path& p) { return fs::symlink_status(io(p)); }
inline fs::file_status symlink_status(const fs::path& p, std::error_code& ec) { return fs::symlink_status(io(p), ec); }

inline bool equivalent(const fs::path& a, const fs::path& b) { return fs::equivalent(io(a), io(b)); }
inline bool equivalent(const fs::path& a, const fs::path& b, std::error_code& ec) {
    return fs::equivalent(io(a), io(b), ec);
}

inline fs::path canonical(const fs::path& p) { return logical(fs::canonical(io(p))); }
inline fs::path canonical(const fs::path& p, std::error_code& ec) { return logical(fs::canonical(io(p), ec)); }

inline fs::path weakly_canonical(const fs::path& p) { return logical(fs::weakly_canonical(io(p))); }
inline fs::path weakly_canonical(const fs::path& p, std::error_code& ec) {
    return logical(fs::weakly_canonical(io(p), ec));
}

// Same result as fs::relative (weakly_canonical of both, then lexically_relative), which
// touches the disk. Short paths go straight to fs::relative so behaviour is unchanged.
inline fs::path relative(const fs::path& p, const fs::path& base) {
    if (io(p).native() == p.native() && io(base).native() == base.native()) return fs::relative(p, base);
    return fsio::weakly_canonical(p).lexically_relative(fsio::weakly_canonical(base));
}
inline fs::path relative(const fs::path& p, const fs::path& base, std::error_code& ec) {
    if (io(p).native() == p.native() && io(base).native() == base.native()) return fs::relative(p, base, ec);
    const fs::path canonical_p = fsio::weakly_canonical(p, ec);
    if (ec) return {};
    const fs::path canonical_base = fsio::weakly_canonical(base, ec);
    if (ec) return {};
    return canonical_p.lexically_relative(canonical_base);
}

} // namespace fsio
