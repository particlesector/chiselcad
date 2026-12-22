#pragma once
#include "CsgNode.h"
#include <manifold/manifold.h>
#include <manifold/cross_section.h>

namespace chisel::csg {

// ---------------------------------------------------------------------------
// PrimitiveGen — tessellates a CsgLeaf into a Manifold mesh.
//
// All parameters are read from the leaf's params map, under the names
// CsgEvaluator::evalPrimitive stores: "x"/"y"/"z" for cube size,
// "r"/"r1"/"r2"/"h" for cylinder, "r" for sphere.  Per-node $fn/$fs/$fa overrides
// are also respected via the params map.
// ---------------------------------------------------------------------------
struct PrimitiveGen {
    // Global resolution settings (from ParseResult / CsgScene)
    double globalFn = 0.0;
    double globalFs = 2.0;
    double globalFa = 12.0;

    // When false (default), use a UV sphere matching OpenSCAD's tessellation.
    // When true, delegate to Manifold's built-in sphere (more uniform but
    // different tessellation and facet counts).
    bool useManifoldSphere = false;

    // Generate the untransformed Manifold for a 3-D leaf.
    // The caller (MeshEvaluator) applies leaf.transform afterwards.
    manifold::Manifold generate(const CsgLeaf& leaf) const;

    // Generate a 2-D CrossSection for a 2-D leaf (Square2D / Circle2D / Polygon2D).
    // Returns an empty CrossSection for 3-D leaf kinds.
    manifold::CrossSection generateCrossSection(const CsgLeaf& leaf) const;

    // Compute how many circular segments to use for a feature of radius r,
    // from the $fn / $fa / $fs in effect for it, the way OpenSCAD does. An
    // $fn of 0 or less means "use $fa and $fs".
    static int resolveSegments(double r, double fn, double fa, double fs);

    // The same for the number of slices in a linear_extrude() of the given
    // height and twist (degrees) whose farthest point from the axis is r.
    static int resolveTwistSlices(double r, double height, double twist, double fn, double fa,
                                  double fs);

  private:
    static double getParam(const std::unordered_map<std::string, double>& p,
                           const std::string& key,
                           double def = 0.0);
};

} // namespace chisel::csg
