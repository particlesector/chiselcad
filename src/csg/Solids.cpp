#include "Solids.h"

#include "Transforms.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <utility>

namespace chisel::csg {

using manifold::Box;
using manifold::Manifold;
using manifold::vec3;

double toleranceFor(const Box& box) {
    const double scale = box.Scale();
    return std::max(std::min(scale, 1.0) * 1e-9, scale * 1e-12);
}

namespace {
// The coordinates along one axis that have to change, and to what
class Alignment {
  public:
    // The coordinates of all solids; those that are within the tolerance of the lowest of them
    // become the most frequent one.
    Alignment(std::vector<double> values, double tolerance) {
        std::sort(values.begin(), values.end());
        std::vector<std::pair<double, std::size_t>> counts;
        const auto alignCounted = [&] {
            const auto best =
                std::max_element(counts.begin(), counts.end(),
                                 [](const auto& p, const auto& q) { return p.second < q.second; });
            if (counts.size() > 1)
                for (const auto& [value, count] : counts)
                    if (value != best->first)
                        m_changes.emplace_back(value, best->first);
            counts.clear();
        };
        for (const double value : values) {
            if (!counts.empty() && value - counts[0].first > tolerance)
                alignCounted();
            if (counts.empty() || counts.back().first != value)
                counts.emplace_back(value, 0);
            ++counts.back().second;
        }
        alignCounted();
    }
    bool isNeeded() const { return !m_changes.empty(); }
    double operator()(double value) const {
        const auto it =
            std::lower_bound(m_changes.begin(), m_changes.end(), value,
                             [](const auto& change, double v) { return change.first < v; });
        return it != m_changes.end() && it->first == value ? it->second : value;
    }

  private:
    std::vector<std::pair<double, double>> m_changes; // sorted
};
} // namespace

// Makes coordinates that only differ by a rounding error the same, however they were
// calculated. The faces of solids then cancel out where they touch.
static void align(const std::vector<Manifold*>& solids) {
    Box all;
    std::array<std::vector<double>, 3> values;
    std::vector<manifold::MeshGL64> meshes;
    meshes.reserve(solids.size());
    for (const Manifold* solid : solids) {
        meshes.push_back(solid->GetMeshGL64());
        const auto& mesh = meshes.back();
        if (mesh.NumVert() == 0)
            continue;
        all = all.Union(solid->BoundingBox());
        for (std::size_t i = 0; i < mesh.NumVert(); ++i) {
            const vec3 p = mesh.GetVertPos(i);
            for (int axis = 0; axis < 3; ++axis)
                values[static_cast<std::size_t>(axis)].push_back(p[axis]);
        }
    }
    if (values[0].empty())
        return;
    const double tolerance = toleranceFor(all);
    const std::array<Alignment, 3> aligned{Alignment(std::move(values[0]), tolerance),
                                           Alignment(std::move(values[1]), tolerance),
                                           Alignment(std::move(values[2]), tolerance)};
    if (!aligned[0].isNeeded() && !aligned[1].isNeeded() && !aligned[2].isNeeded())
        return;
    const auto move = [&](const vec3& p) {
        return vec3(aligned[0](p.x), aligned[1](p.y), aligned[2](p.z));
    };
    for (std::size_t k = 0; k < solids.size(); ++k) {
        bool changes = false;
        for (std::size_t i = 0; i < meshes[k].NumVert() && !changes; ++i) {
            const vec3 p = meshes[k].GetVertPos(i), q = move(p);
            changes = p.x != q.x || p.y != q.y || p.z != q.z;
        }
        if (changes)
            *solids[k] = solids[k]->Warp([&](vec3& p) { p = move(p); });
    }
}

// Manifold can get unions wrong in which many faces coincide.
static void leaveOutCopies(std::vector<Manifold>& solids) {
    using Key = std::array<double, 8>; // most solids that aren't copies differ in this
    std::map<Key, std::vector<manifold::MeshGL64>> seen;
    const auto isCopy = [&seen](const Manifold& solid) {
        if (solid.IsEmpty())
            return false;
        const Box box = solid.BoundingBox();
        manifold::MeshGL64 mesh = solid.GetMeshGL64();
        auto& same =
            seen[{box.min.x, box.min.y, box.min.z, box.max.x, box.max.y, box.max.z,
                  static_cast<double>(mesh.NumVert()), static_cast<double>(mesh.NumTri())}];
        for (const auto& other : same)
            if (other.vertProperties == mesh.vertProperties && other.triVerts == mesh.triVerts)
                return true;
        same.push_back(std::move(mesh));
        return false;
    };
    solids.erase(std::remove_if(solids.begin(), solids.end(), isCopy), solids.end());
}

Manifold unite(std::vector<Manifold> solids) {
    if (solids.size() == 1)
        return solids[0];
    std::vector<Manifold*> pointers;
    for (auto& solid : solids)
        pointers.push_back(&solid);
    align(pointers);
    leaveOutCopies(solids);
    return Manifold::BatchBoolean(solids, manifold::OpType::Add);
}

Manifold subtract(Manifold from, Manifold solid) {
    align({&from, &solid});
    return from - solid;
}

Manifold intersect(Manifold a, Manifold b) {
    align({&a, &b});
    return a ^ b;
}

std::vector<Manifold> uniteTouching(const std::vector<Manifold>& solids) {
    std::vector<std::pair<Box, std::size_t>> boxes;
    Box all;
    for (std::size_t i = 0; i < solids.size(); ++i) {
        if (solids[i].IsEmpty())
            continue;
        boxes.emplace_back(solids[i].BoundingBox(), i);
        all = all.Union(boxes.back().first);
    }
    // Rounding errors may be all that's between them.
    const double tolerance = toleranceFor(all);
    for (auto& [box, i] : boxes) {
        box.min -= vec3(tolerance);
        box.max += vec3(tolerance);
    }
    // Sorted along the longest side, so that each is only compared with a few others
    const auto size = all.Size();
    const int axis = size.x >= size.y && size.x >= size.z ? 0 : size.y >= size.z ? 1 : 2;
    std::sort(boxes.begin(), boxes.end(), [axis](const auto& p, const auto& q) {
        return std::pair(p.first.min[axis], p.second) < std::pair(q.first.min[axis], q.second);
    });
    std::vector<std::size_t> group(solids.size()); // another one in the group, or itself
    for (std::size_t i = 0; i < group.size(); ++i)
        group[i] = i;
    const auto firstOf = [&group](std::size_t i) {
        while (group[i] != i)
            i = group[i] = group[group[i]];
        return i;
    };
    for (std::size_t i = 0; i < boxes.size(); ++i)
        for (std::size_t j = i + 1;
             j < boxes.size() && boxes[j].first.min[axis] <= boxes[i].first.max[axis]; ++j)
            if (boxes[i].first.DoesOverlap(boxes[j].first)) {
                const std::size_t p = firstOf(boxes[i].second), q = firstOf(boxes[j].second);
                group[std::max(p, q)] = std::min(p, q);
            }

    std::vector<std::vector<Manifold>> members(solids.size());
    for (std::size_t i = 0; i < solids.size(); ++i)
        if (!solids[i].IsEmpty())
            members[firstOf(i)].push_back(solids[i]);
    std::vector<Manifold> result;
    for (const auto& touching : members)
        if (!touching.empty())
            result.push_back(unite(touching));
    return result;
}

// How far any of the points is outside of any face of their hull
static double hullError(const Manifold& hull, const std::vector<vec3>& points, double extent) {
    const manifold::MeshGL64 mesh = hull.GetMeshGL64();
    // For huge ones, only some of the points are checked.
    constexpr std::size_t kMaxChecks = 100'000'000;
    const std::size_t step = 1 + mesh.NumTri() * points.size() / kMaxChecks;
    double error = 0.0;
    for (std::size_t t = 0; t < mesh.NumTri(); ++t) {
        const auto corners = mesh.GetTriVerts(t);
        const vec3 a = mesh.GetVertPos(corners[0]);
        const vec3 b = mesh.GetVertPos(corners[1]) - a;
        const vec3 c = mesh.GetVertPos(corners[2]) - a;
        const vec3 normal = manifold::la::cross(b, c);
        const double length = manifold::la::length(normal);
        // The direction of a very thin triangle isn't exact.
        const double longest = std::max(
            {manifold::la::length(b), manifold::la::length(c), manifold::la::length(c - b)});
        if (!(length > longest * extent * 1e-5))
            continue;
        for (std::size_t i = 0; i < points.size(); i += step)
            error = std::max(error, manifold::la::dot(normal, points[i] - a) / length);
    }
    return error;
}

Manifold hullOf(const std::vector<Manifold>& solids) {
    std::vector<vec3> points;
    double extent = 0.0;
    for (const auto& solid : solids) {
        const manifold::MeshGL64 mesh = solid.GetMeshGL64();
        for (std::size_t i = 0; i < mesh.NumVert(); ++i) {
            const vec3 p = mesh.GetVertPos(i);
            points.push_back(p);
            extent = std::max({extent, std::fabs(p.x), std::fabs(p.y), std::fabs(p.z)});
        }
    }
    if (extent < 1e-200)
        return {};

    // A power of 2, so that simple fractions aren't at the edge of a cell
    const double cellSize = std::exp2(std::ceil(std::log2(extent * 1e-10)));
    using Cell = std::array<long long, 3>;
    std::vector<std::pair<Cell, std::size_t>> cells;
    cells.reserve(points.size());
    for (std::size_t i = 0; i < points.size(); ++i)
        cells.push_back(
            {{std::llround(points[i].x / cellSize), std::llround(points[i].y / cellSize),
              std::llround(points[i].z / cellSize)},
             i});
    std::sort(cells.begin(), cells.end());
    std::vector<vec3> distinct;
    for (std::size_t i = 0; i < cells.size(); ++i)
        if (i == 0 || cells[i].first != cells[i - 1].first)
            distinct.push_back(points[cells[i].second]);

    // A dented one usually comes out right if the points are turned first.
    Manifold best = Manifold::Hull(distinct);
    double bestError = hullError(best, distinct, extent);
    for (int i = 1; i <= 20 && bestError > extent * 1e-7; ++i) {
        const glm::dmat4 turn = rotation(37.0 * i, {0.0, 0.0, 1.0}) *
                                rotation(23.0 * i, {0.0, 1.0, 0.0}) *
                                rotation(61.0 * i, {1.0, 0.0, 0.0});
        std::vector<vec3> turned;
        std::map<std::array<double, 3>, vec3> original;
        for (const auto& p : distinct) {
            const glm::dvec3 q(turn * glm::dvec4(p.x, p.y, p.z, 1.0));
            turned.emplace_back(q.x, q.y, q.z);
            original[{q.x, q.y, q.z}] = p;
        }
        Manifold other = Manifold::Hull(turned);
        if (other.Status() != Manifold::Error::NoError)
            continue;
        // Its corners are some of the points, so they can be turned back exactly.
        other = other.Warp([&](vec3& p) {
            if (const auto found = original.find({p.x, p.y, p.z}); found != original.end())
                p = found->second;
        });
        const double error = hullError(other, distinct, extent);
        if (error < bestError) {
            best = other;
            bestError = error;
        }
    }
    return best;
}

} // namespace chisel::csg
