#include "CsgNode.h"

namespace chisel::csg {

Dimensions dimensionsOf(const CsgNode& node) {
    return std::visit(
        [](const auto& n) -> Dimensions {
            using T = std::decay_t<decltype(n)>;
            if constexpr (std::is_same_v<T, CsgLeaf>) {
                const bool flat = n.kind == CsgLeaf::Kind::Square2D ||
                                  n.kind == CsgLeaf::Kind::Circle2D ||
                                  n.kind == CsgLeaf::Kind::Polygon2D;
                return {flat, !flat};
            } else if constexpr (std::is_same_v<T, CsgExtrusion>) {
                return {false, true};
            } else if constexpr (std::is_same_v<T, CsgOffset> || std::is_same_v<T, CsgProjection>) {
                return {true, false};
            } else {
                Dimensions all;
                for (const auto& child : n.children) {
                    const Dimensions d = dimensionsOf(*child);
                    all.has2D = all.has2D || d.has2D;
                    all.has3D = all.has3D || d.has3D;
                    if (all.has2D && all.has3D)
                        break;
                }
                return all;
            }
        },
        node);
}

} // namespace chisel::csg
