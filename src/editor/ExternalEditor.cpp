#include "ExternalEditor.h"

#include <string>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
// after windows.h
#include <shellapi.h>
#else
#include <cerrno>
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

namespace chisel::editor {

// The programs are started without a shell, to which e.g. "$(...)" or "&" in the name
// of a file would be a command.
#if defined(_WIN32)

// VS Code's program. Its `code` command is a batch file, which can only be run by a
// shell, but the program is in the folder above that. Empty if it isn't in PATH.
static std::filesystem::path findCode() {
    std::wstring dirs(GetEnvironmentVariableW(L"PATH", nullptr, 0), L'\0');
    dirs.resize(GetEnvironmentVariableW(L"PATH", dirs.data(), static_cast<DWORD>(dirs.size())));
    if (dirs.empty())
        return {};
    // Only in these folders: by default it would look in the current one as well.
    std::wstring found(32768, L'\0');
    found.resize(SearchPathW(dirs.c_str(), L"code.cmd", nullptr, static_cast<DWORD>(found.size()),
                             found.data(), nullptr));
    if (found.empty())
        return {};
    const auto program = std::filesystem::path(found).parent_path().parent_path() / L"Code.exe";
    std::error_code ec;
    return std::filesystem::is_regular_file(program, ec) ? program : std::filesystem::path{};
}

// `options` must end with a space, unless it's empty.
static bool openInCode(const std::wstring& options, const std::filesystem::path& location) {
    const std::filesystem::path program = findCode();
    if (program.empty())
        return false;
    // The name of a file can't have quotes.
    std::wstring command =
        L"\"" + program.native() + L"\" " + options + L"\"" + location.native() + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        nullptr, &startup, &process))
        return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

static void openFile(const std::filesystem::path& path) {
    if (!openInCode(L"", path))
        ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

static bool goTo(const std::filesystem::path& location) {
    return openInCode(L"--goto ", location);
}

#else

// Runs a program and waits for it. Returns whether it reported success.
static bool run(std::vector<std::string> args) {
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (auto& arg : args)
        argv.push_back(arg.data());
    argv.push_back(nullptr);

    pid_t pid = 0;
    if (posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ) != 0)
        return false;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR)
            return false;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void openFile(const std::filesystem::path& path) {
#if defined(__APPLE__)
    if (!run({"open", "-a", "Visual Studio Code", path.native()}))
        run({"open", path.native()});
#else
    if (!run({"code", path.native()}))
        run({"xdg-open", path.native()});
#endif
}

static bool goTo(const std::filesystem::path& location) {
    return run({"code", "--goto", location.native()});
}

#endif

// So that the name of a file can't be mistaken for an option.
static std::filesystem::path absolutePath(const std::filesystem::path& path) {
    std::error_code ec;
    auto absolute = std::filesystem::absolute(path, ec);
    return ec ? path : absolute;
}

void openInExternalEditor(const std::filesystem::path& path) {
    openFile(absolutePath(path));
}

void openInExternalEditor(const std::filesystem::path& path, int line, int col) {
    // VS Code --goto file:line:col (line and col are 1-based)
    std::filesystem::path location = absolutePath(path);
    location += ":" + std::to_string(line) + ":" + std::to_string(col);
    if (!goTo(location))
        openInExternalEditor(path);
}

} // namespace chisel::editor
