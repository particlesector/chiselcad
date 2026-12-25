#include "import/DxfLoader.h"
#include "OutlineSize.h"

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace chisel::io;
using Catch::Approx;

#ifndef CHISELCAD_TEST_FIXTURE_DIR
#error "CHISELCAD_TEST_FIXTURE_DIR must be defined by the build (see CMakeLists.txt)"
#endif

static std::filesystem::path fixture(const std::string& relPath) {
    return std::filesystem::path(CHISELCAD_TEST_FIXTURE_DIR) / relPath;
}

TEST_CASE("DxfLoader:loads a closed LWPOLYLINE as one contour", "[dxf-loader][tier-e]") {
    auto poly = loadDxfPaths(fixture("import/square.dxf"));
    REQUIRE(poly.error.empty());
    REQUIRE(poly.paths.size() == 1);
    REQUIRE(poly.paths[0].size() == 4);
    REQUIRE(poly.points.size() == 4);
    REQUIRE(poly.points[0].x == Approx(0.0));
    REQUIRE(poly.points[2].x == Approx(1.0));
    REQUIRE(poly.points[2].y == Approx(1.0));
}

TEST_CASE("DxfLoader:closed POLYLINE/VERTEX/SEQEND group is one contour", "[dxf-loader][tier-e]") {
    auto poly = loadDxfPaths(fixture("import/polyline_vertex.dxf"));
    REQUIRE(poly.error.empty());
    REQUIRE(poly.paths.size() == 1);
    REQUIRE(poly.paths[0].size() == 3);
    REQUIRE(poly.points[1].x == Approx(2.0));
}

TEST_CASE("DxfLoader:CIRCLE is tessellated into a closed polygon", "[dxf-loader][tier-e]") {
    auto poly = loadDxfPaths(fixture("import/circle.dxf"));
    REQUIRE(poly.error.empty());
    REQUIRE(poly.paths.size() == 1);
    REQUIRE(poly.paths[0].size() >=
            16); // fixed tessellation resolution, just check "many segments"
    // Every point should sit at radius ~2 from (5,5).
    for (int idx : poly.paths[0]) {
        const auto& p = poly.points[static_cast<std::size_t>(idx)];
        double dist = std::hypot(p.x - 5.0, p.y - 5.0);
        REQUIRE(dist == Approx(2.0).margin(0.01));
    }
}

TEST_CASE("DxfLoader:a file with only open entities (LINE) reports a diagnostic",
          "[dxf-loader][tier-e]") {
    auto poly = loadDxfPaths(fixture("import/open_only.dxf"));
    REQUIRE_FALSE(poly.error.empty());
    REQUIRE(poly.paths.empty());
}

TEST_CASE("DxfLoader:layer= filters to entities on that layer only", "[dxf-loader][tier-e]") {
    auto all = loadDxfPaths(fixture("import/layered.dxf"));
    REQUIRE(all.error.empty());
    REQUIRE(all.paths.size() == 2);

    auto onlyOutline = loadDxfPaths(fixture("import/layered.dxf"), {.layer = "outline"});
    REQUIRE(onlyOutline.error.empty());
    REQUIRE(onlyOutline.paths.size() == 1);
    REQUIRE(onlyOutline.points[0].x == Approx(0.0));

    auto onlyHoles = loadDxfPaths(fixture("import/layered.dxf"), {.layer = "holes"});
    REQUIRE(onlyHoles.error.empty());
    REQUIRE(onlyHoles.paths.size() == 1);
    REQUIRE(onlyHoles.points[0].x == Approx(5.0));
}

TEST_CASE("DxfLoader:missing file reports an error, not a crash", "[dxf-loader][tier-e]") {
    auto poly = loadDxfPaths(fixture("import/does_not_exist.dxf"));
    REQUIRE_FALSE(poly.error.empty());
}

// A DXF file with these group codes and values, separated by spaces, in its ENTITIES
// section, and others in its BLOCKS section.
static RawPolygon2D loadEntities(const std::string& entities, const std::string& blocks = "",
                                 const std::string& layer = "",
                                 const CurveResolution& resolution = {}) {
    std::string text = "0 SECTION 2 BLOCKS " + blocks + " 0 ENDSEC 0 SECTION 2 ENTITIES " +
                       entities + " 0 ENDSEC 0 EOF ";
    std::string lines;
    std::istringstream words(text);
    for (std::string word; words >> word;)
        lines += word + "\n";
    const TempFile file(lines, ".dxf");
    return loadDxfPaths(file.path, {.layer = layer, .resolution = resolution});
}

static std::string line(double x0, double y0, double x1, double y1) {
    std::ostringstream out;
    out << " 0 LINE 8 0 10 " << x0 << " 20 " << y0 << " 11 " << x1 << " 21 " << y1;
    return out.str();
}

// A 2 x 1 rectangle from the origin
static const std::string kBox = " 0 LWPOLYLINE 8 0 70 1 10 0 20 0 10 2 20 0 10 2 20 1 10 0 20 1";

TEST_CASE("DxfLoader:lines and arcs are joined into outlines", "[dxf-loader][issue181]") {
    // In no order, and with some of them backwards
    auto poly =
        loadEntities(line(0, 0, 4, 0) + line(4, 2, 0, 2) + line(4, 0, 4, 2) + line(0, 2, 0, 0));
    REQUIRE(poly.error.empty());
    CHECK(poly.paths.size() == 1);
    CHECK(OutlineSize(poly).area == Approx(8));

    // Two straight sides and two half circles
    poly = loadEntities(line(0, 0, 4, 0) + line(0, 2, 4, 2) +
                        " 0 ARC 8 0 10 4 20 1 40 1 50 270 51 90"
                        " 0 ARC 8 0 10 0 20 1 40 1 50 90 51 270");
    REQUIRE(poly.error.empty());
    CHECK(poly.paths.size() == 1);
    CHECK(OutlineSize(poly).area == Approx(8 + 3.14159).epsilon(0.005));
    CHECK(OutlineSize(poly).isBox(-1, 0, 5, 2));

    // A missing side is added, as in OpenSCAD.
    poly = loadEntities(line(0, 0, 4, 0) + line(4, 0, 4, 2));
    REQUIRE(poly.error.empty());
    CHECK(OutlineSize(poly).area == Approx(4));
}

TEST_CASE("DxfLoader:the arcs of polylines", "[dxf-loader][issue181]") {
    // A bulge of 1 is a half circle.
    const auto poly = loadEntities(" 0 LWPOLYLINE 8 0 70 1 10 0 20 0 42 1 10 2 20 0 42 1");
    REQUIRE(poly.error.empty());
    CHECK(OutlineSize(poly).area == Approx(3.14159).epsilon(0.005));
    CHECK(OutlineSize(poly).isBox(0, -1, 2, 1));
}

TEST_CASE("DxfLoader:ellipses and the resolution", "[dxf-loader][issue181]") {
    const std::string ellipse = " 0 ELLIPSE 8 0 10 0 20 0 11 4 21 0 40 0.5 41 0 42 6.283185307";
    const auto smooth = loadEntities(ellipse);
    REQUIRE(smooth.error.empty());
    CHECK(OutlineSize(smooth).area == Approx(8 * 3.14159).epsilon(0.005));

    CurveResolution resolution;
    resolution.fn = 6;
    const auto hexagon = loadEntities(" 0 CIRCLE 8 0 10 0 20 0 40 10", "", "", resolution);
    REQUIRE(hexagon.paths.size() == 1);
    CHECK(hexagon.paths[0].size() == 6);
}

TEST_CASE("DxfLoader:blocks are inserted", "[dxf-loader][issue181]") {
    const std::string block = "0 BLOCK 8 0 2 B 10 1 20 0" + kBox + " 0 ENDBLK";
    const auto size = [&](const std::string& insert) {
        const auto poly = loadEntities(" 0 INSERT 8 part 2 B " + insert, block);
        INFO(insert);
        REQUIRE(poly.error.empty());
        return OutlineSize(poly);
    };
    CHECK(size("10 10 20 20").isBox(9, 20, 11, 21)); // the base point is at x=1
    CHECK(size("10 0 20 0 41 2 42 3").isBox(-2, 0, 2, 3));
    CHECK(size("10 0 20 0 50 90").isBox(-1, -1, 0, 1));
    CHECK(size("10 1 20 0 70 3 71 2 44 5 45 4").isBox(0, 0, 12, 5)); // 3 columns, 2 rows
    CHECK(size("10 1 20 0 70 3 71 2 44 5 45 4").area == Approx(12));

    // Layer "0" in a block is the layer of the INSERT.
    const std::string insert = " 0 INSERT 8 part 2 B 10 0 20 0";
    CHECK(loadEntities(insert, block, "part").error.empty());
    CHECK_FALSE(loadEntities(insert, block, "0").error.empty());

    // A block that contains itself
    CHECK_FALSE(
        loadEntities(insert, "0 BLOCK 2 B 10 0 20 0" + kBox + " 0 INSERT 2 B 10 0 20 0 0 ENDBLK")
            .error.empty());
}

TEST_CASE("DxfLoader:the same outline twice isn't a hole", "[dxf-loader][issue181]") {
    const auto poly = loadEntities(kBox + kBox);
    REQUIRE(poly.error.empty());
    CHECK(poly.paths.size() == 1);
}

TEST_CASE("DxfLoader:what isn't supported is reported", "[dxf-loader][issue181]") {
    const auto poly = loadEntities(kBox + " 0 SPLINE 8 0 70 8 0 TEXT 8 0 1 hello");
    REQUIRE(poly.error.empty());
    REQUIRE(poly.warnings.size() == 1);
    CHECK(poly.warnings[0].find("SPLINE") != std::string::npos);
    CHECK(poly.warnings[0].find("TEXT") == std::string::npos); // no outline in OpenSCAD either
}

TEST_CASE("DxfLoader:the order of the entities doesn't matter", "[dxf-loader][pr224]") {
    // A grid of 2 x 2 cells: the lines inside don't enclose anything of their own.
    std::vector<std::string> lines;
    for (int i = 0; i <= 2; ++i)
        for (int j = 0; j < 2; ++j) {
            lines.push_back(line(10 * j, 10 * i, 10 * (j + 1), 10 * i));
            lines.push_back(line(10 * i, 10 * j, 10 * i, 10 * (j + 1)));
        }
    std::mt19937 random(1);
    for (int n = 0; n < 60; ++n) {
        std::shuffle(lines.begin(), lines.end(), random);
        std::string entities;
        for (const auto& text : lines)
            entities += text;
        const auto poly = loadEntities(entities);
        REQUIRE(poly.error.empty());
        CHECK(OutlineSize(poly).area == Approx(400));
    }

    // A point where many lines meet
    std::string star;
    for (int i = 0; i < 100; ++i)
        star += line(0, 0, std::cos(i * 0.0628), std::sin(i * 0.0628));
    CHECK_FALSE(loadEntities(star + kBox).paths.empty());
}

TEST_CASE("DxfLoader:arcs with absurd angles", "[dxf-loader][pr224]") {
    // This used to convert a NaN to an int.
    CHECK_FALSE(loadEntities(" 0 ARC 8 0 10 0 20 0 40 1e300 50 1e308 51 -1e308").error.empty());
}
