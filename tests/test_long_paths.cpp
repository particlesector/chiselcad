// In a file of its own because windows.h defines common words like "small" as macros.
#include "app/BuildStats.h"
#include "app/HeadlessBuild.h"
#include "csg/MeshCache.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace chisel::app;

// On Windows, this needs the manifest and a system setting.
TEST_CASE("Paths of more than 260 characters", "[headless][issue229]") {
#ifdef _WIN32
    DWORD enabled = 0, size = sizeof(enabled);
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\FileSystem",
                 L"LongPathsEnabled", RRF_RT_REG_DWORD, nullptr, &enabled, &size);
    if (enabled == 0)
        SKIP("long paths aren't enabled in Windows");
#endif
    const std::filesystem::path root = std::filesystem::temp_directory_path() /
                                       ("chiselcad_test_" + std::to_string(std::random_device{}()));
    const std::filesystem::path folder = root / std::string(150, 'a') / std::string(150, 'b');
    std::filesystem::create_directories(folder);
    std::ofstream(folder / "lib.scad") << "module box() cube(2);";
    std::ofstream(folder / "main.scad") << "use <lib.scad>\nbox();";
    chisel::csg::MeshCache cache;
    const BuildResult result = runBuild(folder / "main.scad", {}, {}, cache);
    const std::string exportError = exportStl(result, folder / "out.stl");
    std::error_code ec;
    const auto exported = std::filesystem::file_size(folder / "out.stl", ec);
    std::filesystem::remove_all(root, ec);

    CHECK(result.diags.empty());
    CHECK(result.triCount == 12);
    CHECK(exportError.empty());
    CHECK(exported > 12 * 50); // the size of a triangle in a binary STL file
}
