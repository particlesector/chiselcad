#ifdef _MSC_VER
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "util/LibraryDirs.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <shlobj.h>
#include <windows.h>
#endif

namespace chisel::util {

namespace fs = std::filesystem;

std::vector<fs::path> splitSearchPath(const fs::path::string_type& list) {
#ifdef _WIN32
    constexpr fs::path::value_type kSeparator = L';';
#else
    constexpr fs::path::value_type kSeparator = ':';
#endif
    std::vector<fs::path> dirs;
    for (std::size_t begin = 0; begin <= list.size();) {
        const std::size_t end = std::min(list.find(kSeparator, begin), list.size());
        if (end > begin)
            dirs.emplace_back(list.substr(begin, end - begin));
        begin = end + 1;
    }
    return dirs;
}

std::vector<fs::path> libraryDirs() {
    std::vector<fs::path> dirs;
#ifdef _WIN32
    if (const wchar_t* list = _wgetenv(L"OPENSCADPATH"))
        dirs = splitSearchPath(list);
    wchar_t documents[MAX_PATH];
    if (SUCCEEDED(
            SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, documents)))
        dirs.push_back(fs::path(documents) / "OpenSCAD" / "libraries");
    if (const wchar_t* appData = _wgetenv(L"APPDATA"))
        dirs.push_back(fs::path(appData) / ".chiselcad" / "libraries");
    if (const wchar_t* programs = _wgetenv(L"ProgramFiles"))
        dirs.push_back(fs::path(programs) / "OpenSCAD" / "libraries");
#else
    if (const char* list = std::getenv("OPENSCADPATH"))
        dirs = splitSearchPath(list);
    if (const char* home = std::getenv("HOME")) {
        dirs.push_back(fs::path(home) / ".local/share/OpenSCAD/libraries");
        dirs.push_back(fs::path(home) / ".chiselcad/libraries");
    }
    dirs.emplace_back("/usr/local/share/openscad/libraries");
    dirs.emplace_back("/usr/share/openscad/libraries");
#endif
    for (auto& dir : dirs) {
        std::error_code ec;
        if (auto absolute = fs::absolute(dir, ec); !ec)
            dir = std::move(absolute);
    }
    return dirs;
}

} // namespace chisel::util
