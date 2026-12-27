#include "csg/Outlines.h"

#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <iterator>
#include <manifold/polygon.h>
#include <numbers>
#include <random>
#include <vector>

using namespace chisel::csg;
using Catch::Approx;
using manifold::CrossSection;
using manifold::OpType;
using manifold::Polygons;
using manifold::SimplePolygon;
using manifold::vec2;

namespace {

SimplePolygon circle(double x, double y, double r, int points) {
    SimplePolygon result;
    for (int i = 0; i < points; ++i) {
        const double angle = 2.0 * std::numbers::pi * i / points;
        result.push_back({x + r * std::cos(angle), y + r * std::sin(angle)});
    }
    return result;
}

// A long row of teeth
SimplePolygon zigzag(int points) {
    SimplePolygon result{{0.0, -5.0}, {static_cast<double>(points), -5.0}};
    for (int i = points; i >= 0; --i)
        result.push_back({static_cast<double>(i), static_cast<double>(i % 2)});
    return result;
}

double areaOf(const Polygons& outlines) {
    double area = 0.0;
    for (const auto& outline : outlines)
        for (std::size_t i = 0; i < outline.size(); ++i)
            area += manifold::la::cross(outline[i], outline[(i + 1) % outline.size()]) / 2.0;
    return area;
}

// Checks that the triangles cover exactly the inside of the outlines.
void checkTriangles(const Polygons& outlines, const std::vector<manifold::ivec3>& triangles) {
    std::vector<vec2> points;
    std::vector<std::array<int, 2>> open;
    for (const auto& outline : outlines) {
        const int first = static_cast<int>(points.size()), n = static_cast<int>(outline.size());
        for (int i = 0; i < n; ++i)
            open.push_back({first + i, first + (i + 1) % n});
        points.insert(points.end(), outline.begin(), outline.end());
    }
    // Without the edges between two triangles, only the outlines are left.
    std::vector<std::array<int, 2>> edges, backwards, left;
    double area = 0.0, smallest = 0.0;
    for (const auto& t : triangles) {
        const vec2 a = points[static_cast<std::size_t>(t[0])];
        const vec2 b = points[static_cast<std::size_t>(t[1])];
        const vec2 c = points[static_cast<std::size_t>(t[2])];
        const double size = manifold::la::cross(b - a, c - a) / 2.0;
        area += size;
        smallest = std::min(smallest, size);
        for (int i = 0; i < 3; ++i) {
            edges.push_back({t[i], t[(i + 1) % 3]});
            backwards.push_back({t[(i + 1) % 3], t[i]});
        }
    }
    std::sort(edges.begin(), edges.end());
    std::sort(backwards.begin(), backwards.end());
    std::sort(open.begin(), open.end());
    std::set_difference(edges.begin(), edges.end(), backwards.begin(), backwards.end(),
                        std::back_inserter(left));
    CHECK(left == open);
    CHECK(smallest > -1e-9);
    CHECK(area == Approx(areaOf(outlines)));
}

} // namespace

TEST_CASE("Outlines: triangulateMonotone() covers the inside", "[outlines][issue228]") {
    std::vector<Polygons> all{
        {{{0, 0}, {1, 0}, {0, 1}}},
        {{{0, 0}, {4, 0}, {4, 4}, {0, 4}}, {{1, 1}, {1, 2}, {2, 2}, {2, 1}}}, // with a hole
        {{{0, 0}, {1, 0}, {1, 1}, {0, 1}}, {{1, 1}, {2, 1}, {2, 2}, {1, 2}}}, // touching
        {{{0, 0}, {1, 0}, {2, 0}, {2, 1}, {1, 1}, {0, 1}}},                   // in a line
        {circle(0, 0, 10, 1000)},
        {zigzag(1000)},
    };
    std::mt19937 random(1);
    std::uniform_real_distribution<> from0to1(0.0, 1.0);
    for (int i = 0; i < 50; ++i) {
        // Circles on top of each other, of which every other layer is cut out
        Polygons circles;
        for (int k = 0; k < 30; ++k)
            circles.push_back(
                circle(from0to1(random) * 10, from0to1(random) * 10, from0to1(random) * 3, 20));
        all.push_back(CrossSection(circles, CrossSection::FillRule::EvenOdd).ToPolygons());
        SimplePolygon star = circle(0, 0, 1, 100);
        for (vec2& p : star)
            p *= 1.0 + 10.0 * from0to1(random);
        all.push_back({star});
    }
    for (const auto& outlines : all) {
        const auto triangles = triangulateMonotone(outlines);
        REQUIRE(triangles);
        checkTriangles(outlines, *triangles);
    }
}

TEST_CASE("Outlines: triangulateMonotone() rejects invalid outlines", "[outlines][issue228]") {
    CHECK_FALSE(triangulateMonotone({{{0, 0}, {1, 1}, {1, 0}, {0, 1}}}));
    // Clockwise, so that the inside is outside
    CHECK_FALSE(triangulateMonotone({{{0, 0}, {0, 1}, {1, 1}, {1, 0}}}));
    CHECK_FALSE(triangulateMonotone({{{0, 0}, {NAN, 1}, {1, 1}, {1, 0}}}));
    CHECK(triangulateMonotone({})->empty());
}

TEST_CASE("Outlines: large ones are the same if turned", "[outlines][issue228]") {
    // It takes many seconds the other way round.
    const SimplePolygon row = zigzag(50'000);
    const double area = areaOf({row});
    const CrossSection shape = makeCrossSection({row}, CrossSection::FillRule::EvenOdd);
    CHECK(shape.Area() == Approx(area));
    CHECK(shape.Bounds().Size().x == Approx(50'000));
    CHECK(shape.Bounds().Size().y == Approx(6));
    checkTriangles(shape.ToPolygons(), triangulate(shape.ToPolygons()));

    // A clockwise contour is a hole for this fill rule.
    SimplePolygon clockwise(row.rbegin(), row.rend());
    CHECK(makeCrossSection({clockwise}, CrossSection::FillRule::Positive).IsEmpty());
    CHECK(makeCrossSection({row}, CrossSection::FillRule::Positive).Area() == Approx(area));

    CHECK(combine({shape, shape.Translate({0.0, 100.0})}, OpType::Add).Area() == Approx(2 * area));
    CHECK(combine({shape, shape}, OpType::Add).Area() == Approx(area));
    CHECK(combine({}, OpType::Add).IsEmpty());
    // The teeth, without what is below them
    const CrossSection below = CrossSection::Square({50'000.0, 5.0}).Translate({0.0, -5.0});
    CHECK(combine({shape, below}, OpType::Subtract).Area() == Approx(25'000));
    CHECK(combine({shape, below}, OpType::Intersect).Area() == Approx(250'000));
    const auto moved = withFastSweep(shape, 0.0, [](const CrossSection& s, double) { return s; });
    CHECK(moved.Area() == Approx(area));
    CHECK(moved.Bounds().Size().x == Approx(50'000));

    // The arcs of an offset() have the same points either way.
    const auto offset = [](const CrossSection& s, double scale) {
        return s.Offset(scale, CrossSection::JoinType::Round, 2.0, 7);
    };
    const CrossSection small({zigzag(5'500)}, CrossSection::FillRule::EvenOdd);
    CHECK(withFastSweep(small, 1.0, offset).Area() ==
          Approx(offset(small, 1.0).Area()).epsilon(1e-9));
}
