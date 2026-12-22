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
    // respecting $fn / $fs / $fa in the same way OpenSCAD does. fnOverride/
    // faOverride/fsOverride are this leaf's own $fn=/$fa=/$fs= arguments (0.0
    // meaning "not given here"), each falling back independently to the
    // corresponding global value when absent.
    int resolveSegments(double r, double fnOverride, double faOverride = 0.0,
                        double fsOverride = 0.0) const;

private:
    static double getParam(const std::unordered_map<std::string, double>& p,
                           const std::string& key,
                           double def = 0.0);
};

} // namespace chisel::csg
