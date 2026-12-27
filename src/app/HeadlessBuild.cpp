#include "HeadlessBuild.h"

#include "csg/CsgEvaluator.h"
#include "csg/MeshEvaluator.h"
#include "csg/Solids.h"
#include "export/StlExporter.h"
#include "lang/Interpreter.h"
#include "lang/SourceLoader.h"
#include "util/LibraryDirs.h"
#include "util/PathUtf8.h"
#include "util/Stack.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <glm/glm.hpp>
#include <manifold/manifold.h>
#include <new>
#include <spdlog/spdlog.h>

namespace chisel::app {

// ---------------------------------------------------------------------------
// Helper: Manifold mesh → flat-shaded vertex/index buffers
//
// `tint` is baked into every vertex so a single draw call can render roots
// with different color() tints (color() is a whole-root attribute — see
// nodeColor() in CsgNode.h — since Manifold's boolean ops merge geometry
// from a subtree's children into one mesh with no per-part identity left).
// ---------------------------------------------------------------------------
static void manifoldToMesh(const manifold::Manifold& m, const glm::vec3& tint,
                           std::vector<render::Vertex>& verts, std::vector<uint32_t>& indices) {
    verts.clear();
    indices.clear();

    auto mesh = m.GetMeshGL();
    size_t triCount = mesh.triVerts.size() / 3;
    verts.reserve(triCount * 3);
    indices.reserve(triCount * 3);

    for (size_t t = 0; t < triCount; ++t) {
        uint32_t i0 = mesh.triVerts[t * 3 + 0];
        uint32_t i1 = mesh.triVerts[t * 3 + 1];
        uint32_t i2 = mesh.triVerts[t * 3 + 2];

        auto vp = [&](uint32_t i) {
            return glm::vec3(mesh.vertProperties[i * mesh.numProp + 0],
                             mesh.vertProperties[i * mesh.numProp + 1],
                             mesh.vertProperties[i * mesh.numProp + 2]);
        };

        glm::vec3 p0 = vp(i0), p1 = vp(i1), p2 = vp(i2);
        // In double precision, so that only a triangle without an area has none.
        const glm::dvec3 d0(p0);
        const glm::dvec3 cross = glm::cross(glm::dvec3(p1) - d0, glm::dvec3(p2) - d0);
        const double length = glm::length(cross);
        const glm::vec3 n = length > 0.0 ? glm::vec3(cross / length) : glm::vec3(0, 0, 1);

        uint32_t base = static_cast<uint32_t>(verts.size());
        verts.push_back({p0, n, tint});
        verts.push_back({p1, n, tint});
        verts.push_back({p2, n, tint});
        indices.push_back(base);
        indices.push_back(base + 1);
        indices.push_back(base + 2);
    }
}

// Whether any two of the meshes might share some space: their bounding boxes
// overlap or touch, apart from rounding errors.
static bool anyBoxesTouch(const std::vector<manifold::Manifold>& meshes) {
    std::vector<manifold::Box> boxes;
    boxes.reserve(meshes.size());
    for (const auto& m : meshes)
        if (!m.IsEmpty()) {
            boxes.push_back(m.BoundingBox());
            const double tolerance = csg::toleranceFor(boxes.back());
            boxes.back().min -= manifold::vec3(tolerance);
            boxes.back().max += manifold::vec3(tolerance);
        }
    // Sorted by x, so that each box is only compared with the few that begin
    // before it ends.
    std::sort(boxes.begin(), boxes.end(),
              [](const auto& a, const auto& b) { return a.min.x < b.min.x; });
    for (std::size_t i = 0; i < boxes.size(); ++i)
        for (std::size_t j = i + 1; j < boxes.size() && boxes[j].min.x <= boxes[i].max.x; ++j)
            if (boxes[i].DoesOverlap(boxes[j]))
                return true;
    return false;
}

// The pipeline itself. Whatever it throws is reported by runBuild(), together with
// the diagnostics that are in `result` by then.
static void runBuildSteps(BuildResult& result, const std::filesystem::path& path,
                          const ViewportState& viewport, const BuildOptions& options,
                          csg::MeshCache& cache, const ProgressFn& onProgress,
                          const AbortFn& shouldAbort) {
    using Clock = std::chrono::steady_clock;
    auto t0 = Clock::now();
    auto elapsedMs = [&] {
        return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    };
    auto aborted = [&] { return shouldAbort && shouldAbort(); };
    auto progress = [&](BuildPhase p) {
        if (onProgress)
            onProgress(p);
    };

    // ---- Phase: Parsing ----
    progress(BuildPhase::Parsing);
    spdlog::info("[mesh] Parsing {}", chisel::util::pathToUtf8(path));

    // Reads the root file, lexes/parses it, and recursively resolves any
    // include<>/use<> directives (in it or its includes) into one merged
    // ParseResult — see SourceLoader.h. Lex/parse-time diagnostics from every
    // file visited already carry their own filePath directly; loaded.files
    // (below, threaded into csgEval.fileTable) additionally lets eval-time
    // diagnostics (assert()/import()/surface()/text() errors) resolve their
    // AST node's SourceLoc::fileId back to a filePath the same way, so
    // DiagnosticsPanel's jump-to-file works across files for both.
    lang::LoadedSource loaded = lang::loadSource(path, util::libraryDirs());
    auto& ast = loaded.result;
    result.files = std::move(loaded.dependencies);

    bool hasError = false;
    for (const auto& d : loaded.diagnostics)
        if (d.level == lang::DiagLevel::Error) {
            hasError = true;
            break;
        }

    // Not only after an error: warnings (e.g. about unknown arguments) are
    // reported for a build that succeeds, too.
    result.diags = std::move(loaded.diagnostics);

    if (hasError) {
        result.errorMsg = "Parse errors";
        progress(BuildPhase::Error);
        return;
    }

    if (aborted())
        return;

    // ---- Phase: Evaluating CSG ----
    progress(BuildPhase::Evaluating);
    csg::CsgEvaluator csgEval;
    csgEval.baseDir = path.parent_path(); // for import()'s relative paths
    csgEval.fileTable =
        &loaded.files; // per-file diagnostics + relative-path resolution across include/use

    // Full evaluate() overload (rather than the convenience one) so $vpr/
    // $vpt/$vpd/$vpf reflect the caller-supplied viewport.
    lang::Interpreter interp;
    interp.baseDir = csgEval.baseDir;
    interp.fileTable = csgEval.fileTable;
    interp.setViewport(viewport.vpr[0], viewport.vpr[1], viewport.vpr[2], viewport.vpt[0],
                        viewport.vpt[1], viewport.vpt[2], viewport.vpd, viewport.vpf);
    interp.loadFunctions(ast);
    interp.loadAssignments(ast);
    auto scene = csgEval.evaluate(ast, interp);

    result.files.insert(result.files.end(), scene.files.begin(), scene.files.end());

    // 2D shapes aren't part of the model, but should be visible.
    const auto flat = std::stable_partition(
        scene.roots.begin(), scene.roots.end(),
        [](const csg::CsgNodePtr& root) { return !csg::dimensionsOf(*root).only2D(); });
    scene.backgroundRoots.insert(scene.backgroundRoots.end(), flat, scene.roots.end());
    scene.roots.erase(flat, scene.roots.end());

    // Forward echo() output as Info diagnostics
    for (const auto& msg : scene.echoMessages) {
        lang::Diagnostic d;
        d.level = lang::DiagLevel::Info;
        d.message = msg;
        result.diags.push_back(std::move(d));
    }
    // Forward assert() failures and other runtime errors and warnings
    for (auto& d : scene.evalDiags)
        result.diags.push_back(std::move(d));

    if (aborted())
        return;

    // ---- Phase: Meshing (Manifold — the slow part) ----
    progress(BuildPhase::Meshing);
    csg::MeshEvaluator meshEval(cache);
    meshEval.useManifoldSphere = options.useManifoldSphere;
    const std::vector<manifold::Manifold> rootMeshes = meshEval.evaluate(scene);
    for (auto& d : meshEval.diagnostics())
        result.diags.push_back(d);

    if (aborted())
        return;

    // ---- Phase: Converting to vertex buffers ----
    progress(BuildPhase::Converting);

    // Each root is converted independently and appended — this keeps objects
    // that are spatially inside other objects visible (no boolean union across roots).
    std::vector<uint32_t> rootVertStart; // per-root start index into result.verts
    rootVertStart.reserve(rootMeshes.size());

    // Background ('%') roots, and 2D ones, were appended after the real ones by
    // MeshEvaluator::evaluate() — see CsgScene::backgroundRoots. They're
    // meshed and rendered like any other root, but excluded from volume/
    // surface-area/triangle stats and from the STL-exportable index range,
    // since OpenSCAD's '%' explicitly means "reference only, not the model."
    for (std::size_t ri = 0; ri < rootMeshes.size(); ++ri) {
        const bool isBackground = ri >= scene.roots.size();
        const auto& m = rootMeshes[ri];
        rootVertStart.push_back(static_cast<uint32_t>(result.verts.size()));

        const csg::CsgNode& srcNode =
            isBackground ? *scene.backgroundRoots[ri - scene.roots.size()] : *scene.roots[ri];
        const csg::ColorAttr& rootColor = csg::nodeColor(srcNode);
        const glm::vec3 tint =
            rootColor.has ? glm::vec3(rootColor.value) : render::kDefaultVertexColor;

        std::vector<render::Vertex> verts;
        std::vector<uint32_t> indices;
        manifoldToMesh(m, tint, verts, indices);

        // Offset indices by the current vertex count before appending
        const auto base = static_cast<uint32_t>(result.verts.size());
        for (auto& idx : indices)
            idx += base;

        result.verts.insert(result.verts.end(), verts.begin(), verts.end());
        result.indices.insert(result.indices.end(), indices.begin(), indices.end());

        if (ri + 1 == scene.roots.size())
            result.realIndexCount = static_cast<uint32_t>(result.indices.size());
    }
    if (scene.backgroundRoots.empty())
        result.realIndexCount = static_cast<uint32_t>(result.indices.size());

    // ---- The model as a whole: the union of the roots ----
    // OpenSCAD has an implicit union() around the file. The roots are only merged
    // for the statistics and the export, and only if it can make a difference.
    std::vector<manifold::Manifold> model = meshEval.model(); // empty ones may be missing
    if (aborted())
        return;
    if (model.size() < scene.roots.size() || anyBoxesTouch(model)) {
        manifold::Manifold merged = csg::unite(model);
        if (merged.Status() == manifold::Manifold::Error::NoError) {
            manifoldToMesh(merged, render::kDefaultVertexColor, result.mergedVerts,
                           result.mergedIndices);
            model.assign(1, std::move(merged));
        } else {
            lang::Diagnostic warn;
            warn.level = lang::DiagLevel::Warning;
            warn.message = "Overlapping top-level objects could not be merged; volume, area and "
                           "STL export count them separately";
            result.diags.push_back(std::move(warn));
        }
    }
    for (const auto& m : model) {
        result.volume += m.Volume();
        result.surfaceArea += m.SurfaceArea();
        result.triCount += static_cast<uint32_t>(m.NumTri());
        result.vertCount += static_cast<uint32_t>(m.NumVert());
    }

    // ---- Optional: pairwise overlap detection ----
    // Background ('%') roots are deliberately excluded: overlapping a
    // reference/ghost object with the real model is the entire point of '%',
    // not a mistake worth warning about.
    if (options.warnOverlappingRoots && scene.roots.size() > 1) {
        // Compute per-root AABB from the already-converted vertex data
        const auto totalVerts = static_cast<uint32_t>(result.verts.size());
        auto rootAABB = [&](std::size_t ri) -> std::pair<glm::vec3, glm::vec3> {
            uint32_t start = rootVertStart[ri];
            uint32_t end = (ri + 1 < rootVertStart.size()) ? rootVertStart[ri + 1] : totalVerts;
            glm::vec3 bmin{1e30f, 1e30f, 1e30f};
            glm::vec3 bmax{-1e30f, -1e30f, -1e30f};
            for (uint32_t vi = start; vi < end; ++vi) {
                bmin = glm::min(bmin, result.verts[vi].pos);
                bmax = glm::max(bmax, result.verts[vi].pos);
            }
            return {bmin, bmax};
        };

        auto aabbOverlap = [](glm::vec3 mn1, glm::vec3 mx1, glm::vec3 mn2, glm::vec3 mx2) {
            return (mn1.x <= mx2.x && mx1.x >= mn2.x) && (mn1.y <= mx2.y && mx1.y >= mn2.y) &&
                   (mn1.z <= mx2.z && mx1.z >= mn2.z);
        };

        for (std::size_t i = 0; i < scene.roots.size(); ++i) {
            if (aborted())
                return;
            auto [mn1, mx1] = rootAABB(i);
            for (std::size_t j = i + 1; j < scene.roots.size(); ++j) {
                auto [mn2, mx2] = rootAABB(j);
                if (!aabbOverlap(mn1, mx1, mn2, mx2))
                    continue;

                // AABBs overlap — run exact Manifold intersection
                manifold::Manifold sect = rootMeshes[i] ^ rootMeshes[j];
                if (std::abs(sect.Volume()) > 1e-6) {
                    lang::Diagnostic warn;
                    warn.level = lang::DiagLevel::Warning;
                    warn.message = "Objects " + std::to_string(i + 1) + " and " +
                                   std::to_string(j + 1) +
                                   " overlap; wrap them in union() or difference() if intentional";
                    result.diags.push_back(std::move(warn));
                }
            }
        }
    }
    result.elapsedMs = elapsedMs();

    // A newer generation may have been requested while the above ran — skip
    // publishing the Done phase for a superseded generation so the on-screen
    // overlay never shows generation N's numbers after generation N+1 has
    // already been queued. The mesh/result itself is still returned either
    // way; it's up to the caller (MeshBuilder) to discard it.
    if (!aborted())
        progress(BuildPhase::Done);

    auto fmtN = [](uint32_t n) {
        std::string s = std::to_string(n);
        int i = static_cast<int>(s.size()) - 3;
        while (i > 0) {
            s.insert(static_cast<size_t>(i), ",");
            i -= 3;
        }
        return s;
    };
    spdlog::info(
        "[mesh] Render: {:.3f}s  |  {} facets  |  {} vertices  |  volume: {:.4f}  |  area: {:.4f}",
        result.elapsedMs / 1000.0, fmtN(result.triCount), fmtN(result.vertCount), result.volume,
        result.surfaceArea);
}

BuildResult runBuild(const std::filesystem::path& path, const ViewportState& viewport,
                     const BuildOptions& options, csg::MeshCache& cache,
                     const ProgressFn& onProgress, const AbortFn& shouldAbort) {
    BuildResult result;
    // Nothing may escape: in the GUI this runs on a thread of its own, where an
    // exception ends the application.
    try {
        chisel::util::runWithStack(chisel::util::kScriptStackSize, [&] {
            runBuildSteps(result, path, viewport, options, cache, onProgress, shouldAbort);
        });
        return result;
    } catch (const std::bad_alloc&) {
        result.errorMsg = "Not enough memory to build this model";
    } catch (const std::exception& e) {
        result.errorMsg = std::string("Build failed: ") + e.what();
    } catch (...) {
        result.errorMsg = "Build failed: unknown error";
    }
    BuildResult failed; // without any half-finished geometry
    failed.errorMsg = std::move(result.errorMsg);
    failed.diags = std::move(result.diags);
    failed.files = std::move(result.files);
    failed.startTime = result.startTime;
    lang::Diagnostic d;
    d.level = lang::DiagLevel::Error;
    d.message = failed.errorMsg;
    failed.diags.push_back(std::move(d));
    if (onProgress)
        onProgress(BuildPhase::Error);
    return failed;
}

std::string exportStl(const std::filesystem::path& outPath,
                      const std::vector<render::Vertex>& verts,
                      const std::vector<uint32_t>& indices, uint32_t realIndexCount,
                      const std::vector<render::Vertex>& mergedVerts,
                      const std::vector<uint32_t>& mergedIndices) {
    if (!mergedIndices.empty())
        return io::exportBinaryStl(outPath, mergedVerts, mergedIndices);
    const auto count = std::min<std::size_t>(realIndexCount, indices.size());
    if (count == 0)
        return kNothingToExport;
    const std::vector<uint32_t> realIndices(indices.begin(),
                                            indices.begin() + static_cast<std::ptrdiff_t>(count));
    return io::exportBinaryStl(outPath, verts, realIndices);
}

std::string exportStl(const BuildResult& result, const std::filesystem::path& outPath) {
    return exportStl(outPath, result.verts, result.indices, result.realIndexCount,
                     result.mergedVerts, result.mergedIndices);
}

} // namespace chisel::app
