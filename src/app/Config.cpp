#ifdef _MSC_VER
#  define _CRT_SECURE_NO_WARNINGS
#endif
#include "Config.h"

#include "util/PathUtf8.h"

#include <cstdlib>
#include <fstream>
#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>
#include <stdexcept>

namespace chisel::app {

using json = nlohmann::json;

std::filesystem::path Config::defaultPath() {
#if defined(_WIN32)
    const wchar_t* appdata = _wgetenv(L"APPDATA");
    std::filesystem::path base = appdata ? appdata : L".";
#else
    const char* home = std::getenv("HOME");
    std::filesystem::path base = home ? home : ".";
#endif
    return base / ".chiselcad" / "config.json";
}

Config Config::load(const std::filesystem::path& path) {
    Config cfg;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return cfg;

    try {
        std::ifstream f(path);
        json j = json::parse(f);
        if (j.contains("windowWidth"))    cfg.windowWidth    = j["windowWidth"];
        if (j.contains("windowHeight"))   cfg.windowHeight   = j["windowHeight"];
        if (j.contains("cameraDistance")) cfg.cameraDistance = j["cameraDistance"];
        if (j.contains("cameraYaw"))      cfg.cameraYaw      = j["cameraYaw"].get<float>();
        if (j.contains("cameraPitch"))    cfg.cameraPitch    = j["cameraPitch"].get<float>();
        if (j.contains("cameraTargetX"))  cfg.cameraTargetX  = j["cameraTargetX"].get<float>();
        if (j.contains("cameraTargetY"))  cfg.cameraTargetY  = j["cameraTargetY"].get<float>();
        if (j.contains("cameraTargetZ"))  cfg.cameraTargetZ  = j["cameraTargetZ"].get<float>();
        if (j.contains("lastFilePath"))   cfg.lastFilePath   = j["lastFilePath"];
        if (j.contains("globalFn"))       cfg.globalFn       = j["globalFn"];
        if (j.contains("globalFs"))       cfg.globalFs       = j["globalFs"];
        if (j.contains("globalFa"))       cfg.globalFa       = j["globalFa"];
        if (j.contains("fontSize"))            cfg.fontSize            = j["fontSize"];
        if (j.contains("warnOverlappingRoots")) cfg.warnOverlappingRoots = j["warnOverlappingRoots"];
    } catch (const std::exception& e) {
        spdlog::warn("Config load failed: {}", e.what());
    }
    return cfg;
}

void Config::save(const std::filesystem::path& path) const {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    try {
        json j;
        j["windowWidth"]    = windowWidth;
        j["windowHeight"]   = windowHeight;
        j["cameraDistance"] = cameraDistance;
        j["cameraYaw"]      = cameraYaw;
        j["cameraPitch"]    = cameraPitch;
        j["cameraTargetX"]  = cameraTargetX;
        j["cameraTargetY"]  = cameraTargetY;
        j["cameraTargetZ"]  = cameraTargetZ;
        j["lastFilePath"]   = lastFilePath;
        j["globalFn"]       = globalFn;
        j["globalFs"]       = globalFs;
        j["globalFa"]       = globalFa;
        j["fontSize"]            = fontSize;
        j["warnOverlappingRoots"] = warnOverlappingRoots;
        // A file name on Linux need not be valid UTF-8. That one is then not found at the
        // next start, but the other settings are kept.
        const std::string text = j.dump(2, ' ', false, json::error_handler_t::replace);

        // If it's a symbolic link, the file that it points to is replaced.
        const auto resolved = std::filesystem::canonical(path, ec);
        const std::filesystem::path target = ec ? path : resolved;
        std::filesystem::path temp = target;
        temp += ".tmp";
        std::ofstream f(temp);
        f << text;
        f.close();
        if (!f) {
            std::filesystem::remove(temp, ec);
            throw std::runtime_error("can't write " + util::pathToUtf8(temp));
        }
        std::filesystem::rename(temp, target);
    } catch (const std::exception& e) {
        spdlog::warn("Config save failed: {}", e.what());
    }
}

} // namespace chisel::app
