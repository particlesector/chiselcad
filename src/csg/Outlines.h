#pragma once
#include <functional>
#include <manifold/cross_section.h>
#include <optional>
#include <vector>

// Faster ways to deal with outlines that have thousands of points. Smaller ones go to
// Manifold as they are.
namespace chisel::csg {

// From how many points on an outline counts as large.
inline constexpr std::size_t kLargeOutline = 5000;

// About as many points as an outline can have to be extruded: this needs some 2 GiB.
inline constexpr std::size_t kMaxOutlinePoints = 1'000'000;

// The CrossSection of these contours.
manifold::CrossSection makeCrossSection(const manifold::Polygons& contours,
                                        manifold::CrossSection::FillRule fillRule);

// The union or intersection of all these shapes, or the first one without the others.
manifold::CrossSection combine(const std::vector<manifold::CrossSection>& shapes,
                               manifold::OpType operation);

// Runs `operation` on `shape`, turned by 90 degrees if that's faster. The direction must not
// matter to the operation.
manifold::CrossSection withFastSweep(
    const manifold::CrossSection& shape,
    const std::function<manifold::CrossSection(const manifold::CrossSection&)>& operation);

// offset(r = ...): grows the shape by r, or shrinks it if r is negative, with corners that are
// arcs of a circle with this many segments. The number of them in one corner is rounded to the
// nearest one, as in OpenSCAD. Manifold rounds it up.
manifold::CrossSection offsetRound(const manifold::CrossSection& shape, double r, int segments);

// Divides the area inside of the outlines into triangles, of points that are numbered
// through all of the outlines. Like manifold::Triangulate(), but in O(n log n).
std::vector<manifold::ivec3> triangulate(const manifold::Polygons& outlines);

// The part of triangulate() for large outlines. Nothing if it can't deal with these ones,
// e.g. because one crosses itself.
std::optional<std::vector<manifold::ivec3>> triangulateMonotone(const manifold::Polygons& outlines);

} // namespace chisel::csg
