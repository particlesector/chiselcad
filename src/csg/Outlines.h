#pragma once
#include <functional>
#include <manifold/cross_section.h>
#include <optional>
#include <vector>

// Operations on 2D shapes. Clipper, which Manifold uses for them, rounds all coordinates to 8
// decimals, so that a shape wouldn't line up with solids any more. So it gets them scaled up.
// There are also faster ways to deal with outlines that have thousands of points.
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

// How much to scale shapes by for Clipper if this is their largest coordinate: a power of 2, so
// that it's exact. The rounding is about 1e-13 of the size then.
double clipperScale(double largest);
double largestCoordinate(const manifold::CrossSection& shape);

// Runs `operation` on `shape`, turned by 90 degrees if that's faster. The direction must not
// matter to the operation. The shape is scaled up for it, and all lengths in it have to be
// multiplied by the second argument. `reach` is how far the result can extend beyond the shape.
manifold::CrossSection withFastSweep(
    const manifold::CrossSection& shape, double reach,
    const std::function<manifold::CrossSection(const manifold::CrossSection&, double)>& operation);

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
