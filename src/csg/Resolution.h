#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>

// ---------------------------------------------------------------------------
// Segment and slice counts from $fn, $fa and $fs. Kept apart from PrimitiveGen
// because CsgEvaluator, which must not depend on Manifold, needs them too.
// ---------------------------------------------------------------------------
namespace chisel::csg {

// OpenSCAD raises any $fa or $fs below this to it.
inline constexpr double kMinResolution = 0.01;

// Converts a segment or slice count to int. The upper bound is far beyond any
// useful resolution; it keeps e.g. a huge twist from exhausting memory.
inline int toResolutionCount(double v) {
    constexpr int kMaxCount = 100'000;
    if (std::isnan(v))
        return 0;
    return v < kMaxCount ? static_cast<int>(v) : kMaxCount;
}

// How many circular segments to use for a feature of radius r, from the $fn,
// $fa and $fs in effect for it. Matches OpenSCAD's formula.
// fn > 0 → use fn directly.
// Otherwise ($fn of 0 or less): ceil(max(min(360/fa, 2π·r/fs), 5))
inline int resolveSegments(double r, double fn, double fa, double fs) {
    // A non-finite $fn (e.g. `$fn = 1/0`) can't be meaningfully converted to
    // a segment count: casting an out-of-range double to int is undefined
    // behavior. Real OpenSCAD clamps to the minimum of 3 sides here —
    // confirmed against a live export: `cylinder($fn=1/0)` renders as a
    // 3-sided prism (5 facets total).
    if (!std::isfinite(fn))
        return 3;
    if (fn > 0.0)
        return std::max(3, toResolutionCount(fn)); // $fn = 6.7 gives 6 sides

    const double byAngle = 360.0 / std::max(fa, kMinResolution);
    const double bySize =
        r > 0.0 ? 2.0 * std::numbers::pi * r / std::max(fs, kMinResolution) : byAngle;
    return std::max(5, toResolutionCount(std::ceil(std::min(byAngle, bySize))));
}

// The most segments around a sphere. It has about n^2 triangles, so toResolutionCount()'s
// limit would be far too much: with this one it's a million, for which Manifold needs
// several hundred MiB.
inline constexpr int kMaxSphereSegments = 1000;

// About how many triangles the sides of a linear_extrude() or rotate_extrude() may have.
// Manifold needs almost 1 GiB for that many.
inline constexpr std::size_t kMaxExtrusionTriangles = 2'000'000;

// How often a profile with this many points can be repeated along an extrusion: each time,
// there are two triangles for each point.
inline int maxExtrusionSteps(std::size_t profilePoints) {
    const std::size_t steps =
        kMaxExtrusionTriangles / (2 * std::max<std::size_t>(profilePoints, 1));
    return static_cast<int>(std::max<std::size_t>(steps, 1));
}

// The number of slices for a linear_extrude() of the given height and twist
// (degrees) whose farthest point from the axis is r. This is OpenSCAD
// 2021.01's Calc::get_helix_slices().
inline int resolveTwistSlices(double r, double height, double twist, double fn, double fa,
                              double fs) {
    twist = std::fabs(twist);
    const int minSlices = std::max(1, toResolutionCount(std::ceil(twist / 120.0)));
    if (!std::isfinite(fn) || twist == 0.0)
        return minSlices;
    if (fn > 0.0)
        return std::max(minSlices, toResolutionCount(std::ceil(twist / 360.0 * fn)));

    // Length of the helix the farthest point travels.
    const double arc = std::hypot(twist * std::numbers::pi / 180.0 * r, height);
    const double byAngle = std::ceil(twist / std::max(fa, kMinResolution));
    const double bySize = std::ceil(arc / std::max(fs, kMinResolution));
    return std::max(minSlices, toResolutionCount(std::min(byAngle, bySize)));
}

// The number of slices for a linear_extrude() that scales x and y differently, so that its
// sides are curved. `length` is the longest way of any point from the bottom to the top.
// The same as in OpenSCAD 2021.01.
inline int resolveScaleSlices(double length, double fn, double fs) {
    const double slices = fn > 0.0 ? fn : std::ceil(length / std::max(fs, kMinResolution));
    return std::max(1, toResolutionCount(slices));
}

} // namespace chisel::csg
