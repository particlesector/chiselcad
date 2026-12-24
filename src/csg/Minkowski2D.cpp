#include "Minkowski2D.h"

#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

namespace chisel::csg {

using manifold::CrossSection;
using manifold::Polygons;
using manifold::SimplePolygon;
using manifold::vec2;

namespace {

// A connected shape: one outer contour, first in the list, and its holes.
struct Part {
    CrossSection shape;
    Polygons contours;
    bool convex = false;
};

std::vector<Part> partsOf(const CrossSection& shape) {
    std::vector<Part> parts;
    for (const CrossSection& component : shape.Decompose()) {
        Part part{component, component.ToPolygons(), false};
        if (part.contours.empty())
            continue;
        const double area = component.Area();
        part.convex =
            part.contours.size() == 1 && component.Hull().Area() - area <= 1e-9 * area;
        parts.push_back(std::move(part));
    }
    return parts;
}

// The union of pieces[first, last). Merged in small groups, because neighbours
// overlap a lot: a single union of them all takes quadratic time.
CrossSection unite(const Polygons& pieces, std::size_t first, std::size_t last) {
    constexpr std::size_t kGroup = 32;
    if (last - first <= kGroup)
        return CrossSection(Polygons(pieces.begin() + static_cast<std::ptrdiff_t>(first),
                                     pieces.begin() + static_cast<std::ptrdiff_t>(last)),
                            CrossSection::FillRule::NonZero)
            .Simplify(); // removes the vertices left along straight edges
    const std::size_t middle = first + (last - first) / 2;
    return (unite(pieces, first, middle) + unite(pieces, middle, last)).Simplify();
}

// The area that a convex shape covers while it moves along a closed contour. For
// each edge, that's the hull of the shape at both ends.
void sweepConvex(const SimplePolygon& shape, const SimplePolygon& contour, Polygons& out) {
    for (std::size_t i = 0; i < contour.size(); ++i) {
        SimplePolygon ends;
        ends.reserve(2 * shape.size());
        for (const vec2 at : {contour[i], contour[(i + 1) % contour.size()]})
            for (const vec2 p : shape)
                ends.push_back(p + at);
        for (SimplePolygon& hull : CrossSection::Hull(ends).ToPolygons())
            out.push_back(std::move(hull));
    }
}

// The area that one closed contour covers while it moves along another: a
// parallelogram for each pair of edges.
void sweepContour(const SimplePolygon& a, const SimplePolygon& b, Polygons& out) {
    for (std::size_t i = 0; i < a.size(); ++i) {
        const vec2 a0 = a[i];
        const vec2 da = a[(i + 1) % a.size()] - a0;
        for (std::size_t j = 0; j < b.size(); ++j) {
            const vec2 b0 = b[j];
            const vec2 db = b[(j + 1) % b.size()] - b0;
            const vec2 p = a0 + b0;
            // Counterclockwise, for all of them to add up
            if (da.x * db.y - da.y * db.x >= 0.0)
                out.push_back({p, p + da, p + da + db, p + db});
            else
                out.push_back({p, p + db, p + da + db, p + da});
        }
    }
}

// Why this works with holes: a point p is in the sum if the mirrored b, placed at
// p, touches a. As b is connected, it then either crosses one of a's contours, so
// that p is in the area that b covers along that contour, or it's entirely inside
// a, along with any one point of b. So the sum is the union of the areas that b
// covers along a's contours, and a itself, moved by a point of b.
//
// The same goes for the area that b covers along a contour: it's what b's
// contours cover, and b itself, moved by a point of that contour.
CrossSection sumOfParts(const Part& a, const Part& b) {
    if (a.convex && b.convex) {
        SimplePolygon sums;
        sums.reserve(a.contours[0].size() * b.contours[0].size());
        for (const vec2 p : a.contours[0])
            for (const vec2 q : b.contours[0])
                sums.push_back(p + q);
        return CrossSection::Hull(sums);
    }
    if (a.convex)
        return sumOfParts(b, a);

    std::vector<CrossSection> areas{a.shape.Translate(b.contours[0][0])};
    Polygons swept;
    for (const SimplePolygon& contour : a.contours) {
        if (b.convex) {
            sweepConvex(b.contours[0], contour, swept);
            continue;
        }
        for (const SimplePolygon& other : b.contours)
            sweepContour(contour, other, swept);
        areas.push_back(b.shape.Translate(contour[0]));
    }
    areas.push_back(unite(swept, 0, swept.size()));
    return CrossSection::BatchBoolean(areas, manifold::OpType::Add).Simplify();
}

} // namespace

CrossSection minkowskiSum(const CrossSection& a, const CrossSection& b) {
    std::vector<CrossSection> sums;
    const std::vector<Part> partsOfB = partsOf(b);
    for (const Part& partOfA : partsOf(a))
        for (const Part& partOfB : partsOfB)
            sums.push_back(sumOfParts(partOfA, partOfB));
    return CrossSection::BatchBoolean(sums, manifold::OpType::Add);
}

} // namespace chisel::csg
