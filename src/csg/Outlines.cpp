#include "Outlines.h"

#include "Alignment.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <manifold/polygon.h>
#include <numbers>
#include <set>
#include <utility>

namespace chisel::csg {

using manifold::CrossSection;
using manifold::vec2;

// ---------------------------------------------------------------------------
// The sweep direction
//
// Clipper goes through a shape from one y to the next, with a sorted list of the edges
// there. New edges are searched for their place one by one, so it's slow if there are many
// edges at the same y, such as in a long row of teeth. Then it's better to turn the shape first.
// ---------------------------------------------------------------------------
namespace {

struct EdgeCount {
    std::size_t points = 0;
    double dx = 0.0, dy = 0.0; // the lengths of all edges in each direction
    vec2 min{INFINITY, INFINITY}, max{-INFINITY, -INFINITY};

    void add(const manifold::Polygons& polys) {
        for (const auto& poly : polys) {
            points += poly.size();
            for (std::size_t i = 0; i < poly.size(); ++i) {
                const vec2 p = poly[i], q = poly[i + 1 < poly.size() ? i + 1 : 0];
                dx += std::fabs(q.x - p.x);
                dy += std::fabs(q.y - p.y);
                min = {std::min(min.x, p.x), std::min(min.y, p.y)};
                max = {std::max(max.x, p.x), std::max(max.y, p.y)};
            }
        }
    }

    // Whether there are fewer edges at the same x than at the same y, on average
    bool shouldTurn() const {
        return points >= kLargeOutline && dx * (max.y - min.y) < dy * (max.x - min.x);
    }
};

// A quarter turn, and back. Mirroring would also swap x and y, but then offset() would
// place the points of its arcs differently.
CrossSection turn(const CrossSection& shape) {
    return shape.Transform({{0.0, 1.0}, {-1.0, 0.0}, {0.0, 0.0}});
}
CrossSection turnBack(const CrossSection& shape) {
    return shape.Transform({{0.0, -1.0}, {1.0, 0.0}, {0.0, 0.0}});
}

} // namespace

double clipperScale(double largest) {
    constexpr double kLargest = 1e5; // 1e13 for Clipper, which has integers of 64 bits
    if (!(largest > 1e-200) || !std::isfinite(largest))
        return 1.0;
    // Larger ones aren't scaled down. Those that are too large for Clipper are an error.
    return std::max(std::exp2(std::floor(std::log2(kLargest / largest))), 1.0);
}

double largestCoordinate(const CrossSection& shape) {
    return shape.IsEmpty() ? 0.0 : shape.Bounds().Scale();
}

CrossSection makeCrossSection(const manifold::Polygons& contours, CrossSection::FillRule fillRule) {
    EdgeCount edges;
    edges.add(contours);
    if (edges.points == 0)
        return {};
    const double scale = clipperScale(std::max({std::fabs(edges.min.x), std::fabs(edges.min.y),
                                                std::fabs(edges.max.x), std::fabs(edges.max.y)}));
    const bool isTurned = edges.shouldTurn();
    manifold::Polygons scaled = contours;
    for (auto& contour : scaled)
        for (vec2& p : contour)
            p = isTurned ? vec2(-p.y, p.x) * scale : p * scale;
    const CrossSection result = CrossSection(scaled, fillRule).Scale(vec2(1.0 / scale));
    return isTurned ? turnBack(result) : result;
}

// Makes coordinates that only differ by a rounding error the same. See Solids.cpp.
static void align(std::vector<CrossSection>& shapes, double largest) {
    std::vector<manifold::Polygons> outlines;
    std::vector<Alignment::Coordinate> x, y;
    for (const auto& shape : shapes) {
        outlines.push_back(shape.ToPolygons());
        for (const auto& outline : outlines.back())
            for (const vec2& p : outline) {
                x.push_back({p.x, outlines.size()});
                y.push_back({p.y, outlines.size()});
            }
    }
    const Alignment alignedX(std::move(x), largest), alignedY(std::move(y), largest);
    if (!alignedX.isNeeded() && !alignedY.isNeeded())
        return;
    for (std::size_t i = 0; i < shapes.size(); ++i) {
        bool changes = false;
        for (auto& outline : outlines[i])
            for (vec2& p : outline) {
                const vec2 moved(alignedX(p.x), alignedY(p.y));
                changes = changes || moved.x != p.x || moved.y != p.y;
                p = moved;
            }
        if (changes)
            shapes[i] = makeCrossSection(outlines[i], CrossSection::FillRule::Positive);
    }
}

CrossSection combine(const std::vector<CrossSection>& shapes, manifold::OpType operation) {
    if (shapes.empty())
        return {};
    double largest = 0.0;
    std::size_t points = 0;
    for (const auto& shape : shapes) {
        largest = std::max(largest, largestCoordinate(shape));
        points += shape.NumVert();
    }
    std::vector<CrossSection> all = shapes;
    if (all.size() > 1)
        align(all, largest);
    EdgeCount edges;
    if (points >= kLargeOutline)
        for (const auto& shape : all)
            edges.add(shape.ToPolygons());
    const bool isTurned = edges.shouldTurn();
    const double scale = clipperScale(largest);
    for (auto& shape : all)
        shape = (isTurned ? turn(shape) : shape).Scale(vec2(scale));
    // Also a single one, so that it's cleaned up
    const CrossSection result =
        (all.size() == 1 ? CrossSection{} + all[0] : CrossSection::BatchBoolean(all, operation))
            .Scale(vec2(1.0 / scale));
    return isTurned ? turnBack(result) : result;
}

CrossSection
withFastSweep(const CrossSection& shape, double reach,
              const std::function<CrossSection(const CrossSection&, double)>& operation) {
    EdgeCount edges;
    if (shape.NumVert() >= kLargeOutline)
        edges.add(shape.ToPolygons());
    const bool isTurned = edges.shouldTurn();
    const double scale = clipperScale(largestCoordinate(shape) + reach);
    const CrossSection result =
        operation((isTurned ? turn(shape) : shape).Scale(vec2(scale)), scale)
            .Scale(vec2(1.0 / scale));
    return isTurned ? turnBack(result) : result;
}

// Every edge is moved, and the gaps between them are filled with arcs at the corners. Where the
// moved edges cross instead, the outline runs through the corner itself. The loops that it makes
// there turn the other way round, so they're outside, as is all that shrinks to nothing.
CrossSection offsetRound(const CrossSection& shape, double r, int segments) {
    // In OpenSCAD, no arc is so coarse that it misses the circle by more than r / 4.
    const double perCircle = std::max<double>(segments, std::numbers::pi / std::acos(0.75));
    std::vector<vec2> turns; // by any number of segments
    for (int i = 0; i < perCircle; ++i) {
        const double angle = std::copysign(360.0 * i / perCircle, r);
        turns.emplace_back(manifold::cosd(angle), manifold::sind(angle));
    }

    manifold::Polygons outlines;
    for (manifold::SimplePolygon corners : shape.ToPolygons()) {
        const auto isSame = [](const vec2& p, const vec2& q) {
            return p.x == q.x && p.y == q.y;
        };
        corners.erase(std::unique(corners.begin(), corners.end(), isSame), corners.end());
        while (corners.size() > 1 && isSame(corners.front(), corners.back()))
            corners.pop_back();
        const std::size_t count = corners.size();
        if (count < 3)
            continue;
        std::vector<vec2> normals; // of the edge from each corner to the next
        for (std::size_t i = 0; i < count; ++i) {
            const vec2 edge = corners[(i + 1) % count] - corners[i];
            normals.push_back(vec2(edge.y, -edge.x) / std::hypot(edge.x, edge.y));
        }

        manifold::SimplePolygon& outline = outlines.emplace_back();
        for (std::size_t i = 0; i < count; ++i) {
            const vec2 corner = corners[i];
            const vec2 before = normals[(i + count - 1) % count], after = normals[i];
            const double sine = manifold::la::cross(before, after);
            const double cosine = manifold::la::dot(before, after);
            outline.push_back(corner + before * r);
            if (sine * r < 0.0 && cosine > -0.999) {
                outline.push_back(corner);
            } else {
                const double angle = std::fabs(std::atan2(sine, cosine));
                // A half is rounded down, and is still one after rounding errors.
                const double steps = angle / (2.0 * std::numbers::pi) * perCircle;
                const auto last =
                    static_cast<std::size_t>(std::max(std::ceil(steps - 0.5 - 1e-9), 1.0));
                for (std::size_t step = 1; step < last; ++step) {
                    const vec2 turn = turns[step];
                    outline.push_back(corner + vec2(before.x * turn.x - before.y * turn.y,
                                                    before.x * turn.y + before.y * turn.x) *
                                                   r);
                }
            }
            outline.push_back(corner + after * r);
        }
    }
    return outlines.empty() ? CrossSection()
                            : makeCrossSection(outlines, CrossSection::FillRule::Positive);
}

// ---------------------------------------------------------------------------
// Triangulation
//
// The usual way, as in "Computational Geometry" by de Berg et al.: a sweep from top to
// bottom adds diagonals that divide the shape into monotone pieces, which any horizontal
// line crosses only once. Those are easy to divide into triangles.
// ---------------------------------------------------------------------------
namespace {

class MonotoneTriangulator {
  public:
    explicit MonotoneTriangulator(const manifold::Polygons& outlines) {
        std::size_t total = 0;
        for (const auto& outline : outlines)
            total += outline.size();
        m_points.reserve(total);
        for (const auto& outline : outlines) {
            const int first = count(), size = static_cast<int>(outline.size());
            for (int i = 0; i < size; ++i) {
                m_points.push_back(outline[static_cast<std::size_t>(i)]);
                m_next.push_back(first + (i + 1) % size);
                m_previous.push_back(first + (i + size - 1) % size);
            }
        }
    }

    std::optional<std::vector<manifold::ivec3>> run() {
        if (!addDiagonals())
            return std::nullopt;
        addTriangles();
        if (!isValid())
            return std::nullopt;
        return std::move(m_triangles);
    }

  private:
    std::vector<vec2> m_points;
    std::vector<int> m_next, m_previous;
    std::vector<std::array<int, 2>> m_diagonals;
    std::vector<manifold::ivec3> m_triangles;

    int count() const { return static_cast<int>(m_points.size()); }
    const vec2& point(int i) const { return m_points[static_cast<std::size_t>(i)]; }
    int next(int i) const { return m_next[static_cast<std::size_t>(i)]; }
    int previous(int i) const { return m_previous[static_cast<std::size_t>(i)]; }

    // More than 0 if c is on the left when going from a to b. It's twice the area.
    double side(int a, int b, int c) const {
        const vec2 ab = point(b) - point(a), ac = point(c) - point(a);
        return ab.x * ac.y - ab.y * ac.x;
    }

    // Whether the sweep comes to a before b: from top to bottom, then from left to right
    bool isBefore(int a, int b) const {
        const vec2 &p = point(a), &q = point(b);
        if (p.y != q.y)
            return p.y > q.y;
        return p.x != q.x ? p.x < q.x : a < b;
    }

    // The edges that the sweep line crosses, from left to right. It's only those that go
    // down, which have the inside on their right, each known by its first point.
    struct FromLeftToRight {
        const MonotoneTriangulator* t;
        using is_transparent = void;
        struct Point {
            int index;
        };
        bool operator()(int a, int b) const {
            if (a == b)
                return false;
            const int aEnd = t->next(a), bEnd = t->next(b);
            if (t->isBefore(a, b)) {
                const double s = t->side(a, aEnd, b);
                return (s != 0.0 ? s : t->side(a, aEnd, bEnd)) > 0.0;
            }
            const double s = t->side(b, bEnd, a);
            return (s != 0.0 ? s : t->side(b, bEnd, aEnd)) < 0.0;
        }
        bool operator()(Point p, int edge) const {
            return t->side(edge, t->next(edge), p.index) <= 0.0;
        }
        bool operator()(int edge, Point p) const {
            return t->side(edge, t->next(edge), p.index) > 0.0;
        }
    };

    bool addDiagonals() {
        const auto n = static_cast<std::size_t>(count());
        std::vector<int> order(n);
        for (std::size_t i = 0; i < n; ++i)
            order[i] = static_cast<int>(i);
        std::sort(order.begin(), order.end(), [this](int a, int b) { return isBefore(a, b); });

        using Edges = std::set<int, FromLeftToRight>;
        Edges edges(FromLeftToRight{this});
        std::vector<Edges::iterator> place(n, edges.end());
        // For each of the edges, the lowest point so far from which one can see the edge
        std::vector<int> helper(n, -1);
        // Points where two parts of the shape above join. Each needs a diagonal downwards.
        std::vector<char> joins(n, 0);

        const auto at = [](int i) {
            return static_cast<std::size_t>(i);
        };
        const auto insert = [&](int v) {
            const auto [it, isNew] = edges.insert(v);
            place[at(v)] = it;
            helper[at(v)] = v;
            return isNew;
        };
        const auto connect = [&](int edge, int v) {
            if (joins[at(helper[at(edge)])])
                m_diagonals.push_back({v, helper[at(edge)]});
        };
        const auto remove = [&](int edge, int v) {
            if (place[at(edge)] == edges.end())
                return false;
            connect(edge, v);
            edges.erase(place[at(edge)]);
            place[at(edge)] = edges.end();
            return true;
        };
        const auto edgeLeftOf = [&](int v) {
            const auto it = edges.lower_bound(FromLeftToRight::Point{v});
            return it == edges.begin() ? -1 : *std::prev(it);
        };

        for (const int v : order) {
            const bool fromAbove = isBefore(previous(v), v), toBelow = isBefore(v, next(v));
            if (fromAbove && toBelow) { // on the left of the shape
                if (!remove(previous(v), v) || !insert(v))
                    return false;
                continue;
            }
            const bool isConvex = side(previous(v), v, next(v)) >= 0.0;
            if (fromAbove && !remove(previous(v), v))
                return false;
            if (fromAbove && isConvex)
                continue; // the lower end of a part
            if (!(toBelow && isConvex)) {
                const int edge = edgeLeftOf(v);
                if (edge < 0)
                    return false;
                if (toBelow) // divides the shape in two
                    m_diagonals.push_back({v, helper[at(edge)]});
                else
                    connect(edge, v);
                helper[at(edge)] = v;
            }
            joins[at(v)] = fromAbove;
            if (toBelow && !insert(v))
                return false;
        }
        return true;
    }

    // The pieces have the edges of the outlines, which are numbered as their first points, and
    // then two for each diagonal, one in each direction.
    int startOf(std::size_t edge) const {
        const std::size_t n = m_points.size();
        return edge < n ? static_cast<int>(edge) : m_diagonals[(edge - n) / 2][(edge - n) % 2];
    }
    int endOf(std::size_t edge) const {
        const std::size_t n = m_points.size();
        return edge < n ? m_next[edge] : m_diagonals[(edge - n) / 2][1 - (edge - n) % 2];
    }

    // Whether p comes before q when turning counterclockwise around v, from its next point
    bool isCounterclockwise(int v, int p, int q) const {
        const auto isInFirstHalf = [this, v](int other) {
            const double s = side(v, next(v), other);
            return s > 0.0 || (s == 0.0 && manifold::la::dot(point(other) - point(v),
                                                             point(next(v)) - point(v)) > 0.0);
        };
        const bool pFirst = isInFirstHalf(p), qFirst = isInFirstHalf(q);
        return pFirst != qFirst ? pFirst : side(v, p, q) > 0.0;
    }

    // Divides each of the pieces into triangles, by walking around it.
    void addTriangles() {
        const auto n = static_cast<std::size_t>(count());
        const auto edgeCount = n + 2 * m_diagonals.size();
        // The diagonals at each point, counterclockwise from the next point of the outline
        std::vector<std::size_t> diagonals(edgeCount - n), firstOf(n + 1, 0), placeOf(edgeCount);
        for (std::size_t e = n; e < edgeCount; ++e)
            ++firstOf[static_cast<std::size_t>(startOf(e)) + 1];
        for (std::size_t i = 0; i < n; ++i)
            firstOf[i + 1] += firstOf[i];
        std::vector<std::size_t> used(firstOf.begin(), firstOf.end() - 1);
        for (std::size_t e = n; e < edgeCount; ++e)
            diagonals[used[static_cast<std::size_t>(startOf(e))]++] = e;
        for (std::size_t i = 0; i < n; ++i) {
            const int v = static_cast<int>(i);
            const auto begin = diagonals.begin();
            std::sort(begin + static_cast<std::ptrdiff_t>(firstOf[i]),
                      begin + static_cast<std::ptrdiff_t>(firstOf[i + 1]),
                      [this, v](std::size_t a, std::size_t b) {
                          return isCounterclockwise(v, endOf(a), endOf(b));
                      });
            for (std::size_t k = firstOf[i]; k < firstOf[i + 1]; ++k)
                placeOf[diagonals[k]] = k;
        }

        std::vector<char> done(edgeCount, 0);
        std::vector<int> piece;
        for (std::size_t first = 0; first < edgeCount; ++first) {
            piece.clear();
            for (std::size_t e = first; !done[e];) {
                done[e] = 1;
                piece.push_back(startOf(e));
                // The next one clockwise from the way back
                const auto v = static_cast<std::size_t>(endOf(e));
                const std::size_t k = e < n ? firstOf[v + 1] : placeOf[((e - n) ^ 1) + n];
                e = k == firstOf[v] ? v : diagonals[k - 1];
            }
            if (piece.size() >= 3)
                addPiece(piece);
        }
    }

    void addPiece(const std::vector<int>& piece) {
        const std::size_t n = piece.size();
        if (n == 3) {
            m_triangles.push_back({piece[0], piece[1], piece[2]});
            return;
        }
        // All points from top to bottom: the ones on the left side come after the top, the
        // ones on the right side before it.
        std::size_t top = 0;
        for (std::size_t i = 1; i < n; ++i)
            if (isBefore(piece[i], piece[top]))
                top = i;
        struct Item {
            int index;
            bool isLeft;
        };
        std::vector<Item> items{{piece[top], true}};
        std::size_t left = (top + 1) % n, right = (top + n - 1) % n;
        while (items.size() < n) {
            const bool isLeft = left != right && isBefore(piece[left], piece[right]);
            items.push_back({piece[isLeft ? left : right], isLeft});
            if (isLeft)
                left = (left + 1) % n;
            else
                right = (right + n - 1) % n;
        }

        // Those that aren't cut off yet. They're all on one side, except for the first.
        std::vector<Item> open{items[0], items[1]};
        const auto add = [this](const Item& v, const Item& upper, const Item& lower, bool isLeft) {
            if (isLeft)
                m_triangles.push_back({upper.index, lower.index, v.index});
            else
                m_triangles.push_back({lower.index, upper.index, v.index});
        };
        for (std::size_t i = 2; i < n; ++i) {
            const Item v = items[i];
            if (i + 1 == n || v.isLeft != open.back().isLeft) {
                for (std::size_t k = 0; k + 1 < open.size(); ++k)
                    add(v, open[k], open[k + 1], open.back().isLeft);
                open = {open.back(), v};
                continue;
            }
            while (open.size() >= 2) {
                const Item &upper = open[open.size() - 2], &lower = open.back();
                const double s = side(upper.index, lower.index, v.index);
                if (v.isLeft ? s <= 0.0 : s >= 0.0)
                    break;
                add(v, upper, lower, v.isLeft);
                open.pop_back();
            }
            open.push_back(v);
        }
    }

    // Triangles whose edges fit together cover the area exactly once if none of them is
    // turned over. As in Manifold, points may be off by a tiny distance.
    bool isValid() const {
        vec2 min{INFINITY, INFINITY}, max{-INFINITY, -INFINITY};
        for (const vec2& p : m_points) {
            min = {std::min(min.x, p.x), std::min(min.y, p.y)};
            max = {std::max(max.x, p.x), std::max(max.y, p.y)};
        }
        const double tolerance = 1e-12 * std::max(max.x - min.x, max.y - min.y);

        std::vector<std::array<int, 2>> edges;
        edges.reserve(m_triangles.size() * 3);
        for (const auto& t : m_triangles) {
            double longest = 0.0;
            for (int i = 0; i < 3; ++i) {
                const int a = t[i], b = t[(i + 1) % 3];
                longest = std::max(longest, manifold::la::length(point(b) - point(a)));
                edges.push_back({a, b});
            }
            if (!(side(t[0], t[1], t[2]) >= -tolerance * longest))
                return false;
        }
        std::sort(edges.begin(), edges.end());
        if (std::adjacent_find(edges.begin(), edges.end()) != edges.end())
            return false;
        const auto has = [&](int a, int b) {
            return std::binary_search(edges.begin(), edges.end(), std::array<int, 2>{a, b});
        };
        for (const auto& [a, b] : edges)
            if ((next(a) == b) == has(b, a))
                return false;
        for (int i = 0; i < count(); ++i)
            if (!has(i, next(i)))
                return false;
        return true;
    }
};

} // namespace

std::optional<std::vector<manifold::ivec3>>
triangulateMonotone(const manifold::Polygons& outlines) {
    return MonotoneTriangulator(outlines).run();
}

std::vector<manifold::ivec3> triangulate(const manifold::Polygons& outlines) {
    std::size_t points = 0;
    for (const auto& outline : outlines)
        points += outline.size();
    if (points >= kLargeOutline)
        if (auto triangles = triangulateMonotone(outlines))
            return std::move(*triangles);
    return manifold::Triangulate(outlines);
}

} // namespace chisel::csg
