#include "app/Application.h"
#include <spdlog/spdlog.h>
#include <exception>
#include <filesystem>
#include <iostream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "util/PathUtf8.h"

#include <windows.h>
#endif

int main(int argc, char** argv) {
    spdlog::set_level(spdlog::level::info);

    std::filesystem::path scadPath;
    if (argc >= 2)
        scadPath = argv[1];

    try {
        chisel::app::Application app(scadPath);
        app.run();
    } catch (const std::exception& e) {
        spdlog::critical("Fatal: {}", e.what());
#ifdef _WIN32
        // Without this, someone who didn't start it from a console sees nothing at all.
        MessageBoxW(nullptr, chisel::util::utf8ToPath(e.what()).wstring().c_str(), L"ChiselCAD",
                    MB_OK | MB_ICONERROR);
#endif
        return 1;
    }
    return 0;
}
