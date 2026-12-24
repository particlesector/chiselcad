#include "app/MeshBuilder.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <thread>

using chisel::app::MeshBuilder;

TEST_CASE("MeshBuilder: can be destroyed right after it's created", "[mesh-builder][issue166]") {
    // The thread used to start before the mutex and the flags it uses existed. That
    // only fails now and then here, but always with ThreadSanitizer.
    for (int i = 0; i < 500; ++i)
        MeshBuilder builder;
}

TEST_CASE("MeshBuilder: builds in the background", "[mesh-builder][issue166]") {
    MeshBuilder builder;
    builder.requestBuild(std::filesystem::path(CHISELCAD_TEST_FIXTURE_DIR) / "headless/cube.scad");
    std::unique_ptr<chisel::app::BuildResult> result;
    const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!(result = builder.poll()) && std::chrono::steady_clock::now() < giveUp)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(result);
    CHECK(result->ok());
    CHECK(result->volume == Catch::Approx(24.0));
}
