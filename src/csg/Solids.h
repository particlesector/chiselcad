#pragma once
#include <manifold/manifold.h>
#include <vector>

namespace chisel::csg {

// How far apart two coordinates in a box of this size may be that are meant to be the same
double toleranceFor(const manifold::Box& box);

// Boolean operations. Coordinates of the solids that are almost the same are made the same
// first. Otherwise, paper-thin layers would remain between faces that differ by a rounding error.
manifold::Manifold unite(std::vector<manifold::Manifold> solids);
manifold::Manifold subtract(manifold::Manifold from, manifold::Manifold solid);
manifold::Manifold intersect(manifold::Manifold a, manifold::Manifold b);

// Unites the solids that touch each other, directly or through others. One solid for each such
// group is left. Uniting them all would be exact as well, but the result can span the whole model
// then, with nearly everything else in its bounding box, which makes the next union very slow.
std::vector<manifold::Manifold> uniteTouching(const std::vector<manifold::Manifold>& solids);

// The convex hull of solids. Manifold's can come out dented, especially if some points are
// almost, but not quite, the same. So only the first of them is used, and the result is checked.
manifold::Manifold hullOf(const std::vector<manifold::Manifold>& solids);

} // namespace chisel::csg
