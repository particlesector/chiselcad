#include "import/SvgLoader.h"
#include "OutlineSize.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>

using namespace chisel::io;
using Catch::Approx;

#ifndef CHISELCAD_TEST_FIXTURE_DIR
#error "CHISELCAD_TEST_FIXTURE_DIR must be defined by the build (see CMakeLists.txt)"
#endif

static std::filesystem::path fixture(const std::string& relPath) {
    return std::filesystem::path(CHISELCAD_TEST_FIXTURE_DIR) / relPath;
}

// The shapes in an <svg> without a size, or with the given attributes. y points up in the
// result, so without a size everything below the top edge has a negative y.
static RawPolygon2D loadShapes(const std::string& shapes, const std::string& attributes = "",
                               const SvgOptions& options = {}) {
    const TempFile file("<?xml version=\"1.0\"?>\n<svg xmlns=\"http://www.w3.org/2000/svg\" "
                        "xmlns:xlink=\"http://www.w3.org/1999/xlink\" " +
                            attributes + ">" + shapes + "</svg>",
                        ".svg");
    return loadSvgPaths(file.path, options);
}

TEST_CASE("SvgLoader:rect becomes a 4-point closed contour", "[svg-loader][tier-e]") {
    auto poly = loadSvgPaths(fixture("import/rect.svg"));
    REQUIRE(poly.error.empty());
    REQUIRE(poly.paths.size() == 1);
    REQUIRE(poly.paths[0].size() == 4);
    // As in OpenSCAD: the page is 10 units of 1/72 inch high, but a unit of the drawing is
    // a millimetre without a viewBox.
    const double height = 10 * 25.4 / 72;
    CHECK(OutlineSize(poly).isBox(1, height - 6, 4, height - 2));
}

TEST_CASE("SvgLoader:circle is tessellated into a closed polygon", "[svg-loader][tier-e]") {
    auto poly = loadSvgPaths(fixture("import/circle.svg"));
    REQUIRE(poly.error.empty());
    REQUIRE(poly.paths.size() == 1);
    for (int idx : poly.paths[0]) {
        const auto& p = poly.points[static_cast<std::size_t>(idx)];
        double dist = std::hypot(p.x - 5.0, p.y + 5.0);
        REQUIRE(dist == Approx(2.0).margin(0.01));
    }
}

TEST_CASE("SvgLoader:polygon points= is a closed contour", "[svg-loader][tier-e]") {
    auto poly = loadSvgPaths(fixture("import/polygon.svg"));
    REQUIRE(poly.error.empty());
    REQUIRE(poly.paths.size() == 1);
    REQUIRE(poly.paths[0].size() == 4);
    CHECK(OutlineSize(poly).isBox(0, -4, 4, 0));
}

TEST_CASE("SvgLoader:path with M/L/Z becomes a closed contour", "[svg-loader][tier-e]") {
    auto poly = loadSvgPaths(fixture("import/path.svg"));
    REQUIRE(poly.error.empty());
    REQUIRE(poly.paths.size() == 1);
    CHECK(poly.paths[0].size() == 4);
    CHECK(OutlineSize(poly).isBox(0, -4, 4, 0));
}

TEST_CASE("SvgLoader:cubic Bezier curves are flattened into the contour", "[svg-loader][tier-e]") {
    auto poly = loadSvgPaths(fixture("import/curve.svg"));
    REQUIRE(poly.error.empty());
    REQUIRE(poly.paths.size() == 1);
    // A flattened curve segment contributes many points, not just the
    // Bezier's 2 endpoints — the path has 4 explicit anchor commands
    // (C, L, L, Z) but should produce well more than 4 points.
    REQUIRE(poly.paths[0].size() > 8);
}

TEST_CASE("SvgLoader:lines are as wide as their stroke", "[svg-loader][issue179]") {
    auto poly = loadShapes(R"(<line x1="0" y1="5" x2="10" y2="5" stroke-width="2"/>)");
    REQUIRE(poly.error.empty());
    CHECK(OutlineSize(poly).isBox(0, -6, 10, -4));
    poly = loadShapes(R"(<g style="stroke-width:2;stroke-linecap:square">)"
                      R"(<path fill="none" d="M0 5H10"/></g>)");
    CHECK(OutlineSize(poly).isBox(-1, -6, 11, -4));
    CHECK(loadSvgPaths(fixture("import/open_only.svg")).error.empty());
}

TEST_CASE("SvgLoader:an open path with a fill is closed", "[svg-loader][issue179]") {
    // Same shape as path.svg's M0,0 L4,0 L4,4 L0,4 Z but without the closing Z.
    auto poly = loadSvgPaths(fixture("import/open_path.svg"));
    REQUIRE(poly.error.empty());
    CHECK(OutlineSize(poly).isBox(0, -4, 4, 0));
    CHECK(OutlineSize(poly).area == Approx(16));
}

TEST_CASE("SvgLoader:missing file reports an error, not a crash", "[svg-loader][tier-e]") {
    auto poly = loadSvgPaths(fixture("import/does_not_exist.svg"));
    REQUIRE_FALSE(poly.error.empty());
}

TEST_CASE("SvgLoader:a number after Z ends the path", "[svg-loader][issue174]") {
    // This used to repeat the Z forever.
    auto poly = loadSvgPaths(fixture("import/number_after_z.svg"));
    REQUIRE(poly.error.empty());
    CHECK(poly.paths.size() == 1);
}

TEST_CASE("SvgLoader:transforms are applied", "[svg-loader][issue179]") {
    const std::string rect = "<rect width=\"4\" height=\"2\"";
    const auto size = [&](const std::string& transform) {
        const auto poly = loadShapes(rect + " transform=\"" + transform + "\"/>");
        REQUIRE(poly.error.empty());
        return OutlineSize(poly);
    };
    CHECK(size("translate(10,20)").isBox(10, -22, 14, -20));
    CHECK(size("translate(10)").isBox(10, -2, 14, 0));
    CHECK(size("scale(2 3)").isBox(0, -6, 8, 0));
    CHECK(size("rotate(90)").isBox(-2, -4, 0, 0));
    CHECK(size("rotate(180 2 1)").isBox(0, -2, 4, 0));
    CHECK(size("matrix(1 0 0 1 5 6)").isBox(5, -8, 9, -6));
    CHECK(size("skewX(45)").isBox(0, -2, 6, 0));
    CHECK(size("translate(10,0) scale(2)").isBox(10, -4, 18, 0)); // the last one first
    // Together with the group's
    const auto nested = loadShapes(R"-(<g transform="translate(5 5)">)-" + rect +
                                   R"-( transform="scale(2)"/></g>)-");
    CHECK(OutlineSize(nested).isBox(5, -9, 13, -5));
}

TEST_CASE("SvgLoader:the size of the page sets the scale", "[svg-loader][issue179]") {
    const std::string rect = R"(<rect x="10" y="20" width="50" height="30"/>)";
    const auto isBox = [&](const std::string& attributes, double x0, double y0, double x1,
                           double y1, const SvgOptions& options = {}) {
        const auto poly = loadShapes(rect, attributes, options);
        INFO(attributes << " " << poly.error);
        return poly.error.empty() && OutlineSize(poly).isBox(x0, y0, x1, y1);
    };
    CHECK(isBox(R"(width="100mm" height="100mm" viewBox="0 0 100 100")", 10, 50, 60, 80));
    CHECK(isBox(R"(width="10cm" height="10cm" viewBox="0 0 200 200")", 5, 75, 30, 90));
    CHECK(isBox(R"(width="1in" height="1in" viewBox="0 0 100 100")", 2.54, 12.7, 15.24, 20.32));
    // Without a unit, the page is `dpi` units per inch.
    CHECK(isBox(R"(width="100" height="100" viewBox="0 0 100 100")", 3.52778, 17.6389, 21.1667,
                28.2222));
    SvgOptions options;
    options.dpi = 25.4;
    CHECK(isBox(R"(width="100" height="100" viewBox="0 0 100 100")", 10, 50, 60, 80, options));
    options.center = true;
    CHECK(
        isBox(R"(width="100mm" height="100mm" viewBox="0 0 100 100")", -25, -15, 25, 15, options));
}

TEST_CASE("SvgLoader:curves are smooth and follow $fn", "[svg-loader][issue179]") {
    constexpr double pi = 3.14159265358979;
    const auto area = [](const std::string& shapes, const SvgOptions& options = {}) {
        const auto poly = loadShapes(shapes, "", options);
        REQUIRE(poly.error.empty());
        return OutlineSize(poly).area;
    };
    const double disc = pi * 100;
    CHECK(area(R"(<circle cx="10" cy="10" r="10"/>)") == Approx(disc).epsilon(0.005));
    CHECK(area(R"(<ellipse cx="10" cy="10" rx="10" ry="5"/>)") == Approx(disc / 2).epsilon(0.005));
    CHECK(area(R"(<path d="M0 10a10 10 0 1 0 20 0a10 10 0 1 0-20 0z"/>)") ==
          Approx(disc).epsilon(0.005));
    // Flags needn't be separated from the numbers after them.
    CHECK(area(R"(<path d="M0 10a10 10 0 1020 0a10 10 0 10-20 0z"/>)") ==
          Approx(disc).epsilon(0.005));
    CHECK(area(R"(<rect width="20" height="20" rx="5"/>)") ==
          Approx(400 - (4 - pi) * 25).epsilon(0.005));
    CHECK(area(R"(<path d="M0 0Q5 10 10 0z"/>)") == Approx(100.0 / 3).epsilon(0.005));
    // S mirrors the control point before it: two equal bumps, one down and one up
    const auto wave = loadShapes(R"(<path d="M0 0C0 4 10 4 10 0S20-4 20 0V9H0z"/>)");
    CHECK(OutlineSize(wave).area == Approx(180).epsilon(0.005));
    CHECK(OutlineSize(wave).maxY == Approx(3).epsilon(0.01));

    SvgOptions options;
    options.resolution.fn = 6;
    CHECK(area(R"(<circle cx="10" cy="10" r="10"/>)", options) == Approx(259.808));
}

TEST_CASE("SvgLoader:overlaps and holes", "[svg-loader][issue179]") {
    const auto area = [](const std::string& shapes) {
        const auto poly = loadShapes(shapes);
        REQUIRE(poly.error.empty());
        return OutlineSize(poly).area;
    };
    // Shapes are added together.
    CHECK(area(R"(<rect width="4" height="4"/><rect x="2" width="4" height="4"/>)") == Approx(24));
    const std::string ring = R"(d="M0 0H10V10H0zM2 2H8V8H2z")";
    CHECK(area("<path " + ring + "/>") == Approx(64));
    CHECK(area("<path fill-rule=\"nonzero\" " + ring + "/>") == Approx(100));
}

TEST_CASE("SvgLoader:styles, use and hidden elements", "[svg-loader][issue179]") {
    const auto size = [](const std::string& shapes) {
        const auto poly = loadShapes(shapes);
        INFO(shapes);
        REQUIRE(poly.error.empty());
        CHECK(poly.warnings.empty());
        return OutlineSize(poly);
    };
    CHECK(size(R"(<style>.w{stroke-width:4;fill:none}</style><path class="w" d="M0 5H10"/>)")
              .isBox(0, -7, 10, -3));
    CHECK(size(R"(<defs><rect id="r" width="2" height="2"/></defs>)"
               R"(<use href="#r" x="3"/><use xlink:href="#r" x="8" y="1"/>)")
              .isBox(3, -3, 10, 0));
    CHECK(size(R"(<rect width="2" height="2"/><rect display="none" width="9" height="9"/>)")
              .isBox(0, -2, 2, 0));
    // One that contains itself
    CHECK_FALSE(
        loadShapes(R"(<g id="a"><rect width="2" height="2"/><use href="#a"/></g>)").error.empty());
}

TEST_CASE("SvgLoader:what isn't supported is reported", "[svg-loader][issue179]") {
    auto poly = loadShapes(R"(<rect width="2" height="2"/><text x="1" y="1">a &gt; b</text>)");
    CHECK(poly.error.empty());
    REQUIRE(poly.warnings.size() == 1);
    CHECK(poly.warnings[0].find("text") != std::string::npos);

    CHECK_FALSE(loadShapes("").error.empty());
    const TempFile other("<html><body/></html>", ".svg");
    CHECK_FALSE(loadSvgPaths(other.path).error.empty());
}

TEST_CASE("SvgLoader:unusual but valid XML", "[svg-loader][issue179]") {
    const TempFile file(R"(<?xml version="1.0"?>
<!DOCTYPE svg PUBLIC "-//W3C//DTD SVG 1.1//EN" "x.dtd" [<!ENTITY a "b">]>
<!-- a > b --><svg:svg xmlns:svg="http://www.w3.org/2000/svg">
<svg:style><![CDATA[ g > rect { fill: none } ]]></svg:style>
<svg:rect id="a>b" width='4' height="2"/></svg:svg>)",
                        ".svg");
    const auto poly = loadSvgPaths(file.path);
    CHECK(poly.error.empty());
    CHECK(OutlineSize(poly).isBox(0, -2, 4, 0));
}

TEST_CASE("SvgLoader:classes, and radii in percent", "[svg-loader][pr224]") {
    const std::string style = "<style>.a{stroke-width:4;fill:none} .a,.b{stroke-width:6}</style>";
    for (const std::string classes : {"x&#9;a", "x\ta", "x\na\n", " a x"}) {
        INFO(classes);
        const auto poly = loadShapes(style + "<path class=\"" + classes + "\" d=\"M0 5H10\"/>");
        CHECK(OutlineSize(poly).isBox(0, -8, 10, -2)); // the later rule wins
    }
    const auto circle = loadShapes(R"(<circle cx="100" cy="50" r="10%"/>)",
                                   R"(width="200mm" height="100mm" viewBox="0 0 200 100")");
    CHECK(OutlineSize(circle).maxX == Approx(100 + 15.8114));
}

TEST_CASE("SvgLoader:large files don't need much more memory", "[svg-loader][pr224]") {
    // Many selectors that share many declarations: a copy for each would be 1.6 GB.
    std::string selectors, declarations, curves = "M0 0";
    for (int i = 0; i < 10'000; ++i) {
        selectors += (i ? ",.c" : ".c") + std::to_string(i);
        declarations += "color:#123456;x:y;";
    }
    const auto poly = loadShapes("<style>" + selectors + "{" + declarations +
                                 "fill:none;stroke-width:2}</style>"
                                 "<path class=\"c9999\" d=\"M0 5H10\"/>");
    CHECK(OutlineSize(poly).isBox(0, -6, 10, -4));

    // Stops at the limit, not after the whole path
    for (int i = 0; i < 40'000; ++i)
        curves += "c1 1 2 2 3 3";
    SvgOptions options;
    options.resolution.fn = 1000;
    CHECK(loadShapes("<path d=\"" + curves + "\"/>", "", options).error ==
          "SVG file has too many points");
}

TEST_CASE("SvgLoader:arcs with absurd angles", "[svg-loader][pr224]") {
    // This used to convert a NaN to an int.
    const auto poly = loadShapes(R"(<path d="M0 0A5 5 1e308 0 1 10 10L0 10Z"/>)");
    REQUIRE(poly.error.empty());
    // A triangle and half a circle: turning a circle doesn't change it.
    CHECK(OutlineSize(poly).area == Approx(50 + 25 * 3.14159).epsilon(0.005));
}
