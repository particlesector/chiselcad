#include "Transforms.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <manifold/common.h>
#include <map>
#include <optional>
#include <utility>

namespace chisel::csg {

glm::dmat4& transformOf(CsgNode& node) {
    return std::visit([](auto& n) -> glm::dmat4& { return n.transform; }, node);
}

glm::dmat4 rotation(double degrees, const glm::dvec3& axis) {
    const double c = manifold::cosd(degrees), s = manifold::sind(degrees);
    glm::dmat4 m{1.0};
    for (int col = 0; col < 3; ++col)
        for (int row = 0; row < 3; ++row)
            m[col][row] = col == row ? axis[col] * axis[col] + (1.0 - axis[col] * axis[col]) * c
                                     : (1.0 - c) * axis[col] * axis[row];
    m[0][1] += s * axis.z;
    m[1][0] -= s * axis.z;
    m[2][0] += s * axis.y;
    m[0][2] -= s * axis.y;
    m[1][2] += s * axis.x;
    m[2][1] -= s * axis.x;
    return m;
}

// Whether what is parallel to an axis stays parallel to one. Solids that are only moved,
// scaled, mirrored or turned by quarter turns relative to each other often have faces in
// the same plane.
static bool isAligned(const glm::dmat4& m) {
    for (int col = 0; col < 3; ++col)
        if ((m[col][0] != 0.0) + (m[col][1] != 0.0) + (m[col][2] != 0.0) > 1)
            return false;
    return true;
}

// The directions of the axes after a transform, in any order and either way round. It's the
// same for two transforms if one is an aligned one followed by the other.
using Directions = std::array<std::array<std::int64_t, 3>, 3>;

static std::optional<Directions> directionsOf(const glm::dmat4& m) {
    Directions out{};
    for (int col = 0; col < 3; ++col) {
        glm::dvec3 axis(m[col]);
        const double length = glm::length(axis);
        if (!(length > 1e-100) || !std::isfinite(length))
            return std::nullopt;
        axis /= length;
        const int first = std::fabs(axis.x) > 1e-6 ? 0 : std::fabs(axis.y) > 1e-6 ? 1 : 2;
        if (axis[first] < 0.0)
            axis = -axis;
        auto& rounded = out[static_cast<std::size_t>(col)];
        for (int row = 0; row < 3; ++row)
            rounded[static_cast<std::size_t>(row)] =
                static_cast<std::int64_t>(std::llround(axis[row] * 1e8));
    }
    std::sort(out.begin(), out.end());
    return out;
}

// The rotation and the position of a transform, without its scale
static glm::dmat4 frameOf(const glm::dmat4& m) {
    glm::dmat4 frame = m;
    for (int col = 0; col < 3; ++col)
        frame[col] /= glm::length(glm::dvec3(m[col]));
    return frame;
}

// A transform as seen from a frame, if it's aligned with it. Rounding errors are removed, so
// that the numbers are those of the script again.
static std::optional<glm::dmat4> alignedWith(const glm::dmat4& inverseFrame, const glm::dmat4& m) {
    glm::dmat4 out = inverseFrame * m;
    const auto rounded = [](double v) {
        return std::round(v * 1e10) / 1e10;
    };
    for (int col = 0; col < 3; ++col) {
        const double length = glm::length(glm::dvec3(out[col]));
        for (int row = 0; row < 3; ++row) {
            double& v = out[col][row];
            if (std::fabs(v) < 1e-12 * length)
                v = 0.0;
            else if (const double r = rounded(v); std::fabs(r - v) < 1e-12 * length)
                v = r;
        }
    }
    for (int row = 0; row < 3; ++row)
        if (const double r = rounded(out[3][row]); std::isfinite(r))
            out[3][row] = r;
    if (!isAligned(out))
        return std::nullopt;
    return out;
}

// One that sees all others as they are if nothing is turned
static bool canInvert(const glm::dmat4& frame) {
    const double det = std::fabs(glm::determinant(frame));
    return det > 1e-6 && std::isfinite(det);
}

std::vector<RotationGroup> groupByRotation(const std::vector<CsgNodePtr>& nodes, std::size_t first,
                                           bool alsoAligned) {
    std::map<Directions, std::vector<std::size_t>> byDirections;
    for (std::size_t i = first; i < nodes.size(); ++i) {
        const glm::dmat4& m = transformOf(*nodes[i]);
        if (!alsoAligned && isAligned(m))
            continue;
        if (const auto directions = directionsOf(m))
            byDirections[*directions].push_back(i);
    }
    std::vector<RotationGroup> groups;
    for (const auto& [directions, members] : byDirections) {
        RotationGroup group;
        group.frame = frameOf(transformOf(*nodes[members[0]]));
        if (members.size() < 2 || !canInvert(group.frame))
            continue;
        const glm::dmat4 inverse = glm::inverse(group.frame);
        for (const std::size_t i : members)
            if (const auto m = alignedWith(inverse, transformOf(*nodes[i])))
                group.members.emplace_back(i, *m);
        if (group.members.size() > 1)
            groups.push_back(std::move(group));
    }
    return groups;
}

// How many levels of moved combinations there are in a node's children
static int countLevels(const std::vector<CsgNodePtr>& children) {
    int levels = 0;
    for (const auto& child : children)
        if (const auto* b = std::get_if<CsgBoolean>(child.get()))
            levels = std::max(levels, b->levels + (isIdentity(b->transform) ? 0 : 1));
    return levels;
}

// Replaces each group by a single node.
static void joinGroups(std::vector<CsgNodePtr>& nodes, const std::vector<RotationGroup>& groups,
                       CsgBoolean::Op op, const ColorAttr& color) {
    for (const RotationGroup& group : groups) {
        CsgBoolean joined;
        joined.op = op;
        joined.color = color;
        joined.transform = group.frame;
        for (const auto& [i, transform] : group.members) {
            transformOf(*nodes[i]) = transform;
            joined.children.push_back(std::exchange(nodes[i], nullptr));
        }
        joined.levels = countLevels(joined.children);
        nodes[group.members[0].first] = makeBoolean(std::move(joined));
    }
    nodes.erase(std::remove(nodes.begin(), nodes.end(), nullptr), nodes.end());
}

CsgNodePtr combineNodes(CsgBoolean::Op op, std::vector<CsgNodePtr> children,
                        const ColorAttr& color) {
    CsgBoolean b;
    b.op = op;
    b.color = color;
    if (op == CsgBoolean::Op::Union || op == CsgBoolean::Op::Intersection) {
        const bool isSingle = children.size() == 1;
        joinGroups(children, groupByRotation(children), op, color);
        if (children.size() == 1 && !isSingle)
            return children[0];
    } else if (op == CsgBoolean::Op::Difference && children.size() > 1) {
        const glm::dmat4 base = transformOf(*children[0]);
        const bool isTurned = !isAligned(base);
        joinGroups(children, groupByRotation(children, 1, isTurned), CsgBoolean::Op::Union, color);
        const glm::dmat4 frame = frameOf(base);
        const auto directions = directionsOf(base);
        if (isTurned && directions && canInvert(frame)) {
            const glm::dmat4 inverse = glm::inverse(frame);
            // At most one of them is turned like the base now.
            const bool isShared =
                std::any_of(children.begin() + 1, children.end(), [&](const CsgNodePtr& child) {
                    return directionsOf(transformOf(*child)) == directions;
                });
            if (isShared) {
                b.transform = frame;
                for (const auto& child : children) {
                    glm::dmat4& m = transformOf(*child);
                    m = alignedWith(inverse, m).value_or(inverse * m);
                }
            }
        }
    }
    b.children = std::move(children);
    b.levels = countLevels(b.children);
    return makeBoolean(std::move(b));
}

CsgNodePtr groupNodes(std::vector<CsgNodePtr> children, const ColorAttr& color, CsgBoolean::Op op) {
    if (children.empty())
        return nullptr;
    if (children.size() == 1)
        return children[0];
    return combineNodes(op, std::move(children), color);
}

} // namespace chisel::csg
