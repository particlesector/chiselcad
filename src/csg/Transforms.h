#pragma once
#include "CsgNode.h"

#include <cstddef>
#include <glm/glm.hpp>
#include <utility>
#include <vector>

namespace chisel::csg {

// The transform that a node applies to its result
glm::dmat4& transformOf(CsgNode& node);

inline bool isIdentity(const glm::dmat4& m) {
    return m == glm::dmat4{1.0};
}

// Turns by this many degrees around an axis, exactly if it's a quarter turn around x, y or z.
// The axis must have a length of 1.
glm::dmat4 rotation(double degrees, const glm::dvec3& axis);

// Nodes that are turned the same way, seen from which their faces fit together exactly
struct RotationGroup {
    glm::dmat4 frame{1.0}; // from there to the nodes' parent
    // The index of each node, and its transform within the frame
    std::vector<std::pair<std::size_t, glm::dmat4>> members;
};
// Finds the groups among the nodes from `first` on. Those that aren't turned at all already fit
// together; they're only a group if `alsoAligned`.
std::vector<RotationGroup> groupByRotation(const std::vector<CsgNodePtr>& nodes,
                                           std::size_t first = 0, bool alsoAligned = false);

// Combines nodes with a boolean operation. If some of them are turned the same way, that
// rotation is applied to the result instead, so that their faces still fit together exactly:
//     difference() { rotate(33) cube(5); rotate(33) cylinder(5, 3, 3); }
// becomes
//     rotate(33) difference() { cube(5); cylinder(5, 3, 3); }
CsgNodePtr combineNodes(CsgBoolean::Op op, std::vector<CsgNodePtr> children,
                        const ColorAttr& color);

// All in one: nothing, the only child itself, or a boolean operation
CsgNodePtr groupNodes(std::vector<CsgNodePtr> children, const ColorAttr& color,
                      CsgBoolean::Op op = CsgBoolean::Op::Union);

} // namespace chisel::csg
