#pragma once
#include <algorithm>

namespace chisel::render {

// The distances of the near and far clipping planes from the eye.
struct DepthRange {
    float zNear;
    float zFar;
};

// A range that holds the whole scene, a sphere of radius `sceneRadius` whose centre
// is `sceneDistance` away from the eye, and the point `targetDistance` away that the
// camera turns around.
inline DepthRange depthRange(float targetDistance, float sceneDistance, float sceneRadius) {
    const float zFar = 1.1f * std::max(sceneDistance + sceneRadius, targetDistance);
    // As far away as possible, for precision, but well before the target when zoomed in.
    return {std::min(zFar / 10000.0f, targetDistance / 10.0f), zFar};
}

} // namespace chisel::render
