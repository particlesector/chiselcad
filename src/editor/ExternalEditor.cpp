#include "ExternalEditor.h"
#include <cstdlib>
#include <string>

namespace chisel::editor {

// Wrapper so callers aren't forced to check the return value.
// GCC's warn_unused_result on std::system() is not suppressible via (void) cast;
// a plain wrapper function carries no such attribute. On Windows, a path can have
// characters that the narrow system() can't take.
static int shell(const std::filesystem::path::string_type& cmd) {
#if defined(_WIN32)
    return _wsystem(cmd.c_str());
#else
    return std::system(cmd.c_str());
#endif
}

void openInExternalEditor(const std::filesystem::path& path) {
    const auto& p = path.native();
#if defined(_WIN32)
    if (shell(L"code \"" + p + L"\"") != 0)
        shell(L"start \"\" \"" + p + L"\"");
#elif defined(__APPLE__)
    if (shell("open -a \"Visual Studio Code\" \"" + p + "\"") != 0)
        shell("open \"" + p + "\"");
#else
    if (shell("code \"" + p + "\"") != 0)
        shell("xdg-open \"" + p + "\"");
#endif
}

void openInExternalEditor(const std::filesystem::path& path, int line, int col) {
    // VS Code --goto file:line:col (line and col are 1-based)
    std::filesystem::path location = path;
    location += ":" + std::to_string(line) + ":" + std::to_string(col);
#if defined(_WIN32)
    const int status = shell(L"code --goto \"" + location.native() + L"\"");
#else
    const int status = shell("code --goto \"" + location.native() + "\"");
#endif
    if (status != 0)
        openInExternalEditor(path);
}

} // namespace chisel::editor
