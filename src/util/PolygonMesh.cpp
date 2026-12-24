#include "PolygonMesh.h"

#include <algorithm>
#include <cmath>
#include <manifold/polygon.h>
#include <utility>

namespace chisel::util {

void triangulateFace(const std::vector<glm::vec3>& positions, const std::vector<uint32_t>& face,
                     std::vector<uint32_t>& out) {
    const std::size_t n = face.size();
    if (n < 3)
        return;

    // Relative to the first corner, to lose less precision far from the origin.
    const glm::dvec3 origin(positions[face[0]]);
    std::vector<glm::dvec3> corners;
    corners.reserve(n);
    for (uint32_t i : face)
        corners.push_back(glm::dvec3(positions[i]) - origin);

    // The normals of the triangles in a fan from the first corner, each as long as
    // twice the area. Their sum is the normal of the face.
    std::vector<glm::dvec3> fan;
    fan.reserve(n - 2);
    glm::dvec3 normal(0.0);
    for (std::size_t i = 1; i + 1 < n; ++i) {
        fan.push_back(glm::cross(corners[i], corners[i + 1]));
        normal += fan.back();
    }
    const double length = glm::length(normal);

    // If none of them is turned over, the fan covers the face exactly: that's so for
    // every convex face, and for a concave one that's visible from its first corner.
    // Without a normal (no area, or a coordinate that isn't finite) there's no plane
    // to do any better in.
    constexpr double kTolerance = 1e-9;
    const bool useFan = !std::isfinite(length) || length == 0.0 ||
                        std::all_of(fan.begin(), fan.end(), [&](const glm::dvec3& triangle) {
                            return glm::dot(triangle, normal) >= -kTolerance * length * length;
                        });

    if (!useFan) {
        // Seen from the side its normal points to, the face is counter-clockwise, as
        // Triangulate() needs it.
        const glm::dvec3 w = normal / length;
        const glm::dvec3 helper =
            std::abs(w.x) < 0.5 ? glm::dvec3(1.0, 0.0, 0.0) : glm::dvec3(0.0, 1.0, 0.0);
        const glm::dvec3 u = glm::normalize(glm::cross(helper, w));
        const glm::dvec3 v = glm::cross(w, u);
        manifold::SimplePolygon outline;
        outline.reserve(n);
        for (const glm::dvec3& corner : corners)
            outline.push_back({glm::dot(corner, u), glm::dot(corner, v)});

        const auto triangles = manifold::Triangulate({outline});
        // Fewer would leave a hole between this face and its neighbours.
        if (triangles.size() == n - 2) {
            for (const auto& triangle : triangles)
                for (int k = 0; k < 3; ++k)
                    out.push_back(face[static_cast<std::size_t>(triangle[k])]);
            return;
        }
    }

    for (std::size_t i = 1; i + 1 < n; ++i) {
        out.push_back(face[0]);
        out.push_back(face[i]);
        out.push_back(face[i + 1]);
    }
}

bool orientOutwards(const std::vector<glm::vec3>& positions, std::vector<uint32_t>& triangles) {
    if (std::any_of(triangles.begin(), triangles.end(),
                    [&](uint32_t i) { return i >= positions.size(); }))
        return false;
    if (triangles.empty())
        return false;
    const glm::dvec3 origin(positions[triangles[0]]);
    double volume = 0.0; // times 6
    double area = 0.0;   // times 2, like the vector
    glm::dvec3 areaVector(0.0);
    for (std::size_t i = 0; i + 2 < triangles.size(); i += 3) {
        const glm::dvec3 a = glm::dvec3(positions[triangles[i]]) - origin;
        const glm::dvec3 b = glm::dvec3(positions[triangles[i + 1]]) - origin;
        const glm::dvec3 c = glm::dvec3(positions[triangles[i + 2]]) - origin;
        const glm::dvec3 normal = glm::cross(b - a, c - a);
        volume += glm::dot(a, glm::cross(b, c));
        area += glm::length(normal);
        areaVector += normal;
    }
    // The normals of a closed surface add up to 0. Unlike a search for open edges,
    // this also works if triangles don't share their vertices, as in an STL file.
    constexpr double kTolerance = 1e-4;
    if (!(volume < 0.0) || !(glm::length(areaVector) <= kTolerance * area))
        return false;
    for (std::size_t i = 0; i + 2 < triangles.size(); i += 3)
        std::swap(triangles[i + 1], triangles[i + 2]);
    return true;
}

} // namespace chisel::util
