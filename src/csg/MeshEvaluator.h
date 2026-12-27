#pragma once
#include "CsgNode.h"
#include "MeshCache.h"
#include "PrimitiveGen.h"
#include "lang/Diagnostic.h"
#include <manifold/manifold.h>
#include <manifold/cross_section.h>
#include <vector>

namespace chisel::csg {

// ---------------------------------------------------------------------------
// MeshEvaluator — converts a CsgScene into Manifold meshes by evaluating
// the CSG tree bottom-up using the Manifold boolean engine.
//
// Each root node is evaluated independently and returned as a separate
// Manifold so that objects inside other objects remain visible (matching
// OpenSCAD preview semantics). The caller concatenates vertex buffers.
// Results for individual subtrees are cached in the caller-owned MeshCache
// (see MeshBuilder, which keeps one alive across rebuilds) to avoid
// recomputing unchanged geometry across reloads.
// ---------------------------------------------------------------------------
class MeshEvaluator {
public:
    explicit MeshEvaluator(MeshCache& cache);

    // Use Manifold's built-in sphere instead of the OpenSCAD-compatible UV sphere.
    bool useManifoldSphere = false;

    // Evaluate the full scene; returns one Manifold per root node.
    std::vector<manifold::Manifold> evaluate(const CsgScene& scene);

    // The solids whose union is the model, without the background: the root nodes', after
    // evaluate(). Those that are turned the same way are united already.
    const std::vector<manifold::Manifold>& model() const { return m_model; }

    // Diagnostics raised during mesh evaluation itself (as opposed to CSG
    // evaluation, which reports through CsgScene::evalDiags) — e.g. a
    // rotate_extrude() profile crossing the rotation axis, or a nested
    // extrusion that isn't supported. Populated by evaluate(); the caller
    // (MeshBuilder) forwards these into BuildResult::diags.
    const std::vector<chisel::lang::Diagnostic>& diagnostics() const { return m_diags; }

private:
    manifold::Manifold    evalNode(const CsgNode& node, const PrimitiveGen& gen);
    // A thin plate in the shape of a 2D node, to have something to show for it.
    manifold::Manifold makePlate(const CsgNode& node, const PrimitiveGen& gen);
    manifold::Manifold    evalLeaf(const CsgLeaf& leaf, const PrimitiveGen& gen);
    manifold::Manifold    evalBoolean(const CsgBoolean& b, const PrimitiveGen& gen);
    // Adds solids to `parts` whose union is the node's. Uniting them all at once is much
    // faster than one after the other, and what's done to one part leaves the others alone.
    // `transform` is applied to them after the node's own.
    void addParts(const CsgNode& node, const glm::dmat4& transform, const PrimitiveGen& gen,
                  std::vector<manifold::Manifold>& parts);
    // For a union or a difference
    void addCombination(const CsgBoolean& b, const glm::dmat4& transform, const PrimitiveGen& gen,
                        std::vector<manifold::Manifold>& parts);
    // Here, it replaces the node's own.
    void addDifference(const CsgBoolean& b, const glm::dmat4& transform, const PrimitiveGen& gen,
                       std::vector<manifold::Manifold>& parts);
    // The same for 2D shapes
    void addShapes(const CsgNode& node, const glm::dmat4& transform, const PrimitiveGen& gen,
                   std::vector<manifold::CrossSection>& shapes);
    // The union of the children, which can be 2D shapes or solids
    manifold::CrossSection uniteShapes(const std::vector<CsgNodePtr>& children,
                                       const PrimitiveGen& gen);
    manifold::Manifold uniteSolids(const std::vector<CsgNodePtr>& children,
                                   const PrimitiveGen& gen);
    manifold::Manifold    evalExtrusion(const CsgExtrusion& e, const PrimitiveGen& gen);
    // The number of segments or slices (`what`) for an extrusion of a profile with this
    // many points: `count`, or fewer, with a warning, if that would take too much memory.
    int limitSteps(int count, std::size_t profilePoints, const char* what);
    // Whether an outline has too many points to be extruded, which is reported then.
    bool isTooLarge(const manifold::CrossSection& cs, const std::string& context);
    manifold::Manifold    evalResize(const CsgResize& r, const PrimitiveGen& gen);
    manifold::CrossSection getChildCrossSection(const CsgNode& node, const glm::dmat4& transform,
                                                const PrimitiveGen& gen);

    // Manifold's boolean/transform/extrude/construction operations don't
    // throw on invalid input (e.g. a non-manifold imported mesh) — they
    // silently propagate an empty/degenerate result. This is the only way
    // the caller learns something went wrong instead of getting unexplained
    // missing/broken geometry: if `m` isn't a valid manifold, records a
    // Diagnostic naming what produced it. `m` is returned unchanged either
    // way (a non-NoError status doesn't necessarily mean totally unusable
    // geometry, so this doesn't discard it — it just makes the failure visible).
    manifold::Manifold checkStatus(manifold::Manifold m, const std::string& context);

    // Meshes are shown and exported in single precision. A solid that doesn't fit is replaced
    // by an empty one, with an error.
    manifold::Manifold checkRange(manifold::Manifold m);

    MeshCache& m_cache;
    std::vector<chisel::lang::Diagnostic> m_diags;
    std::vector<manifold::Manifold> m_model;
    std::size_t m_roundOffsets = 0; // how many offset(r = ...) there were so far
};

} // namespace chisel::csg
