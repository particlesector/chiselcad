#include "app/Application.h"
#include "util/PathUtf8.h"
#include "util/ProgramArgs.h"

#include <exception>
#include <filesystem>
#include <iostream>
#include <spdlog/spdlog.h>
#include <string>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

// An exception's text is UTF-8 or, for example from std::filesystem, in the ANSI code
// page. This must not throw, because it's used while an exception is handled.
static std::wstring widen(const char* text) {
    for (const UINT codePage : {CP_UTF8, CP_ACP}) {
        const DWORD flags = codePage == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0;
        const int size = MultiByteToWideChar(codePage, flags, text, -1, nullptr, 0);
        if (size <= 0)
            continue;
        std::wstring wide(static_cast<std::size_t>(size), L'\0');
        MultiByteToWideChar(codePage, flags, text, -1, wide.data(), size);
        wide.pop_back(); // the terminating 0
        return wide;
    }
    return L"ChiselCAD can't start.";
}
#endif

int main(int argc, char** argv) {
    spdlog::set_level(spdlog::level::info);

    std::filesystem::path scadPath;

    try {
        if (const auto args = chisel::util::programArgs(argc, argv); !args.empty())
            scadPath = chisel::util::utf8ToPath(args[0]);
        chisel::app::Application app(scadPath);
        app.run();
    } catch (const std::exception& e) {
        spdlog::critical("Fatal: {}", e.what());
#ifdef _WIN32
        // Without this, someone who didn't start it from a console sees nothing at all.
        MessageBoxW(nullptr, widen(e.what()).c_str(), L"ChiselCAD", MB_OK | MB_ICONERROR);
#endif
        return 1;
    }
    return 0;
}
