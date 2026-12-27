#include "app/BuildStats.h"
#include "app/HeadlessBuild.h"
#include "csg/CsgEvaluator.h"
#include "csg/MeshCache.h"
#include "csg/MeshEvaluator.h"
#include "import/StlLoader.h"
#include "lang/Lexer.h"
#include "lang/Parser.h"
#include "OutlineSize.h"
#include "util/Stack.h"

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <nlohmann/json.hpp>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace chisel::app;
using Catch::Approx;

#ifndef CHISELCAD_TEST_FIXTURE_DIR
#error "CHISELCAD_TEST_FIXTURE_DIR must be defined by the build (see CMakeLists.txt)"
#endif

static std::filesystem::path fixture(const std::string& relPath) {
    return std::filesystem::path(CHISELCAD_TEST_FIXTURE_DIR) / relPath;
}

// Total volume of a script given as a string, for cases too small to deserve a
// fixture file each.
static double volumeOf(std::string_view src) {
    chisel::lang::Lexer lexer(src);
    chisel::lang::Parser parser(lexer.tokenize());
    const auto parsed = parser.parse();
    REQUIRE_FALSE(parser.hasErrors());
    double volume = 0.0;
    // With as much stack as runBuild(), for recursive modules
    chisel::util::runWithStack(chisel::util::kScriptStackSize, [&] {
        const auto scene = chisel::csg::CsgEvaluator{}.evaluate(parsed);
        chisel::csg::MeshCache cache;
        for (const auto& mesh : chisel::csg::MeshEvaluator(cache).evaluate(scene))
            volume += mesh.Volume();
    });
    return volume;
}

// ---------------------------------------------------------------------------
// runBuild() — the same synchronous pipeline both MeshBuilder (GUI, async)
// and chiselcad_cli (headless) call. These exercise it directly against a
// real Manifold build, which chiselcad_tests couldn't do before chiselcad_
// core existed (MeshEvaluator.cpp wasn't part of the old test target).
// ---------------------------------------------------------------------------
TEST_CASE("runBuild succeeds on a simple solid", "[headless]") {
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/cube.scad"), {}, {}, cache);

    REQUIRE(result.ok());
    CHECK(result.errorMsg.empty());
    CHECK(result.volume == Approx(2.0 * 3.0 * 4.0).margin(1e-6));
    CHECK(result.triCount > 0);
    CHECK(result.vertCount > 0);
    CHECK(result.realIndexCount == result.indices.size());
}

TEST_CASE("runBuild reports parse errors instead of throwing", "[headless]") {
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/broken.scad"), {}, {}, cache);

    REQUIRE_FALSE(result.ok());
    CHECK(result.errorMsg == "Parse errors");
    CHECK(result.volume == 0.0);
    CHECK_FALSE(result.diags.empty());

    bool hasError = false;
    for (const auto& d : result.diags)
        if (d.level == chisel::lang::DiagLevel::Error)
            hasError = true;
    CHECK(hasError);
}

// ---------------------------------------------------------------------------
// v3.9 geometry bugfixes — found via volumetric corpus comparison against
// real OpenSCAD (docs/roadmap.md v3.9). These need a real Manifold build to
// verify (mesh/volume output, not just CsgLeaf params), which chiselcad_core
// now makes possible for chiselcad_tests.
// ---------------------------------------------------------------------------
TEST_CASE("runBuild: per-node $fa/$fs override actually changes tessellation",
          "[headless][v39][bugfix]") {
    // Before this fix, PrimitiveGen::resolveSegments only read a per-node
    // $fn override; $fa/$fs overrides were silently ignored in favor of the
    // *global* $fa/$fs, so sphere(r=5, $fa=40, $fs=0.3) rendered at the
    // global default resolution regardless of its own $fa/$fs. Both fixtures
    // use the same radius; a coarse $fa/$fs must produce far fewer
    // triangles than a fine one, or this override isn't taking effect.
    chisel::csg::MeshCache cache;
    BuildResult coarse = runBuild(fixture("headless/sphere_fa_coarse.scad"), {}, {}, cache);
    BuildResult fine   = runBuild(fixture("headless/sphere_fa_fine.scad"), {}, {}, cache);

    REQUIRE(coarse.ok());
    REQUIRE(fine.ok());
    CHECK(coarse.triCount < fine.triCount / 2);
    // Both approximate the same sphere (r=5, volume 4/3*pi*r^3 ≈ 523.6) from
    // inside, so more segments should mean a volume closer to that ideal.
    constexpr double kIdealVolume = (4.0 / 3.0) * 3.14159265358979323846 * 5.0 * 5.0 * 5.0;
    CHECK(std::abs(fine.volume - kIdealVolume) < std::abs(coarse.volume - kIdealVolume));
}

TEST_CASE("runBuild: cylinder r2 defaults to 1.0 independently of r1, not mirroring it",
          "[headless][v39][bugfix]") {
    // Confirmed against real OpenSCAD: cylinder(h=5, r1=5) (r2 unset) tapers
    // from r1=5 down to r2=1, not a uniform r=5 cylinder. Before this fix,
    // PrimitiveGen defaulted an unset r2 to r1's value instead of 1.0.
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/cylinder_r1_only.scad"), {}, {}, cache);
    REQUIRE(result.ok());

    // Frustum volume = (pi*h/3)*(r1^2 + r1*r2 + r2^2) with r1=5, r2=1, h=5.
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kExpectedFrustumVolume = (kPi * 5.0 / 3.0) * (25.0 + 5.0 * 1.0 + 1.0);
    // A uniform r=5 cylinder (the pre-fix bug) would give pi*25*5 ≈ 392.7 —
    // clearly distinct from the ~162.3 frustum volume expected here.
    CHECK(result.volume == Approx(kExpectedFrustumVolume).margin(1.0));
}

TEST_CASE("runBuild: a non-finite cylinder radius renders as empty, not a garbage cone",
          "[headless][v39][bugfix]") {
    // cylinder(h=10, r1=1, r2=1/0) — confirmed against real OpenSCAD (which
    // renders no geometry at all for any non-finite primitive dimension,
    // matching its own general "invalid parameter -> no geometry" behavior
    // for cube/cylinder/sphere — see docs/roadmap.md, issue #88's
    // primitive-inf-tests.scad corpus mismatch). Before this fix, `1/0` was
    // folded to 0.0 well before reaching PrimitiveGen (Interpreter::
    // evalNumber()'s blanket non-finite -> 0.0 coercion), turning an
    // infinite r2 into a *valid* r2=0 cone with real, nonzero volume instead
    // of empty geometry — a silent, wrong-shape bug, not just a missing
    // error.
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/cylinder_infinite_r2.scad"), {}, {}, cache);
    CHECK(result.volume == Approx(0.0).margin(1e-9));
    CHECK(result.triCount == 0);
}

TEST_CASE("runBuild: a non-finite $fn clamps to the minimum 3 segments",
          "[headless][v39][bugfix]") {
    // cylinder($fn=1/0) — confirmed against real OpenSCAD: renders as a
    // 3-sided prism (Facets: 5 in its own stats output), volume
    // 1.5*sin(120 deg) ~= 1.299038 for the default r=1,h=1. Before this fix,
    // two compounding bugs inflated this: (1) Interpreter::evalNumber()
    // folded the non-finite $fn to 0.0, which PrimitiveGen::resolveSegments
    // treats as "no override" and falls back to the *global* auto-resolution
    // segment count instead of clamping to 3; (2) even with the raw inf
    // value reaching resolveSegments, `static_cast<int>(std::round(inf))` is
    // undefined behavior that empirically yields INT_MAX on this platform
    // (not a small/negative value some other platform's UB might produce),
    // so an unguarded std::max(3, ...) wouldn't have clamped it either.
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/cylinder_fn_infinite.scad"), {}, {}, cache);
    REQUIRE(result.ok());
    constexpr double kExpectedVolume = 1.5 * 0.86602540378; // 1.5*sin(120 deg)
    CHECK(result.volume == Approx(kExpectedVolume).margin(1e-6));
    CHECK(result.triCount == 8); // 3 sides * 2 tris + 2 triangular caps
}

TEST_CASE("runBuild: resize() with a negative newsize component leaves that axis unchanged",
          "[headless][v39][bugfix]") {
    // resize([-5,0,0]) cube() — confirmed against real OpenSCAD
    // (GeometryUtils::getResizeTransform(): `if (newsize[i] > 0) scale[i] =
    // newsize[i]/bbox.sizes()[i]` — a *strictly positive* check, so a
    // negative newsize leaves that axis's scale at the default 1.0, same as
    // an axis omitted entirely) — the whole resize() here is a no-op,
    // volume stays 1 (the unit cube unchanged). Before this fix,
    // MeshEvaluator::evalResize() only excluded exactly-zero newsize values
    // from being "explicit", so -5 was treated as a real (negative) scale
    // factor, giving a wrong, nonzero-magnitude resize (issue #88).
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/resize_negative_newsize.scad"), {}, {}, cache);
    REQUIRE(result.ok());
    CHECK(result.volume == Approx(1.0).margin(1e-6));
}

TEST_CASE("runBuild: resize() auto= with an all-negative-or-zero newsize is also a no-op",
          "[headless][v39][bugfix]") {
    // resize([-5,0,0],auto=3) cube() — confirmed against real OpenSCAD:
    // still a complete no-op (volume 1), not the 5^3=125 the pre-fix
    // `maxExplicit` logic gave by treating auto='s scale factor as the
    // largest *scale* among explicitly-resized axes (which included the
    // negative -5/1 = -5 factor) rather than real's actual rule: the scale
    // of whichever axis has the largest *raw* newsize value, which here is
    // one of the two 0-valued axes (0 > -5), and 0 isn't > 0 either, so its
    // own scale — and therefore the auto-scale broadcast to every axis — is
    // the default 1.0.
    chisel::csg::MeshCache cache;
    BuildResult result =
        runBuild(fixture("headless/resize_negative_newsize_auto.scad"), {}, {}, cache);
    REQUIRE(result.ok());
    CHECK(result.volume == Approx(1.0).margin(1e-6));
}

TEST_CASE("runBuild: an explicit r1 wins over ambiguous r for its own slot, not vice versa",
          "[headless][v39][bugfix]") {
    // cylinder(h=5, r=5, r1=0, center=true) — confirmed against real
    // OpenSCAD (which warns "Cylinder parameters ambiguous" but still
    // renders a frustum, not nothing): r1 stays 0 and r2 takes r's value
    // (5), the same frustum as cylinder(h=5, r1=5, r2=0) (frustum volume is
    // symmetric in r1/r2, so the two are numerically indistinguishable —
    // both give the same expected volume below). Before this fix,
    // PrimitiveGen unconditionally set *both* r1 and r2 to r's value
    // whenever r was given (r >= 0.0), ignoring the explicit r1=0 entirely
    // and rendering a uniform r=5 cylinder instead of a frustum — a much
    // larger, wrong volume (issue #88).
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/cylinder_ambiguous_r_r1.scad"), {}, {}, cache);
    REQUIRE(result.ok());
    // Compare against the equivalent unambiguous cylinder(h=5, r1=0, r2=5) —
    // same tessellation, so this is an exact match rather than an idealized
    // continuous-frustum formula subject to its own tessellation-loss
    // margin. A uniform r=5 cylinder (the pre-fix bug) gives pi*25*5 ≈
    // 392.7 — clearly distinct from either.
    BuildResult unambiguous = runBuild(fixture("headless/cylinder_r1_0_r2_5.scad"), {}, {}, cache);
    REQUIRE(unambiguous.ok());
    CHECK(result.volume == Approx(unambiguous.volume).margin(1e-6));
}

TEST_CASE("runBuild: linear_extrude()'s default height is 100, not 1",
          "[headless][v39][bugfix]") {
    // Confirmed against real OpenSCAD's STL output for
    // linear_extrude(v=[3,2,5]) square([10,10]) (no height given): volume
    // 10000, i.e. a 10x10 profile times height 100 — MeshEvaluator was
    // defaulting to height 1 instead.
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/linear_extrude_default_height.scad"), {}, {}, cache);
    REQUIRE(result.ok());
    CHECK(result.volume == Approx(10.0 * 10.0 * 100.0).margin(1e-6));
}

TEST_CASE("runBuild: non-planar polyhedron() under scale(<bare scalar>) matches real OpenSCAD",
          "[headless][v39][bugfix]") {
    // Issue #86 reported this file (a real-world truncated-icosidodecahedron
    // polyhedron() from OpenSCAD's own test corpus, wrapped in scale(0.02))
    // as a "fan-triangulation of non-planar faces" bug: volume 1.2887 here
    // vs. real OpenSCAD's 1.6544. Bisecting individual polyhedron() calls
    // from that corpus file against a live OpenSCAD 2021.01 + Manifold
    // v3.5.2 oracle (see tests/tools/README.md) shows the fan-triangulated
    // mesh itself was never the problem — the *actual* cause was the
    // already-fixed scale(<bare scalar>) bug (see "CsgEval:scale(scalar)
    // broadcasts to all three axes" in test_csg_evaluator.cpp): scale(0.02)
    // was scaling only the Z axis, badly distorting this polyhedron into a
    // self-intersecting mesh that Manifold's boolean cleanup collapsed to
    // near-zero volume. With that fix in place this file already matches
    // the oracle's 1.6544281 to ~1e-6 relative error; this test pins that
    // so the two don't silently regress independently of each other again.
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/polyhedron_nonplanar_scale.scad"), {}, {}, cache);
    REQUIRE(result.ok());
    CHECK(result.volume == Approx(1.6544281372).margin(1e-5));
}

// ---------------------------------------------------------------------------
// issue #87 — rotate_extrude() volume mismatches. Found via volumetric
// corpus comparison against a live OpenSCAD 2021.01 + Manifold v3.5.2 oracle
// (docs/roadmap.md v3.9/v3.12): a profile entirely on the -X side used to be
// rejected outright (only a straddling profile is actually invalid); a
// negative angle= produced inside-out (negative-volume) geometry because
// Manifold::Revolve() only winds correctly for a positive sweep; and the
// segment count used a fixed proxy radius (10) plus the full-circle count
// even for a partial sweep, instead of the profile's own X-extent scaled by
// angle/360 the way real OpenSCAD's Calc::get_fragments_from_r() does.
// ---------------------------------------------------------------------------
TEST_CASE("runBuild: rotate_extrude() of a profile entirely on -X matches Pappus's theorem",
          "[headless][v87][bugfix]") {
    // translate([-20,0]) square([10,10]): area 100, centroid at x=-15 (15
    // from the axis), entirely on the -X side (doesn't straddle) — a full
    // revolution sweeps volume = 2*pi*area*centroidDistance (Pappus), same
    // as if the profile were mirrored onto +X. This used to be rejected as
    // "crosses the rotation axis" (any x<0 point, not just a straddling
    // profile) and produced no geometry at all.
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/rotate_extrude_negative_x.scad"), {}, {}, cache);
    REQUIRE(result.ok());
    constexpr double kExpectedVolume = 2.0 * 3.14159265358979323846 * 100.0 * 15.0;
    CHECK(result.volume == Approx(kExpectedVolume).margin(1.0));
}

TEST_CASE("runBuild: rotate_extrude() with a negative angle= has positive volume",
          "[headless][v87][bugfix]") {
    // translate([10,0]) square([10,10]): area 100, centroid at x=15, swept
    // through |angle|=90 degrees (pi/2 rad) gives volume =
    // area*centroidDistance*angleRadians (Pappus, partial sweep). A
    // negative angle used to come out with exactly this magnitude but
    // negated (inside-out geometry from Manifold::Revolve()'s winding for a
    // literal negative revolveDegrees), so this also pins the *sign*.
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/rotate_extrude_negative_angle.scad"), {}, {}, cache);
    REQUIRE(result.ok());
    constexpr double kExpectedVolume = 100.0 * 15.0 * (3.14159265358979323846 / 2.0);
    CHECK(result.volume == Approx(kExpectedVolume).margin(1.0));
    CHECK(result.volume > 0.0);
}

TEST_CASE("runBuild: rotate_extrude(angle=0) produces no geometry",
          "[headless][v87][bugfix]") {
    // Real OpenSCAD's rotatePolygon() returns no geometry at all for a
    // literal angle=0 (not a degenerate zero-volume sweep) — distinct from
    // an *unspecified* angle, which means a full 360 circle.
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/rotate_extrude_angle_zero.scad"), {}, {}, cache);
    CHECK(result.volume == 0.0);
    CHECK(result.triCount == 0);
}

TEST_CASE("runBuild: rotate_extrude() segment count tracks distance from the axis, "
          "not the profile's own width",
          "[headless][v87][bugfix]") {
    // Both fixtures revolve the same 1x1 square (so the *same width* either
    // way), just at a different offset from the axis: near = [1,2], far =
    // [3,4]. Real OpenSCAD's own rotatePolygon() (GeometryEvaluator.cc)
    // measures the segment-count radius as max_x-min_x with min_x/max_x
    // *seeded at 0*, not the profile's true [minX,maxX] extent — so a
    // profile's distance from the axis to its far edge drives the segment
    // count, not its own width. A "fix" that used the true per-profile
    // extent instead (i.e. always got 1 either way, since both squares are
    // 1 wide) would make these come out with the *same* triangle count;
    // real OpenSCAD (and this) instead gives far roughly double near's,
    // since far's axis distance is roughly double near's.
    chisel::csg::MeshCache cache;
    BuildResult near = runBuild(fixture("headless/rotate_extrude_radius_near.scad"), {}, {}, cache);
    BuildResult far  = runBuild(fixture("headless/rotate_extrude_radius_far.scad"), {}, {}, cache);

    REQUIRE(near.ok());
    REQUIRE(far.ok());
    CHECK(far.triCount > near.triCount * 3 / 2);
}

TEST_CASE("runBuild honors AbortFn by returning early", "[headless]") {
    chisel::csg::MeshCache cache;
    auto alwaysAbort = [] { return true; };
    BuildResult result = runBuild(fixture("headless/cube.scad"), {}, {}, cache, {}, alwaysAbort);

    // Aborted before meshing ever ran — no geometry, no error either (it's
    // a cancellation, not a failure). See MeshBuilder::buildOne()'s comment
    // on why storing this kind of partial result is still safe.
    CHECK(result.triCount == 0);
    CHECK(result.errorMsg.empty());
}

// ---------------------------------------------------------------------------
// buildResultToJson() — the --stats serialization shared by chiselcad_cli
// and, eventually, compat-suite golden-file comparisons.
// ---------------------------------------------------------------------------
TEST_CASE("buildResultToJson round-trips a successful build", "[headless]") {
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/cube.scad"), {}, {}, cache);

    auto j = nlohmann::json::parse(buildResultToJson(result));
    CHECK(j["ok"].get<bool>() == true);
    CHECK(j["errorMsg"].get<std::string>().empty());
    CHECK(j["volume"].get<double>() == Approx(24.0).margin(1e-6));
    CHECK(j["triCount"].get<unsigned>() == result.triCount);
    CHECK(j["diagnostics"].is_array());
    CHECK(j["diagnostics"].empty());
}

TEST_CASE("buildResultToJson surfaces diagnostics for a failed build", "[headless]") {
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/broken.scad"), {}, {}, cache);

    auto j = nlohmann::json::parse(buildResultToJson(result));
    CHECK(j["ok"].get<bool>() == false);
    CHECK_FALSE(j["diagnostics"].empty());
    const auto& firstDiag = j["diagnostics"][0];
    CHECK(firstDiag["level"].get<std::string>() == "error");
    CHECK(firstDiag.contains("message"));
    CHECK(firstDiag.contains("line"));
}

TEST_CASE("buildResultToJson replaces bytes that aren't valid UTF-8", "[headless][issue148]") {
    BuildResult result;
    result.diags.push_back({chisel::lang::DiagLevel::Info, "ECHO: \"caf\xE9\"", {}, "\xFF.scad"});

    auto j = nlohmann::json::parse(buildResultToJson(result));
    CHECK(j["diagnostics"][0]["message"].get<std::string>() == "ECHO: \"caf\xEF\xBF\xBD\"");
    CHECK(j["diagnostics"][0]["file"].get<std::string>() == "\xEF\xBF\xBD.scad");
}

// The "A" is a rectangle, 0.5 em high and 0.2 (regular) or 0.4 em (bold) wide. An
// em is size * 100/72.
TEST_CASE("runBuild: use <font.ttf> makes a font available by name", "[headless][issue149]") {
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("fonts/main.scad"), {}, {}, cache);
    INFO(buildResultToJson(result));
    REQUIRE(result.ok());
    CHECK(result.diags.empty());
    const double em = 10.0 * 100.0 / 72.0;
    CHECK(result.volume == Approx(0.5 * (0.2 + 0.4) * em * em).epsilon(1e-4));
}

TEST_CASE("runBuild: an unusable font only gives a warning", "[headless][issue149]") {
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("fonts/unusable.scad"), {}, {}, cache);
    CHECK(result.ok());
    CHECK(result.volume == Approx(1.0));
    REQUIRE(result.diags.size() == 2);
    for (const auto& d : result.diags)
        CHECK(d.level == chisel::lang::DiagLevel::Warning);
    CHECK(result.diags[0].message.find("missing.ttf") != std::string::npos);
    CHECK(result.diags[1].message.find("broken.ttf") != std::string::npos);
    CHECK(result.diags[1].loc.line == 1); // counted from 0
}

TEST_CASE("runBuild: a font can't be included", "[headless][issue149]") {
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("fonts/included.scad"), {}, {}, cache);
    CHECK_FALSE(result.ok());
    REQUIRE(result.diags.size() == 1);
    CHECK(result.diags[0].message == "a font can't be included; write use <regular.ttf>");
}

TEST_CASE("runBuild: echo/assert children reach the mesh", "[headless][issue113]") {
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/echo_assert_children.scad"), {}, {}, cache);

    REQUIRE(result.ok());
    CHECK(result.volume == Approx(2.0 * 3.0 * 4.0).margin(1e-6));
}

TEST_CASE("runBuild: intersection with an empty union is empty", "[headless][issue117]") {
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/intersection_empty_union.scad"), {}, {}, cache);

    CHECK(result.triCount == 0);
}

TEST_CASE("runBuild: cylinder positional radii give the right volumes", "[headless][issue116]") {
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/cylinder_positional.scad"), {}, {}, cache);

    REQUIRE(result.ok());
    CHECK(result.volume == Approx(196.0 + 124.0 + 100.0 + 156.0 + 196.0).epsilon(1e-5));
}

TEST_CASE("runBuild: a cylinder with a negative radius is empty", "[headless][issue116]") {
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/cylinder_negative_radius.scad"), {}, {}, cache);

    CHECK(result.triCount == 0);
}

TEST_CASE("runBuild: center from a variable places the shape", "[headless][issue122]") {
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/center_from_variable.scad"), {}, {}, cache);

    REQUIRE(result.ok());
    CHECK(result.volume == Approx(24.0 + 150.0).epsilon(1e-5));
}

TEST_CASE("Mesh: offset(delta) corners match OpenSCAD", "[headless][issue128]") {
    // Areas from OpenSCAD 2021.01, extruded by 1 to be measurable as volumes.
    struct Case {
        const char* offset;
        const char* shape;
        double area;
    };
    const Case cases[] = {
        {"delta=1, chamfer=true", "square(4)", 35.31},
        {"delta=2, chamfer=true", "square(4)", 61.25},
        {"delta=1, chamfer=true", "circle(4, $fn=3)", 45.03},
        {"delta=1, chamfer=true", "polygon([[0,0],[10,0],[0,1]])", 29.67},
        {"delta=1", "square(4)", 36.0},
        {"delta=1", "circle(4, $fn=3)", 46.77},
        {"delta=1", "polygon([[0,0],[10,0],[0,1]])", 48.20},
        {"delta=2", "polygon([[0,0],[10,0],[0,1]])", 135.72},
        {"delta=-1, chamfer=true", "square(4)", 4.0},
        {"delta=-1", "square(4)", 4.0},
    };
    for (const auto& c : cases) {
        const std::string src =
            std::string("linear_extrude(1) offset(") + c.offset + ") " + c.shape + ";";
        INFO(src);
        CHECK(volumeOf(src) == Approx(c.area).margin(0.01));
    }
}

TEST_CASE("Mesh: a sphere with a zero or negative radius is empty", "[headless][issue125]") {
    CHECK(volumeOf("sphere(-1);") == 0.0);
    CHECK(volumeOf("sphere(0);") == 0.0);
    CHECK(volumeOf("sphere(d=-4);") == 0.0);
    // It used to add to what it was subtracted from, and vice versa.
    CHECK(volumeOf("difference() { cube(5); translate([2,2,2]) sphere(-1); }") == Approx(125.0));
    CHECK(volumeOf("union() { cube(5); translate([9,2,2]) sphere(-1); }") == Approx(125.0));
    CHECK(volumeOf("intersection() { cube(5); sphere(-1); }") == 0.0);
    CHECK(volumeOf("hull() { cube(1); translate([9,2,2]) sphere(-1); }") == Approx(1.0));
}

// Volumes and triangle counts from OpenSCAD 2021.01 (issue #131).
TEST_CASE("runBuild: $fn, $fa and $fs in effect decide the tessellation", "[headless][issue131]") {
    struct Case {
        const char* file;
        double volume;
        int triCount;
    };
    for (const Case& c :
         {Case{"resolution_in_module", 259.8076, 20}, Case{"resolution_fn_zero", 311.8675, 116},
          Case{"resolution_rotate_extrude", 124.7077, 48}, Case{"resolution_twist", 264.6563, 68},
          Case{"resolution_twist_fn", 255.0681, 204},
          Case{"resolution_twist_slices", 1058.625, 36}}) {
        INFO(c.file);
        chisel::csg::MeshCache cache;
        BuildResult result =
            runBuild(fixture(std::string("headless/") + c.file + ".scad"), {}, {}, cache);
        REQUIRE(result.ok());
        CHECK(result.volume == Approx(c.volume).margin(1e-3));
        CHECK(static_cast<int>(result.triCount) == c.triCount);
    }
}

TEST_CASE("runBuild: offset(r) uses the $fa and $fs in effect", "[headless][issue131]") {
    // 89.4558 in OpenSCAD 2021.01, the same as with $fn = 8.
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/resolution_offset.scad"), {}, {}, cache);
    REQUIRE(result.ok());
    CHECK(result.volume == Approx(89.4558).margin(1e-3));
}

TEST_CASE("runBuild: a huge twist has a bounded number of slices", "[headless][issue131]") {
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/resolution_twist_huge.scad"), {}, {}, cache);
    REQUIRE(result.ok());
    CHECK(result.triCount <= 100'000 * 8 + 4);
}

TEST_CASE("runBuild: offset(3) and group() match OpenSCAD", "[headless][issue138][issue139]") {
    for (const auto& [file, volume] :
         {std::pair{"offset_positional", 89.4558}, std::pair{"group_in_difference", 25.0}}) {
        INFO(file);
        chisel::csg::MeshCache cache;
        BuildResult result =
            runBuild(fixture(std::string("headless/") + file + ".scad"), {}, {}, cache);
        REQUIRE(result.ok());
        CHECK(result.volume == Approx(volume).margin(1e-3));
    }
}

TEST_CASE("runBuild: reports the parser's warnings if the build succeeds", "[headless][issue138]") {
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(fixture("headless/parse_warnings.scad"), {}, {}, cache);
    REQUIRE(result.ok());
    REQUIRE(result.diags.size() == 3);
    CHECK(result.diags[0].level == chisel::lang::DiagLevel::Warning);
    CHECK(result.diags[0].message == "variable radius not specified as parameter of offset()");
    CHECK(result.diags[0].loc.line == 1); // counted from 0
    CHECK(result.diags[1].level == chisel::lang::DiagLevel::Warning);
    CHECK(result.diags[1].message == "Too many unnamed arguments supplied to translate()");
    CHECK(result.diags[2].level == chisel::lang::DiagLevel::Info);
}

TEST_CASE("Volume: intersection_for() with an empty part", "[headless][issue145]") {
    CHECK(volumeOf("intersection_for(i=[0:1]) { if (i==0) cube(3); else union() {} }") == 0.0);
    CHECK(volumeOf("intersection_for(i=[0:1]) { if (i==0) cube(3); else cube(0); }") == 0.0);
    CHECK(volumeOf("intersection_for(i=[0:1]) { if (i==0) cube(3); }") == Approx(27.0));
}

TEST_CASE("Volume: text() has no holes where a glyph's strokes overlap", "[headless][issue141]") {
    // Volumes from OpenSCAD 2021.01, with the same font.
    CHECK(volumeOf("linear_extrude(1) text(\"H\");") == Approx(31.0766).epsilon(0.001));
    CHECK(volumeOf("linear_extrude(1) text(\"AV\");") == Approx(52.3264).epsilon(0.001));
    // Holes are still holes.
    CHECK(volumeOf("linear_extrude(1) text(\"O\");") == Approx(30.7694).epsilon(0.001));
    // Neighbours may overlap too. (2021.01 places them 2% closer together than
    // the font says, which later versions don't.)
    CHECK(volumeOf("linear_extrude(1) text(\"HHH\", spacing = 0.5);") ==
          Approx(87.3738).epsilon(0.01));
    // polygon() keeps its own rule.
    CHECK(volumeOf("linear_extrude(1) polygon([[0,0],[4,0],[4,4],[0,4],[1,1],[2,1],[2,2],[1,2]],"
                   "[[0,1,2,3],[4,5,6,7]]);") == Approx(15.0));
}

// ---------------------------------------------------------------------------
// The scope of a used file (issue #147). The expected values are OpenSCAD's.
// ---------------------------------------------------------------------------
static std::vector<std::string> messagesOf(const std::string& file) {
    chisel::csg::MeshCache cache;
    const BuildResult result = runBuild(fixture("use_scope/" + file), {}, {}, cache);
    std::vector<std::string> out;
    for (const auto& d : result.diags)
        out.push_back(d.message);
    return out;
}

using Messages = std::vector<std::string>;

TEST_CASE("runBuild: a used file sees its own variables and definitions", "[headless][issue147]") {
    CHECK(messagesOf("scopes.scad") == Messages{
                                           "ECHO: 5, 6, 33",
                                           "ECHO: 5, 6, 4",
                                           "ECHO: \"lib\"",
                                           "ECHO: \"main\"",
                                           "ECHO: 1, 2",
                                           "ECHO: 5",
                                           "ECHO: 9, 33",
                                           "ECHO: \"nested\"",
                                           "ECHO: 6, 9, undef, 8",
                                           "ECHO: 5, 6, 33",
                                           "ECHO: \"main both\"",
                                       });
}

TEST_CASE("runBuild: the last used file that has a definition wins", "[headless][issue147]") {
    CHECK(messagesOf("order.scad") ==
          Messages{"ECHO: \"other\"", "ECHO: \"other\"", "ECHO: \"lib\""});
    CHECK(messagesOf("order2.scad") == Messages{"ECHO: \"lib\""});
    CHECK(messagesOf("include.scad") == Messages{"ECHO: \"lib\", 3"});
}

TEST_CASE("runBuild: use isn't transitive", "[headless][issue147]") {
    CHECK(messagesOf("transitive.scad") == Messages{"ECHO: undef", "ECHO: \"nested\"",
                                                    "Ignoring unknown module 'nested'",
                                                    "Ignoring unknown function 'nested_function'"});
}

TEST_CASE("runBuild: a used file's assignments run again if that can matter",
          "[headless][issue147]") {
    const Messages messages = messagesOf("rerun.scad");
    REQUIRE(messages.size() == 3 * 2 + 201 + 1);
    CHECK(Messages(messages.begin(), messages.begin() + 6) ==
          Messages{"ECHO: \"run\"", "ECHO: 1, 4, 4", "ECHO: \"run\"", "ECHO: 1, 4, 5",
                   "ECHO: \"run\"", "ECHO: 3, 4, 4"});
    // The library's long list doesn't use up the size limit of the script's own.
    CHECK(messages.back() == "ECHO: 201");

    CHECK(messagesOf("random.scad") == Messages{"ECHO: false"});
}

TEST_CASE("runBuild: a used file's assignments are reused if they can't differ",
          "[headless][issue147]") {
    CHECK(messagesOf("reuse.scad") ==
          Messages{"ECHO: [1, 1, 2], [2, 1, 3]", "ECHO: [3, 1, 4], 7", "ECHO: [3, 8, 4]"});
}

TEST_CASE("runBuild: files that use each other", "[headless][issue147]") {
    CHECK(messagesOf("cycle_a.scad") ==
          Messages{"ECHO: \"a\"", "ECHO: \"b\", \"b\"", "ECHO: \"b\", \"a\""});

    // Each one's assignments call the other.
    const Messages endless = messagesOf("endless.scad");
    REQUIRE(endless.size() == 1);
    CHECK(endless[0].starts_with("Recursion detected calling function"));
}

TEST_CASE("runBuild: a failed assertion in a used file's assignments", "[headless][issue147]") {
    CHECK(messagesOf("failing.scad") == Messages{"ECHO: \"before\"", "assert failed: \"boom\""});
}

// ---------------------------------------------------------------------------
// hull() and minkowski() of 2D shapes (#158). Compared with OpenSCAD 2021.01.
// ---------------------------------------------------------------------------
static BuildResult buildSource(const std::string& source) {
    // ctest -j runs the tests in several processes at once.
    static const unsigned kRun = std::random_device{}();
    const auto path = std::filesystem::temp_directory_path() /
                      ("chiselcad_build_source_" + std::to_string(kRun) + ".scad");
    std::ofstream(path, std::ios::binary) << source;
    chisel::csg::MeshCache cache;
    BuildResult result = runBuild(path, {}, {}, cache);
    std::filesystem::remove(path);
    return result;
}

TEST_CASE("runBuild: 2D hull and minkowski inside an extrusion", "[headless][issue158]") {
    const std::string frame = "difference() { square(10); translate([3,3]) square(4); }";
    const std::string elbow = "polygon([[0,0],[10,0],[10,2],[2,2],[2,10],[0,10]]);";
    for (const auto& [shape, volume] : {
             std::pair<std::string, double>
             {"hull() { square(1); translate([5,0]) square(1); }", 6.0},
             // As in OpenSCAD, the sum with an empty shape is empty.
             {"minkowski() { square(10); sphere(1); }", 0.0},
             {"hull() { square(10); square(0); }", 100.0},
             {"offset(delta=1) hull() { square(1); translate([5,0]) square(1); }", 24.0},
             {"hull() { " + frame + " }", 100.0},
             {"minkowski() { square(5); circle(1); }", 45.9331},
             {"minkowski() { square(5); }", 25.0},
             // Transforms of the whole, also with three operands
             {"translate([3,4]) rotate(30) scale([2,1]) minkowski() { square(5); circle(1); "
              "square([1,3]); }", 152.5242},
             {"mirror([1,0]) hull() { circle(3); translate([9,2]) square(1); translate([1,8]) "
              "polygon([[0,0],[1,0],[0,1]]); }", 86.0764},
             // The other operand may be on either side
             {"minkowski() { " + elbow + " square(2); }", 80.0},
             {"minkowski() { square(2); " + elbow + " }", 80.0},
             // Neither is convex
             {"minkowski() { " + elbow +
                  " polygon([[0,0],[3,0],[3,1],[1,1],[1,3],[0,3]]); }",
              97.0},
             // Holes: getting smaller, in both, and reaching around the other
             {"minkowski() { " + frame + " circle(1, $fn=32); }", 139.1215},
             {"minkowski() { " + frame + " difference() { square(1); translate([.4,.4]) "
              "square(.2); } }", 112.0},
             {"minkowski() { " + frame + " difference() { square(3); translate([.5,.5]) "
              "square(2); } }", 168.0},
             // Several parts
             {"minkowski() { union() { square(2); translate([10,0]) square(2); } union() { "
              "circle(1,$fn=16); translate([0,20]) square(3); } }", 80.1228},
             // Nothing at all
             {"minkowski() { square(5); square(0); }", 0.0}}) {
        INFO(shape);
        const BuildResult result = buildSource("linear_extrude(1) " + shape);
        CHECK(result.ok());
        CHECK(result.volume == Approx(volume).epsilon(1e-5).margin(1e-9));
    }
    CHECK(buildSource("rotate_extrude() hull() { translate([5,0]) circle(1); translate([9,0]) "
                      "square(1); }").volume == Approx(367.3507).epsilon(1e-5));
}

TEST_CASE("runBuild: a size of 0 or less gives no geometry", "[headless][issue177]") {
    for (const char* src :
         {"difference() { cube(5); cylinder(r = 0, h = 9); }", "cube(5); cylinder(h = 0, r = 2);",
          "cube(5); translate([9, 0, 0]) cube([1, 1, 0]);", "cube(5); sphere(0);",
          "cube(5); linear_extrude(0) square(2);", "cube(5); cube(1e-60);"}) {
        INFO(src);
        const BuildResult result = buildSource(src);
        CHECK(result.ok());
        CHECK(result.diags.empty());
        CHECK(result.volume == Approx(125.0));
        CHECK(result.triCount == 12);
    }
    for (const char* src :
         {"cube(5); cube(-1);", "cube(5); cylinder(h = -1, r = 2);",
          "cube(5); cylinder(h = 1, r = -2);", "cube(5); sphere(-1);",
          "cube(5); linear_extrude(1) square(-1);", "cube(5); linear_extrude(1) circle(r = -1);",
          "cube(5); linear_extrude(height = -1) square(1);", "cube(5); cube(1e60);",
          "cube(5); sphere(1/0);", "cube(5); linear_extrude(1) square(0/0);"}) {
        INFO(src);
        const BuildResult result = buildSource(src);
        CHECK(result.ok());
        CHECK(result.volume == Approx(125.0));
        REQUIRE(result.diags.size() == 1);
        CHECK(result.diags[0].level == chisel::lang::DiagLevel::Warning);
    }
    // A cone still has a point
    CHECK(buildSource("cylinder(h = 3, r1 = 2, r2 = 0);").volume > 10.0);
}

TEST_CASE("runBuild: a polyhedron with all faces the wrong way round", "[headless][issue171]") {
    const std::string source =
        "module p() polyhedron([[0,0,0],[10,0,0],[10,10,0],[0,10,0],[0,0,10],[10,0,10],"
        "[10,10,10],[0,10,10]], [[3,2,1,0],[0,1,5,4],[4,5,6,7],[1,2,6,5],[2,3,7,6],[3,0,4,7]]);";
    const auto sum = buildSource(source + "union() { translate([5,5,5]) cube(10); p(); }");
    CHECK(sum.ok());
    CHECK(sum.volume == Approx(1875.0));
    REQUIRE(sum.diags.size() == 1);
    CHECK(sum.diags[0].level == chisel::lang::DiagLevel::Warning);
    CHECK(sum.diags[0].loc.col > 0);
    CHECK(buildSource(source + "difference() { translate([5,5,5]) cube(10); p(); }").volume ==
          Approx(875.0));
}

TEST_CASE("runBuild: a polyhedron with concave faces", "[headless][issue172]") {
    const auto result = buildSource(
        "polyhedron([[30,0,0],[30,10,0],[10,10,0],[10,30,0],[0,30,0],[0,0,0],[30,0,5],[30,10,5],"
        "[10,10,5],[10,30,5],[0,30,5],[0,0,5]], [[0,1,2,3,4,5],[11,10,9,8,7,6],[6,7,1,0],"
        "[7,8,2,1],[8,9,3,2],[9,10,4,3],[10,11,5,4],[11,6,0,5]]);");
    CHECK(result.ok());
    CHECK(result.volume == Approx(2500.0));
    CHECK(result.surfaceArea == Approx(1600.0));
}

// The volume inside an exported STL file, which counts overlapping parts twice.
static double exportedVolume(const BuildResult& result) {
    const auto path = std::filesystem::temp_directory_path() / "chiselcad_export_test.stl";
    REQUIRE(exportStl(result, path).empty());
    const auto mesh = chisel::io::loadStlRaw(path);
    std::filesystem::remove(path);
    REQUIRE(mesh.error.empty());
    double volume = 0.0;
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
        volume += glm::dot(mesh.positions[mesh.indices[i]],
                           glm::cross(mesh.positions[mesh.indices[i + 1]],
                                      mesh.positions[mesh.indices[i + 2]])) /
                  6.0;
    return volume;
}

TEST_CASE("runBuild: overlapping top-level objects are merged for the export",
          "[headless][issue173]") {
    const auto overlapping = buildSource("cube(10); translate([5, 0, 0]) cube(10);");
    CHECK(overlapping.volume == Approx(1500.0));
    CHECK(overlapping.surfaceArea == Approx(800.0));
    CHECK(exportedVolume(overlapping) == Approx(1500.0));
    CHECK(overlapping.indices.size() == 2 * 36); // still shown as two

    // One inside the other, with a background object that isn't part of the model
    const auto nested =
        buildSource("cube(10); translate([2, 2, 2]) cube(1); %translate([5, 5, 5]) cube(10);");
    CHECK(nested.volume == Approx(1000.0));
    CHECK(exportedVolume(nested) == Approx(1000.0));

    const auto separate = buildSource("cube(10); translate([20, 0, 0]) cube(10); %cube(3);");
    CHECK(separate.volume == Approx(2000.0));
    CHECK(separate.mergedIndices.empty());
    CHECK(exportedVolume(separate) == Approx(2000.0));
}

TEST_CASE("runBuild: an exception becomes a diagnostic", "[headless][issue175]") {
    chisel::csg::MeshCache cache;
    const auto fail = [](BuildPhase phase) {
        if (phase == BuildPhase::Meshing)
            throw std::length_error("too long");
    };
    const auto result = runBuild(fixture("headless/cube.scad"), {}, {}, cache, fail);
    CHECK_FALSE(result.ok());
    CHECK(result.errorMsg == "Build failed: too long");
    REQUIRE(result.diags.size() == 1);
    CHECK(result.diags[0].level == chisel::lang::DiagLevel::Error);

    // Also one that isn't derived from std::exception
    const auto failOddly = [](BuildPhase phase) {
        if (phase == BuildPhase::Meshing)
            throw 42;
    };
    CHECK_FALSE(runBuild(fixture("headless/cube.scad"), {}, {}, cache, failOddly).ok());
}

// ---------------------------------------------------------------------------
// Exported triangles
// ---------------------------------------------------------------------------
TEST_CASE("HeadlessBuild:exported STL files have no NaN normals or needless triangles",
          "[headless-build][stl]") {
    using chisel::render::Vertex;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const glm::vec3 a(0, 0, 0), b(1, 0, 0), c(2, 0, 0), d(0, 1, 0), up(0, 0, 1), bad(nan, nan, nan);
    const std::vector<Vertex> verts = {
        {a, up, {}},  {b, up, {}},  {d, up, {}},  // a normal triangle
        {a, bad, {}}, {b, bad, {}}, {b, bad, {}}, // two equal corners
        {a, bad, {}}, {b, bad, {}}, {c, bad, {}}, // corners on a line, but still needed
        {a, bad, {}}, {b, bad, {}}, {d, bad, {}}, // only the normal is wrong
    };
    const std::vector<uint32_t> indices = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    const auto path = std::filesystem::temp_directory_path() /
                      ("chiselcad_normals_" + std::to_string(std::random_device{}()) + ".stl");
    REQUIRE(exportStl(path, verts, indices, 12, {}, {}).empty());

    std::ifstream f(path, std::ios::binary);
    f.seekg(80);
    uint32_t count = 0;
    f.read(reinterpret_cast<char*>(&count), 4);
    REQUIRE(count == 3);
    std::vector<glm::vec3> normals;
    for (uint32_t i = 0; i < count; ++i) {
        glm::vec3 n;
        f.read(reinterpret_cast<char*>(&n), 12);
        f.seekg(38, std::ios::cur);
        normals.push_back(n);
    }
    f.close();
    std::filesystem::remove(path);
    CHECK(normals == std::vector<glm::vec3>{up, glm::vec3(0), glm::vec3(0)});
}

TEST_CASE("HeadlessBuild:importing a folder fails only that import()", "[headless-build]") {
    const auto dir = std::filesystem::temp_directory_path() /
                     ("chiselcad_folders_" + std::to_string(std::random_device{}()));
    for (const std::string call :
         {"import(\"d.svg\")", "import(\"d.3mf\")", "import(\"d.amf\")", "import(\"d.stl\")",
          "import(\"d.off\")", "import(\"d.dxf\")", "surface(\"d.png\")", "surface(\"d.dat\")"}) {
        CAPTURE(call);
        const auto name = call.substr(call.find('"') + 1, 5);
        std::filesystem::create_directories(dir / name);
        std::ofstream(dir / "main.scad") << call << "; cube(1);";
        chisel::csg::MeshCache cache;
        const BuildResult result = runBuild(dir / "main.scad", {}, {}, cache);
        CHECK(result.volume == Approx(1.0));
        REQUIRE(result.diags.size() == 1);
        CHECK(result.diags[0].level == chisel::lang::DiagLevel::Error);
        CHECK(result.diags[0].message.find("this is a folder") != std::string::npos);
    }
    std::filesystem::remove_all(dir);
}

TEST_CASE("BuildStats:diagnostics are formatted for the command line", "[build-stats]") {
    chisel::lang::Diagnostic d;
    d.level = chisel::lang::DiagLevel::Warning;
    d.message = "text";
    CHECK(formatDiagnostic(d) == "warning: text");
    d.filePath = "a.scad";
    d.loc.line = 4;
    d.loc.col = 2;
    CHECK(formatDiagnostic(d) == "a.scad:5:3: warning: text");
}

// ---------------------------------------------------------------------------
// 2D shapes at the top level (#183), and resize() of 2D shapes (#184)
// ---------------------------------------------------------------------------
TEST_CASE("runBuild: a 2D shape is shown as a plate that isn't part of the model",
          "[headless][issue183]") {
    const auto flat = buildSource("translate([10, 0]) square([20, 5]);");
    CHECK(flat.ok());
    CHECK(flat.volume == 0.0);
    CHECK(flat.realIndexCount == 0);
    REQUIRE(flat.indices.size() == 36);
    glm::vec3 lo(1e9f), hi(-1e9f);
    for (const auto& v : flat.verts) {
        lo = glm::min(lo, v.pos);
        hi = glm::max(hi, v.pos);
    }
    CHECK(lo.x == Approx(10.0f));
    CHECK(hi.x == Approx(30.0f));
    CHECK(hi.y == Approx(5.0f));
    CHECK(lo.z == Approx(-0.1f));
    CHECK(hi.z == Approx(0.1f));

    const auto mixed = buildSource("square(20); cube(2); circle(9); %square(3);");
    CHECK(mixed.volume == Approx(8.0));
    CHECK(mixed.triCount == 12);
    CHECK(mixed.realIndexCount == 36);
    CHECK(mixed.indices.size() > 3 * 36);
    CHECK(exportedVolume(mixed) == Approx(8.0));
}

TEST_CASE("Volume: resize() of 2D shapes", "[headless][issue184]") {
    const std::string circle = " circle(5, $fn = 32);";
    const double area = 16.0 * 25.0 * std::sin(3.14159265358979 / 16.0);
    CHECK(volumeOf("linear_extrude(1) resize([20, 10])" + circle) == Approx(2 * area));
    CHECK(volumeOf("linear_extrude(1) resize([20, 0])" + circle) == Approx(2 * area));
    CHECK(volumeOf("linear_extrude(1) resize([20, 0], auto = true)" + circle) == Approx(4 * area));
    CHECK(volumeOf("linear_extrude(1) resize([20, -4], auto = true)" + circle) == Approx(4 * area));
    CHECK(volumeOf("linear_extrude(1) resize([0, 0, 50], auto = true)" + circle) == Approx(area));
    CHECK(
        volumeOf("linear_extrude(1) resize([4, 4]) { square(1); translate([1, 1]) square(1); }") ==
        Approx(8.0));
    CHECK(volumeOf("linear_extrude(1) translate([3, 3]) resize([4, 4]) projection() "
                   "cube([1, 2, 3]);") == Approx(16.0));
}

// Compared with OpenSCAD 2021.01, which starts a full turn at -X.
TEST_CASE("runBuild: where rotate_extrude() starts", "[headless][issue204]") {
    auto rangeX = [](const std::string& source) {
        const auto result = buildSource(source);
        double lo = 1e9, hi = -1e9;
        for (const auto& v : result.verts) {
            lo = std::min(lo, static_cast<double>(v.pos.x));
            hi = std::max(hi, static_cast<double>(v.pos.x));
        }
        CHECK(result.volume > 0.0);
        return std::pair(lo, hi);
    };
    for (const char* angle : {"", "angle = 360,", "angle = -360,", "angle = 500,"}) {
        INFO(angle);
        const auto [lo, hi] =
            rangeX(std::string("rotate_extrude(") + angle + " $fn = 3) square([5, 8]);");
        CHECK(lo == Approx(-5.0));
        CHECK(hi == Approx(2.5));
    }
    const auto negative = rangeX("rotate_extrude($fn = 3) translate([-5, 0]) square([5, 8]);");
    CHECK(negative.first == Approx(-2.5));
    CHECK(negative.second == Approx(5.0));
    const auto partial = rangeX("rotate_extrude(angle = 90, $fn = 8) square([5, 8]);");
    CHECK(partial.first == Approx(0.0).margin(1e-5));
    CHECK(partial.second == Approx(5.0));
}

TEST_CASE("runBuild: an object that can't be built doesn't cost the others",
          "[headless][issue212]") {
    const auto result = buildSource("linear_extrude(1) square(1e30); cube(1);");
    CHECK(result.volume == Approx(1.0));
    REQUIRE(result.diags.size() == 1);
    CHECK(result.diags[0].level == chisel::lang::DiagLevel::Error);
    CHECK(result.diags[0].message.starts_with("An object could not be built and is left out"));
}

TEST_CASE("runBuild: a huge number of segments or slices", "[headless][issue207][issue210]") {
    const auto sphere = buildSource("sphere(1, $fn = 1e9);");
    CHECK(sphere.volume == Approx(4.0 / 3.0 * 3.14159265).epsilon(1e-4));
    CHECK(sphere.triCount < 1'100'000);
    CHECK(buildSource("linear_extrude(height = 5, slices = 1e20) square(5);").volume ==
          Approx(125.0));
}

static std::vector<std::string> messagesOfSource(const std::string& source) {
    std::vector<std::string> out;
    for (const auto& d : buildSource(source).diags)
        out.push_back(d.message);
    return out;
}

TEST_CASE("runBuild: recursion has room for thousands of calls", "[headless][issue192]") {
    CHECK(messagesOfSource("function f(n) = n == 0 ? 0 : 1 + f(n - 1); echo(f(5000));") ==
          std::vector<std::string>{"ECHO: 5000"});
    CHECK(
        messagesOfSource("module m(n) if (n > 0) translate([1, 0, 0]) m(n - 1); else echo(\"end\");"
                         " m(2000);") == std::vector<std::string>{"ECHO: \"end\""});
    const auto endless = messagesOfSource("module m() m(); m();");
    CHECK(endless == std::vector<std::string>{"module recursion limit exceeded calling 'm'"});
}

TEST_CASE("runBuild: endless recursion with a growing value is an error, not out of memory",
          "[headless][issue192]") {
    for (const char* src :
         {"function f(v) = 1 + f(concat(v, [1])); echo(f([]));",
          "function f(s) = 1 + f(str(s, \"0123456789abcdef\")); echo(f(\"\"));"}) {
        INFO(src);
        const auto messages = messagesOfSource(src);
        REQUIRE(messages.size() == 1);
        CHECK(messages[0] == "Lists and strings take more than 2 GiB of memory; does the "
                             "recursion of function 'f' end?");
    }
}

TEST_CASE("exportStl: a model without 3D objects is an error", "[headless][issue183]") {
    const auto path = std::filesystem::temp_directory_path() / "chiselcad_no_export_test.stl";
    std::filesystem::remove(path);
    for (const char* src : {"square(5);", "%cube(1);", "x = 1;"}) {
        INFO(src);
        CHECK(exportStl(buildSource(src), path) == kNothingToExport);
        CHECK_FALSE(std::filesystem::exists(path));
    }
}

// ---------------------------------------------------------------------------
// Extrusions
// ---------------------------------------------------------------------------
TEST_CASE("runBuild: the walls of a twisted extrusion don't fold outwards", "[headless][issue205]") {
    // Within 1% of OpenSCAD 2021.01's volumes, measured there
    CHECK(volumeOf("linear_extrude(10, twist = 30, slices = 2)"
                   " difference() { translate([-1, -1]) square(10); square(8); }") ==
          Approx(387).epsilon(0.01));
    CHECK(volumeOf("linear_extrude(20, twist = 360, slices = 10)"
                   " difference() { circle(10, $fn = 20); circle(8, $fn = 20); }") ==
          Approx(2152).epsilon(0.01));
    // Both ways round alike
    CHECK(volumeOf("linear_extrude(10, twist = 50, slices = 3) translate([2, 0]) square(5);") ==
          Approx(volumeOf("linear_extrude(10, twist = -50, slices = 3)"
                          " mirror([1, 0]) translate([2, 0]) square(5);")));
    // Down to a point: a third of the prism
    CHECK(volumeOf("linear_extrude(9, twist = 90, scale = 0, slices = 200)"
                   " square(4, center = true);") == Approx(48).epsilon(0.01));
}

TEST_CASE("runBuild: extrusions have a limited number of triangles", "[headless][issue221]") {
    for (const std::string source :
         {"rotate_extrude($fn = 3000) translate([2, 0]) circle(1, $fn = 3000);",
          "linear_extrude(1, twist = 10, slices = 100000) circle(1, $fn = 100);"}) {
        INFO(source);
        const TempFile file(source, ".scad");
        chisel::csg::MeshCache cache;
        const BuildResult result = runBuild(file.path, {}, {}, cache);
        CHECK(result.ok());
        CHECK(result.triCount > 100'000);
        CHECK(result.triCount <= 2'100'000);
        REQUIRE(result.diags.size() == 1);
        CHECK(result.diags[0].level == chisel::lang::DiagLevel::Warning);
        CHECK(result.diags[0].message.find("limited to") != std::string::npos);
    }
}

TEST_CASE("runBuild: different scales for x and y need several slices", "[headless][issue226]") {
    const auto extrude = [](const std::string& args) {
        return volumeOf("linear_extrude(10, " + args + ") polygon([[0,0], [10,0], [10,10]]);");
    };
    // The volumes of OpenSCAD 2021.01, which all depend on the number of slices
    CHECK(extrude("scale = [2, 0.5]") == Approx(557.2917));
    CHECK(extrude("scale = [1, 1.1]") == Approx(523.6111));
    CHECK(extrude("scale = [5, 0.1]") == Approx(693.5605));
    CHECK(extrude("scale = [2, 0.5], $fn = 50") == Approx(544.1667));
    CHECK(extrude("scale = [2, 0.5], $fs = 0.5") == Approx(545.8333));
    CHECK(extrude("scale = [2, 0.5], slices = 1") == Approx(666.6667));
    CHECK(extrude("scale = [2, 0.5], twist = 90") == Approx(588.7481));
    CHECK(extrude("scale = 2") == Approx(1166.6667));
    // With a small twist, OpenSCAD has a single slice, and a volume of 672.
    CHECK(extrude("scale = [2, 0.5], twist = 1") == Approx(557.3).epsilon(0.01));
}

// ---------------------------------------------------------------------------
// DXF files in extrusions, and dxf_dim() and dxf_cross()
// ---------------------------------------------------------------------------

// A DXF file with these group codes and values, separated by spaces.
static std::string dxf(const std::string& entities) {
    std::istringstream words("0 SECTION 2 ENTITIES " + entities + " 0 ENDSEC 0 EOF");
    std::string lines;
    for (std::string word; words >> word;)
        lines += word + "\n";
    return lines;
}

// Rectangles: 2 x 1 at the origin on layer "a", and 5 x 1 at (10, 0) on layer "b"
static const char* const kTwoLayers = "0 LWPOLYLINE 8 a 70 1 10 0 20 0 10 2 20 0 10 2 20 1 10 0 20 1 "
                                      "0 LWPOLYLINE 8 b 70 1 10 10 20 0 10 15 20 0 10 15 20 1 10 10 20 1";

TEST_CASE("runBuild: extrusions of a file", "[headless][issue225]") {
    const TempFile drawing(dxf(kTwoLayers), ".dxf");
    const auto build = [&](std::string source) {
        for (std::size_t at; (at = source.find("FILE")) != std::string::npos;)
            source.replace(at, 4, "\"" + drawing.path.filename().string() + "\"");
        INFO(source);
        const TempFile file(source, ".scad");
        chisel::csg::MeshCache cache;
        BuildResult result = runBuild(file.path, {}, {}, cache);
        CHECK(result.ok());
        CHECK(std::count(result.files.begin(), result.files.end(), drawing.path) == 1);
        return result;
    };
    const auto volume = [&](const std::string& source) {
        const BuildResult result = build(source);
        for (const auto& d : result.diags)
            UNSCOPED_INFO(d.message);
        CHECK(result.diags.empty());
        return result.volume;
    };
    CHECK(volume("linear_extrude(file = FILE);") == Approx(700));
    CHECK(volume("linear_extrude(file = FILE, height = 3, layer = \"b\");") == Approx(15));
    CHECK(volume("linear_extrude(3, file = FILE);") == Approx(21));
    CHECK(volume("linear_extrude(FILE, \"a\", 3);") == Approx(6));
    CHECK(volume("linear_extrude(FILE, 3);") == Approx(21));
    CHECK(volume("linear_extrude(FILE, height = 3);") == Approx(21));
    // The scale is only that of the top, as without a file. OpenSCAD applies it twice.
    CHECK(volume("linear_extrude(file = FILE, layer = \"a\", height = 3, scale = 2);") == Approx(14));
    // By the theorem of Pappus: 1 x 5 at a distance of 12.5, and moved to 2.5
    const double turn = 2 * 3.14159265;
    CHECK(volume("rotate_extrude(file = FILE, layer = \"b\", $fn = 500);") ==
          Approx(5 * 12.5 * turn).epsilon(0.001));
    CHECK(volume("rotate_extrude(file = FILE, layer = \"b\", origin = [10, 0], $fn = 500);") ==
          Approx(5 * 2.5 * turn).epsilon(0.001));
    // All arguments can be given without names. OpenSCAD's volumes, except for its scale
    CHECK(volume("rotate_extrude(FILE, \"b\", [10, 0]);") == Approx(76.537).epsilon(0.001));
    CHECK(volume("rotate_extrude(FILE, \"b\", [10, 0], 2);") == Approx(623.735).epsilon(0.001));
    CHECK(volume("linear_extrude(FILE, \"a\", 3, [0, 0], 1, false, 90);") ==
          Approx(6.982).epsilon(0.001));
    CHECK(volume("linear_extrude(FILE, \"a\", 3, [1, 1], 2, true);") == Approx(14));
    CHECK(volume("linear_extrude(FILE, 3, [1, 1], 2);") == Approx(49));
    CHECK(volume("linear_extrude(FILE, \"a\", 3, layer = \"b\");") == Approx(15));
    CHECK(volume("linear_extrude(1) import(FILE, \"a\");") == Approx(2));
    CHECK(volume("linear_extrude(1) import(FILE, \"a\", 3, [1, 1], 2);") == Approx(8));
    // import() has the same arguments, and a scale of its own.
    CHECK(volume("linear_extrude(3) import(FILE, scale = 2);") == Approx(84));
    CHECK(volume("rotate_extrude($fn = 500) import(FILE, layer = \"b\", origin = [10, 0]);") ==
          Approx(5 * 2.5 * turn).epsilon(0.001));

    const auto message = [&](const std::string& source) {
        const BuildResult result = build(source);
        REQUIRE(result.diags.size() == 1);
        return result.diags[0].message;
    };
    CHECK(message("linear_extrude(file = FILE, height = 3) square(9);") ==
          "linear_extrude(): the children are ignored because of the file");
    CHECK(message("linear_extrude(3) import(FILE, scale = 0);") ==
          "import(): scale must be a number other than 0; ignoring it");
    CHECK(message("linear_extrude(3) import(FILE, origin = 1);") ==
          "import(): origin must be a list of 2 numbers; ignoring it");
    CHECK(message("linear_extrude(file = FILE, layer = 1);") ==
          "linear_extrude(): layer must be a string, not number; ignoring it");
}

TEST_CASE("runBuild: extrusions of a file that can't be used", "[headless][issue225]") {
    for (const std::string source : {"linear_extrude(file = \"no such.dxf\");",
                                     "rotate_extrude(file = \"no such.svg\");",
                                     "linear_extrude(file = \"a.stl\", height = 3);"}) {
        INFO(source);
        const TempFile file(source, ".scad");
        chisel::csg::MeshCache cache;
        const BuildResult result = runBuild(file.path, {}, {}, cache);
        REQUIRE(result.diags.size() == 1);
        CHECK(result.diags[0].level == chisel::lang::DiagLevel::Error);
    }
    // As if they weren't there
    CHECK(volumeOf("linear_extrude(3, file = undef) square(1);") == Approx(3));
    CHECK(volumeOf("linear_extrude(3, file = \"\") square(1);") == Approx(3));
}

TEST_CASE("runBuild: dxf_dim() and dxf_cross()", "[headless][issue227]") {
    const auto dimension = [](const std::string& name, const std::string& fields) {
        return " 0 DIMENSION 8 dim 1 " + name + " 70 " + fields;
    };
    const auto line = [](const std::string& layer, const std::string& from, const std::string& to) {
        const auto space = [](const std::string& p) { return p.find(','); };
        return " 0 LINE 8 " + layer + " 10 " + from.substr(0, space(from)) + " 20 " +
               from.substr(space(from) + 1) + " 11 " + to.substr(0, space(to)) + " 21 " +
               to.substr(space(to) + 1);
    };
    const TempFile drawing(
        dxf(dimension("width", "0 50 0 13 10 23 0 14 3 24 4") +
            dimension("height", "32 50 90 13 10 23 0 14 3 24 4") +
            dimension("aligned", "1 13 0 23 0 14 3 24 4") +
            dimension("angle", "2 13 0 23 0 14 10 24 0 15 0 25 0 10 0 20 5") +
            dimension("diameter", "3 10 0 20 0 15 6 25 8") +
            dimension("radius", "4 10 0 20 0 15 3 25 4") +
            dimension("reflex", "5 15 0 25 0 13 5 23 0 14 0 24 5 10 -5 20 -5") +
            dimension("y", "6 13 7 23 9") + dimension("x", "70 13 7 23 9") +
            dimension("odd", "9") +
            // A corner, and then a cross
            line("cross", "20,0", "30,0") + line("cross", "30,0", "30,10") +
            line("cross", "0,0", "10,10") + line("cross", "0,10", "10,0") +
            line("corner", "0,0", "1,0") + line("corner", "0,0", "0,1") +
            line("short", "0,0", "4,4") + line("short", "0,10", "4,6")),
        ".dxf");
    const auto messages = [&](const std::string& call) {
        std::string source = "echo(" + call + "); cube();";
        source.replace(source.find("FILE"), 4, "\"" + drawing.path.filename().string() + "\"");
        const TempFile file(source, ".scad");
        chisel::csg::MeshCache cache;
        const BuildResult result = runBuild(file.path, {}, {}, cache);
        CHECK(result.ok());
        CHECK(std::count(result.files.begin(), result.files.end(), drawing.path) == 1);
        std::string out;
        for (const auto& d : result.diags)
            out += (out.empty() ? "" : " | ") + d.message;
        return out;
    };
    const std::string inFile = " in '" + drawing.path.filename().string() + "'";

    for (const auto& [name, value] :
         {std::pair<std::string, std::string>{"width", "7"}, {"height", "4"}, {"aligned", "5"},
          {"angle", "90"}, {"diameter", "10"}, {"radius", "5"}, {"reflex", "270"}, {"x", "7"},
          {"y", "9"}}) {
        INFO(name);
        CHECK(messages("dxf_dim(file = FILE, name = \"" + name + "\")") == "ECHO: " + value);
    }
    CHECK(messages("dxf_dim(FILE, \"dim\", \"height\")") == "ECHO: 4");
    CHECK(messages("dxf_dim(FILE)") == "ECHO: 7"); // the first one
    // Lengths are scaled and positions also moved, but angles stay the same.
    CHECK(messages("dxf_dim(FILE, name = \"width\", origin = [1, 2], scale = -2)") == "ECHO: 14");
    CHECK(messages("dxf_dim(FILE, name = \"y\", origin = [1, 2], scale = 2)") == "ECHO: 14");
    CHECK(messages("dxf_dim(FILE, name = \"angle\", scale = 2)") == "ECHO: 90");

    CHECK(messages("dxf_cross(file = FILE, layer = \"cross\")") == "ECHO: [5, 5]");
    CHECK(messages("dxf_cross(FILE, \"cross\", [1, 2], 2)") == "ECHO: [8, 6]");
    CHECK(messages("dxf_cross(FILE, \"short\")") == "ECHO: [5, 5]");

    CHECK(messages("dxf_dim(FILE, name = \"depth\", layer = \"dim\")") ==
          "ECHO: undef | dxf_dim(): there's no dimension 'depth' on layer 'dim'" + inFile);
    CHECK(messages("dxf_dim(FILE, name = \"odd\")") ==
          "ECHO: undef | dxf_dim(): dimension 'odd' is of an unknown type" + inFile);
    CHECK(messages("dxf_cross(FILE, \"corner\")") ==
          "ECHO: undef | dxf_cross(): there are no lines that cross on layer 'corner'" + inFile);
    CHECK(messages("dxf_dim(FILE, scale = 0)") ==
          "ECHO: 7 | dxf_dim(): scale must be a number other than 0; ignoring it");
}

TEST_CASE("runBuild: dxf_dim() finds its file next to the script that calls it",
          "[headless][issue227]") {
    const std::filesystem::path folder =
        std::filesystem::temp_directory_path() /
        ("chiselcad_test_" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(folder / "lib");
    std::ofstream(folder / "lib" / "a.dxf") << dxf("0 DIMENSION 1 w 70 1 13 0 23 0 14 3 24 4");
    std::ofstream(folder / "lib" / "lib.scad") << "w = dxf_dim(\"a.dxf\"); function size() = w;";
    std::ofstream(folder / "main.scad") << "use <lib/lib.scad>\ncube(size());";
    chisel::csg::MeshCache cache;
    const BuildResult result = runBuild(folder / "main.scad", {}, {}, cache);
    std::filesystem::remove_all(folder);
    CHECK(result.diags.empty());
    CHECK(result.volume == Approx(125));
}

// ---------------------------------------------------------------------------
// BuildResult::files
// ---------------------------------------------------------------------------
TEST_CASE("runBuild: lists every file that the model depends on", "[headless][issue196]") {
    const TempFile part("module part() import(\"no such.svg\");", ".scad");
    const TempFile broken("cube(", ".scad");
    const auto folder = part.path.parent_path();
    const auto build = [&](const std::string& source) {
        const TempFile file(source, ".scad");
        chisel::csg::MeshCache cache;
        BuildResult result = runBuild(file.path, {}, {}, cache);
        CHECK(std::count(result.files.begin(), result.files.end(), file.path) == 1);
        return result;
    };
    const auto has = [](const BuildResult& result, const std::filesystem::path& path) {
        return std::count(result.files.begin(), result.files.end(), path) > 0;
    };
    auto result = build("use <" + part.path.filename().string() +
                        ">\npart(); surface(\"no such.dat\");"
                        " linear_extrude(1) text(\"a\", font = \"no such.ttf\");");
    CHECK(has(result, part.path));
    // Also those that are missing: they could be created later.
    CHECK(has(result, folder / "no such.svg"));
    CHECK(has(result, folder / "no such.dat"));
    CHECK(has(result, folder / "no such.ttf"));

    // After an error as well, or saving the correction wouldn't start a build.
    result = build("include <" + broken.path.filename().string() + ">\ninclude <missing.scad>");
    CHECK_FALSE(result.ok());
    CHECK(has(result, broken.path));
    CHECK(has(result, folder / "missing.scad"));
}

// ---------------------------------------------------------------------------
// Large models. Without what is tested here, each of them takes minutes.
// ---------------------------------------------------------------------------
TEST_CASE("runBuild: extrudes outlines with many points", "[headless][issue228]") {
    const double pi = std::acos(-1.0);
    CHECK(volumeOf("linear_extrude(2) circle(1, $fn = 100000);") == Approx(2 * pi));
    CHECK(volumeOf("linear_extrude(1, scale = 2, center = true) circle(1, $fn = 30000);") ==
          Approx(pi * 7 / 3));
    CHECK(volumeOf("linear_extrude(1) difference() { circle(2, $fn = 30000); "
                   "circle(1, $fn = 30000); }") == Approx(3 * pi));
    CHECK(volumeOf("linear_extrude(1) polygon([for (i = [0:29999]) [i, i % 2], [30000, -5], "
                   "[0, -5]]);") == Approx(164997.5));
    CHECK(volumeOf("linear_extrude(1) for (i = [0:4999]) translate([2 * i, 0]) square(1);") ==
          Approx(5000));
}

TEST_CASE("runBuild: an outline can have too many points", "[headless][issue228]") {
    // 1100 x 1000 squares, which only touch at their corners
    const auto dir = std::filesystem::temp_directory_path() / "chiselcad_test_too_large";
    std::filesystem::create_directories(dir);
    const auto file = dir / "a.scad";
    std::ofstream(file) << "module row() for (x = [0:549]) translate([2 * x, 0]) square(1);\n"
                           "linear_extrude(1) for (y = [0:499]) translate([0, 2 * y]) row();\n"
                           "cube();";
    chisel::csg::MeshCache cache;
    const auto result = runBuild(file, {}, {}, cache);
    std::filesystem::remove_all(dir);
    REQUIRE(result.diags.size() == 1);
    CHECK(result.diags[0].level == chisel::lang::DiagLevel::Error);
    CHECK(result.diags[0].message ==
          "linear_extrude(): the outline has 1100000 points, more than the limit of 1000000; "
          "rendered as empty");
    CHECK(result.volume == Approx(1.0)); // the cube
}

TEST_CASE("runBuild: deeply nested modules", "[headless][issue223]") {
    CHECK(volumeOf("module m(n) { if (n > 0) { cube(); translate([0, 0, 2]) m(n - 1); } } "
                   "m(2000);") == Approx(2000));
    // Each of the holes only cuts the cubes next to it.
    CHECK(volumeOf("module m(n) { if (n > 0) difference() { union() { cube(); "
                   "translate([0, 0, 2]) m(n - 1); } cube(0.5); } } m(1000);") == Approx(875));
    CHECK(volumeOf("module m(n) { if (n > 0) difference() { m(n - 1); translate([n, 0, 0]) "
                   "cube(0.5); } else cube([1001, 1, 1]); } m(1000);") == Approx(876));
}

TEST_CASE("runBuild: a difference() only cuts what it touches", "[headless][issue223]") {
    // The hole goes through two of the three cubes, which overlap.
    CHECK(volumeOf("difference() { union() { cube(2); translate([1, 0, 0]) cube(2); "
                   "translate([9, 0, 0]) cube(2); } translate([0.5, 0.5, -1]) cube([2, 1, 9]); "
                   "translate([20, 0, 0]) cube(); }") == Approx(12 + 8 - 4));
    CHECK(volumeOf("difference() { for (i = [0:2999]) translate([2 * i, 0, 0]) cube(); "
                   "for (i = [0:2999]) translate([2 * i + 0.5, 0, 0]) cube(); }") == Approx(1500));
    CHECK(volumeOf("difference() { cube(2); }") == Approx(8));
    CHECK(volumeOf("difference() { union() {} cube(2); }") == 0.0);
    CHECK(volumeOf("difference() { cube(); cube(2); }") == 0.0);
    CHECK(volumeOf("difference() { difference() { cube(3); cube(1); } "
                   "difference() { cube(2); cube(1); } }") == Approx(27 - 8));
}

TEST_CASE("runBuild: nested rounded offsets", "[headless][issue223]") {
    const auto nested = [](const std::string& arguments, int levels) {
        return volumeOf("module m(n) { if (n > 0) offset(" + arguments +
                        ") m(n - 1); else square(1); } linear_extrude(1) m(" +
                        std::to_string(levels) + ");");
    };
    // The outline is a square with rounded corners, a bit smaller as the arcs aren't round.
    const auto exact = [](double r) { return 1 + 4 * r + std::acos(-1.0) * r * r; };
    CHECK(nested("0.1, $fn = 100", 1) == Approx(exact(0.1)).epsilon(0.001));
    CHECK(nested("0.1, $fn = 100", 100) == Approx(exact(10.0)).epsilon(0.001));
    CHECK(nested("0.01, $fn = 100", 100) == Approx(exact(1.0)).epsilon(0.001));
    CHECK(nested("1", 100) == Approx(exact(100.0)).epsilon(0.01));
}

TEST_CASE("runBuild: an extrusion that is too thin is reported", "[headless][issue231]") {
    const auto dir = std::filesystem::temp_directory_path() / "chiselcad_test_too_thin";
    std::filesystem::create_directories(dir);
    const auto file = dir / "a.scad";
    chisel::csg::MeshCache cache;
    for (const std::string arguments : {"1e20, scale = [2, 1]", "1e15, twist = 10"}) {
        std::ofstream(file) << "linear_extrude(" << arguments << ") square(10);\ncube();";
        const auto result = runBuild(file, {}, {}, cache);
        REQUIRE(result.diags.size() == 1);
        CHECK(result.diags[0].level == chisel::lang::DiagLevel::Error);
        CHECK(result.diags[0].message == "linear_extrude(): the shape is too thin for its size "
                                         "to be built; rendered as empty");
        CHECK(result.volume == Approx(1.0)); // the cube
    }
    // The messages are in the order of the script.
    std::ofstream(file) << "difference() { rotate_extrude() translate([-1, 0]) square(3);\n"
                           "linear_extrude(1e20, scale = [2, 1]) square(10); }";
    const auto two = runBuild(file, {}, {}, cache);
    REQUIRE(two.diags.size() == 2);
    CHECK(two.diags[0].message.starts_with("rotate_extrude()"));
    CHECK(two.diags[1].message.starts_with("linear_extrude()"));
    // An empty shape isn't a problem.
    std::ofstream(file) << "linear_extrude(1) square(0);\ncube();";
    CHECK(runBuild(file, {}, {}, cache).diags.empty());
    std::filesystem::remove_all(dir);
}

// ---------------------------------------------------------------------------
// Rotated and moved parts whose faces lie in the same plane (#234)
// ---------------------------------------------------------------------------
// The volume is hardly any different if a paper-thin layer remains, but the area is.
static double areaOf(const std::string& src) {
    chisel::lang::Lexer lexer(src);
    chisel::lang::Parser parser(lexer.tokenize());
    const auto parsed = parser.parse();
    REQUIRE_FALSE(parser.hasErrors());
    double area = 0.0;
    chisel::util::runWithStack(chisel::util::kScriptStackSize, [&] {
        const auto scene = chisel::csg::CsgEvaluator{}.evaluate(parsed);
        chisel::csg::MeshCache cache;
        chisel::csg::MeshEvaluator evaluator(cache);
        evaluator.evaluate(scene);
        for (const auto& mesh : evaluator.model())
            area += mesh.SurfaceArea();
    });
    return area;
}

TEST_CASE("Volume:no thin remains around a rotated difference()", "[headless][issue234]") {
    const std::string notched = "difference() { cube([5,4,4]); cylinder(4, 3, 3, $fn=7); }";
    const double hullVolume = volumeOf("hull() " + notched);
    const double area = areaOf(notched);
    CHECK(hullVolume == Approx(63.37).epsilon(0.001));
    CHECK(volumeOf("hull() rotate([0,45,41]) " + notched) == Approx(hullVolume));
    std::mt19937 random(234); // NOLINT: the same numbers every time
    for (int i = 0; i < 25; ++i) {
        const auto angle = [&] {
            return std::to_string(random() % 360);
        };
        const std::string rotation = "rotate([" + angle() + "," + angle() + "," + angle() + "]) ";
        INFO(rotation);
        CHECK(volumeOf("hull() " + rotation + notched) == Approx(hullVolume));
        CHECK(areaOf(rotation + notched) == Approx(area));
        CHECK(areaOf("translate([0.1,0.2,0.3]) " + rotation + "scale(1.1) " + notched) ==
              Approx(1.21 * area));
    }
}

TEST_CASE("Volume:parts that are rotated the same way fit together", "[headless][issue234]") {
    const std::string turn = "rotate([20,30,40]) ";
    const std::string first = turn + "cube(5); ";
    const std::string second = turn + "translate([5,0,0]) cube([3.3,5,5]); ";
    const std::string slot = turn + "translate([1,1,0]) cube([1,1,5]); ";
    // On their own, in a group, a module and a loop
    CHECK(areaOf(first + second) == Approx(216.0));
    CHECK(areaOf("union() { " + first + second + "}") == Approx(216.0));
    CHECK(areaOf("module a() { " + first + "} a(); " + second) == Approx(216.0));
    CHECK(areaOf("for (i=[0:2]) " + turn + "translate([i*1.1,0,0]) cube([1.1,2,3]);") ==
          Approx(45.0));
    CHECK(areaOf(turn + "{ cube(5); translate([5,0,0]) cube([3.3,5,5]); }") == Approx(216.0));
    CHECK(areaOf("difference() { " + first + slot + "}") == Approx(168.0));
    CHECK(areaOf("intersection() { " + first + slot + "}") == Approx(22.0));
    // 2-D shapes
    const std::string plate = "difference() { square(5); translate([1.1,0]) square([1.3,5]); }";
    CHECK(areaOf("linear_extrude(2) rotate(17) " + plate) == Approx(91.8));
    CHECK(areaOf("rotate(17) linear_extrude(2) " + plate) == Approx(91.8));
    CHECK(areaOf("linear_extrude(2) { rotate(17) square(5); "
                 "rotate(17) translate([5,0]) square([3.3,5]); }") == Approx(136.2));
    // Turned differently, they only overlap.
    CHECK(
        volumeOf("difference() { cube(5, center=true); rotate(90) cube([5,1,5], center=true); }") ==
        Approx(100.0));
}

TEST_CASE("Volume:transforms of deeply nested groups", "[headless][issue234]") {
    // From 100 levels on, every part is moved on its own. The model is the same.
    for (const int depth : {5, 99, 100, 101, 300}) {
        INFO(depth);
        const std::string n = std::to_string(depth);
        CHECK(volumeOf("module m(n) { cube(1); if (n > 0) translate([2,0,0]) m(n-1); } m(" + n +
                       ");") == Approx(depth + 1.0));
        CHECK(volumeOf("module m(n) { cube([1,1,2]); if (n > 0) translate([2,0,0]) rotate([0,0,90])"
                       " difference() { m(n-1); translate([-9,-9,1]) cube([18,18,2]); } } m(" +
                       n + ");") == Approx(2.0 + std::min(depth, 3)));
    }
}

TEST_CASE("Volume:resize() measures the rotated parts", "[headless][issue234]") {
    // They don't touch each other.
    CHECK(
        volumeOf("resize([10,0,0]) rotate([20,30,40]) { cube(1); translate([5,0,0]) cube(1); }") ==
        Approx(3.9736).epsilon(0.0001));
}

TEST_CASE("Volume:hull() of almost equal points and noisy cuts", "[headless][issue234]") {
    // Manifold's hull was dented
    CHECK(volumeOf("hull() { translate([-4,3.147,0]) { mirror([1,0,0]) linear_extrude(3) "
                   "translate([0.007,-4.755]) offset(0.3) rotate(84.91) circle(3.484,$fn=8); "
                   "rotate([0,45,0.576]) linear_extrude(3) square([4,3.795]); "
                   "sphere(2.569,$fn=7); sphere(2.843,$fn=4); } mirror([1,0,0]) "
                   "translate([1.499,-5,-1.643]) cylinder(2.969,1,1,$fn=7); }") ==
          Approx(364.0816).epsilon(0.0001));
    // The sphere's cut had points at z = 1e-17.
    CHECK(volumeOf("hull() { mirror([1,0,0]) difference() { cube([1.897,3.639,4.939]); "
                   "difference() { linear_extrude(4) rotate(68.716) square([4.521,4.162]); "
                   "sphere(2.517,$fn=10); } } }") == Approx(32.918).epsilon(0.0001));
    CHECK(volumeOf("hull() translate([5.51,6,-1]) difference() { mirror([1,0,0]) "
                   "cylinder(3,3,1,$fn=7); sphere(2.415,$fn=5); cube([3.784,1.655,4.695]); }") ==
          Approx(34.8773).epsilon(0.0001));
    CHECK(volumeOf("hull() { }") == 0.0);
    CHECK(volumeOf("hull() { cube(1e-6); }") == Approx(1e-18));
    CHECK(volumeOf("hull() { translate([1000,0,0]) cube(1); cube(1); }") == Approx(1001.0));
}

// ---------------------------------------------------------------------------
// offset(r = ...) has as many points as in OpenSCAD (#235)
// ---------------------------------------------------------------------------
TEST_CASE("Volume:the corners of offset(r) are like OpenSCAD's", "[headless][issue235]") {
    const auto offset = [](const std::string& arguments, const std::string& shape = "square(5);") {
        return volumeOf("linear_extrude(1) offset(" + arguments + ") " + shape);
    };
    CHECK(offset("r=1") == Approx(47.0));
    CHECK(offset("r=3") == Approx(110.1424));
    CHECK(offset("r=-1") == Approx(9.0));
    CHECK(offset("r=0") == Approx(25.0));
    CHECK(offset("r=-3") == 0.0);
    struct Case {
        int fn;
        double area;
    };
    for (const Case c : {Case{5, 47.0},
                         {6, 47.0},
                         {7, 47.8106},
                         {8, 47.8284},
                         {10, 47.7936},
                         {16, 48.0615},
                         {50, 48.1321}}) {
        INFO(c.fn);
        CHECK(offset("r=1, $fn=" + std::to_string(c.fn)) == Approx(c.area).epsilon(1e-5));
    }
    // Holes shrink if the shape grows, and vice versa.
    const std::string frame = "difference() { square(9); translate([3,3]) square(";
    CHECK(offset("r=-1", frame + "2); }") == Approx(35.0));
    CHECK(offset("r=1, $fn=8", frame + "4); }") == Approx(115.8284));
    CHECK(offset("r=1", frame + "2); }") == Approx(119.0)); // no hole any more
    // delta isn't changed.
    CHECK(offset("delta=1") == Approx(49.0));
}

TEST_CASE("Volume:deeply nested code doesn't crash", "[headless][issue236]") {
    const auto nested = [](const std::string& s, int n) {
        std::string out;
        for (int i = 0; i < n; ++i)
            out += s;
        return out;
    };
    // The limits of the parser are lower than this. What it has read by then is deleted.
    constexpr int n = 300'000;
    for (const std::string& src :
         {nested("union() {", n) + "cube(1);" + nested("}", n),
          nested("rotate(1) ", n) + "cube(1);", "x = " + nested("[", n) + nested("]", n) + ";",
          "x = 1" + nested("+1", n) + ";"}) {
        chisel::lang::Lexer lexer(src);
        chisel::lang::Parser parser(lexer.tokenize());
        parser.parse();
        CHECK(parser.hasErrors());
    }
    CHECK(volumeOf("module m(n) { if (n > 0) translate([0.001,0,0]) m(n-1); else cube(1); } "
                   "m(3000);") == Approx(1.0));
}

TEST_CASE("Volume:many rotated copies are fast", "[headless][issue234]") {
    // Those that are a quarter turn apart form a group, which spans the whole ring. This took a
    // minute when each group became a single solid.
    const auto start = std::chrono::steady_clock::now();
    const std::string ring = "for (a = [0:0.25:359.75]) rotate(a) translate([1000,0,0]) ";
    const double one = volumeOf("sphere(1, $fn=16);");
    CHECK(volumeOf(ring + "sphere(1, $fn=16);") == Approx(1440 * one));
    CHECK(volumeOf("difference() { cylinder(1, 1100, 1100, $fn=100); " + ring +
                   "translate([0,0,-1]) cube(4); }") ==
          Approx(volumeOf("cylinder(1, 1100, 1100, $fn=100);") - 1440 * 16));
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(40));
}

TEST_CASE("runBuild: rotated copies as objects of their own", "[headless][issue234]") {
    const auto dir = std::filesystem::temp_directory_path() / "chiselcad_test_copies";
    std::filesystem::create_directories(dir);
    const auto file = dir / "a.scad";
    chisel::csg::MeshCache cache;
    // Of the first three, two touch each other. The third doesn't, and the last isn't rotated.
    std::ofstream(file) << "rotate(33) cube(5); rotate(33) translate([5,0,0]) cube([3.3,5,5]);\n"
                           "rotate(33) translate([20,0,0]) cube(1); translate([0,0,50]) cube(1);";
    const auto result = runBuild(file, {}, {}, cache);
    CHECK(result.diags.empty());
    CHECK(result.volume == Approx(209.5));
    CHECK(result.surfaceArea == Approx(228.0));
    std::filesystem::remove_all(dir);
}

TEST_CASE("runBuild: coordinates beyond single precision are an error", "[headless][issue234]") {
    const auto dir = std::filesystem::temp_directory_path() / "chiselcad_test_too_far";
    std::filesystem::create_directories(dir);
    const auto file = dir / "a.scad";
    chisel::csg::MeshCache cache;
    for (const std::string src :
         {"scale([1e20,1,1]) scale([1e20,1,1]) cube(1);", "scale(1e30) scale(1e30) sphere(1);",
          "translate([3e38,0,0]) translate([3e38,0,0]) cube(1);",
          "scale([1e20,1,1]) scale([1e20,1,1]) union() { cube(1); cube(2); }",
          "%scale([1e20,1,1]) scale([1e20,1,1]) cube(1);",
          "%scale([1e20,1,1]) scale([1e20,1,1]) square(1);",
          "rotate(33) scale([1e20,1,1]) scale([1e20,1,1]) cube(1); rotate(33) cube(0);"}) {
        INFO(src);
        std::ofstream(file) << src << "\ncube(1);";
        const auto result = runBuild(file, {}, {}, cache);
        REQUIRE(result.diags.size() == 1);
        CHECK(result.diags[0].level == chisel::lang::DiagLevel::Error);
        CHECK(result.volume == Approx(1.0)); // the last cube
        for (const auto& vertex : result.verts)
            CHECK(std::isfinite(vertex.pos.x));
    }
    // What is made small again is fine.
    std::ofstream(file) << "scale(1e-30) scale(1e30) scale(1e30) scale(1e-30) cube(2);";
    const auto result = runBuild(file, {}, {}, cache);
    CHECK(result.diags.empty());
    CHECK(result.volume == Approx(8.0));
    std::filesystem::remove_all(dir);
}

TEST_CASE("Volume:hull() is checked for dents", "[headless][issue238]") {
    const auto check = [](const std::string& src, double volume, double area) {
        CHECK(volumeOf(src) == Approx(volume).epsilon(0.0001));
        CHECK(areaOf(src) == Approx(area).epsilon(0.0001));
    };
    check("hull() { rotate([30,0,24.957]) difference() { rotate([90,0,19]) hull() "
          "rotate([0,0,83.2]) cylinder(5,2,1,$fn=7); rotate([90,0,74.052]) "
          "cylinder(1.729,2.819,1,$fn=7); } translate([-1,-2.428,-1]) linear_extrude(1.599) "
          "rotate(19.989) square([4,5]); }",
          71.6428, 100.3571);
    check("hull() translate([-1,-5,-4.912]) rotate([30,0,22.795]) { mirror([1,0,0]) "
          "linear_extrude(1.689) offset(delta=-0.2) { square([5,5]); rotate(70.819) "
          "square([4,1.646]); } rotate([30,0,82]) cube([3,2,1.91]); mirror([1,0,0]) "
          "linear_extrude(4) square([3,1.967]); }",
          82.2913, 109.8464);
    // Solids that only touch have nothing in common, so they don't make the hull larger.
    check("hull() { cube(1); intersection() { rotate(41) translate([5,0,0]) cube(1); "
          "rotate(41) translate([6,0,0]) cube(1); } }",
          1.0, 6.0);
}

TEST_CASE("Volume:copies that coincide are only counted once", "[headless][issue234]") {
    // Four cubic millimetres too many, as some copies differed by a rounding error
    CHECK(volumeOf("for (q=[0:2]) translate([q*3,0,0]) { translate([0.054,-4,5.816]) "
                   "for (q=[0:2]) translate([q*3,0,0]) { rotate([0,45,18.45]) for (q=[0:2]) "
                   "translate([q*3,0,0]) translate([6,-6,1]) linear_extrude(2) "
                   "offset(delta=-0.2) { square([4,1]); rotate(55.683) { rotate(42.63) "
                   "square([2.585,4.778]); translate([3.669,-1]) circle(1,$fn=13); } "
                   "square([1,5]); } for (q=[0:2]) { cylinder(2.243,3,1,$fn=7); "
                   "cube([4,4,2.155]); } } }") == Approx(563.916).epsilon(0.0001));
    // Tiny objects aren't rounded away.
    CHECK(volumeOf("scale(1e12) translate([1e-12,0,0]) rotate(33) cube(1e-12);") == Approx(1.0));
}

TEST_CASE("Volume:faces at irrational coordinates cancel out", "[headless][issue234]") {
    for (const std::string h : {"10/3", "sqrt(2)", "0.1+0.2", "PI", "1.1*3", "3"}) {
        INFO(h);
        const std::string set = "h = " + h + "; ";
        const double height = volumeOf(set + "cube([1,1,h]);");
        // One is moved, the other isn't.
        CHECK(volumeOf(set + "hull() difference() { cube([5,5,h]); "
                             "translate([3,-1,0]) cube([4,7,h]); }") == Approx(15 * height));
        CHECK(areaOf(set + "difference() { cube([5,5,h]); translate([1,1,0]) cube([2,2,h]); }") ==
              Approx(2 * 21 + 28 * height));
        CHECK(areaOf(set + "difference() { cube([5,5,h]); translate([1,1,h]) mirror([0,0,1]) "
                           "cube([2,2,h]); }") == Approx(2 * 21 + 28 * height));
        CHECK(volumeOf(set + "hull() difference() { cylinder(h, 5, 5, $fn=6); "
                             "rotate(17) cylinder(h, 6, 6, $fn=5); }") ==
              Approx(volumeOf(set + "linear_extrude(h) hull() difference() { circle(5, $fn=6); "
                                    "rotate(17) circle(6, $fn=5); }")));
        // The same height, reached in different steps
        const std::string stack = "{ cube([2,2,h]); translate([0,0,h]) cube([2,2,h]); }";
        CHECK(areaOf(set + "union() " + stack) == Approx(8 + 16 * height));
        CHECK(areaOf(set + "difference() { cube([5,5,2*h]); translate([1,1,0]) " + stack + " }") ==
              Approx(2 * 21 + 56 * height));
        CHECK(areaOf(set + "difference() { difference() { cube([5,5,h]); translate([1,1,-1]) "
                           "cube([1,1,9]); } translate([3,3,0]) cube([1,1,h]); }") ==
              Approx(2 * 23 + 28 * height));
        CHECK(areaOf(set + "rotate([20,30,40]) difference() { cube([5,5,h]); "
                           "translate([1,1,0]) cube([2,2,h]); }") == Approx(2 * 21 + 28 * height));
    }
}

TEST_CASE("runBuild: objects that touch at irrational coordinates", "[headless][issue234]") {
    const auto dir = std::filesystem::temp_directory_path() / "chiselcad_test_irrational";
    std::filesystem::create_directories(dir);
    const auto file = dir / "a.scad";
    chisel::csg::MeshCache cache;
    std::ofstream(file) << "cube([1,1,0.3]); translate([0,0,0.1+0.2]) cube(1);";
    CHECK(runBuild(file, {}, {}, cache).surfaceArea == Approx(7.2));
    std::ofstream(file) << "translate([0,0,-0.1]) cube([1,1,0.8]); translate([0,0,0.7]) cube(1);";
    CHECK(runBuild(file, {}, {}, cache).surfaceArea == Approx(2 + 4 * 1.8));
    // A real gap stays.
    std::ofstream(file) << "cube(1); translate([0,0,1.000001]) cube(1);";
    CHECK(runBuild(file, {}, {}, cache).surfaceArea == Approx(12.0));
    std::filesystem::remove_all(dir);
}

TEST_CASE("Volume:2D shapes line up with solids", "[headless][issue234]") {
    for (const std::string w : {"10/3", "sqrt(2)", "PI*7", "0.1+0.2", "1000/3", "1/300"}) {
        INFO(w);
        const std::string set = "w = " + w + "; ";
        const double width = volumeOf(set + "cube([w,1,1]);");
        CHECK(areaOf(set + "difference() { linear_extrude(1) square(w); cube([w,w,1]); }") == 0.0);
        CHECK(areaOf(set + "difference() { cube([w,w,1]); linear_extrude(1) square(w); }") == 0.0);
        CHECK(volumeOf(set + "hull() difference() { linear_extrude(2) square([w,1]); "
                             "cube([w,1,1]); }") == Approx(width));
        // The error must not grow with the size.
        CHECK(volumeOf(set + "hull() difference() { scale(100) linear_extrude(2) square([w,1]); "
                             "cube([100*w,100,100]); }") == Approx(1e6 * width));
        // Every kind of 2D operation
        for (const std::string shape :
             {"polygon([[0,0],[w,0],[w,1],[0,1]]);",
              "translate([w,0]) mirror([1,0]) square([w,1]);",
              "union() { square([w/2,1]); translate([w/2,0]) square([w/2,1]); }",
              "difference() { square([w,3]); translate([-1,1]) square([w+2,5]); }",
              "intersection() { square([w,3]); translate([-1,-1]) square([w+2,2]); }",
              "hull() { square([w/2,1]); square([w,1]); }",
              "translate([-w/8,-w/8]) offset(delta=-w/8) square([w+w/4,1+w/4]);",
              "resize([w,1]) square(5);", "minkowski() { square([w/2,0.5]); square([w/2,0.5]); }",
              "projection() cube([w,1,1]);"}) {
            INFO(shape);
            CHECK(volumeOf(set + "hull() difference() { linear_extrude(2) " + shape +
                           " cube([w,1,1]); }") == Approx(width));
        }
    }
}

TEST_CASE("Volume:long, thin models don't collapse", "[headless][issue234]") {
    for (const std::string size : {"1e6", "1e9", "1e10"}) {
        INFO(size);
        const std::string slab = "cube([" + size + "," + size + ",1]); ";
        const double area = 2.0 * std::stod(size) * std::stod(size);
        CHECK(volumeOf("union() { " + slab + "translate([0,0,1]) " + slab + "}") == Approx(area));
        CHECK(volumeOf("difference() { " + slab + "translate([0,0,0.5]) " + slab + "}") ==
              Approx(area / 4));
    }
}

TEST_CASE("Volume:solids with slivers aren't changed without need", "[headless][issue234]") {
    // The coordinates within one of the solids differ by rounding errors, which is harmless.
    CHECK(volumeOf("union() { translate([-2*sqrt(2),-0.1,0]) intersection() {"
                   "  union() { sphere(2*sqrt(2),$fn=12);"
                   "    rotate([90,0,0]) linear_extrude(5) circle(PI,$fn=5); }"
                   "  rotate([0,0,90]) union() { mirror([0,0,1]) cube([6,PI,10/3]);"
                   "    sphere(3,$fn=6); } }"
                   "translate([10/3,0,0]) difference() { cube(5,center=true);"
                   "  translate([PI/3,0,0]) cube([sqrt(2),10/3,PI]); } }") ==
          Approx(187.873514).epsilon(1e-7));
}
