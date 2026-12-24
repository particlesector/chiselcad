#pragma once
#include <manifold/cross_section.h>

namespace chisel::csg {

// The Minkowski sum of two 2D shapes: every sum of a point of `a` and a point of
// `b`. Either may have holes or several parts. Empty if either one is.
manifold::CrossSection minkowskiSum(const manifold::CrossSection& a,
                                    const manifold::CrossSection& b);

} // namespace chisel::csg
