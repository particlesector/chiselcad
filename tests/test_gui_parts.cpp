// Parts of the GUI application that work without a window.
#include "app/Config.h"
#include "editor/ExternalEditor.h"
#include "editor/FileWatcher.h"
#include "render/DepthRange.h"
#include "util/PathUtf8.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>

using chisel::app::Config;
namespace fs = std::filesystem;

namespace {

// A new, empty folder that is deleted at the end of the test. Tests can run at the
// same time in several processes.
struct TempDir {
    fs::path path = fs::temp_directory_path() /
                    ("chiselcad_gui_parts_" + std::to_string(std::random_device{}()));
    TempDir() { fs::create_directories(path); }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

} // namespace

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------
TEST_CASE("Config:saving replaces the old settings and leaves nothing else behind", "[config]") {
    const TempDir dir;
    const fs::path file = dir.path / "sub" / "config.json";
    Config config;
    config.fontSize = 2;
    config.save(file);
    config.windowWidth = 1000;
    config.lastFilePath = chisel::util::pathToUtf8(fs::path(u8"dir/\u00e9\u6a21.scad"));
    config.save(file);

    const Config loaded = Config::load(file);
    CHECK(loaded.fontSize == 2);
    CHECK(loaded.windowWidth == 1000);
    CHECK(chisel::util::utf8ToPath(loaded.lastFilePath) == fs::path(u8"dir/\u00e9\u6a21.scad"));
    CHECK(std::distance(fs::directory_iterator(dir.path / "sub"), fs::directory_iterator{}) == 1);
}

TEST_CASE("Config:a file name that isn't valid UTF-8 doesn't cost the other settings", "[config]") {
    const TempDir dir;
    Config config;
    config.fontSize = 2;
    config.lastFilePath = "/tmp/caf\xe9.scad";
    config.save(dir.path / "config.json");
    CHECK(Config::load(dir.path / "config.json").fontSize == 2);
}

#ifndef _WIN32 // where creating a symbolic link needs special rights
TEST_CASE("Config:a symbolic link to the settings is kept", "[config]") {
    const TempDir dir;
    std::ofstream(dir.path / "real.json") << "{}";
    fs::create_symlink(dir.path / "real.json", dir.path / "config.json");
    Config config;
    config.fontSize = 2;
    config.save(dir.path / "config.json");
    CHECK(fs::is_symlink(dir.path / "config.json"));
    CHECK(Config::load(dir.path / "real.json").fontSize == 2);
}
#endif

// ---------------------------------------------------------------------------
// FileWatcher
// ---------------------------------------------------------------------------
TEST_CASE("FileWatcher:a file given by its name alone is watched", "[file-watcher]") {
    const TempDir dir;
    const fs::path file = dir.path / "model.scad";
    std::ofstream(file) << "cube(1);";
    fs::last_write_time(file, fs::last_write_time(file) - std::chrono::hours(1));

    const fs::path oldDir = fs::current_path();
    fs::current_path(dir.path);
    {
        int changes = 0;
        chisel::editor::FileWatcher watcher("model.scad", [&](const fs::path&) { ++changes; });
        CHECK(watcher.isWatching());
        // Still the same file if the program changes its folder
        fs::current_path(oldDir);

        std::ofstream(file) << "cube(2);";
        for (int i = 0; i < 200 && changes == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            watcher.poll();
        }
        CHECK(changes == 1);
    }
}

TEST_CASE("FileWatcher:tells when it can't watch", "[file-watcher]") {
    const TempDir dir;
    const chisel::editor::FileWatcher watcher(dir.path / "missing" / "model.scad",
                                              [](const fs::path&) {});
    CHECK_FALSE(watcher.isWatching());
}

// ---------------------------------------------------------------------------
// Clipping planes
// ---------------------------------------------------------------------------
TEST_CASE("DepthRange:models of any size are between the planes", "[camera]") {
    for (const float radius : {0.01f, 1.0f, 8660.0f, 1e7f}) {
        const float distance = 3.0f * radius; // about what fitToBounds() chooses
        const auto range = chisel::render::depthRange(distance, distance, radius);
        CHECK(range.zNear > 0.0f);
        CHECK(range.zNear < distance - radius);
        CHECK(range.zFar > distance + radius);
    }
    // Zoomed in on a detail of a large model: neither it nor the far end is clipped.
    const auto close = chisel::render::depthRange(0.5f, 9000.0f, 9000.0f);
    CHECK(close.zNear < 0.1f);
    CHECK(close.zFar > 18000.0f);
}

#ifndef _WIN32
// ---------------------------------------------------------------------------
// openInExternalEditor() (#214)
// ---------------------------------------------------------------------------
TEST_CASE("ExternalEditor:the name of a file is never run as a command", "[external-editor]") {
    const TempDir dir;
    // Stands in for VS Code: writes its arguments to a file, one per line.
    const fs::path code = dir.path / "code";
    std::ofstream(code) << "#!/bin/sh\nprintf '%s\\n' \"$@\" > \"" << (dir.path / "args").native()
                        << "\"\n";
    fs::permissions(code, fs::perms::owner_all);
    const char* previous = std::getenv("PATH");
    const std::string oldPath = previous ? previous : "";
    setenv("PATH", (dir.path.native() + ":" + oldPath).c_str(), 1);

    const fs::path injected = dir.path / "injected";
    for (const std::string name :
         {"a b.scad", "$(touch injected).scad", "`touch injected`.scad",
          "a\"; touch injected; \".scad", "a'b.scad", "a;touch injected", "-n.scad"}) {
        INFO(name);
        const fs::path old = fs::current_path();
        fs::current_path(dir.path); // where the commands would leave their traces
        const fs::path file = fs::current_path() / name;
        chisel::editor::openInExternalEditor(name, 3, 7);
        fs::current_path(old);
        CHECK_FALSE(fs::exists(injected));
        std::ifstream in(dir.path / "args");
        std::string option, location;
        std::getline(in, option);
        std::getline(in, location);
        CHECK(option == "--goto");
        CHECK(location == file.native() + ":3:7");
    }
    setenv("PATH", oldPath.c_str(), 1);
}
#endif
