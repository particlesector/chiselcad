#include "util/PolygonMesh.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <numeric>

using namespace chisel::util;
using Catch::Approx;

namespace {

// The sum of the triangles' areas, and the length of the sum of their normals.
// They're equal if no triangle is turned over.
std::pair<double, double> areas(const std::vector<glm::vec3>& points,
                                const std::vector<uint32_t>& triangles) {
    double sum = 0.0;
    glm::dvec3 normal(0.0);
    for (std::size_t i = 0; i + 2 < triangles.size(); i += 3) {
        const glm::dvec3 a(points[triangles[i]]);
        const glm::dvec3 n = glm::cross(glm::dvec3(points[triangles[i + 1]]) - a,
                                        glm::dvec3(points[triangles[i + 2]]) - a);
        sum += glm::length(n) / 2;
        normal += n / 2.0;
    }
    return {sum, glm::length(normal)};
}

} // namespace

TEST_CASE("triangulateFace: a concave face is covered once, from any first corner",
          "[polygon-mesh][issue172]") {
    // An L in planes of several directions, listed both ways round
    const std::vector<glm::vec2> outline{{30, 0}, {30, 10}, {10, 10}, {10, 30}, {0, 30}, {0, 0}};
    for (const bool reversed : {false, true})
        for (uint32_t first = 0; first < 6; ++first)
            for (int plane = 0; plane < 4; ++plane) {
                CAPTURE(reversed, first, plane);
                std::vector<glm::vec3> points;
                for (const auto& p : outline)
                    points.push_back(plane == 0   ? glm::vec3(p, 5)
                                     : plane == 1 ? glm::vec3(5, p)
                                     : plane == 2 ? glm::vec3(p.y, 5, p.x)
                                                  : glm::vec3(p, p.x + p.y));
                std::vector<uint32_t> face(6);
                for (uint32_t i = 0; i < 6; ++i)
                    face[i] = (first + (reversed ? 6 - i : i)) % 6;
                std::vector<uint32_t> triangles;
                triangulateFace(points, face, triangles);
                REQUIRE(triangles.size() == 12);
                const auto [sum, net] = areas(points, triangles);
                CHECK(sum == Approx(plane == 3 ? 500 * std::sqrt(3.0) : 500.0));
                CHECK(net == Approx(sum));
                // The winding is kept: the first corner's edges are used as given.
                const glm::vec3 n = glm::cross(points[1] - points[0], points[5] - points[0]);
                const glm::vec3 t = glm::cross(points[triangles[1]] - points[triangles[0]],
                                               points[triangles[2]] - points[triangles[0]]);
                CHECK((glm::dot(n, t) > 0) != reversed);
            }
}

TEST_CASE("triangulateFace: convex and degenerate faces are split into a fan",
          "[polygon-mesh][issue172]") {
    const std::vector<glm::vec3> points{{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {2, 0, 0}};
    std::vector<uint32_t> triangles;
    triangulateFace(points, {0, 1, 2, 3}, triangles);
    CHECK(triangles == std::vector<uint32_t>{0, 1, 2, 0, 2, 3});
    triangles.clear();
    triangulateFace(points, {0, 1, 4, 1}, triangles); // no area
    CHECK(triangles == std::vector<uint32_t>{0, 1, 4, 0, 4, 1});
    triangles.clear();
    triangulateFace(points, {0, 1}, triangles);
    CHECK(triangles.empty());
}

TEST_CASE("orientOutwards: only turns closed meshes that are inside out",
          "[polygon-mesh][issue171]") {
    // Far from the origin, where an open mesh would seem to have a volume
    const std::vector<glm::vec3> points{{100, 0, 0}, {101, 0, 0}, {100, 1, 0}, {100, 0, 1}};
    const std::vector<uint32_t> outwards{0, 2, 1, 0, 1, 3, 1, 2, 3, 0, 3, 2};
    std::vector<uint32_t> triangles = outwards;
    CHECK_FALSE(orientOutwards(points, triangles));
    CHECK(triangles == outwards);

    for (std::size_t i = 0; i < triangles.size(); i += 3)
        std::swap(triangles[i + 1], triangles[i + 2]);
    CHECK(orientOutwards(points, triangles));
    CHECK(triangles == outwards);

    std::vector<uint32_t> open{0, 1, 2, 0, 3, 1, 1, 3, 2};
    CHECK_FALSE(orientOutwards(points, open));
    std::vector<uint32_t> invalid{0, 1, 99};
    CHECK_FALSE(orientOutwards(points, invalid));
}
