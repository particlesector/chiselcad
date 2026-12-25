#pragma once
#include "lang/Diagnostic.h"
#include <glm/glm.hpp>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

namespace chisel::csg {

// ---------------------------------------------------------------------------
// Forward declarations needed for the recursive variant
// ---------------------------------------------------------------------------
struct CsgBoolean;
struct CsgExtrusion;
struct CsgOffset;
struct CsgProjection;
struct CsgResize;

// ---------------------------------------------------------------------------
// ColorAttr — the color() attribute in effect at a given point in the tree,
// accumulated top-down exactly like the transform matrix (nested color()
// overrides its ancestor's for its own subtree). `has` is false when no
// color() has been applied — the renderer falls back to its default tint.
// ---------------------------------------------------------------------------
struct ColorAttr {
    bool has = false;
    glm::vec4 value{1.0f, 1.0f, 1.0f, 1.0f};
};

// Forced tints applied by the CSG modifier characters `#`/`%` (see
// CsgEvaluator's handling of Modifier in AST.h). No alpha-blending pipeline
// exists yet (see docs/roadmap.md v4), so both render fully opaque rather
// than translucent like OpenSCAD's preview.
inline constexpr glm::vec4 kHighlightColor{1.0f, 0.45f, 0.0f, 1.0f};   // '#' — orange
inline constexpr glm::vec4 kBackgroundColor{0.6f, 0.6f, 0.65f, 1.0f};  // '%' — neutral gray

// ---------------------------------------------------------------------------
// CsgLeaf — a primitive with its fully-accumulated world transform.
// The transform encodes every translate/rotate/scale/mirror applied above
// this node in the AST; the MeshEvaluator applies it after tessellation.
// ---------------------------------------------------------------------------
struct CsgLeaf {
    enum class Kind { Cube, Sphere, Cylinder, Square2D, Circle2D, Polygon2D, Mesh, Polyhedron };

    Kind kind = Kind::Cube;
    // Named params carried forward from the parser ("r", "h", "r1", "r2",
    // "$fn", "$fs", "$fa", "x"/"y"/"z" for cube size, "sx"/"sy" for square,
    // etc.)
    std::unordered_map<std::string, double> params;
    bool center = false;
    glm::mat4 transform{1.0f}; // accumulated model-to-world matrix
    ColorAttr color;           // accumulated color() tint, if any

    // Polygon2D only — resolved contour points and optional path indices
    std::vector<glm::vec2>           polyPoints;
    std::vector<std::vector<int>>    polyPaths;
    // How the contours combine: even-odd for polygon(), where any contour
    // inside another is a hole, but nonzero winding for text(). Fonts draw one
    // glyph from several overlapping contours (the "H" of Roboto is three
    // bars), and mark holes by their opposite direction.
    bool nonZeroFill = false;

    // Mesh/Polyhedron only (import()/surface()/polyhedron()) — raw
    // triangle-mesh geometry in local (file) space; PrimitiveGen hands this
    // straight to Manifold's MeshGL constructor, which does its own
    // manifold-ness/merge validation. Vertex-sharing is producer-specific,
    // not a fixed contract of this field: import() (StlLoader) duplicates a
    // position per triangle vertex, since STL itself has no shared-vertex
    // indexing, while surface() (SurfaceLoader) emits a genuinely
    // shared/welded indexed mesh (each grid point is one position
    // referenced by every triangle that touches it), and polyhedron() fans
    // each (assumed planar/convex) face into triangles sharing the
    // caller-supplied point indices. All are valid triangle soups either
    // way. Resolved eagerly by CsgEvaluator (not deferred to PrimitiveGen)
    // so that a missing file, a parse failure, or a malformed points/faces
    // argument can surface as a Diagnostic instead of silently producing
    // empty geometry.
    std::vector<glm::vec3> meshPositions;
    std::vector<uint32_t>  meshIndices;
};

// ---------------------------------------------------------------------------
// CsgNode — the CSG IR variant
// ---------------------------------------------------------------------------
using CsgNode    = std::variant<CsgLeaf, CsgBoolean, CsgExtrusion, CsgOffset, CsgProjection, CsgResize>;
using CsgNodePtr = std::shared_ptr<CsgNode>;

struct CsgBoolean {
    enum class Op { Union, Difference, Intersection, Hull, Minkowski };

    Op op = Op::Union;
    std::vector<CsgNodePtr> children;
    // Hull and Minkowski are not equivariant under per-child translation:
    // MinkowskiSum(T(A),T(B)) = 2T + sum(shapes), not T + sum.
    // So their children are evaluated in local space and this matrix is
    // applied once to the final result. Identity for Union/Difference/Intersection.
    glm::mat4 transform{1.0f};
    ColorAttr color; // accumulated color() tint in effect at this node
};

// ---------------------------------------------------------------------------
// CsgExtrusion — linear_extrude / rotate_extrude in the CSG IR.
// Children are 2-D CsgLeafs (Square2D / Circle2D / Polygon2D) or CsgBooleans
// of 2-D leaves; MeshEvaluator converts them to CrossSections.
// ---------------------------------------------------------------------------
struct CsgExtrusion {
    enum class Kind { Linear, Rotate };

    Kind kind = Kind::Linear;
    // Resolved numeric params: "height", "twist", "scale_x", "scale_y",
    // "angle", "$fn", "center", "_pos0"
    std::unordered_map<std::string, double> params;
    std::vector<CsgNodePtr> children;
    glm::mat4 transform{1.0f}; // outer 3-D transform applied to the final solid
    ColorAttr color;           // accumulated color() tint in effect at this node
};

// ---------------------------------------------------------------------------
// CsgOffset — offset(r=...) / offset(delta=..., chamfer=...) in the CSG IR.
// Children are 2-D CsgLeaf/CsgBoolean/CsgOffset nodes; MeshEvaluator builds
// their CrossSection, offsets it, then applies `transform`. Offsetting is
// not equivariant under arbitrary per-child transforms (like Hull/
// Minkowski), so children are evaluated in local space and the accumulated
// transform is applied once to the offset result.
// ---------------------------------------------------------------------------
struct CsgOffset {
    // Resolved numeric params: "r" (rounded offset radius, mutually
    // exclusive with delta) or "delta" (straight-edge offset distance),
    // "chamfer" (0/1, only meaningful with delta), "$fn" (segment override
    // for the rounded case).
    std::unordered_map<std::string, double> params;
    std::vector<CsgNodePtr> children;
    glm::mat4 transform{1.0f};
    ColorAttr color;
};

// ---------------------------------------------------------------------------
// CsgProjection — projection(cut=...) in the CSG IR. Children are 3-D
// geometry, evaluated in local space exactly as authored (each child's own
// translate/rotate/scale, if any, already baked in via CsgEvaluator) so
// that a z=0 cut sees them at the position/height they'd actually occupy
// inside the projection() block. `transform` is the accumulated transform
// from *outside* projection() (e.g. a translate() wrapping the whole call)
// and is applied once to the projected 2-D result, same treatment as
// CsgOffset/CsgExtrusion.
// ---------------------------------------------------------------------------
struct CsgProjection {
    bool cut = false; // true: slice at z=0; false (default): full silhouette
    std::vector<CsgNodePtr> children;
    glm::mat4 transform{1.0f};
    ColorAttr color;
};

// ---------------------------------------------------------------------------
// CsgResize — resize(newsize=[x,y,z], auto=...) in the CSG IR. Unlike
// scale() (folded into a leaf's transform at AST-evaluation time), resize's
// scale factor depends on the tessellated bounding box of its children,
// which only exists once MeshEvaluator has built an actual Manifold — see
// MeshEvaluator::evalResize(). Children are unioned and evaluated in local
// space first (matching Hull/Minkowski/Offset/Projection's treatment), with
// the outer transform applied once to the final resized result.
// ---------------------------------------------------------------------------
struct CsgResize {
    // Target size per axis; 0 means "leave this axis at its current extent"
    // unless the matching auto flag below is set.
    double newX = 0.0, newY = 0.0, newZ = 0.0;
    bool autoX = false, autoY = false, autoZ = false;
    std::vector<CsgNodePtr> children;
    glm::mat4 transform{1.0f};
    ColorAttr color;
};

// ---------------------------------------------------------------------------
// Factory helpers
// ---------------------------------------------------------------------------
inline CsgNodePtr makeLeaf(CsgLeaf leaf) {
    return std::make_shared<CsgNode>(std::move(leaf));
}
inline CsgNodePtr makeBoolean(CsgBoolean b) {
    return std::make_shared<CsgNode>(std::move(b));
}
inline CsgNodePtr makeExtrusion(CsgExtrusion e) {
    return std::make_shared<CsgNode>(std::move(e));
}
inline CsgNodePtr makeOffset(CsgOffset o) {
    return std::make_shared<CsgNode>(std::move(o));
}
inline CsgNodePtr makeProjection(CsgProjection p) {
    return std::make_shared<CsgNode>(std::move(p));
}
inline CsgNodePtr makeResize(CsgResize r) {
    return std::make_shared<CsgNode>(std::move(r));
}

// The ColorAttr in effect at the top of this node's subtree (whichever
// color() most closely wraps it), regardless of concrete node kind.
inline const ColorAttr& nodeColor(const CsgNode& node) {
    return std::visit([](const auto& n) -> const ColorAttr& { return n.color; }, node);
}

// Whether this subtree makes flat shapes, solids, or both, which can't be combined:
// a 2D shape among solids is left out, and the other way round.
struct Dimensions {
    bool has2D = false;
    bool has3D = false;
    bool only2D() const { return has2D && !has3D; }
};
Dimensions dimensionsOf(const CsgNode& node);

// ---------------------------------------------------------------------------
// CsgScene — output of CsgEvaluator
// ---------------------------------------------------------------------------
struct CsgScene {
    // Their 2D shapes have no meshes. To show a root that is entirely 2D (see
    // dimensionsOf()), move it to backgroundRoots.
    std::vector<CsgNodePtr>     roots;
    // `%`-tagged nodes (CSG modifier, see docs/roadmap.md v3 Phase 2):
    // evaluated but excluded from their parent's boolean/group, rendered
    // independently as their own reference-only roots instead. Kept apart
    // from `roots` so MeshBuilder can exclude them from volume/surface-area
    // stats and STL export, matching OpenSCAD's "not part of the model"
    // semantics for background objects.
    // 2D ones are shown as thin plates.
    std::vector<CsgNodePtr>     backgroundRoots;
    double globalFn = 0.0;
    double globalFs = 2.0;
    double globalFa = 12.0;
    std::vector<std::string>    echoMessages; // echo() output (one entry per call)
    std::vector<lang::Diagnostic> evalDiags; // assert() failures, other runtime errors and warnings
    // The files that import(), surface() and text() read or tried to read
    std::set<std::filesystem::path> files;
};

} // namespace chisel::csg
