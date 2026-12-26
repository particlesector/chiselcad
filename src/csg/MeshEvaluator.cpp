#include "MeshEvaluator.h"

#include "Minkowski2D.h"
#include "Outlines.h"
#include "Resolution.h"
#include "Transforms.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <glm/glm.hpp>
#include <limits>
#include <manifold/polygon.h>
#include <map>
#include <new>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace chisel::csg {

// ---------------------------------------------------------------------------
// Cache key helpers
// ---------------------------------------------------------------------------
static std::string fmtFloat(double v) {
    // %.17g is round-trip-safe for a double (17 significant digits is the
    // maximum needed to uniquely recover any double from its decimal text)
    // — %.6g previously used here could give two distinct values the same
    // cache key, causing MeshCache to return the wrong cached mesh.
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.17g", v);
    return buf;
}

// Order-sensitive hash combine (boost-style), used below to fold arbitrarily
// large geometry data (polygon points, imported mesh vertices) into a fixed-
// size digest for the cache key — spelling every coordinate out as text
// would make the key computation itself slow to recompute on every rebuild
// for large imported meshes.
static void hashCombine(std::size_t& seed, std::size_t v) {
    seed ^= v + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
}

static std::string fmtHash(std::size_t h) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%zx", h);
    return buf;
}

// Serialize a leaf into a deterministic string key.
// The key encodes kind, all params (sorted), center, and the 16 matrix
// elements so that any change to geometry or placement is detected. It also
// folds in every input from `gen` that generate()/generateCrossSection()
// can consult besides the leaf itself (global $fn/$fs/$fa, which affect
// resolveSegments() for a round leaf without $fn/$fs/$fa params of its own,
// and useManifoldSphere, which picks between two different sphere
// tessellators) — required now that MeshCache is hoisted to persist across
// rebuilds (see MeshBuilder): a leaf with identical params can legitimately
// need a different mesh across two builds if one of these globals changed,
// and without them in the key a persistent cache would return a stale mesh.
static std::string leafKey(const CsgLeaf& leaf, const PrimitiveGen& gen) {
    std::string k;
    k.reserve(256);

    k += gen.useManifoldSphere ? "ms1:" : "ms0:";
    k += fmtFloat(gen.globalFn); k += ':';
    k += fmtFloat(gen.globalFs); k += ':';
    k += fmtFloat(gen.globalFa); k += ':';

    switch (leaf.kind) {
    case CsgLeaf::Kind::Cube:      k += "cube:";      break;
    case CsgLeaf::Kind::Sphere:    k += "sphere:";    break;
    case CsgLeaf::Kind::Cylinder:  k += "cylinder:";  break;
    case CsgLeaf::Kind::Square2D:  k += "square2d:";  break;
    case CsgLeaf::Kind::Circle2D:  k += "circle2d:";  break;

    // Polygon2D/Mesh carry their actual geometry outside `params` (in
    // polyPoints/polyPaths or meshPositions/meshIndices), so — unlike the
    // parametric primitives above — the key must fold that data in too, or
    // e.g. two different polygon()s / two different imported files with the
    // same transform would collide in MeshCache and silently swap geometry.
    case CsgLeaf::Kind::Polygon2D: {
        k += leaf.nonZeroFill ? "polygon2d-nonzero:" : "polygon2d:";
        std::size_t h = 0;
        for (const auto& pt : leaf.polyPoints) {
            hashCombine(h, std::hash<double>{}(pt.x));
            hashCombine(h, std::hash<double>{}(pt.y));
        }
        for (const auto& path : leaf.polyPaths)
            for (int idx : path)
                hashCombine(h, std::hash<int>{}(idx));
        k += fmtHash(h);
        k += ':';
        break;
    }

    // Mesh (import()/surface()) and Polyhedron (polyhedron()) carry their
    // actual geometry outside `params` too — same rationale as Polygon2D
    // above, just distinct label prefixes so two builtins can't collide.
    case CsgLeaf::Kind::Mesh:
    case CsgLeaf::Kind::Polyhedron: {
        k += (leaf.kind == CsgLeaf::Kind::Mesh) ? "mesh:" : "polyhedron:";
        std::size_t h = 0;
        for (const auto& pos : leaf.meshPositions) {
            hashCombine(h, std::hash<double>{}(pos.x));
            hashCombine(h, std::hash<double>{}(pos.y));
            hashCombine(h, std::hash<double>{}(pos.z));
        }
        for (uint32_t idx : leaf.meshIndices)
            hashCombine(h, std::hash<uint32_t>{}(idx));
        k += fmtHash(h);
        k += ':';
        break;
    }
    }

    // Sort params for a stable key
    std::vector<std::pair<std::string, double>> sorted(leaf.params.begin(), leaf.params.end());
    std::sort(sorted.begin(), sorted.end());
    for (const auto& [name, val] : sorted) {
        k += name; k += '='; k += fmtFloat(val); k += ':';
    }

    k += leaf.center ? "c1:" : "c0:";

    // Transform — 4 columns, each 4 rows
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row) {
            k += fmtFloat(leaf.transform[col][row]);
            k += ',';
        }
    return k;
}

// ---------------------------------------------------------------------------
// toAffine: glm::dmat4 → manifold::mat3x4
// Manifold::Transform expects manifold's own linalg type (mat3x4 = 3 rows,
// 4 columns, column-major), not glm::dmat4x3. We copy element-by-element to
// avoid any type punning. The homogeneous bottom row is dropped.
// ---------------------------------------------------------------------------
static manifold::mat3x4 toAffine(const glm::dmat4& m) {
    manifold::mat3x4 r;
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 3; ++row)
            r[col][row] = m[col][row];
    return r;
}

// Apply the 2-D portion (rotation/scale/shear in XY, plus XY translation)
// of a 4x4 world transform to a CrossSection. A no-op when transform is
// identity, so callers can apply this unconditionally.
static manifold::CrossSection apply2DTransform(manifold::CrossSection cs,
                                               const glm::dmat4& transform) {
    if (isIdentity(transform))
        return cs;
    manifold::mat2x3 m2;
    m2[0][0] = transform[0][0]; m2[0][1] = transform[0][1];
    m2[1][0] = transform[1][0]; m2[1][1] = transform[1][1];
    m2[2][0] = transform[3][0]; m2[2][1] = transform[3][1];
    return cs.Transform(m2);
}

static manifold::Manifold transformed(const manifold::Manifold& solid,
                                      const glm::dmat4& transform) {
    if (isIdentity(transform))
        return solid;
    const manifold::Manifold out = solid.Transform(toAffine(transform));
    // Manifold would put it off. If this is united with solids that it doesn't touch, the
    // bounding box of the result is too large then: that of the turned box.
    if (out.Status() != manifold::Manifold::Error::NoError || out.IsEmpty())
        return out;
    // Copies that are moved to the same place in different steps are only the same after
    // rounding. Uniting solids that are almost the same can go wrong.
    constexpr double kPerUnit = 1e12;
    const double scale = out.BoundingBox().Scale();
    if (scale < 0.01 || scale > 1e4) // too small to be rounded, or already less exact than that
        return out;
    const auto rounded = [](double v) {
        return std::round(v * kPerUnit) / kPerUnit;
    };
    return out.Warp([&](manifold::vec3& p) { p = {rounded(p.x), rounded(p.y), rounded(p.z)}; });
}

// Human-readable name for a Manifold::Error status, used in diagnostics.
static const char* manifoldErrorName(manifold::Manifold::Error e) {
    using E = manifold::Manifold::Error;
    switch (e) {
    case E::NoError:                      return "NoError";
    case E::NonFiniteVertex:              return "NonFiniteVertex";
    case E::NotManifold:                  return "NotManifold";
    case E::VertexOutOfBounds:            return "VertexOutOfBounds";
    case E::PropertiesWrongLength:        return "PropertiesWrongLength";
    case E::MissingPositionProperties:    return "MissingPositionProperties";
    case E::MergeVectorsDifferentLengths: return "MergeVectorsDifferentLengths";
    case E::MergeIndexOutOfBounds:        return "MergeIndexOutOfBounds";
    case E::TransformWrongLength:         return "TransformWrongLength";
    case E::RunIndexWrongLength:          return "RunIndexWrongLength";
    case E::FaceIDWrongLength:            return "FaceIDWrongLength";
    case E::InvalidConstruction:          return "InvalidConstruction";
    default:                              return "unknown error";
    }
}

static const char* leafKindName(CsgLeaf::Kind k) {
    switch (k) {
    case CsgLeaf::Kind::Cube:      return "cube()";
    case CsgLeaf::Kind::Sphere:    return "sphere()";
    case CsgLeaf::Kind::Cylinder:  return "cylinder()";
    case CsgLeaf::Kind::Square2D:  return "square()";
    case CsgLeaf::Kind::Circle2D:  return "circle()";
    case CsgLeaf::Kind::Polygon2D:  return "polygon()";
    case CsgLeaf::Kind::Mesh:       return "import()/surface()";
    case CsgLeaf::Kind::Polyhedron: return "polyhedron()";
    }
    return "leaf";
}

static const char* booleanOpName(CsgBoolean::Op op) {
    switch (op) {
    case CsgBoolean::Op::Union:        return "union()";
    case CsgBoolean::Op::Difference:   return "difference()";
    case CsgBoolean::Op::Intersection: return "intersection()";
    case CsgBoolean::Op::Hull:         return "hull()";
    case CsgBoolean::Op::Minkowski:    return "minkowski()";
    }
    return "boolean op";
}

// Removes rounding errors from the points of a boolean operation's result. Where one part cuts
// through the bottom of another at z = 0, the new points can be at z = 1e-17. If something else
// with the same bottom is cut away or added then, a layer of that thickness would remain.
static manifold::Manifold withoutNoise(const manifold::Manifold& solid) {
    if (solid.Status() != manifold::Manifold::Error::NoError || solid.IsEmpty())
        return solid;
    const manifold::Box box = solid.BoundingBox();
    const double tolerance = std::min(box.Scale() * 1e-13, 1e-10);
    const auto denoised = [tolerance](double v) {
        const double rounded = std::round(v * 1e8) / 1e8;
        return std::fabs(rounded - v) <= tolerance ? rounded : v;
    };
    const manifold::MeshGL64 mesh = solid.GetMeshGL64();
    const auto& values = mesh.vertProperties; // only the positions
    if (std::all_of(values.begin(), values.end(), [&](double v) { return denoised(v) == v; }))
        return solid;
    return solid.Warp(
        [&](manifold::vec3& p) { p = {denoised(p.x), denoised(p.y), denoised(p.z)}; });
}

static manifold::Manifold unite(const std::vector<manifold::Manifold>& solids) {
    return solids.size() == 1
               ? solids[0]
               : withoutNoise(manifold::Manifold::BatchBoolean(solids, manifold::OpType::Add));
}

// Unites the solids that touch each other, directly or through others. One solid for each such
// group is left. Uniting them all would be exact as well, but the result can span the whole model
// then, with nearly everything else in its bounding box, which makes the next union very slow.
static std::vector<manifold::Manifold>
uniteTouching(const std::vector<manifold::Manifold>& solids) {
    std::vector<std::pair<manifold::Box, std::size_t>> boxes;
    manifold::Box all;
    for (std::size_t i = 0; i < solids.size(); ++i) {
        if (solids[i].IsEmpty())
            continue;
        boxes.emplace_back(solids[i].BoundingBox(), i);
        all = all.Union(boxes.back().first);
    }
    // Rounding errors may be all that's between them.
    const double tolerance = all.Scale() * 1e-10;
    for (auto& [box, i] : boxes) {
        box.min -= manifold::vec3(tolerance);
        box.max += manifold::vec3(tolerance);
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

    std::vector<std::vector<manifold::Manifold>> members(solids.size());
    for (std::size_t i = 0; i < solids.size(); ++i)
        if (!solids[i].IsEmpty())
            members[firstOf(i)].push_back(solids[i]);
    std::vector<manifold::Manifold> result;
    for (const auto& touching : members)
        if (!touching.empty())
            result.push_back(unite(touching));
    return result;
}

// How far any of the points is outside of any face of their hull
static double hullError(const manifold::Manifold& hull, const std::vector<manifold::vec3>& points,
                        double extent) {
    const manifold::MeshGL64 mesh = hull.GetMeshGL64();
    // For huge ones, only some of the points are checked.
    constexpr std::size_t kMaxChecks = 100'000'000;
    const std::size_t step = 1 + mesh.NumTri() * points.size() / kMaxChecks;
    double error = 0.0;
    for (std::size_t t = 0; t < mesh.NumTri(); ++t) {
        const auto corners = mesh.GetTriVerts(t);
        const manifold::vec3 a = mesh.GetVertPos(corners[0]);
        const manifold::vec3 b = mesh.GetVertPos(corners[1]) - a;
        const manifold::vec3 c = mesh.GetVertPos(corners[2]) - a;
        const manifold::vec3 normal = manifold::la::cross(b, c);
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

// The convex hull of solids. Manifold's can come out dented, especially if some points are
// almost, but not quite, the same. So only the first of them is used, and the result is checked.
static manifold::Manifold hullOf(const std::vector<manifold::Manifold>& solids) {
    std::vector<manifold::vec3> points;
    double extent = 0.0;
    for (const auto& solid : solids) {
        const manifold::MeshGL64 mesh = solid.GetMeshGL64();
        for (std::size_t i = 0; i < mesh.NumVert(); ++i) {
            const manifold::vec3 p = mesh.GetVertPos(i);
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
    std::vector<manifold::vec3> distinct;
    for (std::size_t i = 0; i < cells.size(); ++i)
        if (i == 0 || cells[i].first != cells[i - 1].first)
            distinct.push_back(points[cells[i].second]);

    // A dented one usually comes out right if the points are turned first.
    manifold::Manifold best = manifold::Manifold::Hull(distinct);
    double bestError = hullError(best, distinct, extent);
    for (int i = 1; i <= 20 && bestError > extent * 1e-7; ++i) {
        const glm::dmat4 turn = rotation(37.0 * i, {0.0, 0.0, 1.0}) *
                                rotation(23.0 * i, {0.0, 1.0, 0.0}) *
                                rotation(61.0 * i, {1.0, 0.0, 0.0});
        std::vector<manifold::vec3> turned;
        std::map<std::array<double, 3>, manifold::vec3> original;
        for (const auto& p : distinct) {
            const glm::dvec3 q(turn * glm::dvec4(p.x, p.y, p.z, 1.0));
            turned.emplace_back(q.x, q.y, q.z);
            original[{q.x, q.y, q.z}] = p;
        }
        manifold::Manifold other = manifold::Manifold::Hull(turned);
        if (other.Status() != manifold::Manifold::Error::NoError)
            continue;
        // Its corners are some of the points, so they can be turned back exactly.
        other = other.Warp([&](manifold::vec3& p) {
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

// Extrudes a profile that is turned by `twist` degrees and scaled by `scaleTop` on the way
// up, in this many steps.
static manifold::Manifold extrude(const manifold::Polygons& polys, double height, int numSlices,
                                  double twist, manifold::vec2 scaleTop);

// ---------------------------------------------------------------------------
// MeshEvaluator
// ---------------------------------------------------------------------------
MeshEvaluator::MeshEvaluator(MeshCache& cache)
    : m_cache(cache) {}

manifold::Manifold MeshEvaluator::checkStatus(manifold::Manifold m, const std::string& context) {
    auto status = m.Status();
    if (status != manifold::Manifold::Error::NoError) {
        chisel::lang::Diagnostic d;
        d.level   = chisel::lang::DiagLevel::Error;
        d.message = context + ": invalid geometry (" + manifoldErrorName(status) +
                    "); rendered as empty";
        m_diags.push_back(std::move(d));
        // Discard the Manifold returned alongside an error status
        // rather than passing it through: it isn't a best-effort partial
        // result, it's whatever partially-constructed/garbage state Manifold
        // was in when the operation failed (e.g. a non-finite cylinder
        // radius previously came back as a finite-looking but wrong cone
        // collapsed to a point — a real, silent volume bug, not just a
        // cosmetic one). Real OpenSCAD renders no geometry at all for an
        // invalid primitive/op, which {} matches (issue #88).
        return {};
    }
    return m;
}

manifold::Manifold MeshEvaluator::checkRange(manifold::Manifold m) {
    constexpr double kMax = std::numeric_limits<float>::max();
    if (m.IsEmpty() || m.BoundingBox().Scale() <= kMax)
        return m;
    chisel::lang::Diagnostic d;
    d.level = chisel::lang::DiagLevel::Error;
    d.message = "An object has coordinates that are too large to be shown or exported; rendered "
                "as empty";
    m_diags.push_back(std::move(d));
    return {};
}

std::vector<manifold::Manifold> MeshEvaluator::evaluate(const CsgScene& scene) {
    PrimitiveGen gen;
    gen.globalFn           = scene.globalFn;
    gen.globalFs           = scene.globalFs;
    gen.globalFa           = scene.globalFa;
    gen.useManifoldSphere  = useManifoldSphere;

    // Background ('%') roots are appended after the "real" ones — MeshBuilder
    // uses scene.roots.size() as the boundary to exclude them from volume/
    // surface-area stats and STL export while still meshing/rendering them.
    std::vector<manifold::Manifold> result;
    result.reserve(scene.roots.size() + scene.backgroundRoots.size());
    // One that fails is left out, the others are still built.
    auto add = [&](const CsgNode& root, bool isBackground) {
        try {
            // A 2D shape is only for show, so it can't be one of the "real" ones.
            result.push_back(isBackground && dimensionsOf(root).only2D() ? makePlate(root, gen)
                                                                         : evalNode(root, gen));
        } catch (const std::bad_alloc&) {
            throw; // the others would probably fail as well
        } catch (const std::exception& e) {
            chisel::lang::Diagnostic d;
            d.level = chisel::lang::DiagLevel::Error;
            d.message = std::string("An object could not be built and is left out: ") + e.what();
            m_diags.push_back(std::move(d));
            result.emplace_back();
        }
    };
    // The rotation that a group has in common is applied last, so that its solids can be
    // united before.
    const auto groups = groupByRotation(scene.roots);
    std::vector<const std::pair<std::size_t, glm::dmat4>*> inGroup(scene.roots.size(), nullptr);
    for (const RotationGroup& group : groups)
        for (const auto& member : group.members)
            inGroup[member.first] = &member;
    for (std::size_t i = 0; i < scene.roots.size(); ++i) {
        if (!inGroup[i]) {
            add(*scene.roots[i], false);
            continue;
        }
        CsgNode turnedBack = *scene.roots[i];
        transformOf(turnedBack) = inGroup[i]->second;
        add(turnedBack, false);
    }
    m_model.clear();
    for (std::size_t i = 0; i < result.size(); ++i)
        if (!inGroup[i]) {
            result[i] = checkRange(std::move(result[i]));
            m_model.push_back(result[i]);
        }
    for (const RotationGroup& group : groups) {
        std::vector<manifold::Manifold> solids;
        for (const auto& [i, transform] : group.members) {
            const manifold::Manifold solid = result[i];
            result[i] = checkRange(transformed(solid, group.frame));
            if (!result[i].IsEmpty())
                solids.push_back(solid);
        }
        const auto united = uniteTouching(solids);
        if (std::all_of(united.begin(), united.end(), [](const auto& solid) {
                return solid.Status() == manifold::Manifold::Error::NoError;
            }))
            solids = united;
        for (const auto& solid : solids)
            m_model.push_back(transformed(solid, group.frame));
    }
    for (const auto& root : scene.backgroundRoots) {
        add(*root, true);
        result.back() = checkRange(std::move(result.back()));
    }
    return result;
}

manifold::Manifold MeshEvaluator::makePlate(const CsgNode& node, const PrimitiveGen& gen) {
    const manifold::CrossSection cs = getChildCrossSection(node, glm::dmat4{1.0}, gen);
    if (cs.IsEmpty() || isTooLarge(cs, "2D shape"))
        return {};
    const auto size = cs.Bounds().Size();
    const double thickness = std::max(size.x, size.y) / 100.0;
    return checkStatus(extrude(cs.ToPolygons(), thickness, 1, 0.0, {1.0, 1.0})
                           .Translate({0.0, 0.0, -thickness / 2.0}),
                       "2D shape");
}

manifold::Manifold MeshEvaluator::evalNode(const CsgNode& node, const PrimitiveGen& gen) {
    return std::visit([&](const auto& n) -> manifold::Manifold {
        using T = std::decay_t<decltype(n)>;
        if constexpr (std::is_same_v<T, CsgLeaf>)
            return evalLeaf(n, gen);
        else if constexpr (std::is_same_v<T, CsgBoolean>)
            return evalBoolean(n, gen);
        else if constexpr (std::is_same_v<T, CsgExtrusion>)
            return evalExtrusion(n, gen);
        else if constexpr (std::is_same_v<T, CsgResize>)
            return evalResize(n, gen);
        else
            return {}; // CsgOffset/CsgProjection: 2-D only, no 3-D representation unless extruded
    }, node);
}

manifold::Manifold MeshEvaluator::evalLeaf(const CsgLeaf& leaf, const PrimitiveGen& gen) {
    const std::string key = leafKey(leaf, gen);
    manifold::Manifold mesh = m_cache.getOrCompute(
        key, [&]() { return transformed(gen.generate(leaf), leaf.transform); });
    // Checked on every call (not just on a cache miss) so a status problem
    // is reported for every build that includes this leaf, not just the
    // first one that happened to compute it.
    return checkStatus(std::move(mesh), leafKindName(leaf.kind));
}

manifold::Manifold MeshEvaluator::evalBoolean(const CsgBoolean& b, const PrimitiveGen& gen) {
    if (b.children.empty())
        return {};

    // Hull takes all children at once in local space, then applies the stored transform
    if (b.op == CsgBoolean::Op::Hull) {
        std::vector<manifold::Manifold> meshes;
        meshes.reserve(b.children.size());
        for (const auto& child : b.children)
            meshes.push_back(evalNode(*child, gen));
        const auto result = hullOf(meshes);
        return checkStatus(transformed(result, b.transform), booleanOpName(b.op));
    }

    if (b.op == CsgBoolean::Op::Union || b.op == CsgBoolean::Op::Difference) {
        std::vector<manifold::Manifold> parts;
        addCombination(b, glm::dmat4{1.0}, gen, parts);
        return checkStatus(unite(parts), booleanOpName(b.op));
    }

    manifold::Manifold result = evalNode(*b.children[0], gen);
    for (std::size_t i = 1; i < b.children.size(); ++i) {
        const manifold::Manifold child = evalNode(*b.children[i], gen);
        if (b.op == CsgBoolean::Op::Intersection)
            result = withoutNoise(result ^ child);
        else
            result = result.MinkowskiSum(child);
    }
    return checkStatus(transformed(std::move(result), b.transform), booleanOpName(b.op));
}

// Whether the result of a boolean operation is moved, rather than what it combines. That's
// exact, but each level unites all that's below it once more, which would take minutes if
// there are thousands of them. So the parts of the highest ones are moved then.
static bool isMovedAsOne(const CsgBoolean& b) {
    constexpr int kMaxLevels = 100;
    return !isIdentity(b.transform) && b.levels < kMaxLevels;
}

void MeshEvaluator::addParts(const CsgNode& node, const glm::dmat4& transform,
                             const PrimitiveGen& gen, std::vector<manifold::Manifold>& parts) {
    const auto* b = std::get_if<CsgBoolean>(&node);
    if (b && (b->op == CsgBoolean::Op::Union || b->op == CsgBoolean::Op::Difference)) {
        addCombination(*b, transform, gen, parts);
        return;
    }
    manifold::Manifold solid = evalNode(node, gen);
    if (!solid.IsEmpty())
        parts.push_back(transformed(std::move(solid), transform));
}

void MeshEvaluator::addCombination(const CsgBoolean& b, const glm::dmat4& transform,
                                   const PrimitiveGen& gen,
                                   std::vector<manifold::Manifold>& parts) {
    const auto add = [&](const glm::dmat4& toParent, std::vector<manifold::Manifold>& out) {
        if (b.op == CsgBoolean::Op::Difference) {
            addDifference(b, toParent, gen, out);
            return;
        }
        for (const auto& child : b.children)
            addParts(*child, toParent, gen, out);
    };
    const glm::dmat4 toParent = transform * b.transform;
    if (!isMovedAsOne(b)) {
        add(toParent, parts);
        return;
    }
    std::vector<manifold::Manifold> own;
    add(glm::dmat4{1.0}, own);
    for (auto& united : uniteTouching(own)) {
        const manifold::Manifold solid = checkStatus(std::move(united), booleanOpName(b.op));
        if (!solid.IsEmpty())
            parts.push_back(transformed(solid, toParent));
    }
}

void MeshEvaluator::addDifference(const CsgBoolean& b, const glm::dmat4& transform,
                                  const PrimitiveGen& gen, std::vector<manifold::Manifold>& parts) {
    if (b.children.empty())
        return;
    // If something is cut from another difference, it can all be cut at once.
    std::vector<std::pair<const CsgBoolean*, glm::dmat4>> levels{{&b, transform}};
    const CsgNode* base = nullptr;
    glm::dmat4 toParent = transform; // from the base
    while (true) {
        base = levels.back().first->children[0].get();
        const auto* inner = std::get_if<CsgBoolean>(base);
        while (inner && inner->op == CsgBoolean::Op::Union && inner->children.size() == 1 &&
               !isMovedAsOne(*inner)) {
            toParent = toParent * inner->transform;
            base = inner->children[0].get();
            inner = std::get_if<CsgBoolean>(base);
        }
        if (!inner || inner->op != CsgBoolean::Op::Difference || inner->children.empty() ||
            isMovedAsOne(*inner))
            break;
        toParent = toParent * inner->transform;
        levels.emplace_back(inner, toParent);
    }

    // The parts of this difference are the ones from here on. All is evaluated in the order
    // of the script, for the messages.
    const auto first = static_cast<std::ptrdiff_t>(parts.size());
    addParts(*base, toParent, gen, parts);
    std::vector<manifold::Manifold> cutters;
    for (auto level = levels.rbegin(); level != levels.rend(); ++level)
        for (std::size_t i = 1; i < level->first->children.size(); ++i)
            addParts(*level->first->children[i], level->second, gen, cutters);

    // Only what they can touch has to be cut. The boxes are sorted from left to right, so
    // that not all of them have to be compared.
    const auto boxesOf = [](auto begin, auto end) {
        std::vector<manifold::Box> boxes;
        for (auto it = begin; it != end; ++it)
            boxes.push_back(it->BoundingBox());
        std::sort(boxes.begin(), boxes.end(),
                  [](const auto& p, const auto& q) { return p.min.x < q.min.x; });
        return boxes;
    };
    const auto touches = [](const manifold::Manifold& solid,
                            const std::vector<manifold::Box>& boxes) {
        const manifold::Box box = solid.BoundingBox();
        for (const manifold::Box& other : boxes) {
            if (other.min.x > box.max.x)
                break;
            if (box.DoesOverlap(other))
                return true;
        }
        return false;
    };
    const auto cutterBoxes = boxesOf(cutters.begin(), cutters.end());
    const auto cut =
        std::stable_partition(parts.begin() + first, parts.end(),
                              [&](const auto& part) { return !touches(part, cutterBoxes); });
    if (cut == parts.end())
        return;
    std::vector<manifold::Manifold> solids(cut, parts.end());
    parts.erase(cut, parts.end());
    const auto solidBoxes = boxesOf(solids.begin(), solids.end());
    cutters.erase(std::remove_if(cutters.begin(), cutters.end(),
                                 [&](const auto& cutter) { return !touches(cutter, solidBoxes); }),
                  cutters.end());
    manifold::Manifold result =
        withoutNoise(checkStatus(unite(solids) - unite(cutters), booleanOpName(b.op)));
    if (!result.IsEmpty())
        parts.push_back(std::move(result));
}

manifold::Manifold MeshEvaluator::uniteSolids(const std::vector<CsgNodePtr>& children,
                                              const PrimitiveGen& gen) {
    std::vector<manifold::Manifold> parts;
    for (const auto& child : children)
        addParts(*child, glm::dmat4{1.0}, gen, parts);
    return unite(parts);
}

// Whether it moves 2D shapes only within their plane. Others are applied to each shape, after
// all that's around them: tilted by 90 degrees and back, nothing would be left in between.
static bool isFlat(const glm::dmat4& m) {
    return m[0][2] == 0.0 && m[1][2] == 0.0 && m[2][0] == 0.0 && m[2][1] == 0.0;
}

void MeshEvaluator::addShapes(const CsgNode& node, const glm::dmat4& transform,
                              const PrimitiveGen& gen,
                              std::vector<manifold::CrossSection>& shapes) {
    const auto* b = std::get_if<CsgBoolean>(&node);
    if (!b || b->op != CsgBoolean::Op::Union) {
        shapes.push_back(getChildCrossSection(node, transform, gen));
        return;
    }
    const glm::dmat4 toParent = transform * b->transform;
    if (isMovedAsOne(*b) && isFlat(toParent)) {
        shapes.push_back(apply2DTransform(uniteShapes(b->children, gen), toParent));
        return;
    }
    for (const auto& child : b->children)
        addShapes(*child, toParent, gen, shapes);
}

manifold::CrossSection MeshEvaluator::uniteShapes(const std::vector<CsgNodePtr>& children,
                                                  const PrimitiveGen& gen) {
    std::vector<manifold::CrossSection> shapes;
    for (const auto& child : children)
        addShapes(*child, glm::dmat4{1.0}, gen, shapes);
    return combine(shapes, manifold::OpType::Add);
}

// The factor by which resize() scales each axis of a shape with the given extent, of
// which it only looks at the first `dims` axes.
//
// Matches real OpenSCAD's GeometryUtils::getResizeTransform() exactly
// (confirmed against a live export — docs/roadmap.md, issue #88's
// resize-tests.scad corpus mismatch: `resize([-5,0,0])` leaves the
// shape completely unresized in real OpenSCAD, not scaled by |-5|):
// (1) an axis is only "explicitly resized" when newsize is *strictly
// positive*, not merely non-zero — a negative newsize is ignored, not scaled
// by its magnitude; (2) `auto=`'s scale factor is the scale of whichever axis
// has the largest *raw* newsize value (which may itself default to 1.0
// if that axis isn't itself >0), not the largest *scale factor* among
// the explicitly-resized axes — those two only coincide when extents
// happen to be uniform across axes.
static std::array<double, 3> resizeScale(const CsgResize& r, const std::array<double, 3>& extent,
                                         std::size_t dims) {
    const std::array<double, 3> newsize{r.newX, r.newY, r.newZ};
    const std::array<bool, 3> autosize{r.autoX, r.autoY, r.autoZ};

    std::array<double, 3> scale{1.0, 1.0, 1.0};
    std::size_t maxdim = 0;
    for (std::size_t i = 0; i < dims; ++i) {
        if (newsize[i] > newsize[maxdim])
            maxdim = i;
        if (newsize[i] > 0.0 && extent[i] > 1e-9)
            scale[i] = newsize[i] / extent[i];
    }
    const double autoscale = scale[maxdim];
    for (std::size_t i = 0; i < dims; ++i)
        if (autosize[i] && newsize[i] <= 0.0)
            scale[i] = autoscale;
    return scale;
}

// ---------------------------------------------------------------------------
// getChildCrossSection — recursively build a CrossSection from a 2-D subtree.
// Handles CsgLeaf (2-D kinds), CsgBoolean and CsgResize (of 2-D children),
// CsgOffset (grow/shrink), and CsgProjection (3-D → 2-D).
// 3-D leaves produce an empty CrossSection.
// ---------------------------------------------------------------------------
manifold::CrossSection MeshEvaluator::getChildCrossSection(const CsgNode& node,
                                                           const glm::dmat4& transform,
                                                           const PrimitiveGen& gen) {
    return std::visit(
        [&](const auto& n) -> manifold::CrossSection {
            const glm::dmat4 toParent = transform * n.transform;
            using T = std::decay_t<decltype(n)>;

            if constexpr (std::is_same_v<T, CsgLeaf>) {
                // Apply the 2-D portion of the accumulated transform so that
                // translate/rotate applied to 2-D children is respected.
                return apply2DTransform(gen.generateCrossSection(n), toParent);
            } else if constexpr (std::is_same_v<T, CsgBoolean>) {
                if (n.children.empty())
                    return {};
                if (n.op == CsgBoolean::Op::Hull) {
                    std::vector<manifold::CrossSection> children;
                    children.reserve(n.children.size());
                    for (const auto& child : n.children)
                        children.push_back(getChildCrossSection(*child, glm::dmat4{1.0}, gen));
                    return apply2DTransform(manifold::CrossSection::Hull(children), toParent);
                }
                std::vector<manifold::CrossSection> shapes;
                if (n.op == CsgBoolean::Op::Union) {
                    addShapes(node, transform, gen, shapes);
                    return combine(shapes, manifold::OpType::Add);
                }
                // The result is moved, if possible, and else the children
                const bool isLast = n.op == CsgBoolean::Op::Minkowski || isFlat(toParent);
                const glm::dmat4 before = isLast ? glm::dmat4{1.0} : toParent;
                const glm::dmat4 after = isLast ? toParent : glm::dmat4{1.0};
                shapes.push_back(getChildCrossSection(*n.children[0], before, gen));
                for (std::size_t i = 1; i < n.children.size(); ++i) {
                    if (n.op == CsgBoolean::Op::Difference)
                        addShapes(*n.children[i], before, gen, shapes);
                    else
                        shapes.push_back(getChildCrossSection(*n.children[i], before, gen));
                }
                manifold::CrossSection result = shapes[0];
                if (n.op == CsgBoolean::Op::Difference) {
                    result = combine(shapes, manifold::OpType::Subtract);
                } else if (n.op == CsgBoolean::Op::Intersection) {
                    result = combine(shapes, manifold::OpType::Intersect);
                } else {
                    for (std::size_t i = 1; i < shapes.size(); ++i)
                        result = minkowskiSum(result, shapes[i]);
                }
                return apply2DTransform(result, after);
            } else if constexpr (std::is_same_v<T, CsgOffset>) {
                const std::size_t offsetsBefore = m_roundOffsets;
                manifold::CrossSection cs = uniteShapes(n.children, gen);

                auto getP = [&](const std::string& k, double def) -> double {
                    auto it = n.params.find(k);
                    return (it != n.params.end()) ? it->second : def;
                };

                if (n.params.count("r")) {
                    double r = getP("r", 0.0);
                    int segs =
                        resolveSegments(std::abs(r), getP("$fn", gen.globalFn),
                                        getP("$fa", gen.globalFa), getP("$fs", gen.globalFs));
                    cs = offsetRound(cs, r, segs);
                    // A corner that has been rounded before gets twice as many points every time,
                    // which are soon closer together than anyone could see.
                    if (m_roundOffsets++ != offsetsBefore) {
                        constexpr double kMaxError = 1e-5;
                        const double arcError =
                            std::abs(r) * (1.0 - std::cos(std::numbers::pi / std::max(segs, 3)));
                        cs = withFastSweep(cs, [&](const manifold::CrossSection& shape) {
                            return shape.Simplify(std::min(kMaxError, arcError / 10.0));
                        });
                    }
                } else if (n.params.count("delta")) {
                    double delta = getP("delta", 0.0);
                    bool chamfer = getP("chamfer", 0.0) != 0.0;
                    cs = withFastSweep(cs, [&](const manifold::CrossSection& shape) {
                        // OpenSCAD's chamfer cuts a corner at distance delta from the
                        // original one, which is Clipper's Square join (Bevel cuts
                        // deeper). Without it, corners extend to a point however sharp
                        // they are, so the miter limit has to be out of reach: the
                        // default of 2 squares off anything under 60 degrees.
                        constexpr double kMiterLimit = 1e6;
                        return shape.Offset(delta,
                                            chamfer ? manifold::CrossSection::JoinType::Square
                                                    : manifold::CrossSection::JoinType::Miter,
                                            kMiterLimit);
                    });
                }

                return apply2DTransform(cs, toParent);
            } else if constexpr (std::is_same_v<T, CsgProjection>) {
                if (n.children.empty())
                    return {};

                // Union all 3-D children (each already carries its own local
                // transform from CsgEvaluator) into one solid, then flatten it.
                const manifold::Manifold solid = uniteSolids(n.children, gen);

                manifold::Polygons polys = n.cut ? solid.Slice(0.0) : solid.Project();
                auto cs = polys.empty()
                              ? manifold::CrossSection{}
                              : makeCrossSection(polys, manifold::CrossSection::FillRule::EvenOdd);
                return apply2DTransform(cs, toParent);
            } else if constexpr (std::is_same_v<T, CsgExtrusion>) {
                // Nested extrusion (e.g. linear_extrude() rotate_extrude()
                // square(); ...) — realize the inner extrusion to its actual
                // 3-D solid (evalExtrusion() already bakes that node's own
                // transform into it), then flatten it to a silhouette exactly
                // like CsgProjection's cut=false case above, so the outer
                // extrude re-extrudes a well-defined 2-D shape instead of the
                // geometry being silently dropped.
                manifold::Manifold inner = transformed(evalExtrusion(n, gen), transform);
                manifold::Polygons polys = inner.Project();
                return polys.empty()
                           ? manifold::CrossSection{}
                           : makeCrossSection(polys, manifold::CrossSection::FillRule::EvenOdd);
            } else {
                const manifold::CrossSection cs = uniteShapes(n.children, gen);
                if (cs.IsEmpty())
                    return {};
                const auto size = cs.Bounds().Size();
                const auto scale = resizeScale(n, {size.x, size.y, 0.0}, 2);
                return apply2DTransform(cs.Scale({scale[0], scale[1]}), toParent);
            }
        },
        node);
}

// Mirrors a profile across the Y axis. Negating x also reverses the winding of
// each polygon, so the vertex order is reversed too: solids built from it would
// otherwise come out inside-out (negative volume).
static void mirrorX(manifold::Polygons& polys) {
    for (auto& poly : polys) {
        for (auto& pt : poly)
            pt.x = -pt.x;
        std::reverse(poly.begin(), poly.end());
    }
}

// As extrude(), but it builds the mesh itself. With a twist, the sides consist of quads that
// aren't flat, and it matters which diagonal divides them into triangles. This is the
// shorter one, as in OpenSCAD. If both have the same length, because the edge points at the
// axis, it's the one that makes the polygon (or hole) larger. Manifold's Extrude() always
// takes the same one, with which long walls bulge out if there are few slices.
static manifold::Manifold extrudeLayers(const manifold::Polygons& polys, double height,
                                        int numSlices, double twist, manifold::vec2 scaleTop) {
    scaleTop = {std::max(scaleTop.x, 0.0), std::max(scaleTop.y, 0.0)};
    // Then the last layer is one point for each polygon.
    const bool isCone = scaleTop.x == 0.0 && scaleTop.y == 0.0;

    manifold::MeshGL64 mesh;
    mesh.numProp = 3;
    std::size_t layerSize = 0;
    for (const auto& poly : polys)
        layerSize += poly.size();
    const auto slices = static_cast<std::size_t>(numSlices);
    mesh.vertProperties.reserve((slices + 1) * layerSize * 3);
    mesh.triVerts.reserve((2 * slices + 2) * layerSize * 3);

    const auto vertex = [&](std::size_t i) {
        const double* v = &mesh.vertProperties[i * 3];
        return manifold::vec3(v[0], v[1], v[2]);
    };
    const auto addTriangle = [&](std::size_t a, std::size_t b, std::size_t c) {
        mesh.triVerts.insert(mesh.triVerts.end(), {a, b, c});
    };

    for (std::size_t layer = 0; layer <= slices; ++layer) {
        const double t = static_cast<double>(layer) / numSlices;
        const double angle = twist * t;
        const double c = manifold::cosd(angle);
        const double s = manifold::sind(angle);
        const double sx = 1.0 + (scaleTop.x - 1.0) * t, sy = 1.0 + (scaleTop.y - 1.0) * t;
        if (layer == slices && isCone)
            break;
        for (const auto& poly : polys)
            for (const auto& pt : poly) {
                // Turned first, then scaled, as in OpenSCAD
                mesh.vertProperties.insert(
                    mesh.vertProperties.end(),
                    {sx * (c * pt.x - s * pt.y), sy * (s * pt.x + c * pt.y), height * t});
            }
    }

    std::size_t first = 0; // the polygon's first point in its layer
    for (std::size_t p = 0; p < polys.size(); ++p) {
        const std::size_t n = polys[p].size();
        double area = 0.0; // twice that, and negative for a hole
        for (std::size_t i = 0; i < n; ++i)
            area += manifold::la::cross(polys[p][i], polys[p][(i + 1) % n]);
        for (std::size_t layer = 0; layer < slices; ++layer) {
            const std::size_t below = layer * layerSize + first, above = below + layerSize;
            for (std::size_t i = 0; i < n; ++i) {
                const std::size_t j = (i + 1) % n;
                if (isCone && layer + 1 == slices) {
                    addTriangle(below + i, below + j, slices * layerSize + p);
                    continue;
                }
                const auto a = vertex(below + i), b = vertex(below + j);
                const auto c = vertex(above + j), d = vertex(above + i);
                const double ac = manifold::la::length2(c - a);
                const double bd = manifold::la::length2(d - b);
                bool useAC = ac < bd;
                if (std::fabs(ac - bd) <= 1e-6 * (ac + bd)) {
                    // Whether the ridge between a and c is above the plane through the others
                    const bool bulgesOut =
                        manifold::la::dot(manifold::la::cross(b - a, c - a), d - a) < 0.0;
                    useAC = bulgesOut == (area > 0.0);
                }
                if (useAC) {
                    addTriangle(below + i, below + j, above + j);
                    addTriangle(below + i, above + j, above + i);
                } else {
                    addTriangle(below + i, below + j, above + i);
                    addTriangle(below + j, above + j, above + i);
                }
            }
        }
        first += n;
    }
    if (isCone)
        for (std::size_t p = 0; p < polys.size(); ++p)
            mesh.vertProperties.insert(mesh.vertProperties.end(), {0.0, 0.0, height});

    // The profile has the same triangles at both ends.
    for (const auto& triangle : triangulate(polys)) {
        const auto a = static_cast<std::size_t>(triangle[0]);
        const auto b = static_cast<std::size_t>(triangle[1]);
        const auto c = static_cast<std::size_t>(triangle[2]);
        addTriangle(a, c, b);
        if (!isCone)
            addTriangle(slices * layerSize + a, slices * layerSize + b, slices * layerSize + c);
    }
    return manifold::Manifold(mesh);
}

static manifold::Manifold extrude(const manifold::Polygons& polys, double height, int numSlices,
                                  double twist, manifold::vec2 scaleTop) {
    std::size_t points = 0;
    for (const auto& poly : polys)
        points += poly.size();
    // A straight side consists of flat quads, for which Manifold's own function will do. But
    // that one is slow for large profiles.
    const bool isStraight = twist == 0.0 && scaleTop.x == scaleTop.y;
    if (isStraight && points < kLargeOutline)
        return manifold::Manifold::Extrude(polys, height, numSlices - 1, 0.0, scaleTop);
    return extrudeLayers(polys, height, numSlices, twist, scaleTop);
}

bool MeshEvaluator::isTooLarge(const manifold::CrossSection& cs, const std::string& context) {
    if (cs.NumVert() <= kMaxOutlinePoints)
        return false;
    chisel::lang::Diagnostic d;
    d.level = chisel::lang::DiagLevel::Error;
    d.message = context + ": the outline has " + std::to_string(cs.NumVert()) +
                " points, more than the limit of " + std::to_string(kMaxOutlinePoints) +
                "; rendered as empty";
    m_diags.push_back(std::move(d));
    return true;
}

int MeshEvaluator::limitSteps(int count, std::size_t profilePoints, const char* what) {
    const int limit = maxExtrusionSteps(profilePoints);
    if (count <= limit)
        return count;
    chisel::lang::Diagnostic d;
    d.level = chisel::lang::DiagLevel::Warning;
    d.message = std::string(what) + " is limited to " + std::to_string(limit) +
                ", because the profile has " + std::to_string(profilePoints) + " points";
    m_diags.push_back(std::move(d));
    return limit;
}

// ---------------------------------------------------------------------------
// evalExtrusion — convert a CsgExtrusion node to a 3-D Manifold
// ---------------------------------------------------------------------------
manifold::Manifold MeshEvaluator::evalExtrusion(const CsgExtrusion& e,
                                                  const PrimitiveGen& gen) {
    // Build the unified 2-D cross-section from all children
    const manifold::CrossSection cs = uniteShapes(e.children, gen);
    const std::string call =
        e.kind == CsgExtrusion::Kind::Linear ? "linear_extrude()" : "rotate_extrude()";
    if (cs.IsEmpty() || isTooLarge(cs, call))
        return {};

    auto getP = [&](const std::string& k, double def) -> double {
        auto it = e.params.find(k);
        return (it != e.params.end()) ? it->second : def;
    };

    const double fn = getP("$fn", gen.globalFn);
    const double fa = getP("$fa", gen.globalFa);
    const double fs = getP("$fs", gen.globalFs);

    manifold::Manifold result;

    if (e.kind == CsgExtrusion::Kind::Linear) {
        // OpenSCAD's default linear_extrude() height is 100, not 1 —
        // confirmed against real OpenSCAD's STL output for
        // linear_extrude(v=[3,2,5]) square([10,10]) (no height given):
        // volume 10000, i.e. a 10x10 profile times height 100 (docs/
        // roadmap.md v3.9).
        double height = getP("height", getP("h", getP("_pos0", 100.0)));
        // Like a primitive without a height; Manifold would report an error.
        if (static_cast<float>(height) <= 0.0f)
            return {};
        double twist  = -getP("twist",  0.0); // OpenSCAD uses left-hand rule; Manifold uses right-hand
        const double scaleX = getP("scale_x", 1.0);
        const double scaleY = getP("scale_y", 1.0);
        double slices = getP("slices", 0.0);
        // Divisions are only needed where the sides are curved: with a twist, or if x and y
        // are scaled differently. A plain scale taper works correctly with 0 divisions.
        // With both, the larger number counts. OpenSCAD only looks at the twist then, which
        // is far too coarse if that is small.
        // An explicit slices=... always wins over the $fn/$fa/$fs-derived one —
        // it's OpenSCAD's dedicated knob for this and should be honored even
        // when the caller also set $fn for an unrelated reason (e.g. a
        // sibling circle() in the same file).
        const manifold::Polygons polys = cs.ToPolygons();
        int numSlices = 1;
        if (slices > 0.0)
            numSlices = std::max(1, toResolutionCount(slices));
        else if (twist != 0.0 || scaleX != scaleY) {
            double r = 0.0, length = 0.0;
            for (const auto& poly : polys)
                for (const auto& pt : poly) {
                    r = std::max(r, std::hypot(pt.x, pt.y));
                    length = std::max(
                        length, std::hypot(pt.x * (scaleX - 1.0), pt.y * (scaleY - 1.0), height));
                }
            if (twist != 0.0)
                numSlices = resolveTwistSlices(r, height, twist, fn, fa, fs);
            if (scaleX != scaleY)
                numSlices = std::max(numSlices, resolveScaleSlices(length, fn, fs));
        }
        numSlices = limitSteps(numSlices, cs.NumVert(), "linear_extrude(): the number of slices");
        bool   center = (getP("center", 0.0) != 0.0);

        result = extrude(polys, height, numSlices, twist, {scaleX, scaleY});

        if (center)
            result = result.Translate({0.0, 0.0, -height * 0.5});
    } else {
        // rotate_extrude — angle resolution matches real OpenSCAD's own
        // (RotateExtrudeNode::instantiate/rotateextrude.cc, verified against
        // a live 2021.01 binary): a missing, non-finite (NaN/+-Inf), or
        // out-of-(-360,360] angle all fall back to a full 360° revolution.
        // Confirmed against rotate_extrude-angle.scad's corpus cases, which
        // exercise exactly these edges (unspecified, 0/0, 1/0, -1/0, 360,
        // -360, 1000, -1000).
        double angle = getP("angle", 360.0);
        if (!std::isfinite(angle) || angle <= -360.0 || angle > 360.0)
            angle = 360.0;

        // angle=0 is a distinct case from "unspecified"/"out of range" —
        // real OpenSCAD's rotatePolygon() returns no geometry at all for it
        // (not a degenerate zero-volume sweep), matching
        // rotate_extrude-angle.scad's own "// show nothing" comment on its
        // angle=0 case.
        if (angle == 0.0) return {};

        manifold::Polygons polys = cs.ToPolygons();

        // Real OpenSCAD only rejects a profile that *straddles* the
        // rotation axis (points strictly on both sides) — a profile lying
        // entirely on the -X side is valid, it just revolves mirrored back
        // onto +X (confirmed against rotate_extrude-tests.scad's "Object in
        // negative X" case, translate([-20,0]) square(10)). This used to
        // reject *any* point with x<0, including profiles entirely on the
        // negative side.
        // minX/maxX are deliberately seeded at 0.0, not the true extremes —
        // matching real OpenSCAD's own rotatePolygon() (GeometryEvaluator.cc
        // in the 2021.01 oracle this was verified against), which does the
        // same (`double min_x = 0; double max_x = 0;` before the same
        // fmin/fmax scan). This isn't an oversight there: it means a profile
        // that never touches the axis gets its segment-count radius (below)
        // measured as the axis-to-far-edge distance, not the profile's own
        // width — confirmed against a live 2021.01 binary, which uses 24
        // segments (not the "true extent"-implied 16) for
        // rotate_extrude(a=-45) applied to a profile spanning x=[16,26] (a
        // width of 10, but 26 measured from the axis).
        constexpr double kAxisEps = 1e-4;
        double minX = 0.0, maxX = 0.0;
        for (const auto& poly : polys) {
            for (const auto& pt : poly) {
                minX = std::min(minX, static_cast<double>(pt.x));
                maxX = std::max(maxX, static_cast<double>(pt.x));
            }
        }

        if (minX < -kAxisEps && maxX > kAxisEps) {
            chisel::lang::Diagnostic d;
            d.level   = chisel::lang::DiagLevel::Error;
            d.message = "rotate_extrude(): profile crosses the rotation axis "
                        "(all points must have the same X sign); geometry skipped";
            m_diags.push_back(std::move(d));
            return {};
        }

        // Manifold's own Revolve() only keeps x>=0 geometry (it silently
        // clips away anything with x<0 rather than mirroring it), so a
        // profile entirely on the -X side must be mirrored onto +X before
        // handing it off. Revolving the mirrored profile through the same
        // angle and then rotating the result 180° about Z reproduces the
        // original sweep: (x*cos(a), x*sin(a)) for x<0 is identical to
        // ((-x)*cos(a+180), (-x)*sin(a+180)) for -x>0. Negating x alone
        // mirrors (and thus reverses the winding of) each polygon, which
        // mirrorX() accounts for.
        bool mirrored = minX < -kAxisEps;
        if (mirrored)
            mirrorX(polys);
        // Segment count uses (0-seeded) maxX-minX as the radius proxy,
        // matching real OpenSCAD's Calc::get_fragments_from_r(max_x-min_x,
        // ...) exactly — not a fixed stand-in radius (this used to be a
        // hardcoded 10.0). Computed from the pre-mirror min/max: negating
        // every x negates and swaps min/max, so this span is the same
        // either way — no need to branch on `mirrored` here.
        double radius = maxX - minX;
        int segs = resolveSegments(radius, fn, fa, fs);
        // Real OpenSCAD scales that full-circle count down for a partial
        // sweep (floor, matching OpenSCAD's own minimum of 1) rather than
        // tessellating the whole arc at full-circle density — passing the
        // full-circle count straight through to Revolve() (as this used to)
        // over-tessellates any angle<360 sweep relative to real OpenSCAD's
        // actual output. The floor is 3, not 1: Manifold::Revolve() only
        // honors an explicit circularSegments > 2, silently falling back to
        // its own internal auto-quality segment count (built from a default
        // it knows nothing about our angle/profile) for 0/1/2 — which
        // produced degenerate/empty geometry here for a small-enough angle,
        // not just an imprecise tessellation.
        segs = std::max(3, static_cast<int>(segs * std::fabs(angle) / 360.0));
        segs = std::max(3, limitSteps(segs, cs.NumVert(),
                                      "rotate_extrude(): the number of segments"));

        // Manifold::Revolve() winds its side faces correctly for a
        // positive sweep but comes out inside-out (negative volume) for a
        // literal negative revolveDegrees, so always sweep by the positive
        // magnitude and mirror the *result* across the XZ plane (Y -> -Y)
        // for an originally-negative angle instead: revolving a profile
        // point through angle -A gives (x*cos(-A), x*sin(-A), y) =
        // (x*cos(A), -x*sin(A), y), i.e. exactly the +A sweep with Y
        // negated. Manifold's Mirror() (unlike Revolve()) is a generic
        // transform and keeps winding correct on its own.
        result = manifold::Manifold::Revolve(polys, segs, std::fabs(angle));
        if (angle < 0.0)
            result = result.Mirror({0.0, 1.0, 0.0});

        // OpenSCAD starts a full turn on the opposite side, at -X. That only
        // shows with an odd number of segments.
        if (mirrored != (angle == 360.0))
            result = result.Rotate(0.0, 0.0, 180.0);
    }

    // Manifold drops what is thinner than its tolerance, which grows with the size.
    if (result.Status() == manifold::Manifold::Error::NoError && result.IsEmpty()) {
        chisel::lang::Diagnostic d;
        d.level = chisel::lang::DiagLevel::Error;
        d.message = call + ": the shape is too thin for its size to be built; rendered as empty";
        m_diags.push_back(std::move(d));
        return {};
    }

    return checkStatus(transformed(result, e.transform), call);
}

// ---------------------------------------------------------------------------
// evalResize — union the children, measure their bounding box, and scale to
// match newsize (see CsgResize's doc comment in CsgNode.h for why this can't
// be resolved at CsgEvaluator time the way scale() is).
// ---------------------------------------------------------------------------
manifold::Manifold MeshEvaluator::evalResize(const CsgResize& r, const PrimitiveGen& gen) {
    if (r.children.empty()) return {};

    manifold::Manifold result = uniteSolids(r.children, gen);

    const manifold::Box box = result.BoundingBox();
    const auto scale =
        resizeScale(r, {box.max.x - box.min.x, box.max.y - box.min.y, box.max.z - box.min.z}, 3);
    result = result.Scale({scale[0], scale[1], scale[2]});

    return checkStatus(transformed(result, r.transform), "resize()");
}

} // namespace chisel::csg
