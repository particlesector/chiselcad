#include "csg/CsgEvaluator.h"
#include "lang/Lexer.h"
#include "lang/Parser.h"
#include "lang/SourceLoader.h"

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#ifndef _WIN32
#include <pthread.h>
#endif

using namespace chisel::lang;
using namespace chisel::csg;
using Catch::Approx;

#ifndef CHISELCAD_TEST_FIXTURE_DIR
#error "CHISELCAD_TEST_FIXTURE_DIR must be defined by the build (see CMakeLists.txt)"
#endif

static std::filesystem::path fixture(const std::string& relPath) {
    return std::filesystem::path(CHISELCAD_TEST_FIXTURE_DIR) / relPath;
}

// ---------------------------------------------------------------------------
// Test helpers
// ---------------------------------------------------------------------------
static ParseResult parse(std::string_view src) {
    Lexer lexer(src);
    auto tokens = lexer.tokenize();
    REQUIRE_FALSE(lexer.hasErrors());
    Parser parser(std::move(tokens));
    auto result = parser.parse();
    REQUIRE_FALSE(parser.hasErrors());
    return result;
}

static CsgScene evaluate(std::string_view src) {
    CsgEvaluator ev;
    return ev.evaluate(parse(src));
}

static CsgScene evaluateWithBaseDir(std::string_view src, const std::filesystem::path& baseDir) {
    CsgEvaluator ev;
    ev.baseDir = baseDir;
    return ev.evaluate(parse(src));
}

static const CsgLeaf& asLeaf(const CsgNodePtr& n) {
    return std::get<CsgLeaf>(*n);
}
static const CsgBoolean& asBool(const CsgNodePtr& n) {
    return std::get<CsgBoolean>(*n);
}
static const CsgOffset& asOffset(const CsgNodePtr& n) {
    return std::get<CsgOffset>(*n);
}
static const CsgProjection& asProjection(const CsgNodePtr& n) {
    return std::get<CsgProjection>(*n);
}
static const CsgResize& asResize(const CsgNodePtr& n) {
    return std::get<CsgResize>(*n);
}
static const CsgExtrusion& asExtrusion(const CsgNodePtr& n) {
    return std::get<CsgExtrusion>(*n);
}

// ---------------------------------------------------------------------------
// Global params forwarding
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:global $fn forwarded to scene", "[csg]") {
    auto s = evaluate("$fn = 48; cube([1,1,1]);");
    REQUIRE(s.globalFn == Approx(48.0));
    REQUIRE(s.roots.size() == 1);
}

TEST_CASE("CsgEval:non-literal global $fn is evaluated, not discarded", "[csg]") {
    auto s = evaluate("$fn = 16*2; cube([1,1,1]);");
    REQUIRE(s.globalFn == Approx(32.0));
}

TEST_CASE("CsgEval:non-literal global $fn can reference an earlier variable", "[csg]") {
    auto s = evaluate("quality = 4; $fn = quality * 8; cube([1,1,1]);");
    REQUIRE(s.globalFn == Approx(32.0));
}

// A later literal reassignment must win over an earlier non-literal one —
// and vice versa — matching plain last-assignment-wins variable semantics
// regardless of which form (literal vs. expression) each assignment takes.
TEST_CASE("CsgEval:a later literal $fn reassignment wins over an earlier non-literal one",
          "[csg][bugfix]") {
    auto s = evaluate("quality = 1; $fn = quality * 4; $fn = 8;");
    REQUIRE(s.globalFn == Approx(8.0));
}

TEST_CASE("CsgEval:a later non-literal $fn reassignment wins over an earlier literal one",
          "[csg][bugfix]") {
    auto s = evaluate("quality = 1; $fn = 8; $fn = quality * 4;");
    REQUIRE(s.globalFn == Approx(4.0));
}

// ---------------------------------------------------------------------------
// Primitives produce CsgLeaf nodes
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:cube produces CsgLeaf", "[csg]") {
    auto s = evaluate("cube([10, 20, 30]);");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Cube);
    REQUIRE(leaf.params.at("x") == Approx(10.0));
    REQUIRE(leaf.params.at("y") == Approx(20.0));
    REQUIRE(leaf.params.at("z") == Approx(30.0));
    REQUIRE(leaf.center == false);
}

TEST_CASE("CsgEval:cube centered flag preserved", "[csg]") {
    auto s = evaluate("cube([5,5,5], center=true);");
    REQUIRE(asLeaf(s.roots[0]).center == true);
}

TEST_CASE("CsgEval:sphere produces CsgLeaf", "[csg]") {
    auto s = evaluate("sphere(r=7);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Sphere);
    REQUIRE(leaf.params.at("r") == Approx(7.0));
}

TEST_CASE("CsgEval:cylinder produces CsgLeaf", "[csg]") {
    auto s = evaluate("cylinder(h=12, r1=4, r2=1);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Cylinder);
    REQUIRE(leaf.params.at("h") == Approx(12.0));
    REQUIRE(leaf.params.at("r1") == Approx(4.0));
    REQUIRE(leaf.params.at("r2") == Approx(1.0));
}

// ---------------------------------------------------------------------------
// cube()/cylinder()/sphere() argument-form handling (issue #31)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:cube bare scalar shorthand", "[csg]") {
    auto s = evaluate("cube(5);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.params.at("x") == Approx(5.0));
    REQUIRE(leaf.params.at("y") == Approx(5.0));
    REQUIRE(leaf.params.at("z") == Approx(5.0));
}

TEST_CASE("CsgEval:cube named size vector", "[csg]") {
    auto s = evaluate("cube(size=[10,20,30]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.params.at("x") == Approx(10.0));
    REQUIRE(leaf.params.at("y") == Approx(20.0));
    REQUIRE(leaf.params.at("z") == Approx(30.0));
}

TEST_CASE("CsgEval:cube named size scalar", "[csg]") {
    auto s = evaluate("cube(size=4);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.params.at("x") == Approx(4.0));
    REQUIRE(leaf.params.at("y") == Approx(4.0));
    REQUIRE(leaf.params.at("z") == Approx(4.0));
}

TEST_CASE("CsgEval:cube positional vector variable", "[csg]") {
    auto s = evaluate("v = [1,2,3]; cube(v);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.params.at("x") == Approx(1.0));
    REQUIRE(leaf.params.at("y") == Approx(2.0));
    REQUIRE(leaf.params.at("z") == Approx(3.0));
}

TEST_CASE("CsgEval:cylinder bare positional height", "[csg]") {
    auto s = evaluate("cylinder(10);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.params.at("h") == Approx(10.0));
}

// Positional order is h, r1, r2, center (issue #116; checked against OpenSCAD
// 2021.01) — the second argument is the bottom radius only.
TEST_CASE("CsgEval:cylinder positional radii are r1 and r2", "[csg][issue116]") {
    auto two = asLeaf(evaluate("cylinder(10, 5);").roots[0]);
    REQUIRE(two.params.at("h") == Approx(10.0));
    REQUIRE(two.params.at("r1") == Approx(5.0));
    REQUIRE(two.params.count("r") == 0);
    REQUIRE(two.params.count("r2") == 0);

    auto four = asLeaf(evaluate("cylinder(10, 5, 3, true);").roots[0]);
    REQUIRE(four.params.at("h") == Approx(10.0));
    REQUIRE(four.params.at("r1") == Approx(5.0));
    REQUIRE(four.params.at("r2") == Approx(3.0));
    REQUIRE(four.center);
}

TEST_CASE("CsgEval:cylinder ignores arguments that aren't numbers", "[csg][issue116]") {
    auto a = asLeaf(evaluate("cylinder(8, undef, 3);").roots[0]);
    REQUIRE(a.params.count("r1") == 0);
    REQUIRE(a.params.at("r2") == Approx(3.0));

    auto b = asLeaf(evaluate("cylinder(h=8, r=4, d=undef, r1=\"a\");").roots[0]);
    REQUIRE(b.params.at("r") == Approx(4.0));
    REQUIRE(b.params.count("r1") == 0);
}

TEST_CASE("CsgEval:cylinder diameter forms", "[csg]") {
    auto s1 = evaluate("cylinder(h=10, d=6);");
    REQUIRE(asLeaf(s1.roots[0]).params.at("r") == Approx(3.0));

    auto s2 = evaluate("cylinder(h=10, d1=8, d2=2);");
    const auto& leaf2 = asLeaf(s2.roots[0]);
    REQUIRE(leaf2.params.at("r1") == Approx(4.0));
    REQUIRE(leaf2.params.at("r2") == Approx(1.0));
}

TEST_CASE("CsgEval:sphere diameter form", "[csg]") {
    auto s = evaluate("sphere(d=10);");
    REQUIRE(asLeaf(s.roots[0]).params.at("r") == Approx(5.0));
}

TEST_CASE("CsgEval:d always overrides r when both are given, order-independent",
          "[csg][v39][bugfix]") {
    // Confirmed against real OpenSCAD (docs/roadmap.md v3.9): d wins over r
    // regardless of which is given first, not just when r is absent —
    // sphere(r=1, d=10) means radius 5, not 1.
    REQUIRE(asLeaf(evaluate("sphere(r=1, d=10);").roots[0]).params.at("r") == Approx(5.0));
    REQUIRE(asLeaf(evaluate("sphere(d=10, r=1);").roots[0]).params.at("r") == Approx(5.0));
    REQUIRE(asLeaf(evaluate("circle(r=1, d=10);").roots[0]).params.at("r") == Approx(5.0));

    auto c1 = asLeaf(evaluate("cylinder(h=1, r=1, d=10);").roots[0]);
    REQUIRE(c1.params.at("r") == Approx(5.0));
    auto c2 = asLeaf(evaluate("cylinder(h=1, r1=1, d1=10, r2=1, d2=10);").roots[0]);
    REQUIRE(c2.params.at("r1") == Approx(5.0));
    REQUIRE(c2.params.at("r2") == Approx(5.0));
}

// ---------------------------------------------------------------------------
// Identity transform on un-transformed primitives
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:un-transformed leaf has identity matrix", "[csg]") {
    auto s = evaluate("sphere(r=3);");
    const auto& leaf = asLeaf(s.roots[0]);
    const glm::mat4 I{1.0f};
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            REQUIRE(leaf.transform[c][r] == Approx(I[c][r]).margin(1e-5));
}

// ---------------------------------------------------------------------------
// Translate folds into the leaf transform
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:translate folds into leaf", "[csg]") {
    auto s = evaluate("translate([3, 7, -2]) sphere(r=1);");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    // Column 3 of the matrix is the translation vector
    REQUIRE(leaf.transform[3][0] == Approx(3.0f));
    REQUIRE(leaf.transform[3][1] == Approx(7.0f));
    REQUIRE(leaf.transform[3][2] == Approx(-2.0f));
    // Diagonal should be 1 (no scale)
    REQUIRE(leaf.transform[0][0] == Approx(1.0f));
    REQUIRE(leaf.transform[1][1] == Approx(1.0f));
    REQUIRE(leaf.transform[2][2] == Approx(1.0f));
}

// ---------------------------------------------------------------------------
// Nested translates accumulate
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:nested translates accumulate", "[csg]") {
    // translate([1,0,0]) translate([0,2,0]) cube → leaf at [1,2,0]
    auto s = evaluate("translate([1,0,0]) translate([0,2,0]) cube([5,5,5]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.transform[3][0] == Approx(1.0f));
    REQUIRE(leaf.transform[3][1] == Approx(2.0f));
    REQUIRE(leaf.transform[3][2] == Approx(0.0f));
}

// ---------------------------------------------------------------------------
// Scale folds into the leaf transform
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:scale folds into leaf", "[csg]") {
    auto s = evaluate("scale([2, 3, 4]) cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.transform[0][0] == Approx(2.0f));
    REQUIRE(leaf.transform[1][1] == Approx(3.0f));
    REQUIRE(leaf.transform[2][2] == Approx(4.0f));
}

// ---------------------------------------------------------------------------
// Mirror [1,0,0] reflects x — matrix should negate x column
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:mirror [1,0,0] negates x column", "[csg]") {
    auto s = evaluate("mirror([1, 0, 0]) cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.transform[0][0] == Approx(-1.0f));
    REQUIRE(leaf.transform[1][1] == Approx(1.0f));
    REQUIRE(leaf.transform[2][2] == Approx(1.0f));
}

// ---------------------------------------------------------------------------
// Mirror [0,0,0] is identity (OpenSCAD edge case)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:mirror [0,0,0] is identity", "[csg]") {
    auto s = evaluate("mirror([0, 0, 0]) sphere(r=1);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.transform[0][0] == Approx(1.0f));
    REQUIRE(leaf.transform[1][1] == Approx(1.0f));
    REQUIRE(leaf.transform[2][2] == Approx(1.0f));
}

// ---------------------------------------------------------------------------
// scale(scalar) broadcasts uniformly, and empty-argument-list transforms
// (bugfix — issue #90's rotate-parameters.scad / scale-mirror2D-3D-tests.scad)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:scale(scalar) broadcasts to all three axes", "[csg][bugfix]") {
    // Confirmed against real OpenSCAD's builtin_scale(): when the argument
    // isn't a vector but is a plain number, it falls back to
    // `scalevec.setConstant(num)` — a uniform scale — not the "scalar means
    // Z axis only" rule that's correct for rotate(angle) but was previously
    // (incorrectly) shared by scale/translate/mirror's argument decoding too.
    auto s = evaluate("scale(2) cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.transform[0][0] == Approx(2.0f));
    REQUIRE(leaf.transform[1][1] == Approx(2.0f));
    REQUIRE(leaf.transform[2][2] == Approx(2.0f));
}

TEST_CASE("CsgEval:rotate() with no arguments is identity", "[csg][bugfix]") {
    auto s = evaluate("rotate() cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    const glm::mat4 I{1.0f};
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            REQUIRE(leaf.transform[c][r] == Approx(I[c][r]).margin(1e-5));
}

TEST_CASE("CsgEval:mirror() with no arguments defaults to axis [1,0,0]", "[csg][bugfix]") {
    // Confirmed against real OpenSCAD's builtin_mirror(): x/y/z are
    // pre-initialized to 1.0/0.0/0.0 before attempting to convert the
    // (here, absent) 'v' argument, so a totally bare mirror() mirrors
    // across the X axis, same as mirror([1,0,0]).
    auto s = evaluate("mirror() cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.transform[0][0] == Approx(-1.0f));
    REQUIRE(leaf.transform[1][1] == Approx(1.0f));
    REQUIRE(leaf.transform[2][2] == Approx(1.0f));
}

TEST_CASE("CsgEval:rotate(a, v) rotates by angle a around an arbitrary axis v",
          "[csg][bugfix]") {
    // rotate(90, [0,0,1]) — 90-degree rotation around Z, expressed via the
    // angle+axis form rather than the [x,y,z] Euler form. Previously
    // unparseable at all (parseTransform only accepted one argument); now
    // implemented via glm::rotate(angle, axis), matching real OpenSCAD's
    // angle_axis_degrees(a, v).
    auto s = evaluate("rotate(90, [0,0,1]) cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.transform[0][0] == Approx(0.0f).margin(1e-4));
    REQUIRE(leaf.transform[0][1] == Approx(1.0f).margin(1e-4));
    REQUIRE(leaf.transform[1][0] == Approx(-1.0f).margin(1e-4));
    REQUIRE(leaf.transform[1][1] == Approx(0.0f).margin(1e-4));
    REQUIRE(leaf.transform[2][2] == Approx(1.0f).margin(1e-4));
}

TEST_CASE("CsgEval:rotate(a=..., v=...) named arguments work in either order",
          "[csg][bugfix]") {
    auto s1 = evaluate("rotate(a=90, v=[0,0,1]) cube([1,1,1]);");
    auto s2 = evaluate("rotate(v=[0,0,1], a=90) cube([1,1,1]);");
    const auto& l1 = asLeaf(s1.roots[0]);
    const auto& l2 = asLeaf(s2.roots[0]);
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r)
            REQUIRE(l1.transform[c][r] == Approx(l2.transform[c][r]).margin(1e-5));
    REQUIRE(l1.transform[1][0] == Approx(-1.0f).margin(1e-4));
}

TEST_CASE("CsgEval:rotate([x,y,z] vector) ignores a 'v' axis argument", "[csg][bugfix]") {
    // Matches real OpenSCAD: "when deg_a is an array, the 'v' argument is
    // ignored" — a two-positional-argument rotate() where the first
    // argument is a 3-element vector should fall back to the Euler form,
    // never the angle-axis form.
    auto withV    = evaluate("rotate([0,0,90], [1,0,0]) cube([1,1,1]);");
    auto withoutV = evaluate("rotate([0,0,90]) cube([1,1,1]);");
    const auto& a = asLeaf(withV.roots[0]);
    const auto& b = asLeaf(withoutV.roots[0]);
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r)
            REQUIRE(a.transform[c][r] == Approx(b.transform[c][r]).margin(1e-5));
}

TEST_CASE("CsgEval:rotate([x,y,z]) composes X, then Y, then Z, matching real OpenSCAD",
          "[csg][bugfix]") {
    // Confirmed against real OpenSCAD (docs/roadmap.md, issue #88's
    // module-recursion.scad corpus mismatch): rotate([x,y,z]) rotates a
    // point about X first, then Y, then Z — i.e. Rz*(Ry*(Rx*p)). A single
    // non-zero axis alone can't distinguish composition order (nothing to
    // compose), so this uses two: rotate([40,0,180]) applied to (0,1,0)
    // must equal Rz(180) applied to (Rx(40) applied to (0,1,0)), not the
    // reverse (Rx applied to Rz's result) — the bug this regresses had the
    // three glm::rotate() calls composing in the opposite (Z-first) order.
    auto s = evaluate("rotate([40,0,180]) cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    glm::vec4 p = leaf.transform * glm::vec4(0.0f, 1.0f, 0.0f, 0.0f);

    constexpr double kPi = 3.14159265358979323846;
    const double rx = 40.0 * kPi / 180.0;
    const double cosRx = std::cos(rx), sinRx = std::sin(rx);
    // Rx(40) * (0,1,0) = (0, cos40, sin40); Rz(180) then negates x and y.
    const float expectedX = 0.0f;
    const float expectedY = static_cast<float>(-cosRx);
    const float expectedZ = static_cast<float>(sinRx);

    REQUIRE(p.x == Approx(expectedX).margin(1e-4));
    REQUIRE(p.y == Approx(expectedY).margin(1e-4));
    REQUIRE(p.z == Approx(expectedZ).margin(1e-4));
}

// ---------------------------------------------------------------------------
// multmatrix() folds the given 4x4 rows straight into the leaf transform
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:multmatrix translation column", "[csg]") {
    auto s = evaluate("multmatrix([[1,0,0,5],[0,1,0,7],[0,0,1,-2],[0,0,0,1]]) cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.transform[3][0] == Approx(5.0f));
    REQUIRE(leaf.transform[3][1] == Approx(7.0f));
    REQUIRE(leaf.transform[3][2] == Approx(-2.0f));
    REQUIRE(leaf.transform[0][0] == Approx(1.0f));
    REQUIRE(leaf.transform[1][1] == Approx(1.0f));
    REQUIRE(leaf.transform[2][2] == Approx(1.0f));
}

TEST_CASE("CsgEval:multmatrix arbitrary linear map", "[csg]") {
    // Row 0 = [2,0,0,0] doubles x; row 1 = [0,0,1,0] swaps y<-z's basis vector.
    auto s = evaluate("multmatrix([[2,0,0,0],[0,0,1,0],[0,1,0,0],[0,0,0,1]]) sphere(r=1);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.transform[0][0] == Approx(2.0f)); // column 0, row 0
    REQUIRE(leaf.transform[1][2] == Approx(1.0f)); // column 1, row 2
    REQUIRE(leaf.transform[2][1] == Approx(1.0f)); // column 2, row 1
}

TEST_CASE("CsgEval:multmatrix composes with outer translate", "[csg]") {
    auto s = evaluate(
        "translate([10,0,0]) multmatrix([[1,0,0,1],[0,1,0,0],[0,0,1,0],[0,0,0,1]]) cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.transform[3][0] == Approx(11.0f));
}

TEST_CASE("CsgEval:multmatrix() with no arguments is identity", "[csg][bugfix]") {
    // parseTransform's "empty positional argument is optional" case (added
    // for translate()/rotate()/scale()/mirror() — see the matching
    // bugfix tests) also makes a bare multmatrix() parse, which raised a
    // review question of whether that's correct or should instead error.
    // Checked real OpenSCAD's source directly (src/core/TransformNode.cc's
    // builtin_multmatrix()): it binds a single "m" parameter and only
    // applies it `if (parameters["m"].type() == Value::Type::VECTOR)` —
    // when "m" is absent (or any other non-vector value), that whole block
    // is skipped with no error or warning, and the node's matrix stays at
    // its constructor default of Identity(). So a bare multmatrix() being
    // silently identity isn't ChiselCAD-only permissiveness — it's exactly
    // real OpenSCAD's own documented behavior.
    auto s = evaluate("multmatrix() cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    const glm::mat4 I{1.0f};
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            REQUIRE(leaf.transform[c][r] == Approx(I[c][r]).margin(1e-5));
}

// ---------------------------------------------------------------------------
// render() groups children under an implicit union, no transform of its own
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:render single child passes through untouched", "[csg]") {
    auto s = evaluate("render() cube([2,2,2]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Cube);
    REQUIRE(leaf.transform[0][0] == Approx(1.0f));
}

TEST_CASE("CsgEval:render multiple children implicitly unions", "[csg]") {
    auto s = evaluate("render() { cube([2,2,2]); sphere(r=1); }");
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Union);
    REQUIRE(b.children.size() == 2);
}

TEST_CASE("CsgEval:render(convexity=...) ignores the hint", "[csg]") {
    auto s = evaluate("render(convexity = 6) sphere(r=3);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Sphere);
}

// ---------------------------------------------------------------------------
// color() sets an inherited tint, overridable by a nested color()
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:color by name tints a leaf", "[csg]") {
    auto s = evaluate("color(\"red\") cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.color.has);
    REQUIRE(leaf.color.value.r == Approx(1.0f));
    REQUIRE(leaf.color.value.g == Approx(0.0f));
    REQUIRE(leaf.color.value.b == Approx(0.0f));
    REQUIRE(leaf.color.value.a == Approx(1.0f));
}

TEST_CASE("CsgEval:color by hex string", "[csg]") {
    auto s = evaluate("color(\"#00ff00\") sphere(r=1);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.color.has);
    REQUIRE(leaf.color.value.r == Approx(0.0f));
    REQUIRE(leaf.color.value.g == Approx(1.0f));
    REQUIRE(leaf.color.value.b == Approx(0.0f));
}

TEST_CASE("CsgEval:color by vector with alpha component", "[csg]") {
    auto s = evaluate("color([0,0,1,0.25]) cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.color.has);
    REQUIRE(leaf.color.value.b == Approx(1.0f));
    REQUIRE(leaf.color.value.a == Approx(0.25f));
}

TEST_CASE("CsgEval:color positional alpha overrides vector alpha", "[csg]") {
    auto s = evaluate("color([1,1,1,1], 0.5) cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.color.value.a == Approx(0.5f));
}

TEST_CASE("CsgEval:color propagates through nested transforms", "[csg]") {
    auto s = evaluate("color(\"blue\") translate([1,0,0]) cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.color.has);
    REQUIRE(leaf.color.value.b == Approx(1.0f));
    REQUIRE(leaf.transform[3][0] == Approx(1.0f));
}

TEST_CASE("CsgEval:color propagates to every child of a group", "[csg]") {
    auto s = evaluate("color(\"green\") { cube([1,1,1]); sphere(r=1); }");
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Union);
    REQUIRE(b.color.has);
    for (const auto& child : b.children) {
        const auto& leaf = asLeaf(child);
        REQUIRE(leaf.color.has);
        REQUIRE(leaf.color.value.g == Approx(0.5f));
    }
}

TEST_CASE("CsgEval:nested color overrides its own subtree only", "[csg]") {
    auto s = evaluate("color(\"red\") { cube([1,1,1]); color(\"blue\") sphere(r=1); }");
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.children.size() == 2);
    const auto& cubeLeaf = asLeaf(b.children[0]);
    REQUIRE(cubeLeaf.color.value.r == Approx(1.0f));
    const auto& sphereLeaf = asLeaf(b.children[1]);
    REQUIRE(sphereLeaf.color.value.b == Approx(1.0f));
    REQUIRE(sphereLeaf.color.value.r == Approx(0.0f));
}

TEST_CASE("CsgEval:no color() leaves color unset", "[csg]") {
    auto s = evaluate("cube([1,1,1]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE_FALSE(leaf.color.has);
}

// ---------------------------------------------------------------------------
// offset() resolves r/delta/chamfer to doubles and evaluates children
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:offset with rounded radius", "[csg]") {
    auto s = evaluate("offset(r=2) circle(r=5);");
    const auto& o = asOffset(s.roots[0]);
    REQUIRE(o.params.at("r") == Approx(2.0));
    REQUIRE(o.params.count("delta") == 0);
    REQUIRE(o.children.size() == 1);
    const auto& child = asLeaf(o.children[0]);
    REQUIRE(child.kind == CsgLeaf::Kind::Circle2D);
}

TEST_CASE("CsgEval:offset with delta and chamfer resolves chamfer to 0/1", "[csg]") {
    auto s = evaluate("offset(delta=1, chamfer=true) square([10,10]);");
    const auto& o = asOffset(s.roots[0]);
    REQUIRE(o.params.at("delta") == Approx(1.0));
    REQUIRE(o.params.at("chamfer") == Approx(1.0));
}

TEST_CASE("CsgEval:offset children evaluated in local space, transform stored outer", "[csg]") {
    auto s = evaluate("translate([10,0,0]) offset(r=1) circle(r=5);");
    const auto& o = asOffset(s.roots[0]);
    // Outer translate is stored on the offset node itself...
    REQUIRE(o.transform[3][0] == Approx(10.0f));
    // ...not baked into the child leaf's transform.
    const auto& child = asLeaf(o.children[0]);
    REQUIRE(child.transform[3][0] == Approx(0.0f));
}

TEST_CASE("CsgEval:offset wraps multiple children into a union", "[csg]") {
    auto s = evaluate("offset(r=-1) { square([5,5]); circle(r=3); }");
    const auto& o = asOffset(s.roots[0]);
    REQUIRE(o.params.at("r") == Approx(-1.0));
    REQUIRE(o.children.size() == 2);
}

TEST_CASE("CsgEval:offset propagates inherited color to children", "[csg]") {
    auto s = evaluate("color(\"red\") offset(r=1) circle(r=5);");
    const auto& o = asOffset(s.roots[0]);
    REQUIRE(o.color.has);
    REQUIRE(o.color.value.r == Approx(1.0f));
    const auto& child = asLeaf(o.children[0]);
    REQUIRE(child.color.has);
    REQUIRE(child.color.value.r == Approx(1.0f));
}

// ---------------------------------------------------------------------------
// projection() resolves "cut" and evaluates 3-D children in local space
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:projection defaults cut to false", "[csg]") {
    auto s = evaluate("projection() cube([2,2,2]);");
    const auto& p = asProjection(s.roots[0]);
    REQUIRE_FALSE(p.cut);
    REQUIRE(p.children.size() == 1);
    const auto& child = asLeaf(p.children[0]);
    REQUIRE(child.kind == CsgLeaf::Kind::Cube);
}

TEST_CASE("CsgEval:projection with cut=true resolves cut to true", "[csg]") {
    auto s = evaluate("projection(cut = true) sphere(r=5);");
    const auto& p = asProjection(s.roots[0]);
    REQUIRE(p.cut);
}

TEST_CASE("CsgEval:projection children evaluated in local space, transform stored outer", "[csg]") {
    auto s = evaluate("translate([10,0,0]) projection() sphere(r=5);");
    const auto& p = asProjection(s.roots[0]);
    // Outer translate is stored on the projection node itself...
    REQUIRE(p.transform[3][0] == Approx(10.0f));
    // ...not baked into the 3-D child leaf's transform.
    const auto& child = asLeaf(p.children[0]);
    REQUIRE(child.transform[3][0] == Approx(0.0f));
}

TEST_CASE("CsgEval:projection wraps multiple children", "[csg]") {
    auto s = evaluate("projection() { cube([2,2,2]); sphere(r=1); }");
    const auto& p = asProjection(s.roots[0]);
    REQUIRE(p.children.size() == 2);
}

TEST_CASE("CsgEval:projection propagates inherited color to children", "[csg]") {
    auto s = evaluate("color(\"blue\") projection() cube([2,2,2]);");
    const auto& p = asProjection(s.roots[0]);
    REQUIRE(p.color.has);
    REQUIRE(p.color.value.b == Approx(1.0f));
    const auto& child = asLeaf(p.children[0]);
    REQUIRE(child.color.has);
    REQUIRE(child.color.value.b == Approx(1.0f));
}

// ---------------------------------------------------------------------------
// Booleans preserve tree structure
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:union produces CsgBoolean", "[csg]") {
    auto s = evaluate("union() { cube([5,5,5]); sphere(r=3); }");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Union);
    REQUIRE(b.children.size() == 2);
    REQUIRE(asLeaf(b.children[0]).kind == CsgLeaf::Kind::Cube);
    REQUIRE(asLeaf(b.children[1]).kind == CsgLeaf::Kind::Sphere);
}

TEST_CASE("CsgEval:difference produces CsgBoolean", "[csg]") {
    auto s = evaluate("difference() { cube([10,10,10]); sphere(r=6); }");
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Difference);
    REQUIRE(b.children.size() == 2);
}

TEST_CASE("CsgEval:intersection produces CsgBoolean", "[csg]") {
    auto s = evaluate("intersection() { sphere(r=8); cube([12,12,12], center=true); }");
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Intersection);
}

TEST_CASE("CsgEval:empty union has no children", "[csg]") {
    auto s = evaluate("union() {};");
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.children.empty());
}

TEST_CASE("CsgEval:intersection with a no-geometry operand (render()) yields nothing",
          "[csg][bugfix]") {
    // Confirmed against real OpenSCAD (issue #88's intersection-tests.scad
    // corpus mismatch): `intersection() { cube(4, center=true); render(); }`
    // renders no geometry at all, not the bare cube. A childless render()
    // evaluates to nullptr (no geometry of its own) — before this fix, that
    // nullptr child was silently dropped from the intersection's child
    // list instead of making the whole intersection empty, so it fell back
    // to returning the sole remaining cube operand unintersected.
    auto s = evaluate("intersection() { cube(4, center=true); render(); }");
    REQUIRE(s.roots.empty());
}

TEST_CASE("CsgEval:intersection ignores a non-geometry echo() statement, not the whole result",
          "[csg][bugfix]") {
    // Confirmed against real OpenSCAD (the same corpus file's own comment:
    // "Non-geometry (echo) statement as first child should be ignored").
    // echo() also evaluates to nullptr, like render() above, but for the
    // opposite reason — it was never a geometry statement to begin with —
    // so it must be skipped rather than nullifying the intersection.
    auto s = evaluate("intersection() { echo(\"hi\"); cube([5,5,5], center=true); "
                       "cylinder(r=2, h=20, center=true); }");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Intersection);
    REQUIRE(b.children.size() == 2); // echo() itself contributes no child
}

// ---------------------------------------------------------------------------
// Transform wrapping a boolean moves its result, not the operands
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:translate wrapping union moves the union", "[csg]") {
    auto s = evaluate("translate([5, 0, 0])"
                      "  union() { cube([1,1,1]); sphere(r=1); }");
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Union);
    REQUIRE(b.children.size() == 2);
    REQUIRE(b.transform[3][0] == 5.0);
    REQUIRE(asLeaf(b.children[0]).transform == glm::dmat4(1.0));
    REQUIRE(asLeaf(b.children[1]).transform == glm::dmat4(1.0));
}

// ---------------------------------------------------------------------------
// Multiple roots
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:multiple top-level roots", "[csg]") {
    auto s = evaluate("cube([1,1,1]); sphere(r=1);");
    REQUIRE(s.roots.size() == 2);
}

// ---------------------------------------------------------------------------
// hull() and minkowski()
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:hull produces CsgBoolean", "[csg]") {
    auto s = evaluate("hull() { sphere(r=1); cube([2,2,2]); }");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Hull);
    REQUIRE(b.children.size() == 2);
}

TEST_CASE("CsgEval:minkowski produces CsgBoolean", "[csg]") {
    auto s = evaluate("minkowski() { cube([10,10,10]); sphere(r=1); }");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Minkowski);
    REQUIRE(b.children.size() == 2);
}

TEST_CASE("CsgEval:hull stores outer transform", "[csg]") {
    auto s = evaluate("translate([5,0,0]) hull() { sphere(r=1); cube([2,2,2]); }");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Hull);
    REQUIRE(b.children.size() == 2);
    // Outer translate must be on the node, not baked into children
    REQUIRE(b.transform[3][0] == Approx(5.0f));
    const auto& child = asLeaf(b.children[0]);
    REQUIRE(child.transform[3][0] == Approx(0.0f)); // local space — no x offset
}

TEST_CASE("CsgEval:minkowski stores outer transform", "[csg]") {
    auto s = evaluate("translate([0,-35,0]) minkowski() { cube([10,10,10]); sphere(r=1); }");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Minkowski);
    // Outer translate on node, children at origin
    REQUIRE(b.transform[3][1] == Approx(-35.0f));
    const auto& child = asLeaf(b.children[0]);
    REQUIRE(child.transform[3][1] == Approx(0.0f)); // local space — no y offset
}

// ---------------------------------------------------------------------------
// if / else
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:if true yields then geometry", "[csg]") {
    auto s = evaluate("if (1) sphere(r=5);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Sphere);
}

TEST_CASE("CsgEval:if false yields no geometry", "[csg]") {
    auto s = evaluate("if (0) sphere(r=5);");
    REQUIRE(s.roots.empty());
}

TEST_CASE("CsgEval:if false else yields else geometry", "[csg]") {
    auto s = evaluate("if (0) sphere(r=5); else cube([3,3,3]);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Cube);
}

TEST_CASE("CsgEval:if true else skips else geometry", "[csg]") {
    auto s = evaluate("if (1) sphere(r=5); else cube([3,3,3]);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Sphere);
}

TEST_CASE("CsgEval:if condition from expression", "[csg]") {
    auto s = evaluate("if (3 > 2) sphere(r=4);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Sphere);
}

TEST_CASE("CsgEval:if condition from variable", "[csg]") {
    auto s = evaluate("show = 1; if (show) cube([5,5,5]);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Cube);
}

TEST_CASE("CsgEval:if multiple then children wrapped in union", "[csg]") {
    auto s = evaluate("if (1) { sphere(r=1); cube([2,2,2]); }");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Union);
    REQUIRE(b.children.size() == 2);
}

TEST_CASE("CsgEval:if inherits outer transform", "[csg]") {
    auto s = evaluate("translate([7,0,0]) if (1) sphere(r=1);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).transform[3][0] == Approx(7.0f));
}

// ---------------------------------------------------------------------------
// for loops
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:for range produces one child per step", "[csg]") {
    // [0:2] → i=0,1,2 — three spheres wrapped in a union
    auto s = evaluate("for (i = [0:2]) sphere(r=1);");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Union);
    REQUIRE(b.children.size() == 3);
}

TEST_CASE("CsgEval:for range with step", "[csg]") {
    // [0:2:6] → i=0,2,4,6 — four children
    auto s = evaluate("for (i = [0:2:6]) sphere(r=1);");
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.children.size() == 4);
}

TEST_CASE("CsgEval:for list produces one child per value", "[csg]") {
    auto s = evaluate("for (v = [1, 5, 9]) cube([v, v, v]);");
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Union);
    REQUIRE(b.children.size() == 3);
}

TEST_CASE("CsgEval:for single iteration returns leaf directly", "[csg]") {
    // [3:3] → i=3 only — no wrapping union needed
    auto s = evaluate("for (i = [3:3]) sphere(r=2);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Sphere);
}

TEST_CASE("CsgEval:for uses loop variable in child", "[csg]") {
    // translate([i,0,0]) — each sphere should sit at x = i
    auto s = evaluate("for (i = [0:2]) translate([i*5, 0, 0]) sphere(r=1);");
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.children.size() == 3);
    REQUIRE(asLeaf(b.children[0]).transform[3][0] == Approx(0.0f));
    REQUIRE(asLeaf(b.children[1]).transform[3][0] == Approx(5.0f));
    REQUIRE(asLeaf(b.children[2]).transform[3][0] == Approx(10.0f));
}

TEST_CASE("CsgEval:for restores outer variable after loop", "[csg]") {
    // 'i' is set before the loop; the for loop should restore it afterward
    auto s = evaluate("i = 99; for (i = [0:1]) sphere(r=1); cube([i,i,i]);");
    // cube gets i=99 (restored), for produces 2 spheres
    REQUIRE(s.roots.size() == 2);
    REQUIRE(asLeaf(s.roots[1]).params.at("x") == Approx(99.0));
}

TEST_CASE("CsgEval:for empty range yields no geometry", "[csg]") {
    // Positive step past the end — no iterations. The step must be explicit:
    // [5:3] would have its bounds swapped.
    auto s = evaluate("for (i = [5:1:3]) sphere(r=1);");
    REQUIRE(s.roots.empty());
}

TEST_CASE("CsgEval:for() with no arguments yields no geometry", "[csg][bugfix]") {
    // Matches real OpenSCAD's builtin_for(), which skips the body entirely
    // when the for()'s argument list is empty (no variable to iterate means
    // no iterations, not one vacuous pass).
    auto s = evaluate("for() sphere(r=1);");
    REQUIRE(s.roots.empty());
}

TEST_CASE("CsgEval:for() with no arguments under a transform still yields no geometry", "[csg][bugfix]") {
    auto s = evaluate("translate([1,0,0]) for() cube(1);");
    REQUIRE(s.roots.empty());
}

TEST_CASE("CsgEval:intersection_for combines iterations with Intersection, not Union",
          "[csg][bugfix]") {
    // intersection_for(...) shares for()'s entire grammar/iteration
    // machinery (see Parser::parseFor's isIntersection flag) but must
    // combine the instantiated children with CsgBoolean::Op::Intersection
    // instead of Op::Union — this is what distinguishes it from a plain
    // for() loop, per OpenSCAD's own documented semantics ("a variant of
    // the for statement that intersects the children rather than doing a
    // union"). See issue #89: the parser previously didn't recognise
    // intersection_for at all, so it fell through to an undefined
    // module-call and produced no geometry whatsoever.
    auto s = evaluate("intersection_for(i = [0:2]) translate([i*5, 0, 0]) cube(10);");
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Intersection);
    REQUIRE(b.children.size() == 3);
}

TEST_CASE("CsgEval:intersection_for empty range yields no geometry", "[csg][bugfix]") {
    auto s = evaluate("intersection_for(i = [5:1:3]) sphere(r=1);");
    REQUIRE(s.roots.empty());
}

TEST_CASE("CsgEval:intersection_for with a single iteration yields that child directly",
          "[csg][bugfix]") {
    // Matches plain for()'s existing single-iteration behavior (see
    // CsgEvaluator::evalFor: all.size() == 1 returns the child as-is rather
    // than wrapping a single-child boolean node).
    auto s = evaluate("intersection_for(i = [0:0]) sphere(r=1);");
    REQUIRE(s.roots.size() == 1);
    asLeaf(s.roots[0]); // would throw std::bad_variant_access if wrapped in a CsgBoolean
}

TEST_CASE("CsgEval:assign() is the deprecated statement form of let()", "[csg][bugfix]") {
    // assign(x = ..., ...) { ... } is OpenSCAD's original (later deprecated)
    // syntax for what let() does today — block-scoped bindings visible to
    // its children only. See issue #89: the parser previously didn't
    // recognise assign() as a builtin at all, so it fell through to an
    // undefined module-call and produced no geometry whatsoever.
    auto s = evaluate("assign(x = 5, y = x + 1) cube(y);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).params.at("x") == Approx(6.0));
}

TEST_CASE("CsgEval:assign() bindings do not leak past the block", "[csg][bugfix]") {
    auto s = evaluate("x = 99; assign(x = 5) cube(x); cube(x);");
    REQUIRE(s.roots.size() == 2);
    REQUIRE(asLeaf(s.roots[0]).params.at("x") == Approx(5.0));
    REQUIRE(asLeaf(s.roots[1]).params.at("x") == Approx(99.0));
}

TEST_CASE("CsgEval:multi-variable for() iterates the Cartesian product of all clauses",
          "[csg][bugfix]") {
    // for (x=[0:1], y=[0:1], z=[0:1]) — real OpenSCAD's multi-variable
    // for-loop form (upstream corpus for-nested-tests.scad/mirror-tests.scad/
    // edge-cases.scad). 2 x 2 x 2 = 8 children, nested outer-to-inner in the
    // order the clauses were written (x slowest, z fastest).
    auto s = evaluate("for (x=[0:1], y=[0:1], z=[0:1]) translate([x,y,z]) sphere(r=1);");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.children.size() == 8);
    REQUIRE(asLeaf(b.children[0]).transform[3][2] == Approx(0.0f)); // x=0,y=0,z=0
    REQUIRE(asLeaf(b.children[1]).transform[3][2] == Approx(1.0f)); // x=0,y=0,z=1
    REQUIRE(asLeaf(b.children[2]).transform[3][1] == Approx(1.0f)); // x=0,y=1,z=0
    REQUIRE(asLeaf(b.children[4]).transform[3][0] == Approx(1.0f)); // x=1,y=0,z=0
    REQUIRE(asLeaf(b.children[7]).transform[3][0] == Approx(1.0f)); // x=1,y=1,z=1
    REQUIRE(asLeaf(b.children[7]).transform[3][1] == Approx(1.0f));
    REQUIRE(asLeaf(b.children[7]).transform[3][2] == Approx(1.0f));
}

TEST_CASE("CsgEval:multi-variable for() later clause can reference an earlier clause's variable",
          "[csg][bugfix]") {
    // for (i=[0:2], j=[0:i]) — j's range depends on i, which must already be
    // bound by the time j's clause runs (matches real OpenSCAD). i=0 → j
    // has 1 value (0); i=1 → 2 values (0,1); i=2 → 3 values (0,1,2). Total
    // children: 1 + 2 + 3 = 6.
    auto s = evaluate("for (i=[0:2], j=[0:i]) sphere(r=1);");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.children.size() == 6);
}

TEST_CASE("CsgEval:multi-variable for() restores outer variable between outer iterations",
          "[csg][bugfix]") {
    // A body-local assignment or inner-clause binding must not leak into
    // the next outer iteration — same guarantee the single-variable case
    // already had, now checked across nesting levels.
    auto s = evaluate("for (x=[0:1], y=[10,20]) translate([x,y,0]) sphere(r=1);");
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.children.size() == 4);
    REQUIRE(asLeaf(b.children[0]).transform[3][0] == Approx(0.0f));
    REQUIRE(asLeaf(b.children[0]).transform[3][1] == Approx(10.0f));
    REQUIRE(asLeaf(b.children[1]).transform[3][0] == Approx(0.0f));
    REQUIRE(asLeaf(b.children[1]).transform[3][1] == Approx(20.0f));
    REQUIRE(asLeaf(b.children[2]).transform[3][0] == Approx(1.0f));
    REQUIRE(asLeaf(b.children[2]).transform[3][1] == Approx(10.0f));
}

TEST_CASE("CsgEval:for over bracketed point-list literal iterates per-point, not flattened",
          "[csg]") {
    // Regression test: a bracketed list literal whose own elements are
    // vectors — the common point-list idiom — must yield one iteration per
    // point (2), not one per flattened scalar (6).
    auto s = evaluate("for (p = [[1,2,3], [4,5,6]]) translate(p) sphere(r=1);");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.children.size() == 2);
    REQUIRE(asLeaf(b.children[0]).transform[3][0] == Approx(1.0f));
    REQUIRE(asLeaf(b.children[0]).transform[3][1] == Approx(2.0f));
    REQUIRE(asLeaf(b.children[0]).transform[3][2] == Approx(3.0f));
    REQUIRE(asLeaf(b.children[1]).transform[3][0] == Approx(4.0f));
    REQUIRE(asLeaf(b.children[1]).transform[3][1] == Approx(5.0f));
    REQUIRE(asLeaf(b.children[1]).transform[3][2] == Approx(6.0f));
}

TEST_CASE("CsgEval:for over variable holding a point list still expands per-point", "[csg]") {
    // Same point-list idiom via a variable (expression form) — must keep
    // working the same way it did before the bracketed-list fix.
    auto s = evaluate("pts = [[1,2,3], [4,5,6]]; for (p = pts) translate(p) sphere(r=1);");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.children.size() == 2);
    REQUIRE(asLeaf(b.children[1]).transform[3][0] == Approx(4.0f));
}

// ---------------------------------------------------------------------------
// User-defined modules
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:simple module call produces geometry", "[csg]") {
    auto s = evaluate("module ball(r) { sphere(r=r); }"
                      "ball(5);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Sphere);
    REQUIRE(asLeaf(s.roots[0]).params.at("r") == Approx(5.0));
}

TEST_CASE("CsgEval:module call with named args", "[csg]") {
    auto s = evaluate("module pill(r, h) { cylinder(r=r, h=h); }"
                      "pill(h=10, r=3);");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Cylinder);
    REQUIRE(leaf.params.at("r") == Approx(3.0));
    REQUIRE(leaf.params.at("h") == Approx(10.0));
}

TEST_CASE("CsgEval:module call with default param", "[csg]") {
    auto s = evaluate("module disk(r, h = 2) { cylinder(r=r, h=h); }"
                      "disk(r=6);");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.params.at("r") == Approx(6.0));
    REQUIRE(leaf.params.at("h") == Approx(2.0));
}

TEST_CASE("CsgEval:module-local variable assignment is visible to later statements in the body",
          "[csg][bugfix]") {
    // Previously parsed and silently discarded; d must actually reach cube().
    auto s = evaluate("module box(r) { d = r * 2; cube(d); }"
                      "box(3);");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.params.at("x") == Approx(6.0));
    REQUIRE(leaf.params.at("y") == Approx(6.0));
    REQUIRE(leaf.params.at("z") == Approx(6.0));
}

TEST_CASE("CsgEval:module-local variable assignment does not leak past the module call",
          "[csg][bugfix]") {
    auto s = evaluate("module box() { d = 42; cube(d); }"
                      "box();"
                      "sphere(r=d);" // 'd' is undef here -> no radius given
    );
    REQUIRE(s.roots.size() == 2);
    REQUIRE(asLeaf(s.roots[1]).params.count("r") == 0);
}

TEST_CASE("CsgEval:module-local assignment can re-derive from an earlier module parameter",
          "[csg][bugfix]") {
    auto s = evaluate("module box(r) { r = r + 1; cube(r); }"
                      "box(4);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).params.at("x") == Approx(5.0));
}

TEST_CASE("CsgEval:local assignment inside a transform block does not leak to sibling statements",
          "[csg][bugfix]") {
    auto s = evaluate("translate([1,0,0]) { x = 5; cube(x); }"
                      "sphere(r=x);" // 'x' undef outside the block -> no radius given
    );
    REQUIRE(s.roots.size() == 2);
    REQUIRE(asLeaf(s.roots[1]).params.count("r") == 0);
}

TEST_CASE("CsgEval:local assignment inside an if-block is scoped to that block", "[csg][bugfix]") {
    auto s = evaluate("if (true) { y = 7; cube(y); }"
                      "sphere(r=y);");
    REQUIRE(s.roots.size() == 2);
    REQUIRE(asLeaf(s.roots[0]).params.at("x") == Approx(7.0));
    REQUIRE(asLeaf(s.roots[1]).params.count("r") == 0);
}

TEST_CASE("CsgEval:local assignment inside a for-body does not leak past the loop",
          "[csg][bugfix]") {
    // Previously only the loop variable itself was saved/restored around a
    // for loop; any other variable a body statement assigned would leak
    // into the enclosing scope forever once assignments-in-blocks became
    // possible. z must read back as its pre-loop value (1), not 99.
    auto s = evaluate("z = 1;"
                      "for (i = [0:2]) { z = 99; cube(z); }"
                      "sphere(r=z);");
    REQUIRE(s.roots.size() == 2);
    REQUIRE(asLeaf(s.roots[1]).params.at("r") == Approx(1.0));
}

TEST_CASE(
    "CsgEval:local assignment inside a nested if-block inside a for-body is scoped to that if",
    "[csg][bugfix]") {
    // Each `{}` — including a control-flow block nested inside another —
    // is its own scope: an assignment inside the inner if() must not
    // survive to a sibling statement in the enclosing for-body once that
    // if() returns, matching OpenSCAD's per-block scoping.
    auto s = evaluate("for (i = [0:1]) {"
                      "  if (i == 0) { z = 5; }"
                      "  cube(z == undef ? 1 : 2);"
                      "}");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.children.size() == 2);
    // Both iterations see z as undef by the time cube() runs: the if()'s
    // own scope already restored it before the sibling statement executes.
    REQUIRE(asLeaf(b.children[0]).params.at("x") == Approx(1.0));
    REQUIRE(asLeaf(b.children[1]).params.at("x") == Approx(1.0));
}

TEST_CASE("CsgEval:module with multi-primitive body wraps in union", "[csg]") {
    auto s = evaluate("module combo() { sphere(r=1); cube([2,2,2]); }"
                      "combo();");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.op == CsgBoolean::Op::Union);
    REQUIRE(b.children.size() == 2);
}

TEST_CASE("CsgEval:module call restores caller env", "[csg]") {
    // 'r' exists in caller scope; module should not clobber it
    auto s = evaluate("module ball(r) { sphere(r=r); }"
                      "r = 99;"
                      "ball(3);"
                      "sphere(r=r);");
    REQUIRE(s.roots.size() == 2);
    REQUIRE(asLeaf(s.roots[0]).params.at("r") == Approx(3.0));
    REQUIRE(asLeaf(s.roots[1]).params.at("r") == Approx(99.0));
}

TEST_CASE("CsgEval:unbound module parameter is undef, not the caller's/global same-named variable",
          "[csg][bugfix]") {
    auto s = evaluate("r = 42;"
                      "module ball(r) { sphere(r=r); }"
                      "ball();");
    REQUIRE(s.roots.size() == 1);
    // undef counts as not given, rather than being the enclosing global r = 42.
    REQUIRE(asLeaf(s.roots[0]).params.count("r") == 0);
}

TEST_CASE("CsgEval:parent_module(1) returns the immediate caller's module name", "[csg][v35][bugfix]") {
    // parent_module(0) is the *current* module (verified against a live
    // OpenSCAD 2021.01 binary via parent_module-tests.scad); the immediate
    // caller is idx=1, not idx=0.
    auto s = evaluate("module inner() { echo(parent_module(1)); }"
                      "module outer() { inner(); }"
                      "outer();");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("outer") != std::string::npos);
}

TEST_CASE("CsgEval:$parent_modules counts the ancestor module chain", "[csg][v35][bugfix]") {
    // $parent_modules counts the *current* module too (3 deep: outer, mid,
    // inner), not just the ancestors above it — verified against a live
    // OpenSCAD 2021.01 binary via parent_module-tests.scad.
    auto s = evaluate("module inner() { echo($parent_modules); }"
                      "module mid() { inner(); }"
                      "module outer() { mid(); }"
                      "outer();");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("3") != std::string::npos);
}

TEST_CASE("CsgEval:parent_module/$parent_modules at the top of the call chain has no parent",
          "[csg][v35][bugfix]") {
    auto s = evaluate("module solo() { echo($parent_modules); echo(parent_module(0));"
                      " echo(parent_module(1)); }"
                      "solo();");
    REQUIRE(s.echoMessages.size() == 3);
    REQUIRE(s.echoMessages[0].find("1") != std::string::npos);      // $parent_modules: just solo itself
    REQUIRE(s.echoMessages[1].find("solo") != std::string::npos);   // parent_module(0): solo itself
    REQUIRE(s.echoMessages[2].find("undef") != std::string::npos);  // parent_module(1): no caller
}

TEST_CASE("CsgEval:children() evaluates caller-authored geometry in the caller's scope, not the "
          "callee's params",
          "[csg][bugfix]") {
    auto s = evaluate("r = 100;"
                      "module container(r) { children(); }"
                      "container(5) sphere(r=r);");
    REQUIRE(s.roots.size() == 1);
    // sphere(r=r) was written at the call site, so r must resolve to the
    // caller's r = 100, not container's own parameter r = 5.
    REQUIRE(asLeaf(s.roots[0]).params.at("r") == Approx(100.0));
}

TEST_CASE("CsgEval:undefined module call yields no geometry", "[csg]") {
    // unknown_module() is not defined — should silently produce nothing
    Lexer lexer("unknown_module(5);");
    auto tokens = lexer.tokenize();
    Parser parser(std::move(tokens));
    auto result = parser.parse();
    // Parser produces a ModuleCallNode (structural), no errors
    CsgEvaluator ev;
    auto s = ev.evaluate(result);
    REQUIRE(s.roots.empty());
}

TEST_CASE("CsgEval:module call inherits outer transform", "[csg]") {
    auto s = evaluate("module dot() { sphere(r=1); }"
                      "translate([4, 0, 0]) dot();");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).transform[3][0] == Approx(4.0f));
}

TEST_CASE("CsgEval:module called multiple times", "[csg]") {
    auto s = evaluate("module dot(r) { sphere(r=r); }"
                      "dot(1); dot(2); dot(3);");
    REQUIRE(s.roots.size() == 3);
    REQUIRE(asLeaf(s.roots[0]).params.at("r") == Approx(1.0));
    REQUIRE(asLeaf(s.roots[1]).params.at("r") == Approx(2.0));
    REQUIRE(asLeaf(s.roots[2]).params.at("r") == Approx(3.0));
}

// ===========================================================================
// Tier C — Module System Completeness
// ===========================================================================

// ---------------------------------------------------------------------------
// echo()
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:echo captures message", "[csg][tier-c]") {
    auto s = evaluate("echo(\"hello\");");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("hello") != std::string::npos);
}

TEST_CASE("CsgEval:echo multiple args", "[csg][tier-c]") {
    auto s = evaluate("echo(\"x=\", 42);");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("42") != std::string::npos);
}

TEST_CASE("CsgEval:echo formats number", "[csg][tier-c]") {
    auto s = evaluate("echo(3.14);");
    REQUIRE(!s.echoMessages.empty());
    REQUIRE(s.echoMessages[0].find("3.14") != std::string::npos);
}

TEST_CASE("CsgEval:echo formats a range literal as [start : step : end], not an expanded list",
          "[csg][bugfix]") {
    // Spaced colons match OpenSCAD's own formatting (verified against a
    // live OpenSCAD 2021.01 binary: echo([0:2:10]) => "[0 : 2 : 10]").
    auto s = evaluate("echo([0:2:10]);");
    REQUIRE(!s.echoMessages.empty());
    REQUIRE(s.echoMessages[0].find("[0 : 2 : 10]") != std::string::npos);
}

TEST_CASE("CsgEval:list comprehension builds polygon() points end-to-end", "[csg][bugfix]") {
    auto s = evaluate("polygon(points=[for (i = [0:3]) [i, i * 2]]);");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Polygon2D);
    REQUIRE(leaf.polyPoints.size() == 4);
    REQUIRE(leaf.polyPoints[2].x == Approx(2.0f));
    REQUIRE(leaf.polyPoints[2].y == Approx(4.0f));
}

TEST_CASE("CsgEval:polygon with a positional (unnamed) 4+ point list", "[csg][bugfix]") {
    // Previously misparsed entirely — see the matching Parser-level bugfix
    // tests. A positional polygon() point list is the overwhelmingly common
    // real-world form (upstream test corpus's scale-mirror2D-3D-tests.scad
    // uses exactly this, with 4 points).
    auto s = evaluate("polygon([[-0.5,-0.5],[1,-0.5],[1,1],[-0.5,0.5]]);");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Polygon2D);
    REQUIRE(leaf.polyPoints.size() == 4);
    REQUIRE(leaf.polyPoints[0].x == Approx(-0.5f));
    REQUIRE(leaf.polyPoints[0].y == Approx(-0.5f));
    REQUIRE(leaf.polyPoints[3].x == Approx(-0.5f));
    REQUIRE(leaf.polyPoints[3].y == Approx(0.5f));
}

TEST_CASE("CsgEval:polygon with exactly 3 positional points (previous accidental pass-through)",
          "[csg][bugfix]") {
    // A 3-point positional polygon used to parse without error but land its
    // points under "x"/"y"/"z" (parseParamList's generic vector-decompose
    // case) instead of "points" — CsgEvaluator's `p.params.count("points")`
    // was always false, so it silently produced zero points.
    auto s = evaluate("polygon([[0,0],[10,0],[5,8]]);");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Polygon2D);
    REQUIRE(leaf.polyPoints.size() == 3);
}

TEST_CASE("CsgEval:for over a variable holding a range literal expands it", "[csg][bugfix]") {
    auto s = evaluate("r = [0:2];"
                      "for (i = r) cube(i + 1);");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.children.size() == 3);
    REQUIRE(asLeaf(b.children[0]).params.at("x") == Approx(1.0));
    REQUIRE(asLeaf(b.children[1]).params.at("x") == Approx(2.0));
    REQUIRE(asLeaf(b.children[2]).params.at("x") == Approx(3.0));
}

TEST_CASE("CsgEval:echo in for loop", "[csg][tier-c]") {
    auto s = evaluate("for (i = [1:3]) echo(i);");
    REQUIRE(s.echoMessages.size() == 3);
}

TEST_CASE("CsgEval:echo does not produce geometry", "[csg][tier-c]") {
    auto s = evaluate("echo(\"no geo\"); cube([1,1,1]);");
    REQUIRE(s.roots.size() == 1); // only the cube
    REQUIRE(s.echoMessages.size() == 1);
}

TEST_CASE("CsgEval:$special named arg to a user module call parses and overrides scope",
          "[csg][v37]") {
    // Previously `m($fn=64)` failed to parse at all here (the generic
    // module-call argument list only recognized plain-identifier named
    // args) — found via a corpus comparison against OpenSCAD's own test
    // suite (see docs/roadmap.md v3.7). CsgEvaluator::evalModuleCall
    // already bound any named arg into scope regardless of whether it
    // matched a declared parameter, so once the parser accepts the syntax,
    // the override is visible inside the module body for free.
    auto s = evaluate("module m() { echo($fn); }\nm($fn = 64);");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0] == "ECHO: 64");
}

TEST_CASE("CsgEval:echo formats named arguments as name = value", "[csg][v35]") {
    auto s = evaluate("echo(x=1, \"hi\", y=2);");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("x = 1") != std::string::npos);
    REQUIRE(s.echoMessages[0].find("y = 2") != std::string::npos);
    REQUIRE(s.echoMessages[0].find("\"hi\"") != std::string::npos);
}

// ---------------------------------------------------------------------------
// assert()
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:assert pass produces no error", "[csg][tier-c]") {
    auto s = evaluate("assert(1 > 0); cube([1,1,1]);");
    REQUIRE(s.evalDiags.empty());
    REQUIRE(s.roots.size() == 1);
}

TEST_CASE("CsgEval:assert fail records error", "[csg][tier-c]") {
    auto s = evaluate("assert(1 < 0);");
    REQUIRE(!s.evalDiags.empty());
    REQUIRE(s.evalDiags[0].level == chisel::lang::DiagLevel::Error);
}

TEST_CASE("CsgEval:assert fail with message", "[csg][tier-c]") {
    auto s = evaluate("assert(false, \"bad value\");");
    REQUIRE(!s.evalDiags.empty());
    REQUIRE(s.evalDiags[0].message.find("bad value") != std::string::npos);
}

TEST_CASE("CsgEval:assert pass inside module", "[csg][tier-c]") {
    auto s = evaluate("module sc(n) { assert(n > 0); cube([n, n, n]); }"
                      "sc(5);");
    REQUIRE(s.evalDiags.empty());
    REQUIRE(s.roots.size() == 1);
}

TEST_CASE("CsgEval:assert fail inside module", "[csg][tier-c]") {
    auto s = evaluate("module sc(n) { assert(n > 0, \"n must be positive\"); }"
                      "sc(-1);");
    REQUIRE(!s.evalDiags.empty());
    REQUIRE(s.evalDiags[0].message.find("n must be positive") != std::string::npos);
}

// A failed assert() must abort evaluation of its enclosing block (and the
// rest of the script), not just record a diagnostic while every sibling
// statement keeps evaluating and landing in the output geometry (#46).
TEST_CASE("CsgEval:assert fail inside module suppresses later statements in that module",
          "[csg][bugfix]") {
    auto s = evaluate("module sc(n) { assert(n > 0, \"n must be positive\"); cube([n, n, n]); }"
                      "sc(-1);");
    REQUIRE(!s.evalDiags.empty());
    REQUIRE(s.roots.empty()); // cube([-1,-1,-1]) must not appear in output
}

TEST_CASE("CsgEval:assert fail aborts the rest of the script but keeps earlier geometry",
          "[csg][bugfix]") {
    auto s = evaluate("cube([1,1,1]); assert(false); cube([2,2,2]);");
    REQUIRE(!s.evalDiags.empty());
    REQUIRE(s.roots.size() == 1); // only the cube before the failing assert()
    REQUIRE(asLeaf(s.roots[0]).params.at("x") == Approx(1.0));
}

// ---------------------------------------------------------------------------
// Module recursion-depth guard (#30) — a module with no base case (or mutual
// recursion) must not overflow the native call stack.
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:unbounded module recursion is capped, not a stack-overflow crash",
          "[csg][bugfix]") {
    auto s = evaluate("module r() { r(); }"
                      "r();");
    REQUIRE_FALSE(s.evalDiags.empty());
    REQUIRE(s.evalDiags[0].level == chisel::lang::DiagLevel::Error);
}

TEST_CASE("CsgEval:mutually recursive modules with no base case are capped", "[csg][bugfix]") {
    auto s = evaluate("module a() { b(); }"
                      "module b() { a(); }"
                      "a();");
    REQUIRE_FALSE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:legitimate bounded module recursion still produces geometry", "[csg][bugfix]") {
    // Depth well under the cap; the guard must not interfere with normal use.
    auto s =
        evaluate("module nest(n) { if (n > 0) { translate([1,0,0]) nest(n-1); } else { cube(1); } }"
                 "nest(50);");
    REQUIRE(s.evalDiags.empty());
    REQUIRE(s.roots.size() == 1);
}

// ---------------------------------------------------------------------------
// children() / $children
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:children basic passthrough", "[csg][tier-c]") {
    auto s = evaluate("module wrap() { children(); }"
                      "wrap() cube([5,5,5]);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(std::holds_alternative<CsgLeaf>(*s.roots[0]));
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Cube);
}

TEST_CASE("CsgEval:children with transform", "[csg][tier-c]") {
    auto s = evaluate("module lifted() { translate([0,0,10]) children(); }"
                      "lifted() cube([1,1,1]);");
    REQUIRE(s.roots.size() == 1);
    // The cube should have a z-translation of 10
    REQUIRE(asLeaf(s.roots[0]).transform[3][2] == Approx(10.0f));
}

TEST_CASE("CsgEval:children multiple", "[csg][tier-c]") {
    auto s = evaluate("module wrap() { children(); }"
                      "wrap() { sphere(r=1); cube([2,2,2]); }");
    // Both children unioned into one boolean, so we get one root (a boolean)
    REQUIRE(s.roots.size() == 1);
    REQUIRE(std::holds_alternative<CsgBoolean>(*s.roots[0]));
    REQUIRE(asBool(s.roots[0]).children.size() == 2);
}

TEST_CASE("CsgEval:children indexed", "[csg][tier-c]") {
    auto s = evaluate("module first_only() { children(0); }"
                      "first_only() { sphere(r=3); cube([1,1,1]); }");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(std::holds_alternative<CsgLeaf>(*s.roots[0]));
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Sphere);
}

TEST_CASE("CsgEval:children index out of range returns nothing", "[csg][tier-c]") {
    auto s = evaluate("module bad() { children(99); }"
                      "bad() cube([1,1,1]);");
    REQUIRE(s.roots.empty());
}

TEST_CASE("CsgEval:children with a vector of indices evaluates each one", "[csg][v35]") {
    auto s = evaluate("module pick() { children([0,2]); }"
                      "pick() { sphere(r=1); cube([1,1,1]); cylinder(h=1,r=1); }");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(std::holds_alternative<CsgBoolean>(*s.roots[0]));
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.children.size() == 2);
    REQUIRE(asLeaf(b.children[0]).kind == CsgLeaf::Kind::Sphere);
    REQUIRE(asLeaf(b.children[1]).kind == CsgLeaf::Kind::Cylinder);
}

TEST_CASE("CsgEval:children with a range of indices evaluates each index in range", "[csg][v35]") {
    auto s = evaluate("module first_two() { children([0:1]); }"
                      "first_two() { sphere(r=1); cube([1,1,1]); cylinder(h=1,r=1); }");
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.children.size() == 2);
    REQUIRE(asLeaf(b.children[0]).kind == CsgLeaf::Kind::Sphere);
    REQUIRE(asLeaf(b.children[1]).kind == CsgLeaf::Kind::Cube);
}

TEST_CASE("CsgEval:children with a vector of indices skips out-of-range entries", "[csg][v35]") {
    auto s = evaluate("module pick() { children([0,99]); }"
                      "pick() { sphere(r=1); cube([1,1,1]); }");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(std::holds_alternative<CsgLeaf>(*s.roots[0]));
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Sphere);
}

TEST_CASE("CsgEval:children outside module returns nothing", "[csg][tier-c]") {
    // children() called at top level — not inside a module body
    auto s = evaluate("children();");
    REQUIRE(s.roots.empty());
}

TEST_CASE("CsgEval:children repeated in for loop", "[csg][tier-c]") {
    auto s = evaluate("module repeat3() {"
                      "    for (i = [0:2])"
                      "        translate([i * 10, 0, 0]) children();"
                      "}"
                      "repeat3() sphere(r=2);");
    // 3 translated copies of sphere, unioned by for → one CsgBoolean with 3 children
    REQUIRE(s.roots.size() == 1);
    const auto& b = asBool(s.roots[0]);
    REQUIRE(b.children.size() == 3);
}

TEST_CASE("CsgEval:$children count is correct", "[csg][tier-c]") {
    // Module uses $children to decide geometry
    auto s = evaluate("module maybe(n) {"
                      "    if ($children == n) { cube([1,1,1]); }"
                      "}"
                      "maybe(2) { sphere(r=1); sphere(r=2); }");
    // $children == 2 is true, so cube is produced
    REQUIRE(s.roots.size() == 1);
    REQUIRE(std::holds_alternative<CsgLeaf>(*s.roots[0]));
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Cube);
}

TEST_CASE("CsgEval:$children zero when no children", "[csg][tier-c]") {
    auto s = evaluate("module maybe() {"
                      "    if ($children == 0) { cube([1,1,1]); }"
                      "}"
                      "maybe();");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Cube);
}

// ---------------------------------------------------------------------------
// linear_extrude/rotate_extrude params — MeshEvaluator (which actually
// consumes these to build geometry) isn't part of the test binary (it links
// manifold, which the test target doesn't), so this only verifies the
// params survive parsing + CsgEvaluator's generic pass-through into the
// CsgExtrusion IR node — the half that's actually unit-testable here.
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:linear_extrude slices param is threaded into the IR", "[csg][v35]") {
    auto s = evaluate("linear_extrude(height=10, twist=90, slices=50) square(5);");
    REQUIRE(s.roots.size() == 1);
    const auto& ext = asExtrusion(s.roots[0]);
    REQUIRE(ext.params.at("slices") == Approx(50.0));
    REQUIRE(ext.params.at("twist") == Approx(90.0));
    REQUIRE(ext.params.at("height") == Approx(10.0));
}

TEST_CASE("CsgEval:linear_extrude scale must be exactly a 2-vector, else no scaling",
          "[csg][v39][bugfix]") {
    // A malformed 3-element scale vector isn't a valid linear_extrude()
    // scale in OpenSCAD — it's rejected entirely (no scale_x/scale_y set,
    // meaning MeshEvaluator falls back to unscaled 1.0/1.0), not "take the
    // first two components" as this used to do. Confirmed against real
    // OpenSCAD's STL output (docs/roadmap.md v3.9): linear_extrude(height=20,
    // scale=[4,5,6]) square(10) comes out as a plain unscaled 10x10x20 prism
    // (volume 2000), not scaled by 4/5 as ChiselCAD previously did.
    auto bad = asExtrusion(
        evaluate("linear_extrude(height=20, scale=[4,5,6]) square(10);").roots[0]);
    REQUIRE_FALSE(bad.params.count("scale_x"));
    REQUIRE_FALSE(bad.params.count("scale_y"));

    // A genuine 2-vector still works.
    auto good = asExtrusion(
        evaluate("linear_extrude(height=20, scale=[4,5]) square(10);").roots[0]);
    REQUIRE(good.params.at("scale_x") == Approx(4.0));
    REQUIRE(good.params.at("scale_y") == Approx(5.0));
}

TEST_CASE("CsgEval:linear_extrude non-finite scale is rejected, not passed through",
          "[csg][v105][bugfix]") {
    // Issue #105: linear_extrude-parameter-tests.scad crashed with heap
    // corruption ("free(): invalid next size (fast)"). Root cause: scale=
    // is a real IEEE-754 Number for 1/0, -1/0, and 0/0 (evaluate()'s
    // arithmetic propagates non-finite doubles), so it passed the
    // sv.isNumber() check here — but unlike the generic param path (which
    // routes through evalNumber() and folds non-finite to 0.0) and unlike
    // "angle" (which is explicitly resolved to a finite fallback), this
    // branch used to assign the raw inf/nan straight into scale_x/scale_y.
    // MeshEvaluator/Manifold::Extrude then lerped every extruded vertex
    // toward that non-finite scale, corrupting the heap. Non-finite scale
    // must leave scale_x/scale_y unset (MeshEvaluator's default: no
    // scaling), same as any other malformed scale value.
    auto posInf = asExtrusion(
        evaluate("linear_extrude(height=20, scale=1/0) square(10);").roots[0]);
    REQUIRE_FALSE(posInf.params.count("scale_x"));
    REQUIRE_FALSE(posInf.params.count("scale_y"));

    auto negInf = asExtrusion(
        evaluate("linear_extrude(height=20, scale=-1/0) square(10);").roots[0]);
    REQUIRE_FALSE(negInf.params.count("scale_x"));
    REQUIRE_FALSE(negInf.params.count("scale_y"));

    auto nan = asExtrusion(
        evaluate("linear_extrude(height=20, scale=0/0) square(10);").roots[0]);
    REQUIRE_FALSE(nan.params.count("scale_x"));
    REQUIRE_FALSE(nan.params.count("scale_y"));

    // Same for a 2-vector with a non-finite component.
    auto vecInf = asExtrusion(
        evaluate("linear_extrude(height=20, scale=[1/0, 2]) square(10);").roots[0]);
    REQUIRE_FALSE(vecInf.params.count("scale_x"));
    REQUIRE_FALSE(vecInf.params.count("scale_y"));

    // Symmetric case: non-finite in the second component only.
    auto vecInf2 = asExtrusion(
        evaluate("linear_extrude(height=20, scale=[2, 1/0]) square(10);").roots[0]);
    REQUIRE_FALSE(vecInf2.params.count("scale_x"));
    REQUIRE_FALSE(vecInf2.params.count("scale_y"));

    // A finite scale is unaffected.
    auto finite = asExtrusion(
        evaluate("linear_extrude(height=20, scale=2) square(10);").roots[0]);
    REQUIRE(finite.params.at("scale_x") == Approx(2.0));
    REQUIRE(finite.params.at("scale_y") == Approx(2.0));
}

TEST_CASE("CsgEval:rotate_extrude angle keeps NaN/Infinity distinct from a literal 0",
          "[csg][v87][bugfix]") {
    // Real OpenSCAD (Value::getFiniteDouble()) treats a non-finite angle=
    // as "not given" (full 360° circle), which is a completely different
    // outcome from a literal angle=0 (MeshEvaluator's "no geometry at all"
    // case). It's left out of the params then, with a warning.
    for (const char* angle : {"0/0", "1/0", "-1/0", "\"a\""}) {
        INFO(angle);
        const auto s = evaluate(std::string("rotate_extrude(angle=") + angle + ") circle(5);");
        CHECK(asExtrusion(s.roots.at(0)).params.count("angle") == 0);
        REQUIRE(s.evalDiags.size() == 1);
        CHECK(s.evalDiags[0].message.starts_with("rotate_extrude(): angle must be a number"));
    }
    const auto undefined = evaluate("rotate_extrude(angle=undef) circle(5);");
    CHECK(asExtrusion(undefined.roots.at(0)).params.count("angle") == 0);
    CHECK(undefined.evalDiags.empty());

    // A literal 0 is preserved as 0, not folded into the "not given" case.
    auto zero = asExtrusion(evaluate("rotate_extrude(angle=0) circle(5);").roots[0]);
    REQUIRE(zero.params.at("angle") == Approx(0.0));

    // An ordinary finite angle is unaffected.
    auto normal = asExtrusion(evaluate("rotate_extrude(angle=45) circle(5);").roots[0]);
    REQUIRE(normal.params.at("angle") == Approx(45.0));
}

// ---------------------------------------------------------------------------
// Recursive functions (Tier C — confirmed already working via Tier A impl)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:recursive function drives geometry", "[csg][tier-c]") {
    auto s = evaluate("function fib(n) = n <= 1 ? n : fib(n-1) + fib(n-2);"
                      "sphere(r = fib(6));" // fib(6) = 8
    );
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).params.at("r") == Approx(8.0));
}

// ---------------------------------------------------------------------------
// Tier E: import()
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:import() produces a Mesh leaf from an absolute path", "[csg][tier-e]") {
    std::string src = "import(\"" + fixture("import/triangle.stl").string() + "\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Mesh);
    REQUIRE(leaf.meshPositions.size() == 3);
    REQUIRE(leaf.meshIndices.size() == 3);
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:import() resolves a relative path against baseDir", "[csg][tier-e]") {
    auto s = evaluateWithBaseDir("import(\"triangle.stl\");", fixture("import"));
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Mesh);
    REQUIRE(leaf.meshPositions.size() == 3);
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:import() honors an outer transform and color", "[csg][tier-e]") {
    std::string src = "color(\"red\") translate([1,2,3]) import(\"" +
                      fixture("import/triangle.stl").string() + "\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Mesh);
    REQUIRE(leaf.color.has);
    REQUIRE(leaf.transform[3][0] == Approx(1.0)); // translation column
    REQUIRE(leaf.transform[3][1] == Approx(2.0));
    REQUIRE(leaf.transform[3][2] == Approx(3.0));
}

TEST_CASE("CsgEval:import() with file= named argument", "[csg][tier-e]") {
    std::string src = "import(file=\"" + fixture("import/triangle.stl").string() + "\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Mesh);
}

TEST_CASE("CsgEval:import() missing file reports a diagnostic, not a crash", "[csg][tier-e]") {
    auto s = evaluate("import(\"does_not_exist.stl\");");
    REQUIRE(s.roots.empty());
    REQUIRE_FALSE(s.evalDiags.empty());
    REQUIRE(s.evalDiags[0].level == chisel::lang::DiagLevel::Error);
}

TEST_CASE("CsgEval:import() unsupported format reports a diagnostic", "[csg][tier-e]") {
    auto s = evaluate("import(\"model.obj\");");
    REQUIRE(s.roots.empty());
    REQUIRE_FALSE(s.evalDiags.empty());
    REQUIRE(s.evalDiags[0].message.find("unsupported") != std::string::npos);
}

TEST_CASE("CsgEval:import() dispatches a .off path to the OFF loader", "[csg][tier-e]") {
    std::string src = "import(\"" + fixture("import/quad.off").string() + "\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Mesh);
    REQUIRE(leaf.meshPositions.size() == 4);
    REQUIRE(leaf.meshIndices.size() == 6);
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:import() dispatches a .dxf path to a Polygon2D leaf", "[csg][tier-e]") {
    std::string src =
        "linear_extrude(1) import(\"" + fixture("import/square.dxf").string() + "\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(asExtrusion(s.roots[0]).children.at(0));
    REQUIRE(leaf.kind == CsgLeaf::Kind::Polygon2D);
    REQUIRE(leaf.polyPaths.size() == 1);
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:import() layer= filters a .dxf import", "[csg][tier-e]") {
    std::string src =
        "import(\"" + fixture("import/layered.dxf").string() + "\", layer=\"holes\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Polygon2D);
    REQUIRE(leaf.polyPaths.size() == 1);
    REQUIRE(leaf.polyPoints[0].x == Approx(5.0));
}

TEST_CASE("CsgEval:import() dispatches a .3mf path to a Mesh leaf", "[csg][tier-e]") {
    std::string src = "import(\"" + fixture("import/tetra.3mf").string() + "\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Mesh);
    REQUIRE(leaf.meshPositions.size() == 4);
    REQUIRE(leaf.meshIndices.size() == 12);
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:import() dispatches a .amf path to a Mesh leaf", "[csg][tier-e]") {
    std::string src = "import(\"" + fixture("import/tetra.amf").string() + "\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Mesh);
    REQUIRE(leaf.meshPositions.size() == 4);
    REQUIRE(leaf.meshIndices.size() == 12);
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:import() dispatches a .svg path to a Polygon2D leaf", "[csg][tier-e]") {
    std::string src = "linear_extrude(1) import(\"" + fixture("import/rect.svg").string() + "\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(asExtrusion(s.roots[0]).children.at(0));
    REQUIRE(leaf.kind == CsgLeaf::Kind::Polygon2D);
    REQUIRE(leaf.polyPaths.size() == 1);
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:import() with no arguments reports a diagnostic", "[csg][tier-e]") {
    auto s = evaluate("import();");
    REQUIRE(s.roots.empty());
    REQUIRE_FALSE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:import() recognizes a file literally named '.stl'", "[csg][tier-e]") {
    // std::filesystem::path::extension() treats ".stl" (leading dot, no
    // other dot) as having *no* extension (the "dotfile" rule) — the
    // matching in evalImport() must not rely on extension() alone.
    std::string src = "import(\"" + fixture("import/.stl").string() + "\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Mesh);
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:import() positional argument wins over file= regardless of order",
          "[csg][tier-e]") {
    const std::string realPath = fixture("import/triangle.stl").string();

    // Named argument appears first in the source, positional second — the
    // positional must still win (order-independent precedence).
    auto s1 = evaluate("import(file=\"does_not_exist.stl\", \"" + realPath + "\");");
    REQUIRE(s1.roots.size() == 1);
    REQUIRE(s1.evalDiags.empty());

    // Positional first, named second — positional wins here too.
    auto s2 = evaluate("import(\"" + realPath + "\", file=\"does_not_exist.stl\");");
    REQUIRE(s2.roots.size() == 1);
    REQUIRE(s2.evalDiags.empty());
}

// ---------------------------------------------------------------------------
// Tier E: surface()
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:surface() produces a Mesh leaf from an absolute path", "[csg][tier-e]") {
    std::string src = "surface(\"" + fixture("surface/simple.dat").string() + "\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Mesh);
    REQUIRE(leaf.meshPositions.size() == 18);
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:surface() resolves a relative path against baseDir", "[csg][tier-e]") {
    auto s = evaluateWithBaseDir("surface(\"simple.dat\");", fixture("surface"));
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Mesh);
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:surface() with file=, center=, and invert= named arguments", "[csg][tier-e]") {
    std::string src = "surface(file=\"" + fixture("surface/simple.dat").string() +
                      "\", center=true, invert=true);";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Mesh);
    // Center cell (grid index 4): was the peak (z=5), inverted -> 0. `center`
    // only ever offsets X/Y in real OpenSCAD, never Z (see SurfaceLoader.cpp),
    // so the inverted low point stays at z=0.
    REQUIRE(leaf.meshPositions[4].z == Approx(0.0));
}

TEST_CASE("CsgEval:surface() honors an outer transform and color", "[csg][tier-e]") {
    std::string src = "color(\"red\") translate([1,2,3]) surface(\"" +
                      fixture("surface/simple.dat").string() + "\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.color.has);
    REQUIRE(leaf.transform[3][0] == Approx(1.0));
    REQUIRE(leaf.transform[3][1] == Approx(2.0));
    REQUIRE(leaf.transform[3][2] == Approx(3.0));
}

TEST_CASE("CsgEval:surface() missing file reports a diagnostic, not a crash", "[csg][tier-e]") {
    auto s = evaluate("surface(\"does_not_exist.dat\");");
    REQUIRE(s.roots.empty());
    REQUIRE_FALSE(s.evalDiags.empty());
    REQUIRE(s.evalDiags[0].level == chisel::lang::DiagLevel::Error);
}

TEST_CASE("CsgEval:surface() with no arguments reports a diagnostic", "[csg][tier-e]") {
    auto s = evaluate("surface();");
    REQUIRE(s.roots.empty());
    REQUIRE_FALSE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:surface() inconsistent row length reports a diagnostic", "[csg][tier-e]") {
    std::string src = "surface(\"" + fixture("surface/inconsistent.dat").string() + "\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.empty());
    REQUIRE_FALSE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:surface() dispatches a .png path to the PNG heightmap loader", "[csg][tier-e]") {
    std::string src = "surface(\"" + fixture("surface/simple.png").string() + "\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Mesh);
    REQUIRE(leaf.meshPositions.size() == 18);
    REQUIRE(s.evalDiags.empty());
}

// ---------------------------------------------------------------------------
// Tier E: text()
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:text() produces a Polygon2D leaf using the bundled default font",
          "[csg][tier-e]") {
    auto s = evaluate("linear_extrude(1) text(\"A\");");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(asExtrusion(s.roots[0]).children.at(0));
    REQUIRE(leaf.kind == CsgLeaf::Kind::Polygon2D);
    REQUIRE_FALSE(leaf.polyPoints.empty());
    REQUIRE_FALSE(leaf.polyPaths.empty());
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:text() with named text= argument", "[csg][tier-e]") {
    auto s = evaluate("linear_extrude(1) text(text=\"A\");");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(asExtrusion(s.roots[0]).children.at(0)).kind == CsgLeaf::Kind::Polygon2D);
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:text() honors an outer transform and color", "[csg][tier-e]") {
    auto s = evaluate("color(\"red\") translate([1,2,3]) text(\"A\");");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.color.has);
    REQUIRE(leaf.transform[3][0] == Approx(1.0));
    REQUIRE(leaf.transform[3][1] == Approx(2.0));
    REQUIRE(leaf.transform[3][2] == Approx(3.0));
}

TEST_CASE("CsgEval:text() with a custom font resolves relative to baseDir", "[csg][tier-e]") {
    auto s =
        evaluateWithBaseDir("linear_extrude(1) text(\"A\", font=\"custom.ttf\");", fixture("text"));
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(asExtrusion(s.roots[0]).children.at(0)).kind == CsgLeaf::Kind::Polygon2D);
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:text() with a custom font at an absolute path", "[csg][tier-e]") {
    std::string src =
        "linear_extrude(1) text(\"A\", font=\"" + fixture("text/custom.ttf").string() + "\");";
    auto s = evaluate(src);
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(asExtrusion(s.roots[0]).children.at(0)).kind == CsgLeaf::Kind::Polygon2D);
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:text() empty string produces no root and no diagnostic", "[csg][tier-e]") {
    auto s = evaluate("text(\"\");");
    REQUIRE(s.roots.empty());
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:text() with no arguments reports a diagnostic", "[csg][tier-e]") {
    auto s = evaluate("text();");
    REQUIRE(s.roots.empty());
    REQUIRE_FALSE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:text() non-string argument reports a diagnostic", "[csg][tier-e]") {
    auto s = evaluate("text(5);");
    REQUIRE(s.roots.empty());
    REQUIRE_FALSE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:text() missing font file reports a diagnostic, not a crash", "[csg][tier-e]") {
    auto s = evaluate("text(\"A\", font=\"does_not_exist.ttf\");");
    REQUIRE(s.roots.empty());
    REQUIRE_FALSE(s.evalDiags.empty());
    REQUIRE(s.evalDiags[0].level == chisel::lang::DiagLevel::Error);
}

TEST_CASE("CsgEval:text() uses the default font for a name it can't find", "[csg][issue149]") {
    const auto expected = asLeaf(evaluate("text(\"A\");").roots.at(0)).polyPoints;
    auto check = [&](const char* font, std::size_t warnings) {
        INFO(font);
        auto s = evaluate(std::string("linear_extrude(1) for (i = [0:1]) text(\"A\", font = \"") +
                          font + "\");");
        REQUIRE(s.roots.size() == 1);
        REQUIRE(asLeaf(asBool(asExtrusion(s.roots[0]).children.at(0)).children.at(0)).polyPoints ==
                expected);
        REQUIRE(s.evalDiags.size() == warnings); // once, not for every iteration
        for (const auto& d : s.evalDiags)
            CHECK(d.level == chisel::lang::DiagLevel::Warning);
    };
    check("Roboto", 0); // the default font's own name
    check("Roboto:style=Regular", 0);
    check("Roboto:style=Bold", 1);
    check("Liberation Sans", 1);
}

TEST_CASE("CsgEval:text() ignores direction/language/script for forward compatibility",
          "[csg][tier-e]") {
    auto s = evaluate(
        "linear_extrude(1) text(\"A\", direction=\"ltr\", language=\"en\", script=\"latin\");");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(s.evalDiags.empty());
}

// ---------------------------------------------------------------------------
// v3 Phase 2: CSG modifier characters (# % ! *)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:disabled (*) subtree is skipped entirely", "[csg]") {
    auto s = evaluate("*cube(1); sphere(r=1);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Sphere);
}

TEST_CASE("CsgEval:disabled (*) subtree runs no side effects (echo)", "[csg]") {
    auto s = evaluate("*echo(\"should not run\");");
    REQUIRE(s.echoMessages.empty());
}

TEST_CASE("CsgEval:background (%) node is excluded from its parent's boolean", "[csg]") {
    auto s = evaluate("union() { cube(1); %sphere(r=1); }");
    REQUIRE(s.roots.size() == 1);
    const auto& u = asBool(s.roots[0]);
    REQUIRE(u.children.size() == 1);
    REQUIRE(asLeaf(u.children[0]).kind == CsgLeaf::Kind::Cube);
}

TEST_CASE("CsgEval:background (%) node becomes its own tinted root", "[csg]") {
    auto s = evaluate("union() { cube(1); %sphere(r=1); }");
    REQUIRE(s.backgroundRoots.size() == 1);
    const auto& leaf = asLeaf(s.backgroundRoots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Sphere);
    REQUIRE(leaf.color.has);
    REQUIRE(leaf.color.value == kBackgroundColor);
}

TEST_CASE("CsgEval:background (%) node keeps its accumulated transform", "[csg]") {
    auto s = evaluate("translate([5,0,0]) %cube(1);");
    REQUIRE(s.roots.empty());
    REQUIRE(s.backgroundRoots.size() == 1);
    const auto& leaf = asLeaf(s.backgroundRoots[0]);
    REQUIRE(leaf.transform[3][0] == Approx(5.0));
}

TEST_CASE("CsgEval:highlight (#) forces a tint but still participates in its parent boolean",
          "[csg]") {
    auto s = evaluate("union() { #cube(1); sphere(r=1); }");
    REQUIRE(s.roots.size() == 1);
    const auto& u = asBool(s.roots[0]);
    REQUIRE(u.children.size() == 2); // both children still present — # doesn't exclude
    REQUIRE(asLeaf(u.children[0]).color.value == kHighlightColor);
}

TEST_CASE("CsgEval:highlight (#) at top level tints the scene root", "[csg]") {
    auto s = evaluate("#cube(1);");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.color.has);
    REQUIRE(leaf.color.value == kHighlightColor);
}

TEST_CASE("CsgEval:root (!) makes its subtree the only thing in the scene", "[csg]") {
    auto s = evaluate("cube(1); !sphere(r=1); cylinder(h=1,r=1);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Sphere);
}

TEST_CASE("CsgEval:root (!) discards its own enclosing boolean, not just siblings", "[csg]") {
    auto s = evaluate("union() { cube(1); !sphere(r=1); }");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Sphere);
}

TEST_CASE("CsgEval:root (!) also discards background roots", "[csg]") {
    auto s = evaluate("%cube(1); !sphere(r=1);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Sphere);
    REQUIRE(s.backgroundRoots.empty());
}

TEST_CASE("CsgEval:stacked modifiers combine (highlight + root)", "[csg]") {
    auto s = evaluate("#!cube(1);");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.color.has);
    REQUIRE(leaf.color.value == kHighlightColor);
}

// ---------------------------------------------------------------------------
// v3 Phase 3: polyhedron(points=, faces=)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:polyhedron with triangular faces produces a Polyhedron leaf", "[csg][tier-f]") {
    auto s = evaluate("polyhedron(points=[[0,0,0],[10,0,0],[0,10,0],[0,0,10]],"
                      "           faces=[[0,1,2],[0,1,3],[1,2,3],[0,2,3]]);");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.kind == CsgLeaf::Kind::Polyhedron);
    REQUIRE(leaf.meshPositions.size() == 4);
    REQUIRE(leaf.meshIndices.size() == 12); // 4 faces, already triangles
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:polyhedron fan-triangulates an n-gon face", "[csg][tier-f]") {
    auto s = evaluate("polyhedron(points=[[0,0,0],[1,0,0],[1,1,0],[0,1,0]], faces=[[0,1,2,3]]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.meshPositions.size() == 4);
    REQUIRE(leaf.meshIndices.size() == 6); // one quad -> 2 triangles
    REQUIRE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:polyhedron flips face winding to Manifold's CCW-from-outside convention",
          "[csg][v39][bugfix]") {
    // OpenSCAD's documented polyhedron() convention lists each face's
    // vertices clockwise as seen from outside the solid; Manifold expects
    // counter-clockwise from outside. Before this fix, every polyhedron()
    // came out with exactly negated volume — confirmed via corpus
    // comparison against real OpenSCAD's STL export (docs/roadmap.md v3.9)
    // — because the fan-triangulation preserved the input winding verbatim
    // instead of flipping it. For face [0,1,2,3], fan-triangulating from
    // vertex 0 with the winding flipped produces (0,2,1) then (0,3,2), not
    // the input-order (0,1,2) then (0,2,3).
    auto s = evaluate("polyhedron(points=[[0,0,0],[1,0,0],[1,1,0],[0,1,0]], faces=[[0,1,2,3]]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.meshIndices.size() == 6);
    REQUIRE(leaf.meshIndices[0] == 0);
    REQUIRE(leaf.meshIndices[1] == 2);
    REQUIRE(leaf.meshIndices[2] == 1);
    REQUIRE(leaf.meshIndices[3] == 0);
    REQUIRE(leaf.meshIndices[4] == 3);
    REQUIRE(leaf.meshIndices[5] == 2);
}

TEST_CASE("CsgEval:polyhedron accepts triangles= as an alias for faces=", "[csg][tier-f]") {
    auto s = evaluate("polyhedron(points=[[0,0,0],[1,0,0],[0,1,0]], triangles=[[0,1,2]]);");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.meshIndices.size() == 3);
}

TEST_CASE("CsgEval:polyhedron honors an outer transform and color", "[csg][tier-f]") {
    auto s = evaluate("color(\"red\") translate([1,2,3]) "
                      "polyhedron(points=[[0,0,0],[1,0,0],[0,1,0]], faces=[[0,1,2]]);");
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.color.has);
    REQUIRE(leaf.transform[3][0] == Approx(1.0));
    REQUIRE(leaf.transform[3][1] == Approx(2.0));
    REQUIRE(leaf.transform[3][2] == Approx(3.0));
}

TEST_CASE("CsgEval:polyhedron missing points/faces reports a diagnostic", "[csg][tier-f]") {
    auto s = evaluate("polyhedron(points=[[0,0,0],[1,0,0],[0,1,0]]);");
    REQUIRE(s.roots.empty());
    REQUIRE_FALSE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:polyhedron out-of-range face index reports a diagnostic", "[csg][tier-f]") {
    auto s = evaluate("polyhedron(points=[[0,0,0],[1,0,0],[0,1,0]], faces=[[0,1,5]]);");
    REQUIRE(s.roots.empty());
    REQUIRE_FALSE(s.evalDiags.empty());
}

TEST_CASE("CsgEval:polyhedron ignores convexity for forward compatibility", "[csg][tier-f]") {
    auto s =
        evaluate("polyhedron(points=[[0,0,0],[1,0,0],[0,1,0]], faces=[[0,1,2]], convexity=4);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(s.evalDiags.empty());
}

// ---------------------------------------------------------------------------
// v3 Phase 3: resize(newsize=, auto=)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:resize resolves named newsize", "[csg][tier-f]") {
    auto s = evaluate("resize(newsize=[10,20,30]) cube(1);");
    const auto& r = asResize(s.roots[0]);
    REQUIRE(r.newX == Approx(10.0));
    REQUIRE(r.newY == Approx(20.0));
    REQUIRE(r.newZ == Approx(30.0));
    REQUIRE_FALSE(r.autoX);
    REQUIRE_FALSE(r.autoY);
    REQUIRE_FALSE(r.autoZ);
    REQUIRE(r.children.size() == 1);
    REQUIRE(asLeaf(r.children[0]).kind == CsgLeaf::Kind::Cube);
}

TEST_CASE("CsgEval:resize resolves a positional newsize", "[csg][tier-f]") {
    auto s = evaluate("resize([5,0,0]) sphere(r=1);");
    const auto& r = asResize(s.roots[0]);
    REQUIRE(r.newX == Approx(5.0));
    REQUIRE(r.newY == Approx(0.0));
    REQUIRE(r.newZ == Approx(0.0));
}

TEST_CASE("CsgEval:resize auto=true broadcasts to every axis", "[csg][tier-f]") {
    auto s = evaluate("resize([10,0,0], auto=true) cube(1);");
    const auto& r = asResize(s.roots[0]);
    REQUIRE(r.autoX);
    REQUIRE(r.autoY);
    REQUIRE(r.autoZ);
}

TEST_CASE("CsgEval:resize auto as a per-axis vector", "[csg][tier-f]") {
    auto s = evaluate("resize([10,0,0], auto=[true,false,true]) cube(1);");
    const auto& r = asResize(s.roots[0]);
    REQUIRE(r.autoX);
    REQUIRE_FALSE(r.autoY);
    REQUIRE(r.autoZ);
}

TEST_CASE("CsgEval:resize children evaluated in local space, transform stored outer",
          "[csg][tier-f]") {
    auto s = evaluate("translate([10,0,0]) resize([5,5,5]) cube(1);");
    const auto& r = asResize(s.roots[0]);
    REQUIRE(r.transform[3][0] == Approx(10.0f));
    const auto& child = asLeaf(r.children[0]);
    REQUIRE(child.transform[3][0] == Approx(0.0f));
}

TEST_CASE("CsgEval:resize wraps multiple children into a union child list", "[csg][tier-f]") {
    auto s = evaluate("resize([5,5,5]) { cube(1); sphere(r=1); }");
    const auto& r = asResize(s.roots[0]);
    REQUIRE(r.children.size() == 2);
}

TEST_CASE("CsgEval:resize propagates inherited color to children", "[csg][tier-f]") {
    auto s = evaluate("color(\"blue\") resize([5,5,5]) cube(1);");
    const auto& r = asResize(s.roots[0]);
    REQUIRE(r.color.has);
    const auto& child = asLeaf(r.children[0]);
    REQUIRE(child.color.has);
    REQUIRE(child.color.value.b == Approx(1.0f));
}

// ---------------------------------------------------------------------------
// Tier E: per-file eval-time diagnostics (v3 Phase 4) — assert()/import()/
// surface()/text() errors and relative-path resolution for code reached via
// include/use must be attributed to the file that actually contains the
// call, not always the root file. Unlike the tests above (which parse a
// snippet directly), these go through SourceLoader so include/use are
// actually resolved and CsgEvaluator::fileTable is populated.
// ---------------------------------------------------------------------------
static CsgScene evaluateFile(const std::filesystem::path& rootPath) {
    auto loaded = loadSource(rootPath);
    for (const auto& d : loaded.diagnostics)
        REQUIRE(d.level != DiagLevel::Error);
    CsgEvaluator ev;
    ev.baseDir = rootPath.parent_path();
    ev.fileTable = &loaded.files;
    return ev.evaluate(loaded.result);
}

TEST_CASE(
    "CsgEval:assert() failure inside an included file carries that file's path, not the root's",
    "[csg][tier-e]") {
    auto s = evaluateFile(fixture("eval_diag/main.scad"));
    REQUIRE_FALSE(s.evalDiags.empty());
    // Compare as std::filesystem::path, not as raw strings: the actual
    // filePath is built by SourceLoader joining a non-slash-terminated
    // parent_path() with a bare "child.scad" (inserting the platform's
    // preferred_separator — a backslash on Windows), while fixture() joins
    // a single already-slash-separated "eval_diag/child.scad" string onto
    // an already-slash-terminated base (inserting nothing) — both name the
    // same file, but their .string() forms can differ by separator
    // character on Windows even though path::operator== correctly treats
    // them as equal (it compares parsed path components, not raw bytes).
    REQUIRE(std::filesystem::path(s.evalDiags[0].filePath) == fixture("eval_diag/child.scad"));
    REQUIRE(s.evalDiags[0].loc.line == 0); // assert() is child.scad's first line
    REQUIRE(s.evalDiags[0].message.find("boom") != std::string::npos);
}

TEST_CASE("CsgEval:import() inside a used file resolves a relative path against that file's own "
          "directory",
          "[csg][tier-e]") {
    // sub/lib.scad's import("nested.stl") must resolve against
    // eval_diag/sub/ (where nested.stl actually lives), not eval_diag/ (the
    // root file's directory, which has no nested.stl) — proves the fix
    // isn't just falling back to baseDir.
    auto s = evaluateFile(fixture("eval_diag/main2.scad"));
    REQUIRE(s.evalDiags.empty());
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Mesh);
}

// ---------------------------------------------------------------------------
// Per-file diagnostics for the other eval-time error sites (assert()/
// import() are covered above) — surface()/text()/polyhedron() errors and
// the module recursion limit all go through the same fileId ->
// resolveFilePath() plumbing in CsgEvaluator, but each is its own call
// site, so each needs its own fixture proving the wiring reaches it.
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:surface() failure inside an included file carries that file's path",
          "[csg][tier-e]") {
    auto s = evaluateFile(fixture("eval_diag/surface_main.scad"));
    REQUIRE_FALSE(s.evalDiags.empty());
    REQUIRE(std::filesystem::path(s.evalDiags[0].filePath) ==
            fixture("eval_diag/surface_child.scad"));
}

TEST_CASE("CsgEval:text() failure inside an included file carries that file's path",
          "[csg][tier-e]") {
    auto s = evaluateFile(fixture("eval_diag/text_main.scad"));
    REQUIRE_FALSE(s.evalDiags.empty());
    REQUIRE(std::filesystem::path(s.evalDiags[0].filePath) == fixture("eval_diag/text_child.scad"));
}

TEST_CASE("CsgEval:polyhedron() failure inside an included file carries that file's path",
          "[csg][tier-e]") {
    auto s = evaluateFile(fixture("eval_diag/polyhedron_main.scad"));
    REQUIRE_FALSE(s.evalDiags.empty());
    REQUIRE(std::filesystem::path(s.evalDiags[0].filePath) ==
            fixture("eval_diag/polyhedron_child.scad"));
}

TEST_CASE("CsgEval:module recursion limit inside an included file carries that file's path",
          "[csg][tier-e]") {
    auto s = evaluateFile(fixture("eval_diag/recursion_main.scad"));
    REQUIRE_FALSE(s.evalDiags.empty());
    REQUIRE(s.evalDiags[0].message.find("recursion limit") != std::string::npos);
    REQUIRE(std::filesystem::path(s.evalDiags[0].filePath) ==
            fixture("eval_diag/recursion_child.scad"));
}

// ---------------------------------------------------------------------------
// A called module/function never sees the caller's local variables — only
// its own parameters, top-level globals, and $-specials (verified against a
// live OpenSCAD 2021.01 binary via variable-scope-tests.scad's "special
// variable inheritance" case).
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:a module call does not leak the caller's locals into the callee", "[csg][bugfix]") {
    auto s = evaluate("module callee() { echo(a); }"
                      "module caller(a) { callee(); }"
                      "caller(23);");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("undef") != std::string::npos);
}

TEST_CASE("CsgEval:a module call still sees top-level globals", "[csg][bugfix]") {
    auto s = evaluate("g = 42;"
                      "module callee() { echo(g); }"
                      "module caller(g) { callee(); }" // caller's own `g` param must not leak either
                      "caller(1);");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("42") != std::string::npos);
}

TEST_CASE("CsgEval:$fn set by an outer caller is dynamically visible many calls deep", "[csg][bugfix]") {
    auto s = evaluate("module inner() { echo($fn); }"
                      "module mid() { inner(); }"
                      "mid($fn=17);");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("17") != std::string::npos);
}

TEST_CASE("CsgEval:a named function call does not leak the caller's locals either", "[csg][bugfix]") {
    auto s = evaluate("function callee() = a;"
                      "function caller(a) = callee();"
                      "echo(caller(23));");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("undef") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Nested module/function definitions (a module/function defined inside
// another module's body) — previously silently dropped by the parser
// entirely. See LocalModuleDefStmt/LocalFunctionDefStmt in AST.h.
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:a module can define and call a locally-scoped helper module", "[csg][bugfix]") {
    auto s = evaluate("module outer() {"
                      "  module inner() { echo(\"called\"); }"
                      "  inner();"
                      "}"
                      "outer();");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("called") != std::string::npos);
}

TEST_CASE("CsgEval:a locally-scoped helper module is callable before its own textual definition "
          "(hoisted within the body)", "[csg][bugfix]") {
    auto s = evaluate("module outer() {"
                      "  inner();"
                      "  module inner() { echo(\"called\"); }"
                      "}"
                      "outer();");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("called") != std::string::npos);
}

TEST_CASE("CsgEval:a locally-scoped helper module does not leak into sibling/later module calls",
          "[csg][bugfix]") {
    auto s = evaluate("module outer() {"
                      "  module inner() { echo(\"from outer\"); }"
                      "  inner();"
                      "}"
                      "outer();"
                      "inner();"); // undefined at this scope: outer()'s local `inner` already ended
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("from outer") != std::string::npos);
}

TEST_CASE("CsgEval:a module can define and call a locally-scoped helper function", "[csg][bugfix]") {
    auto s = evaluate("module outer() {"
                      "  function double(x) = x * 2;"
                      "  echo(double(21));"
                      "}"
                      "outer();");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("42") != std::string::npos);
}

TEST_CASE("CsgEval:recursive module with a local def restores correctly at each depth",
          "[csg][bugfix]") {
    // evalModuleCall saves/restores only the specific names a local def
    // shadows (not a full map copy) — this exercises that restore staying
    // correct across nested/recursive calls of the *same* module, where
    // each call level pushes and pops its own local `helper` registration.
    auto s = evaluate(
        "function double(x) = x * 100;" // file-scope def of the same name, shadowed locally
        "module recur(n) {"
        "  function double(x) = x * 2;" // local def, same name as the file-scope one above
        "  echo(n, double(n));"
        "  if (n < 3) recur(n + 1);"
        "}"
        "recur(1);"
        "echo(double(1));"); // back at file scope: the file-scope def must be intact
    REQUIRE(s.echoMessages.size() == 4);
    REQUIRE(s.echoMessages[0].find("1, 2") != std::string::npos);
    REQUIRE(s.echoMessages[1].find("2, 4") != std::string::npos);
    REQUIRE(s.echoMessages[2].find("3, 6") != std::string::npos);
    REQUIRE(s.echoMessages[3].find("100") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Top-level module/function redefinition: OpenSCAD always uses the *last*
// definition of a name in the file, regardless of the call's position
// relative to the redefinitions (verified against a live OpenSCAD 2021.01
// binary via redefinition.scad).
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:a module call before its final redefinition still uses the last definition",
          "[csg][bugfix]") {
    auto s = evaluate("m();"
                      "module m() { echo(\"first\"); }"
                      "module m() { echo(\"second\"); }");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("second") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Recursion-detected hard abort (issue #83 follow-up) — matches real
// OpenSCAD's fatal "Recursion detected calling function 'X'" behavior for
// an unconditionally-recursive function, verified against a live OpenSCAD
// 2021.01 binary and the actual upstream test files (recursion-test-
// function.scad, issue3118-recur-limit.scad, fetched from openscad/openscad
// since neither is in this repo): no echo output at all for the statement
// whose argument triggers it, an Error diagnostic naming the function, and
// every later top-level statement skipped — the same "rest of script halts"
// semantics already used for a failed assert().
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:unconditional self-recursion aborts the script like a failed assert",
          "[csg][bugfix]") {
    auto s = evaluate("echo(\"before\");"
                      "function crash() = crash();"
                      "echo(crash());"
                      "echo(\"after\");");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("before") != std::string::npos);
    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].level == DiagLevel::Error);
    REQUIRE(s.evalDiags[0].message.find("Recursion detected") != std::string::npos);
    REQUIRE(s.evalDiags[0].message.find("crash") != std::string::npos);
}

TEST_CASE("CsgEval:redefining a builtin to unconditionally call itself also aborts",
          "[csg][bugfix]") {
    // Matches upstream issue3118-recur-limit.scad exactly: redefining `sin`
    // to ignore its argument and call itself.
    auto s = evaluate("function sin(x) = sin();"
                      "echo(sin(30));");
    REQUIRE(s.echoMessages.empty());
    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].message.find("Recursion detected") != std::string::npos);
    REQUIRE(s.evalDiags[0].message.find("sin") != std::string::npos);
}

TEST_CASE("CsgEval:ordinary (non-runaway) recursion produces no recursion-abort diagnostic",
          "[csg][bugfix]") {
    // Regression check: the new abort path must not fire for legitimate
    // recursion that actually terminates.
    auto s = evaluate("function fact(n) = n <= 1 ? 1 : n * fact(n - 1);"
                      "echo(fact(5));");
    REQUIRE(s.evalDiags.empty());
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.echoMessages[0].find("120") != std::string::npos);
}

TEST_CASE("CsgEval:recursion aborting inside a primitive's own parameter drops that primitive too",
          "[csg][bugfix]") {
    // Regression test for a review comment on PR #102: a recursion abort
    // discovered while evaluating a *primitive's* own parameter (as opposed
    // to echo()/assert(), which had their own inline checks from the start)
    // must still discard that primitive's own geometry, not just halt
    // whatever comes after it — matches real OpenSCAD's exception-based
    // unwind, which never produces geometry for the statement that itself
    // triggered the exception.
    auto s = evaluate("function crash() = crash();"
                      "cube(crash());"
                      "cube(5);");
    REQUIRE(s.roots.empty());
    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].message.find("Recursion detected") != std::string::npos);
}

// Issue #101: full diagnostic-wording parity, including the "TRACE: called
// by ..." call-stack lines, verified byte-for-byte (modulo the fixture's own
// filename) against real OpenSCAD 2021.01's actual output for its own
// upstream test files — both fixtures below are untouched copies of
// recursion-test-function.scad/issue3118-recur-limit.scad (fetched from
// openscad/openscad, neither is otherwise in this repo).
TEST_CASE("CsgEval:recursion-detected abort message matches OpenSCAD's file/line/TRACE wording",
          "[csg][bugfix]") {
    auto s = evaluateFile(fixture("eval_diag/function_recursion.scad"));
    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].message ==
            "Recursion detected calling function 'crash' in file function_recursion.scad, line 1\n"
            "TRACE: called by 'crash' in file function_recursion.scad, line 1\n"
            "TRACE: called by 'echo' in file function_recursion.scad, line 3");
}

TEST_CASE("CsgEval:recursion-detected abort matches OpenSCAD wording for a redefined builtin too",
          "[csg][bugfix]") {
    // Matches upstream issue3118-recur-limit.scad exactly: redefining `sin`
    // to ignore its argument and call itself.
    auto s = evaluateFile(fixture("eval_diag/issue3118_recur_limit.scad"));
    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].message ==
            "Recursion detected calling function 'sin' in file issue3118_recur_limit.scad, line 3\n"
            "TRACE: called by 'sin' in file issue3118_recur_limit.scad, line 3\n"
            "TRACE: called by 'echo' in file issue3118_recur_limit.scad, line 4");
}

// General case (no upstream oracle for this exact shape, unlike the two
// byte-exact tests above — but a straightforward extension of the same
// mechanism): nested user-module calls should each contribute their own
// TRACE line, innermost to outermost, ending at the echo() that triggered
// evaluation.
TEST_CASE("CsgEval:recursion-detected abort TRACE lines walk nested module calls", "[csg][bugfix]") {
    auto s = evaluate("function crash() = crash();"
                      "module b() { echo(crash()); }"
                      "module a() { b(); }"
                      "a();");
    REQUIRE(s.evalDiags.size() == 1);
    const std::string& msg = s.evalDiags[0].message;
    auto posCrash = msg.find("Recursion detected calling function 'crash'");
    auto posTraceCrash = msg.find("TRACE: called by 'crash'");
    auto posEcho = msg.find("TRACE: called by 'echo'");
    auto posB = msg.find("TRACE: called by 'b'");
    auto posA = msg.find("TRACE: called by 'a'");
    REQUIRE(posCrash != std::string::npos);
    REQUIRE(posTraceCrash != std::string::npos);
    REQUIRE(posEcho != std::string::npos);
    REQUIRE(posB != std::string::npos);
    REQUIRE(posA != std::string::npos);
    // Innermost (crash's own self-call) to outermost (a() at the top level).
    REQUIRE(posCrash < posTraceCrash);
    REQUIRE(posTraceCrash < posEcho);
    REQUIRE(posEcho < posB);
    REQUIRE(posB < posA);
}

// General case, ordinary (non-tail) recursion rather than
// evalFunctionBody()'s tail-hop trampoline: each real nested call is its own
// Interpreter::m_callStack frame, so the abort's TRACE should walk all of
// them (unlike the collapsed single self-line a pure tail call produces
// above).
TEST_CASE("CsgEval:recursion-detected abort TRACE lines walk ordinary (non-tail) call frames",
          "[csg][bugfix]") {
    // `1 + f(n)` is not a tail call (the recursive call isn't the whole
    // body), so this recurses for real rather than trampolining.
    auto s = evaluate("function f(n) = 1 + f(n);"
                      "echo(f(0));");
    REQUIRE(s.evalDiags.size() == 1);
    const std::string& msg = s.evalDiags[0].message;
    REQUIRE(msg.find("Recursion detected calling function 'f'") != std::string::npos);
    std::size_t traceCount = 0;
    for (std::size_t pos = 0; (pos = msg.find("TRACE: called by 'f'", pos)) != std::string::npos;
         ++pos)
        ++traceCount;
    // One TRACE line per real recursive call frame beneath the abort site —
    // comfortably more than the single collapsed line a tail call produces.
    REQUIRE(traceCount > 10);
    REQUIRE(msg.find("TRACE: called by 'echo'") != std::string::npos);
}

// Same general case as above, but for a recursive *closure* (a function-
// literal value bound to a variable) rather than a `function` def — self-
// calls on a closure route through Interpreter::callClosure(), a separate
// m_callStack push site from evaluate()'s FunctionCall
// case the tests above exercise (see PR #103 review).
//
// The fixture deliberately puts the recursive call `f(n)` on a *different*
// line from the `function(n)` literal itself: callClosure() must report
// each frame's location as the call site (this test's line 2), not the
// closure's definition site (line 1) — pushing def->loc instead would still
// pass a same-line version of this test undetected (see PR #103 review,
// which caught exactly that on an earlier version of this test).
TEST_CASE("CsgEval:recursion-detected abort TRACE lines cover the closure call-frame site too",
          "[csg][bugfix]") {
    auto s = evaluateFile(fixture("eval_diag/closure_recursion.scad"));
    REQUIRE(s.evalDiags.size() == 1);
    const std::string& msg = s.evalDiags[0].message;
    REQUIRE(msg.find("Recursion detected calling function 'f' in file closure_recursion.scad, "
                      "line 2") != std::string::npos);
    const std::string traceLine = "TRACE: called by 'f' in file closure_recursion.scad, line 2";
    std::size_t traceCount = 0;
    for (std::size_t pos = 0; (pos = msg.find(traceLine, pos)) != std::string::npos; ++pos)
        ++traceCount;
    REQUIRE(traceCount > 10);
    // The definition site (line 1) must never appear — that would mean a
    // frame fell back to def->loc instead of the call site.
    REQUIRE(msg.find("line 1") == std::string::npos);
    REQUIRE(msg.find("TRACE: called by 'echo' in file closure_recursion.scad, line 3") !=
            std::string::npos);
}

// ---------------------------------------------------------------------------
// assert()/echo() as chainable expressions (issue #109)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:failing assert expression in an assignment aborts the script",
          "[csg][issue109]") {
    // Previously `x = assert(false);` silently evaluated to undef.
    auto s = evaluate("x = assert(false, \"boom\"); echo(\"after\"); cube(1);");
    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].level == DiagLevel::Error);
    REQUIRE(s.evalDiags[0].message == "assert failed: \"boom\"");
    REQUIRE(s.echoMessages.empty());
    REQUIRE(s.roots.empty());
}

TEST_CASE("CsgEval:an abort in an assignment is reported even with no geometry",
          "[csg][issue109]") {
    // There's no node for evalNode() to visit here, so nothing used to check.
    auto s = evaluate("x = assert(false, \"boom\") 1;");
    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].message == "assert failed: \"boom\"");

    auto r = evaluate("function f(n) = 1 + f(n); x = f(1);");
    REQUIRE(r.evalDiags.size() == 1);
    REQUIRE(r.evalDiags[0].message.find("Recursion detected") != std::string::npos);
}

TEST_CASE("CsgEval:assert expression in a node's argument drops that node and the rest",
          "[csg][issue109]") {
    auto s = evaluate("cube(1); echo(\"before\"); sphere(assert(false, \"r\") 1);"
                      "echo(\"after\"); cube(2);");
    REQUIRE(s.roots.size() == 1); // geometry from before the abort is kept
    REQUIRE(s.echoMessages == std::vector<std::string>{"ECHO: \"before\""});
    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].message == "assert failed: \"r\"");
}

TEST_CASE("CsgEval:an aborted builtin argument reports only the abort", "[csg][issue109]") {
    // The aborted argument reads as undef, which would otherwise also trigger
    // each builtin's own "must be a string/vector" error.
    for (const char* src : {"text(assert(false, \"boom\") \"t\");",
                            "import(assert(false, \"boom\") \"f.stl\");",
                            "polyhedron(points = assert(false, \"boom\") [], faces = []);"}) {
        INFO(src);
        auto s = evaluate(src);
        REQUIRE(s.evalDiags.size() == 1);
        REQUIRE(s.evalDiags[0].message == "assert failed: \"boom\"");
    }
}

TEST_CASE("CsgEval:expression and statement echoes share one ordered log", "[csg][issue109]") {
    // Top-level assignments all run first, then statements in order.
    auto s = evaluate("a = echo(\"A\") 1; echo(\"stmt\", a); b = echo(\"B\") 2;"
                      "cube(echo(\"arg\") 3); echo(\"end\");");
    REQUIRE(s.echoMessages == std::vector<std::string>{"ECHO: \"A\"", "ECHO: \"B\"",
                                                       "ECHO: \"stmt\", 1", "ECHO: \"arg\"",
                                                       "ECHO: \"end\""});
    REQUIRE(s.roots.size() == 1);
}

TEST_CASE("CsgEval:node arguments are evaluated exactly once", "[csg][issue109]") {
    for (const char* src : {"cube(echo(1) 3);",
                            "cube(size = echo(1) [1, 2, 3]);",
                            "sphere(d = echo(1) 2);",
                            "cylinder(h = 1, d1 = echo(1) 2, r2 = 1);",
                            "linear_extrude(1) square(echo(1) 2);",
                            "linear_extrude(1) circle(echo(1) 2);",
                            "linear_extrude(1) polygon(echo(1) [[0, 0], [1, 0], [0, 1]]);",
                            "translate(echo(1) [1, 2, 3]) cube(1);",
                            "rotate(echo(1) 30) cube(1);",
                            "rotate(a = 30, v = echo(1) [1, 0, 0]) cube(1);",
                            "scale(echo(1) 2) cube(1);",
                            "mirror(echo(1) [1, 0, 0]) cube(1);",
                            "color(echo(1) \"red\") cube(1);",
                            "resize(echo(1) [1, 2, 3]) cube(1);",
                            "linear_extrude(height = echo(1) 2) square(1);",
                            "rotate_extrude(angle = echo(1) 90) translate([2, 0]) square(1);",
                            "linear_extrude(1) offset(r = echo(1) 1) square(1);",
                            "linear_extrude(1) projection(cut = echo(1) true) cube(1);",
                            "linear_extrude(1) text(echo(1) \"a\");",
                            "if (echo(1) true) cube(1);",
                            "for (i = echo(1) [1, 2]) cube(i);",
                            "module m(p) { cube(p); cube(p); } m(echo(1) 1);",
                            "module m(p = echo(1) 1) { cube(p); cube(p); } m();"}) {
        INFO(src);
        auto s = evaluate(src);
        CHECK(s.echoMessages.size() == 1);
        CHECK(s.evalDiags.empty());
        CHECK(s.roots.size() == 1);
    }
}

TEST_CASE("CsgEval:statement assert accepts named arguments in any order", "[csg][issue109]") {
    // Arguments used to be read by position, so this tested the message.
    auto s = evaluate("assert(message = \"m\", condition = false); cube(1);");
    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].message == "assert failed: \"m\"");
    REQUIRE(s.roots.empty());

    auto ok = evaluate("assert(message = undef, condition = true); cube(1);");
    REQUIRE(ok.evalDiags.empty());
    REQUIRE(ok.roots.size() == 1);
}

TEST_CASE("CsgEval:assert expression failing in a used library names the library file",
          "[csg][issue109]") {
    auto s = evaluateFile(fixture("eval_diag/assert_expr_main.scad"));
    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].message == "assert failed: \"size must be positive\"");
    REQUIRE(std::filesystem::path(s.evalDiags[0].filePath) ==
            fixture("eval_diag/assert_expr_lib.scad"));
    REQUIRE(s.evalDiags[0].loc.line == 1);
    REQUIRE(s.roots.size() == 1); // cube(checked(2)) succeeded before the abort
}

// ---------------------------------------------------------------------------
// Children of statement-form echo()/assert() (issue #113) — expected results
// checked against OpenSCAD 2021.01.
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:echo and assert statements render their children", "[csg][issue113]") {
    auto s = evaluate("echo(\"x\") cube(1); assert(true) translate([5, 0, 0]) sphere(1);");
    REQUIRE(s.evalDiags.empty());
    REQUIRE(s.echoMessages == std::vector<std::string>{"ECHO: \"x\""});
    REQUIRE(s.roots.size() == 2);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Cube);
    REQUIRE(asLeaf(s.roots[1]).kind == CsgLeaf::Kind::Sphere);
    REQUIRE(asLeaf(s.roots[1]).transform[3][0] == Approx(5.0f));
}

TEST_CASE("CsgEval:nested echo/assert statements all run, outermost first", "[csg][issue113]") {
    auto s = evaluate("echo(\"a\") assert(true) echo(\"b\") cube(1);");
    REQUIRE(s.echoMessages == std::vector<std::string>{"ECHO: \"a\"", "ECHO: \"b\""});
    REQUIRE(s.roots.size() == 1);
}

TEST_CASE("CsgEval:echo with a block unions it in its own scope", "[csg][issue113]") {
    auto s = evaluate("x = 1; echo(\"a\") { x = 2; cube(x); sphere(x); } echo(x);");
    REQUIRE(s.roots.size() == 1);
    const auto& u = asBool(s.roots[0]);
    REQUIRE(u.op == CsgBoolean::Op::Union);
    REQUIRE(u.children.size() == 2);
    REQUIRE(asLeaf(u.children[0]).params.at("x") == Approx(2.0));
    REQUIRE(s.echoMessages.back() == "ECHO: 1");
}

TEST_CASE("CsgEval:a failed assert statement never evaluates its children", "[csg][issue113]") {
    auto s = evaluate("cube(1); assert(false, \"m\") { echo(\"child\"); cube(2); } cube(3);");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(s.echoMessages.empty());
    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].message == "assert failed: \"m\"");
}

TEST_CASE("CsgEval:guard-style assert works in modules, loops and children()",
          "[csg][issue113]") {
    auto s = evaluate("module box(n) { assert(n > 0, \"n\") cube(n); }"
                      "module wrap() { echo($children) children(); }"
                      "box(2); wrap() box(3); for (i = [1:3]) assert(i < 3) cube(i);");
    REQUIRE(s.echoMessages == std::vector<std::string>{"ECHO: 1"});
    REQUIRE(s.evalDiags.size() == 1); // the loop's i == 3 iteration
    REQUIRE(s.roots.size() == 2);
    REQUIRE(asLeaf(s.roots[0]).params.at("x") == Approx(2.0));
    REQUIRE(asLeaf(s.roots[1]).params.at("x") == Approx(3.0));
}

TEST_CASE("CsgEval:intersection counts echo/assert children as operands", "[csg][issue113]") {
    auto s = evaluate("intersection() { echo(\"x\") cube(5); assert(true) sphere(1); cube(3); }");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asBool(s.roots[0]).op == CsgBoolean::Op::Intersection);
    REQUIRE(asBool(s.roots[0]).children.size() == 3);

    // Geometry that turns out empty still empties the intersection.
    REQUIRE(evaluate("intersection() { echo(\"x\") render(); cube(3); }").roots.empty());
}

TEST_CASE("CsgEval:intersection still skips echo/assert with no geometry inside",
          "[csg][issue113]") {
    for (const char* first : {"echo(\"x\");", "assert(true);", "echo(\"x\") {}",
                              "echo(\"x\") echo(\"y\");", "echo(\"x\") { a = 1; }",
                              "echo(\"x\") *cube(9);", "*cube(9);"}) {
        INFO(first);
        auto s = evaluate("intersection() { " + std::string(first) + " cube(3); }");
        REQUIRE(s.roots.size() == 1);
        REQUIRE(asBool(s.roots[0]).children.size() == 1);
    }
}

TEST_CASE("CsgEval:recursion abort inside echo's child traces through the echo",
          "[csg][issue113]") {
    auto s = evaluate("function crash() = crash(); echo(\"x\") cube(crash());");
    REQUIRE(s.echoMessages.size() == 1);
    REQUIRE(s.roots.empty());
    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].message.find("TRACE: called by 'echo'") != std::string::npos);
}

TEST_CASE("CsgEval:runaway module recursion through guards hits the depth limit cleanly",
          "[csg][issue113]") {
    auto s = evaluate("module m(n) { assert(n >= 0) echo(n) assert(true) m(n + 1); } m(0);");
    REQUIRE(s.echoMessages.size() > 100); // how deep exactly depends on the stack
    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].message.find("module recursion limit") != std::string::npos);
    REQUIRE(s.roots.empty());
}

// Volume-checked against OpenSCAD 2021.01: whether an `if`, a children(i) or
// an unknown module creates anything is only known once it's evaluated.
TEST_CASE("CsgEval:intersection skips statements that instantiate nothing",
          "[csg][issue113][issue117]") {
    for (const char* first :
         {"if (false) cube(1);", "assert(true) if (false) cube(1);",
          "echo(\"x\") { if (false) cube(1); }", "echo(\"x\") echo(\"y\") if (false) cube(1);",
          "nosuchmodule();", "echo(\"x\") nosuchmodule();", "children();"}) {
        INFO(first);
        auto s = evaluate("intersection() { " + std::string(first) + " cube(3); }");
        REQUIRE(s.roots.size() == 1);
        REQUIRE(asBool(s.roots[0]).children.size() == 1);
    }
}

TEST_CASE("CsgEval:intersection is emptied by statements that instantiate empty geometry",
          "[csg][issue113][issue117]") {
    for (const char* first :
         {"if (true) {}", "if (false) cube(1); else {}", "if (true) echo(\"x\");",
          "if (true) if (false) cube(1);", "echo(\"x\") if (true) {}", "for (i = [0:-1:1]) cube(1);",
          "echo(\"x\") for (i = [0:-1:1]) cube(1);",
          "let (a = 1) if (false) cube(1);", "echo(\"x\") %cube(9);", "render();"}) {
        INFO(first);
        REQUIRE(evaluate("intersection() { " + std::string(first) + " cube(3); }").roots.empty());
    }
}

TEST_CASE("CsgEval:intersection and children() with nothing to instantiate",
          "[csg][issue113][issue117]") {
    auto rootCount = [](const std::string& arg, const std::string& body) {
        return evaluate("module w() { intersection() { children(" + arg + "); cube(3); } } w()" +
                        body)
            .roots.size();
    };
    // children(i) stands for that one child, so a missing one is skipped...
    CHECK(rootCount("0", ";") == 1);
    CHECK(rootCount("3", " cube(1);") == 1);
    CHECK(rootCount("0", " if (false) cube(1);") == 1);
    CHECK(rootCount("0", " echo(\"x\");") == 1);
    // ...while children() and the list forms are always a group.
    CHECK(rootCount("", ";") == 0);
    CHECK(rootCount("", " if (false) cube(1);") == 0);
    CHECK(rootCount("[0]", ";") == 0);
    CHECK(rootCount("[5, 6]", " cube(1);") == 0);
}

// ---------------------------------------------------------------------------
// center / size arguments of cube(), square() and cylinder() (issue #122) —
// expected results checked against OpenSCAD 2021.01.
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:center is evaluated like any other argument", "[csg][issue122]") {
    for (const char* src :
         {"c = true; cube(2, center=c);", "c = true; cube(2, c);", "c = true; cube([1, 2, 3], c);",
          "cube(2, center=!false);", "c = true; cube(center=c, 2);", "c = true; square(2, center=c);",
          "c = true; square([1, 2], c);", "c = true; cylinder(8, r=5, center=c);",
          "c = true; cylinder(8, 5, 3, c);",
          "module b(center=false) { cube(2, center=center); } b(center=true);"}) {
        INFO(src);
        REQUIRE(asLeaf(evaluate(src).roots[0]).center);
    }
}

TEST_CASE("CsgEval:only true in center's own position centers", "[csg][issue122]") {
    for (const char* src :
         {"cube(2);", "cube(2, center=1);", "cube(2, center=\"a\");", "cube(2, center=undef);",
          "cube(true);", "cube(2, false, true);", "cube(2, true, center=false);", "square(true, 2);",
          "cylinder(8, 5, true);", "cylinder(8, true, 3);", "cylinder(8, 5, 3, false, true);"}) {
        INFO(src);
        REQUIRE_FALSE(asLeaf(evaluate(src).roots[0]).center);
    }
}

TEST_CASE("CsgEval:a non-number still takes up its positional slot", "[csg][issue122]") {
    for (const char* src : {"cylinder(6, [1, 2], 3);", "cylinder(6, true, 3);"}) {
        INFO(src);
        auto leaf = asLeaf(evaluate(src).roots[0]);
        REQUIRE(leaf.params.at("h") == Approx(6.0));
        REQUIRE(leaf.params.count("r1") == 0);
        REQUIRE(leaf.params.at("r2") == Approx(3.0));
    }
}

TEST_CASE("CsgEval:size takes a number or a vector of the right length", "[csg][issue122]") {
    auto cube = [](const std::string& size) {
        auto p = asLeaf(evaluate("v = [1, 2, 3]; cube(" + size + ");").roots[0]).params;
        return std::vector<double>{p.at("x"), p.at("y"), p.at("z")};
    };
    using V = std::vector<double>;
    CHECK(cube("2") == V{2, 2, 2});
    CHECK(cube("v") == V{1, 2, 3});
    CHECK(cube("[for (i = v) i * 2]") == V{2, 4, 6});
    CHECK(cube("v[1]") == V{2, 2, 2});
    CHECK(cube("[5, 6]") == V{1, 1, 1});
    // As in OpenSCAD, the numbers before one that can't be used still count.
    CHECK(cube("[5, undef, 6]") == V{5, 1, 1});
    CHECK(cube("[1, 2, \"a\"]") == V{1, 2, 1});
    CHECK(cube("undef") == V{1, 1, 1});

    auto square = asLeaf(evaluate("v = [4, 5]; square(v);").roots[0]).params;
    CHECK(square.at("sx") == Approx(4.0));
    CHECK(square.at("sy") == Approx(5.0));
}

TEST_CASE("CsgEval:an undef radius falls back to the default", "[csg][issue122]") {
    CHECK(asLeaf(evaluate("sphere(undef);").roots[0]).params.count("r") == 0);
    CHECK(asLeaf(evaluate("circle(r=2, d=undef);").roots[0]).params.at("r") == Approx(2.0));
}

TEST_CASE("CsgEval:a scaled vector works as a transform and a size", "[csg][issue124]") {
    auto s = evaluate("v = [1,2,3]; translate(v * 2) cube(v / 2);");
    REQUIRE(s.roots.size() == 1);
    const auto& leaf = asLeaf(s.roots[0]);
    REQUIRE(leaf.transform[3][0] == Approx(2.0));
    REQUIRE(leaf.transform[3][1] == Approx(4.0));
    REQUIRE(leaf.transform[3][2] == Approx(6.0));
    REQUIRE(leaf.params.at("x") == Approx(0.5));
    REQUIRE(leaf.params.at("y") == Approx(1.0));
    REQUIRE(leaf.params.at("z") == Approx(1.5));
}

// Runs a script and returns its echo() output, requiring no errors.
static std::vector<std::string> echoesOf(std::string_view src) {
    INFO(src);
    auto s = evaluate(src);
    for (const auto& d : s.evalDiags)
        REQUIRE(d.level != chisel::lang::DiagLevel::Error);
    return s.echoMessages;
}

TEST_CASE("CsgEval:for over an empty list runs zero times", "[csg][issue118]") {
    REQUIRE(evaluate("for (i = []) cube(1); cube(2);").roots.size() == 1);
    REQUIRE(evaluate("intersection_for (i = []) cube(1); cube(2);").roots.size() == 1);
    REQUIRE(echoesOf("for (i = [], j = [1]) echo(i, j);").empty());
    REQUIRE(echoesOf("for (i = [1], j = []) echo(i, j);").empty());
}

TEST_CASE("CsgEval:for accepts any expression that starts with a bracket", "[csg][issue118]") {
    using Echoes = std::vector<std::string>;
    // Each of these was a parse error: the header had its own list parser.
    REQUIRE(echoesOf("for (i = [for (j = [1,2]) j * 2]) echo(i);") == Echoes{"ECHO: 2", "ECHO: 4"});
    REQUIRE(echoesOf("for (i = [each [1,2], 3]) echo(i);") ==
            Echoes{"ECHO: 1", "ECHO: 2", "ECHO: 3"});
    REQUIRE(echoesOf("for (i = [[1,2],[3]][0]) echo(i);") == Echoes{"ECHO: 1", "ECHO: 2"});
    REQUIRE(echoesOf("for (i = [1,2] * 2) echo(i);") == Echoes{"ECHO: 2", "ECHO: 4"});
    // Elements that are vectors or ranges themselves are not flattened.
    REQUIRE(echoesOf("for (i = [[1,2],[3,4]]) echo(i);") ==
            Echoes{"ECHO: [1, 2]", "ECHO: [3, 4]"});
    REQUIRE(echoesOf("for (i = [[1:2]]) echo(i);") == Echoes{"ECHO: [1 : 1 : 2]"});
}

TEST_CASE("CsgEval:for over a string visits characters, and over undef nothing",
          "[csg][issue118]") {
    using Echoes = std::vector<std::string>;
    REQUIRE(echoesOf("for (c = \"\xC3\xA9z\") echo(c);") ==
            Echoes{"ECHO: \"\xC3\xA9\"", "ECHO: \"z\""});
    REQUIRE(echoesOf("for (c = undef) echo(c);").empty());
    REQUIRE(echoesOf("for (c = 5) echo(c);") == Echoes{"ECHO: 5"});
    REQUIRE(echoesOf("echo([for (c = \"ab\") c], [each \"ab\"], [each undef]);") ==
            Echoes{"ECHO: [\"a\", \"b\"], [\"a\", \"b\"], []"});
}

TEST_CASE("CsgEval:a range without a step swaps reversed bounds and warns", "[csg][issue119]") {
    using Echoes = std::vector<std::string>;
    REQUIRE(echoesOf("for (i = [2:0]) echo(i);") == Echoes{"ECHO: 0", "ECHO: 1", "ECHO: 2"});
    REQUIRE(echoesOf("r = [3:0]; echo(r, r.begin, r.end, r[0]);") ==
            Echoes{"ECHO: [0 : 1 : 3], 0, 3, 0"});
    REQUIRE(echoesOf("echo([for (i = [1:0]) i], [1.5:1], [3:0] == [0:3]);") ==
            Echoes{"ECHO: [0, 1], [1 : 1 : 1.5], true"});
    auto s = evaluate("module m() children([1:0]); m() { cube(1); cube(2); }");
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asBool(s.roots[0]).children.size() == 2);

    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].level == chisel::lang::DiagLevel::Warning);
    REQUIRE(s.evalDiags[0].message.find("begin value greater") != std::string::npos);
    REQUIRE(s.evalDiags[0].loc.col == 20); // the range itself
}

TEST_CASE("CsgEval:a reversed range warns once per place in the source", "[csg][issue119]") {
    REQUIRE(evaluate("for (i = [0:9]) for (j = [1:0]) cube(1);").evalDiags.size() == 1);
    REQUIRE(evaluate("a = [1:0]; b = [1:0];").evalDiags.size() == 2);
}

TEST_CASE("CsgEval:ranges that are not swapped", "[csg][issue119]") {
    using Echoes = std::vector<std::string>;
    const char* unswapped[] = {
        "for (i = [3:1:0]) echo(i);",     "for (i = [0:-1:3]) echo(i);",
        "for (i = [5:\"a\"]) echo(i);",   "for (i = [undef:3]) echo(i);",
        "for (i = [1:undef:3]) echo(i);", "for (i = [0:0/0]) echo(i);",
        "for (i = [0:0/0:3]) echo(i);",
    };
    for (const char* src : unswapped) {
        REQUIRE(echoesOf(src).empty());
        REQUIRE(evaluate(src).evalDiags.empty());
    }
    // Endless ones give a warning about it, and no others.
    for (const char* src : {"for (i = [5:1/0]) echo(i);", "for (i = [0:0:3]) echo(i);"}) {
        REQUIRE(echoesOf(src).empty());
        REQUIRE(evaluate(src).evalDiags.size() == 1);
    }
    REQUIRE(echoesOf("for (i = [2:-1:0]) echo(i);") == Echoes{"ECHO: 2", "ECHO: 1", "ECHO: 0"});
    REQUIRE(echoesOf("for (i = [3:3]) echo(i);") == Echoes{"ECHO: 3"});
    REQUIRE(echoesOf("echo([0:\"a\"], [0:1/0]);") == Echoes{"ECHO: undef, [0 : 1 : inf]"});
    REQUIRE(echoesOf("for (i = [0:1/0:3]) echo(i);") == Echoes{"ECHO: 0"});
}

TEST_CASE("CsgEval:builtin flags are only set by true itself", "[csg][issue127]") {
    auto centered = [](const std::string& v) {
        auto s = evaluate("t = true; linear_extrude(height=2, center=" + v + ") square(2);");
        return asExtrusion(s.roots.at(0)).params.at("center") != 0.0;
    };
    auto chamfered = [](const std::string& v) {
        auto s = evaluate("t = true; offset(delta=1, chamfer=" + v + ") square(4);");
        return asOffset(s.roots.at(0)).params.at("chamfer") != 0.0;
    };
    auto cut = [](const std::string& v) {
        auto s = evaluate("t = true; projection(cut=" + v + ") cube(1);");
        return asProjection(s.roots.at(0)).cut;
    };
    for (const char* v : {"true", "t", "1 < 2"}) {
        INFO(v);
        CHECK(centered(v));
        CHECK(chamfered(v));
        CHECK(cut(v));
    }
    for (const char* v : {"false", "1", "\"a\"", "[1]", "undef"}) {
        INFO(v);
        CHECK_FALSE(centered(v));
        CHECK_FALSE(chamfered(v));
        CHECK_FALSE(cut(v));
    }
}
TEST_CASE("CsgEval:surface() flags are only set by true itself", "[csg][issue127]") {
    // Grid index 0 is a corner (moved by center); index 4 is the peak (z=5,
    // which invert turns into 0).
    auto positions = [](const std::string& flags) {
        auto s = evaluate("surface(\"" + fixture("surface/simple.dat").string() + "\"" + flags +
                          ");");
        return asLeaf(s.roots.at(0)).meshPositions;
    };
    const auto plain  = positions("");
    const auto truthy = positions(", center=1, invert=\"a\"");
    const auto both   = positions(", center=true, invert=true");
    REQUIRE(truthy[0].x == Approx(plain[0].x));
    REQUIRE(truthy[4].z == Approx(5.0));
    REQUIRE(both[0].x != Approx(plain[0].x));
    REQUIRE(both[4].z == Approx(0.0));
}

TEST_CASE("CsgEval:resize() auto takes only true as a scalar, but anything truthy in a vector",
          "[csg][issue127]") {
    auto autoY = [](const std::string& v) {
        auto s = evaluate("resize([10,0,0], auto=" + v + ") cube(1);");
        return asResize(s.roots.at(0)).autoY;
    };
    CHECK(autoY("true"));
    CHECK_FALSE(autoY("1"));
    CHECK_FALSE(autoY("\"a\""));
    CHECK(autoY("[0,1,0]"));
    CHECK(autoY("[0,\"a\"]"));
    CHECK_FALSE(autoY("[1,0,1]"));
}

// ---------------------------------------------------------------------------
// Block assignments run before the block's other statements (issue #121).
// Every expected value below was checked against OpenSCAD 2021.01.
// ---------------------------------------------------------------------------
using Echoes = std::vector<std::string>;

// Every echo() line, without its "ECHO: " prefix.
static Echoes echoes(const CsgScene& s) {
    Echoes out;
    for (const auto& line : s.echoMessages) {
        REQUIRE(line.starts_with("ECHO: "));
        out.push_back(line.substr(6));
    }
    return out;
}

TEST_CASE("CsgEval:a later assignment in a block reaches geometry above it", "[csg][issue121]") {
    auto cubeSize = [](std::string_view src) {
        auto s = evaluate(src);
        REQUIRE(s.roots.size() == 1);
        return asLeaf(s.roots[0]).params.at("x");
    };
    CHECK(cubeSize("module m() { cube(s); s = 5; } m();") == Approx(5.0));
    CHECK(cubeSize("s = 2; translate([0,0,0]) { cube(s); s = 5; }") == Approx(5.0));
    CHECK(cubeSize("module m() { s = 2; cube(s); s = 5; } m();") == Approx(5.0));
    CHECK(cubeSize("module m() { if (true) { cube(s); } s = 5; } m();") == Approx(5.0));
    CHECK(cubeSize("module m() { s = 2; b = s; s = 5; cube(b); } m();") == Approx(5.0));
}

TEST_CASE("CsgEval:a repeated name keeps its first position and takes its last value",
          "[csg][issue121]") {
    // `a = c` still can't see a c that is first assigned later.
    auto s = evaluate("module m() { s=2; b=s; s=5; a=c; c=5; echo(a,b,c,s); } m();");
    REQUIRE(echoes(s) == Echoes{"undef, 5, 5, 5"});
}

TEST_CASE("CsgEval:assignments run first in every kind of block", "[csg][issue121]") {
    const std::string body = "{ echo(s); s = 5; }";
    for (const char* head : {"union()",
                             "difference()",
                             "intersection()",
                             "hull()",
                             "minkowski()",
                             "translate([1,0,0])",
                             "rotate(5)",
                             "multmatrix([[1,0,0,0]])",
                             "render()",
                             "color(\"red\")",
                             "resize([1,1,1])",
                             "linear_extrude(1)",
                             "rotate_extrude()",
                             "offset(1)",
                             "projection()",
                             "let(a = 1)",
                             "assign(a = 1)",
                             "for (i = [0:0])",
                             "intersection_for(i = [0:0])",
                             "if (true)",
                             "if (false) {} else",
                             "assert(true)"}) {
        INFO(head);
        auto s = evaluate("s = 1; " + std::string(head) + body + " echo(s);");
        CHECK(echoes(s) == Echoes{"5", "1"}); // and doesn't leak out
    }
}

TEST_CASE("CsgEval:a block's assignments see the enclosing value and bindings", "[csg][issue121]") {
    CHECK(echoes(evaluate("s = 2; union() { echo(s); s = s + 1; }")) == Echoes{"3"});
    CHECK(echoes(evaluate("let(a = 1) { echo(a, b); b = a + 1; a = 10; }")) == Echoes{"10, 2"});
    CHECK(echoes(evaluate("module m(s = 2) { b = s; echo(b, s); s = 5; } m(); m(3);")) ==
          Echoes{"2, 5", "3, 5"});
}

TEST_CASE("CsgEval:a for body's assignments run on every iteration", "[csg][issue121]") {
    CHECK(echoes(evaluate("for (i = [0:1]) { echo(i, s); s = i * 2; }")) == Echoes{"0, 0", "1, 2"});
    // Overwriting the loop variable doesn't affect the iteration itself.
    CHECK(echoes(evaluate("for (i = [0:1]) { echo(i); i = 9; }")) == Echoes{"9", "9"});
}

TEST_CASE("CsgEval:a module body's assignments can use local functions and recurse",
          "[csg][issue121]") {
    CHECK(echoes(evaluate("module m() { echo(a); a = f(2); function f(x) = x + 1; } m();")) ==
          Echoes{"3"});
    CHECK(echoes(evaluate("module m() { echo(f(3)); f = function(n) n <= 0 ? 0 : n + f(n - 1); }"
                          "m();")) == Echoes{"6"});
}

TEST_CASE("CsgEval:special variables assigned late in a body reach calls above",
          "[csg][issue121]") {
    auto s = evaluate("module n() { echo($fn, $k); } module m() { n(); $fn = 9; $k = 3; } m();");
    REQUIRE(echoes(s) == Echoes{"9, 3"});
    // ...and the previous values are back once the body is done.
    CHECK(echoes(evaluate("$fn = 4; module m() { $fn = 9; } m(); echo($fn);")) == Echoes{"4"});
}

TEST_CASE("CsgEval:a failed assert in a block assignment stops the block's other statements",
          "[csg][issue121]") {
    auto s = evaluate("module m() { echo(\"first\"); cube(1); s = assert(false, \"no\") 5; }"
                      "m(); cube(2);");
    REQUIRE(echoes(s).empty());
    REQUIRE(s.roots.empty());
    REQUIRE(s.evalDiags.size() == 1);
    REQUIRE(s.evalDiags[0].message == "assert failed: \"no\"");

    // Same in a block passed to a module: the module's body never starts.
    auto c = evaluate("module m() { echo(\"body\"); } m() { s = assert(false, \"no\") 5; }");
    REQUIRE(echoes(c).empty());
    REQUIRE(c.evalDiags.size() == 1);
}

TEST_CASE("CsgEval:a recursion abort in a block assignment names the enclosing module",
          "[csg][issue121]") {
    for (const char* src : {"function f(n) = 1 + f(n); module m() { s = f(1); } m();",
                            "function f(n) = 1 + f(n); module m() {} m() { s = f(1); }"}) {
        INFO(src);
        auto s = evaluate(src);
        REQUIRE(s.evalDiags.size() == 1);
        CHECK(s.evalDiags[0].message.find("TRACE: called by 'm'") != std::string::npos);
    }
}

TEST_CASE("CsgEval:assignments in a child block run once per module call, before its body",
          "[csg][issue121]") {
    CHECK(echoes(evaluate("module m() { echo(\"body\"); children(); children(); }"
                          "m() { echo(s); s = echo(\"assign\") 5; }")) ==
          Echoes{"\"assign\"", "\"body\"", "5", "5"});
    // Even if the module never uses its children.
    CHECK(echoes(evaluate("module m() { echo(\"body\"); } m() { s = echo(\"assign\") 5; }")) ==
          Echoes{"\"assign\"", "\"body\""});
}

TEST_CASE("CsgEval:a child block's assignments stay out of the module and the caller",
          "[csg][issue121]") {
    CHECK(echoes(evaluate("s = 1; module m() { children(); echo(s); }"
                          "m() { echo(s); s = 5; } echo(s);")) == Echoes{"5", "1", "1"});
    CHECK(echoes(evaluate("module inner() { children(); }"
                          "module outer() { z = 3; inner() { echo(z, y); y = z; children(); } }"
                          "outer() { echo(v); v = 8; }")) == Echoes{"3, 3", "8"});
}

TEST_CASE("CsgEval:assignments don't count as children", "[csg][issue121]") {
    auto s = evaluate("module m() { echo($children); children(0); }"
                      "m() { s = 5; cube(s); t = 6; sphere(t); }");
    REQUIRE(echoes(s) == Echoes{"2"});
    REQUIRE(s.roots.size() == 1);
    REQUIRE(asLeaf(s.roots[0]).kind == CsgLeaf::Kind::Cube);
    REQUIRE(asLeaf(s.roots[0]).params.at("x") == Approx(5.0));

    CHECK(echoes(evaluate("module m() { children([0:1]); children([1]); children(2); }"
                          "m() { a = 1; echo(\"p\"); echo(\"q\", a); }")) ==
          Echoes{"\"p\"", "\"q\", 1", "\"q\", 1"});
    CHECK(echoes(evaluate("module m() { echo($children); } m() { a = 1; }")) == Echoes{"0"});
}

// ---------------------------------------------------------------------------
// $-variables: tessellation (issue #131) and children (issue #133).
// Every expected value below was checked against OpenSCAD 2021.01.
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:$fn, $fs and $fa in effect for a shape reach its params", "[csg][issue131]") {
    auto param = [](std::string_view src, const char* name) {
        auto s = evaluate(src);
        REQUIRE(s.roots.size() == 1);
        return asLeaf(s.roots[0]).params.at(name);
    };
    for (const char* src :
         {"module m() { $fn = 6; cylinder(r=10, h=1); } m();",
          "module m() { cylinder(r=10, h=1); $fn = 6; } m();",
          "module n() cylinder(r=10, h=1); module m() { $fn = 6; n(); } m();",
          "module m() { sphere(10); } m($fn = 6);", "$fn = 6; circle(10);",
          "translate([1,0,0]) { $fn = 6; circle(10); }", "let($fn = 6) sphere(10);",
          "translate([0,0,0], $fn = 6) sphere(10);", "rotate(0, $fn = 6) sphere(10);",
          "color(\"red\", $fn = 6) sphere(10);", "render($fn = 6) sphere(10);",
          "for (i = [0:0], $fn = 6) sphere(10);", "for ($fn = [6]) sphere(10);",
          "module m() { $fn = 6; children(); } m() sphere(10);",
          // The shape's own argument, then the innermost setting, wins.
          "$fn = 8; module m() { $fn = 7; sphere(10, $fn = 6); } m();",
          "rotate(0, $fn = 6) { $fn = 7; sphere(10); }"}) {
        INFO(src);
        CHECK(param(src, "$fn") == Approx(6.0));
    }
    CHECK(param("module m() { sphere(10); } m($fa = 60, $fs = 3);", "$fa") == Approx(60.0));
    CHECK(param("module m() { sphere(10); } m($fa = 60, $fs = 3);", "$fs") == Approx(3.0));
    // An explicit 0 (or a non-number) turns an outer $fn off.
    CHECK(param("$fn = 8; sphere(10, $fn = 0);", "$fn") == Approx(0.0));
    CHECK(param("$fn = 8; sphere(10, $fn = undef);", "$fn") == Approx(0.0));
}

TEST_CASE("CsgEval:a call's $-arguments are in effect for its children", "[csg][issue131]") {
    for (const char* head :
         {"hull($k = 1)", "minkowski($k = 1)", "translate([0,0,0], $k = 1)", "translate($k = 1)",
          "scale(1, $k = 1)", "mirror([1,0,0], $k = 1)", "multmatrix($k = 1)",
          "rotate($k = 1, a = 5)", "projection($k = 1)", "offset(r = 1, $k = 1)",
          "rotate_extrude($k = 1)", "linear_extrude(1, $k = 1)", "color(\"red\", $k = 1)",
          "render($k = 1)", "resize([1,1,1], $k = 1)", "for (i = [0:0], $k = 1)",
          "intersection_for(i = [0:0], $k = 1)"}) {
        INFO(head);
        CHECK(echoes(evaluate(std::string(head) + " echo($k); echo($k);")) == Echoes{"1", "undef"});
    }
    // OpenSCAD doesn't pass them on for these.
    for (const char* head :
         {"union($k = 1)", "difference($k = 1)", "intersection($k = 1)", "assert(true, $k = 1)"}) {
        INFO(head);
        CHECK(echoes(evaluate(std::string(head) + " echo($k);")) == Echoes{"undef"});
    }
    // They win over the block's own assignments.
    CHECK(echoes(evaluate("rotate(0, $k = 1) { a = $k; $k = 2; echo(a, $k); }")) == Echoes{"1, 1"});
}

TEST_CASE("CsgEval:a $-argument is evaluated once", "[csg][issue131]") {
    for (const char* src : {"sphere(1, $fn = echo(\"x\") 5);", "cube(1, $fn = echo(\"x\") 5);",
                            "linear_extrude(1, $fn = echo(\"x\") 5) square(1);",
                            "offset(r = 1, $fn = echo(\"x\") 5) square(1);"}) {
        INFO(src);
        CHECK(echoes(evaluate(src)) == Echoes{"\"x\""});
    }
}

TEST_CASE("CsgEval:transforms take their argument by name", "[csg][issue131]") {
    for (const char* src : {"translate(v = [1,2,3]) cube(1);", "translate([1,2,3]) cube(1);",
                            "translate(v = [9,9,9], [1,2,3]) cube(1);",
                            "multmatrix(m = [[1,0,0,1],[0,1,0,2],[0,0,1,3]]) cube(1);"}) {
        INFO(src);
        auto s = evaluate(src);
        REQUIRE(s.roots.size() == 1);
        CHECK(asLeaf(s.roots[0]).transform[3] == glm::dvec4(1, 2, 3, 1));
    }
}

TEST_CASE("CsgEval:children see the $-variables their module set", "[csg][issue133]") {
    auto run = [](std::string_view src) {
        return echoes(evaluate(src));
    };
    CHECK(run("module m() { $k = 7; children(); } m() echo($k);") == Echoes{"7"});
    CHECK(run("module m() children(); m($k = 5) echo($k);") == Echoes{"5"});
    CHECK(run("module m(n) for ($i = [1:n]) children(); m(2) echo($i);") == Echoes{"1", "2"});
    // Through nested calls, the innermost wins.
    CHECK(run("module i() { $k = 5; children(); } module o() { $k = 7; i() children(); }"
              "o() echo($k);") == Echoes{"5"});
    // They win over the child block's own assignments, which ran earlier.
    CHECK(run("module m() { $k = 7; children(); } m() { $k = 2; echo($k); }") == Echoes{"7"});
    CHECK(run("module m() { $k = 7; children(); } m() { s = $k; echo(s, $k); }") ==
          Echoes{"undef, 7"});
    // Unless the module leaves them alone.
    CHECK(run("$k = 0; module m() children(); m() { $k = 2; echo($k); }") == Echoes{"2"});
    // Ordinary variables, $children, and whatever follows stay the caller's.
    CHECK(run("module m() { k = 7; $k = 7; children(); } m() echo(k); echo($k);") ==
          Echoes{"undef", "undef"});
    CHECK(run("module o() { m() echo($children); } module m() children();"
              "o() { cube(1); cube(2); cube(3); }") == Echoes{"3"});
}

// ---------------------------------------------------------------------------
// Bare { ... } blocks (issue #132)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:a bare block belongs to the enclosing one", "[csg][issue132]") {
    auto run = [](std::string_view src) {
        return echoes(evaluate(src));
    };
    CHECK(run("{ s = 5; } echo(s);") == Echoes{"5"});
    CHECK(run("{ s = 5; } echo(s); { s = 6; }") == Echoes{"6"});
    CHECK(run("module m() { s = 1; { s = 5; } echo(s); } m();") == Echoes{"5"});
    CHECK(run("module m() { { { t = 2; } } echo(t); } m();") == Echoes{"2"});
    CHECK(run("{ module q() { echo(3); } function f(x) = x; } q(); echo(f(4));") ==
          Echoes{"3", "4"});
    CHECK(run("module m() echo($children); m() { { cube(1); cube(2); } cube(3); }") == Echoes{"3"});

    auto s = evaluate("{ cube(1); {} { cube(2); } }; cube(3);");
    REQUIRE(s.roots.size() == 3);
    auto d = evaluate("difference() { { cube(5); cube(6); } cube(1); }");
    REQUIRE(d.roots.size() == 1);
    REQUIRE(asBool(d.roots[0]).children.size() == 3);
}

TEST_CASE("CsgEval:text() uses the $fn, $fa and $fs in effect", "[csg][issue131][issue140]") {
    // Segments per curve. "O" has 32 curves, and 6 points besides.
    auto segments = [](const std::string& src) {
        INFO(src);
        auto s = evaluate(src);
        REQUIRE(s.roots.size() == 1);
        return (asLeaf(s.roots[0]).polyPoints.size() - 6) / 32;
    };
    // The same as in OpenSCAD 2021.01.
    CHECK(segments("text(\"O\");") == 4);
    CHECK(segments("text(\"O\", $fa = 60, $fs = 5);") == 2);
    CHECK(segments("text(\"O\", $fa = 1, $fs = 0.1);") == 46);
    CHECK(segments("text(\"O\", size = 1);") == 2);
    CHECK(segments("text(\"O\", size = 100);") == 4);
    CHECK(segments("text(\"O\", $fn = 8);") == 2);
    CHECK(segments("text(\"O\", $fn = 40);") == 6);
    CHECK(segments("text(\"O\", $fn = 100);") == 13);
    CHECK(segments("text(\"O\", $fn = 1/0);") == 2);

    CHECK(segments("$fn = 40; text(\"O\");") == 6);
    CHECK(segments("module m() { $fn = 40; text(\"O\"); } m();") == 6);
    CHECK(segments("$fn = 40; text(\"O\", $fn = 0);") == 4);
    CHECK(segments("$fa = 60; $fs = 5; text(\"O\");") == 2);
}

// ---------------------------------------------------------------------------
// Lexical scopes (issues #134, #136).
// Every expected value below was checked against OpenSCAD 2021.01.
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:local definitions see the module they're in", "[csg][issue134]") {
    auto run = [](std::string_view src) {
        return echoes(evaluate(src));
    };
    CHECK(run("module m() { s = 5; function f(x) = x + s; echo(f(1)); } m();") == Echoes{"6"});
    CHECK(run("module m(s) { module n() echo(s); n(); } m(5);") == Echoes{"5"});
    CHECK(run("module m(s) { module n() { module p() echo(s, t); t = 3; p(); } n(); } m(5);") ==
          Echoes{"5, 3"});
    CHECK(run("module m(s) { function f(x) = x <= 0 ? s : g(x - 1); function g(x) = f(x);"
              "echo(f(5)); } m(8);") == Echoes{"8"});
    CHECK(run("g = 1; module m() { g = 2; h(); module h() echo(g); } m();") == Echoes{"2"});
    CHECK(run("module m(a) { module n(b = a) echo(b); n(); } m(1);") == Echoes{"1"});

    // Each call of a recursive module has its own.
    CHECK(run("module m(k) { module n() echo(k); if (k > 0) m(k - 1); n(); } m(2);") ==
          Echoes{"0", "1", "2"});
    CHECK(run("module m(p) { module n() echo(p); children(); n(); } m(1) m(2);") ==
          Echoes{"2", "1"});
}

TEST_CASE("CsgEval:local definitions don't see where they're called", "[csg][issue134]") {
    auto run = [](std::string_view src) {
        return echoes(evaluate(src));
    };
    CHECK(run("module m() { x = 1; module n() echo(x); union() { x = 2; n(); } } m();") ==
          Echoes{"1"});
    CHECK(run("module m() { x = 1; function f() = x; union() { x = 2; echo(f()); } } m();") ==
          Echoes{"1"});
    CHECK(run("module n(v) echo(v); module m() { v = 4; n(); } m();") == Echoes{"undef"});
    // Their own variables stay their own.
    CHECK(run("module m(a) { module n() { a = 9; echo(a); } n(); echo(a); } m(1);") ==
          Echoes{"9", "1"});
}

TEST_CASE("CsgEval:a local definition is only visible inside its module", "[csg][issue134]") {
    auto run = [](std::string_view src) {
        return echoes(evaluate(src));
    };
    const std::string global = "module n() echo(\"global\"); function f() = \"global\";";
    const std::string local = "module n() echo(\"local\"); function f() = \"local\";";
    CHECK(run(global + "module m() {" + local + "n(); echo(f()); } m(); n();") ==
          Echoes{"\"local\"", "\"local\"", "\"global\""});
    CHECK(run(global + "module o() { n(); echo(f()); } module m() {" + local + "o(); } m();") ==
          Echoes{"\"global\"", "\"global\""});
    CHECK(run(global + "module m() {" + local + "children(); } m() { n(); echo(f()); }") ==
          Echoes{"\"global\"", "\"global\""});
    CHECK(run(global + "function g() = f(); module m() {" + local + "echo(g()); } m();") ==
          Echoes{"\"global\""});
}

TEST_CASE("CsgEval:a function literal sees its scope's final variables", "[csg][issue136]") {
    auto run = [](std::string_view src) {
        return echoes(evaluate(src));
    };
    CHECK(run("f = function(v) v + k; k = 2; echo(f(1));") == Echoes{"3"});
    CHECK(run("f = function(v) v + k; k = 2; k = 3; echo(f(1));") == Echoes{"4"});
    CHECK(run("module m() { f = function(v) v + k; k = 2; echo(f(1)); } m();") == Echoes{"3"});
    CHECK(run("even = function(n) n == 0 ? true : odd(n - 1);"
              "odd = function(n) n == 0 ? false : even(n - 1); echo(even(10));") == Echoes{"true"});
    CHECK(run("g = let(a = b) function(v) [v, a, b]; b = 5; echo(g(1));") ==
          Echoes{"[1, undef, 5]"});
    // Its own scope's, not the caller's.
    CHECK(run("f = function(v) v + k; union() { k = 2; echo(f(1)); }") == Echoes{"undef"});
    CHECK(run("module m(s) { f = function(x) x + s + t; t = 100; n(f); }"
              "module n(f) { s = 0; echo(f(1)); } m(8);") == Echoes{"109"});
    // Calls of the module or function it's in don't share variables.
    CHECK(run("function add(n) = function(v) v + n; a = add(1); b = add(10);"
              "echo(a(1), b(1), a(1));") == Echoes{"2, 11, 2"});
    CHECK(run("module m(k) { f = function(v) v + k + j; j = k * 10; echo(f(1));"
              "if (k > 0) m(k - 1); echo(f(1)); } m(1);") == Echoes{"12", "1", "1", "12"});
}

TEST_CASE("CsgEval:$-variables in functions are the caller's", "[csg][issue136]") {
    auto run = [](std::string_view src) {
        return echoes(evaluate(src));
    };
    CHECK(run("f = function() $k; module m() { $k = 4; echo(f()); } $k = 1; m(); echo(f());") ==
          Echoes{"4", "1"});
    CHECK(run("$k = 1; f = let($k = 2) function() $k; echo(f(), f($k = 3), let($k = 4) f());") ==
          Echoes{"1, 3, 4"});
    CHECK(run("function g() = $k; f = function() g(); echo(f($k = 4), $k);") == Echoes{"4, undef"});
}

TEST_CASE("CsgEval:function literals in a list comprehension keep their variable",
          "[csg][issue136]") {
    // Unlike OpenSCAD 2021.01, where they'd all see the last value.
    CHECK(echoes(evaluate("h = [for (i = [1:3]) function(v) [i, v, z]]; z = 9;"
                          "echo(h[0](1), h[2](1));")) == Echoes{"[1, 1, 9], [3, 1, 9]"});
    CHECK(echoes(evaluate("h = [for (i = [0:2]) let(f = function() i) f];"
                          "echo(h[0](), h[2]());")) == Echoes{"0, 2"});
}

TEST_CASE("CsgEval:children see a $-variable the module set to the value it had",
          "[csg][issue133]") {
    auto run = [](std::string_view src) {
        return echoes(evaluate(src));
    };
    CHECK(run("$k = 0; module m() { $k = 0; children(); } m() { $k = 2; echo($k); }") ==
          Echoes{"0"});
    CHECK(run("$k = 0; module m() children(); m($k = 0) { $k = 2; echo($k); } echo($k);") ==
          Echoes{"0", "0"});
    // The innermost of nested modules decides, with children() passed on.
    CHECK(run("module a() { $k = 1; b() { $k = 2; echo($k); children(); } }"
              "module b() { $k = 3; children(0); children(1); } a() echo($k);") ==
          Echoes{"3", "3"});
    CHECK(run("module a() { $k = 1; b() { $k = 2; echo($k); children(); } }"
              "module b() { children(0); children(1); } a() echo($k);") == Echoes{"2", "2"});
    CHECK(run("module a() { b() { $k = 2; children(); } } module b() children();"
              "a() { $k = 9; echo($k); }") == Echoes{"2"});
}

TEST_CASE("CsgEval:calls don't get slower with many function literals around them",
          "[csg][issue136]") {
    // Leaving a scope must not examine the ones around it, which are still in
    // use. When it did, this took minutes rather than a fraction of a second.
    std::string literals;
    for (int i = 0; i < 1000; ++i)
        literals += "f" + std::to_string(i) + " = function(x) x + " + std::to_string(i) + ";";
    const std::string calls = "function g(x) = x + 1; echo(len([for (i = [1:9000]) g(i)]));"
                              "for (i = [1:2000]) c();";
    const std::string c = "module c() children();";
    CHECK(echoes(evaluate(c + literals + calls)) == Echoes{"9000"});
    CHECK(echoes(evaluate(c + "module m() {" + literals + calls + "} m();")) == Echoes{"9000"});
    CHECK(echoes(evaluate(c + "module m() {" + literals +
                          "for (i = [1:2000]) c() if (i == 2000) echo(f999(i)); } m();")) ==
          Echoes{"2999"});
}

// ---------------------------------------------------------------------------
// offset()'s arguments (issue #138)
// Every expected value below was checked against OpenSCAD 2021.01.
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:offset() takes its radius by position", "[csg][issue138]") {
    auto params = [](const std::string& args) {
        auto s = evaluate("x = 5; offset(" + args + ") square(4);");
        REQUIRE(s.roots.size() == 1);
        return std::get<CsgOffset>(*s.roots[0]).params;
    };
    for (const char* args : {"3", "3, 4", "r = 3", "1, r = 3", "r = 1, 3", "3, delta = 1",
                             "delta = 1, 3", "$fn = 8, 3", "x - 2"}) {
        INFO(args);
        CHECK(params(args).at("r") == Approx(3.0));
    }
    CHECK(params("-1").at("r") == Approx(-1.0));
    CHECK(params("0").at("r") == Approx(0.0));
    CHECK(params("3, $fn = 8").at("$fn") == Approx(8.0));

    // The default, also if what's given isn't a number.
    for (const char* args : {"", "chamfer = true", "undef", "\"a\"", "[1]", "r = true",
                             "delta = undef", "r = undef, delta = \"a\""}) {
        INFO(args);
        CHECK(params(args).at("r") == Approx(1.0));
    }
    CHECK(params("delta = 2").count("r") == 0);
    CHECK(params("r = undef, delta = 2").count("r") == 0);
    CHECK(params("r = undef, delta = 2").at("delta") == Approx(2.0));
}

// ---------------------------------------------------------------------------
// group() (issue #139)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:group() unions its children", "[csg][issue139]") {
    REQUIRE(evaluate("group() cube(2);").roots.size() == 1);
    CHECK(evaluate("group();").roots.empty());

    auto two = evaluate("group() { cube(1); translate([5,0,0]) cube(1); }");
    REQUIRE(two.roots.size() == 1);
    CHECK(asBool(two.roots[0]).op == CsgBoolean::Op::Union);
    CHECK(asBool(two.roots[0]).children.size() == 2);

    // One operand, however many children it has.
    auto diff = evaluate("difference() { group() { cube(3); cube(1); } cube(1); }");
    REQUIRE(diff.roots.size() == 1);
    CHECK(asBool(diff.roots[0]).children.size() == 2);

    auto moved = evaluate("translate([1,2,3]) group() cube(1);");
    REQUIRE(moved.roots.size() == 1);
    CHECK(asLeaf(moved.roots[0]).transform[3] == glm::dvec4(1, 2, 3, 1));

    // Even an empty group is a geometry node.
    for (const char* g : {"group();", "group() {}", "group() echo(1);"}) {
        INFO(g);
        CHECK(evaluate(std::string("intersection() { cube(3); ") + g + " }").roots.empty());
    }
}

TEST_CASE("CsgEval:group() is a scope but not a module call", "[csg][issue139]") {
    auto run = [](std::string_view src) {
        return echoes(evaluate(src));
    };
    CHECK(run("group() { a = 2; echo(a); } echo(a);") == Echoes{"2", "undef"});
    CHECK(run("module m() group() echo($children, $parent_modules, parent_module(0));"
              "m() { cube(1); cube(2); }") == Echoes{"2, 1, \"m\""});
    // The arguments aren't even evaluated.
    CHECK(run("group($k = 1) echo($k);") == Echoes{"undef"});
    CHECK(run("group(echo(\"x\") 1) echo(2);") == Echoes{"2"});

    auto s = evaluate("module m() group() children(); m() cube(2);");
    CHECK(s.roots.size() == 1);
}

TEST_CASE("CsgEval:a user-defined group module replaces the builtin", "[csg][issue139]") {
    auto run = [](std::string_view src) {
        return echoes(evaluate(src));
    };
    CHECK(run("module group() echo(\"mine\"); group() echo(\"child\");") == Echoes{"\"mine\""});
    // Only where it's visible.
    CHECK(run("module m() { module group() echo(\"mine\"); group() echo(1); } m();"
              "group() echo(2);") == Echoes{"\"mine\"", "2"});
    CHECK(run("group = 3; group() echo(group);") == Echoes{"3"});
}

TEST_CASE("CsgEval:a difference() that starts from nothing is empty", "[csg][issue139]") {
    for (const char* first : {"group();", "group() group();", "render();", "translate([1,0,0]);",
                              "if (true) {}", "for (i = []) cube(1);", "e();", "let (a = 1) {}"}) {
        INFO(first);
        CHECK(
            evaluate(std::string("module e() {} difference() { ") + first + " cube(3); cube(1); }")
                .roots.empty());
    }
    CHECK(evaluate("module m() difference() { children(); cube(3); } m();").roots.empty());

    // These aren't operands at all, so the first cube is the base.
    for (const char* first :
         {"echo(1);", "a = 1;", "if (false) cube(2);", "%cube(9);", "%group();", "*cube(9);"}) {
        INFO(first);
        auto s = evaluate(std::string("difference() { ") + first + " cube(3); cube(1); }");
        REQUIRE(s.roots.size() == 1);
        CHECK(asBool(s.roots[0]).children.size() == 2);
    }
    // An empty operand later on subtracts nothing.
    auto s = evaluate("difference() { cube(3); group(); cube(1); }");
    REQUIRE(s.roots.size() == 1);
    CHECK(asBool(s.roots[0]).children.size() == 2);
}

// Every result below was checked against OpenSCAD 2021.01.
TEST_CASE("CsgEval:intersection_for() with an empty operand is empty", "[csg][issue145]") {
    auto rootsWith = [](const std::string& other) {
        return evaluate("module e() {} intersection_for (i = [0:1]) {" + other + "}").roots.size();
    };
    for (const char* stmt : {"group();", "render();", "e();", "let (a = 1) {}",
                             "for (i = []) cube(1);", "intersection_for (k = [0]) {}"}) {
        INFO(stmt);
        CHECK(rootsWith(std::string("cube(3); ") + stmt) == 0);
        CHECK(rootsWith(std::string("if (i == 0) cube(3); else ") + stmt) == 0);
    }
    // Skipped as a statement of its own, but taking an `else` is enough to count.
    for (const char* stmt :
         {"echo(1);", "%cube(1);", "%group();", "*cube(1);", "if (false) cube(1);", "{}"}) {
        INFO(stmt);
        CHECK(rootsWith(std::string("cube(3); ") + stmt) == 1);
        CHECK(rootsWith(std::string("if (i == 0) cube(3); else ") + stmt) == 0);
    }
    CHECK(rootsWith("if (i == 0) cube(3);") == 1);

    // The remaining iterations still run.
    CHECK(echoes(evaluate("intersection_for (i = [0:2]) { group(); echo(i); }")) ==
          Echoes{"0", "1", "2"});
    // for() is a union.
    CHECK(evaluate("for (i = [0:1]) { cube(3); group(); }").roots.size() == 1);
}

// ---------------------------------------------------------------------------
// User-defined modules with a builtin's name (issue #144). Every result below
// was checked against OpenSCAD 2021.01.
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:a user-defined module replaces a builtin", "[csg][issue144]") {
    struct Case {
        const char* src;
        Echoes expected;
    };
    for (const auto& [src, expected] : {
             // Before or after the call.
             Case{"module cube(size, center) echo(size, center); cube(center = true, 2);",
                  {"2, true"}},
             Case{"cube(1); module cube(a) echo(a);", {"1"}},
             // Every kind of builtin.
             Case{"module translate(v) { echo(v); children(); } translate(1) sphere();", {"1"}},
             Case{"module union() { echo($children); } union() { sphere(); sphere(); }", {"2"}},
             Case{"module linear_extrude(h) echo(h); linear_extrude(h = 3) square(2);", {"3"}},
             Case{"module color(c) echo(c); color(4) sphere();", {"4"}},
             Case{"module offset(r) echo(r); offset(5) square();", {"5"}},
             Case{"module text(t) echo(t); text(6);", {"6"}},
             Case{"module group() echo(7); group();", {"7"}},
             Case{"module intersection_for(i) echo(i); intersection_for(5);", {"5"}},
             Case{"module assign(x) echo(x); assign(x = 5);", {"5"}},
             Case{"module children(i) echo(i); module m() children(2); m() sphere();", {"2"}},
             // A local definition applies to the whole body it's in, and what's nested there...
             Case{"module m() { cube(1); union() cube(2); module cube(a) echo(a); } m();",
                  {"1", "2"}},
             Case{"module m() { module n() cube(3); module cube(a) echo(a); n(); } m();", {"3"}},
             // ...but not to anything outside, such as the caller's children.
             Case{"module m() { module cube(a) echo(a); children(); } m() cube(1); cube(2);", {}},
             // Functions and variables have their own namespaces.
             Case{"function cube(a) = a; sphere = 3; cube(1); sphere(1);", {}},
         }) {
        INFO(src);
        CHECK(echoes(evaluate(src)) == expected);
    }
    CHECK(evaluate("module cube(a) sphere(a); cube(1);").roots.size() == 1);
    CHECK(evaluate("module m() { module cube() {} children(); } m() cube(1);").roots.size() == 1);
}

// Every result below was checked against OpenSCAD 2021.01.
TEST_CASE("CsgEval:unary plus gives back its operand", "[csg]") {
    CHECK(echoes(evaluate("echo(+\"a\", +undef, +[1], +true, [+1 : +3]);")) ==
          Echoes{"\"a\", undef, [1], true, [1 : 1 : 3]"});
    CHECK(echoes(evaluate("echo(2 ^ +2, +2 ^ 2, +-2 ^ 2, -+3, 1 + + +2, !+1);")) ==
          Echoes{"4, 4, -4, -3, 3, false"});
}

// Every result below was checked against OpenSCAD 2021.01.
TEST_CASE("CsgEval:extra commas are skipped", "[csg][issue153]") {
    struct Case {
        const char* src;
        Echoes expected;
    };
    for (const auto& [src, expected] : {
             Case{"echo(,1,,2);", {"1, 2"}},
             Case{"module m(,a,,b,) echo(a, b); m(,1,,2);", {"1, 2"}},
             Case{"function f(,a,,b,) = a - b; echo(f(,3,,1));", {"2"}},
             Case{"f = function(,a,,b,) a - b; echo(f(,3,,1));", {"2"}},
             Case{"echo([1,,2,,], [,]);", {"[1, 2], []"}},
             Case{"for (,i = [1,2],, j = [3]) echo(i, j);", {"1, 3", "2, 3"}},
             Case{"let (,a = 1,, b = 2) echo(a, b);", {"1, 2"}},
             Case{"echo(let (,a = 1,, b = 2) a, [for (,i = [1,2],, j = [3]) i]);", {"1, [1, 2]"}},
         }) {
        INFO(src);
        CHECK(echoes(evaluate(src)) == expected);
    }
    auto cube = evaluate("cube(1,,true);");
    REQUIRE(cube.roots.size() == 1);
    CHECK(asLeaf(cube.roots[0]).center);
}

TEST_CASE("CsgEval:values without a variable name", "[csg][issue153]") {
    struct Case {
        const char* src;
        Echoes expected;
    };
    for (const auto& [src, expected] : {
             // A loop still runs once per value.
             Case{"for (5) echo(1);", {"1"}},
             Case{"for ([1,2], i = [5,6]) echo(i);", {"5", "6", "5", "6"}},
             Case{"for ([]) echo(1);", {}},
             Case{"intersection_for ([1,2]) echo(1);", {"1", "1"}},
             Case{"echo([for ([1,2]) 7]);", {"[7, 7]"}},
             Case{"echo([for (5, i = 0; i < 2; 5, i = i + 1) i]);", {"[0, 1]"}},
             Case{"let (5, a = 1) echo(a);", {"1"}},
             Case{"assign(5, a = 1) echo(a);", {"1"}},
             Case{"echo(let (5) 1);", {"1"}},
         }) {
        INFO(src);
        CHECK(echoes(evaluate(src)) == expected);
    }
}

// ---------------------------------------------------------------------------
// OpenSCAD 2021.01 evaluates a call's arguments in the scope of the call's own
// block, and applies the block's $-variables to the module's body. Later versions
// don't, and neither does ChiselCAD (issue #135).
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:a call doesn't see the assignments in its own block", "[csg][issue135]") {
    using Strings = std::vector<std::string>;
    CHECK(echoesOf("module m(a, b = x) { echo(a, b); children(); }"
                   "x = 1; m(x) { x = 2; echo(x); }") == Strings{"ECHO: 1, 1", "ECHO: 2"});
    CHECK(echoesOf("module m(a) { echo(a, $v); children(); }"
                   "$v = 0; m($v) { $v = 2; echo($v); }") == Strings{"ECHO: 0, 0", "ECHO: 2"});
    CHECK(echoesOf("module m(a = $v) echo(a);"
                   "$v = 0; m() { $v = 2; }") == Strings{"ECHO: 0"});
}

TEST_CASE("CsgEval:calls to undefined functions and modules give a warning", "[csg][issue147]") {
    auto s = evaluate("nothing(); for (i = [0:3]) nothing2(); echo(none(1)); x = 5; echo(x(1));");
    std::vector<std::string> messages;
    for (const auto& d : s.evalDiags) {
        CHECK(d.level == DiagLevel::Warning);
        messages.push_back(d.message);
    }
    CHECK(messages == std::vector<std::string>{
                          "Ignoring unknown module 'nothing'",
                          "Ignoring unknown module 'nothing2'",
                          "Ignoring unknown function 'none'",
                          "Ignoring unknown function 'x'",
                      });
    CHECK(s.echoMessages == std::vector<std::string>{"ECHO: undef", "ECHO: undef"});
}

TEST_CASE("CsgEval:$parent_modules is undefined outside of any module", "[csg]") {
    CHECK(echoesOf("echo($parent_modules);") == std::vector<std::string>{"ECHO: undef"});
}

TEST_CASE("CsgEval:only a library whose assignments can't differ is reused", "[csg][issue147]") {
    // Whether a library's file scope is kept after a script has called into it.
    auto isReused = [](const std::string& file, const std::string& module) {
        const auto loaded = loadSource(fixture("use_scope/" + file));
        Interpreter interp;
        interp.loadFunctions(loaded.result);
        interp.loadAssignments(loaded.result);
        CsgEvaluator().evaluate(loaded.result, interp);
        const auto callee = interp.findModule(module);
        REQUIRE(callee.library);
        return callee.library->scope != nullptr;
    };
    CHECK(isReused("reuse.scad", "pure_module"));
    CHECK_FALSE(isReused("rerun.scad", "state"));
}

TEST_CASE("CsgEval:file-scope assignments see the default resolution", "[csg]") {
    CHECK(echoesOf("q = [$fn, $fs, $fa]; echo(q);") ==
          std::vector<std::string>{"ECHO: [0, 2, 12]"});
    auto s = evaluate("$fa = $fa / 2; $fn = $fn + 3;");
    CHECK(s.globalFa == Approx(6.0));
    CHECK(s.globalFn == Approx(3.0));
    CHECK(s.globalFs == Approx(2.0));
}

// ---------------------------------------------------------------------------
// Long ranges in statements (#163)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:for runs for all of a long range, or not at all", "[csg][issue163]") {
    // OpenSCAD 2021.01 already refuses 10,000 values here.
    auto s = evaluate("for (i = [0:12000]) if (i >= 11999) cube(1);");
    REQUIRE(s.roots.size() == 1);
    CHECK(std::get<CsgBoolean>(*s.roots[0]).children.size() == 2);
    CHECK(s.evalDiags.empty());

    for (const char* loop : {"for", "intersection_for"}) {
        INFO(loop);
        s = evaluate(std::string(loop) + " (i = [0:1000000]) cube(1);");
        CHECK(s.roots.empty());
        REQUIRE(s.evalDiags.size() == 1);
        CHECK(s.evalDiags[0].level == chisel::lang::DiagLevel::Warning);
        CHECK(s.evalDiags[0].message ==
              "Bad range parameter in for statement: too many elements (1000001)");
    }

    s = evaluate("module m() children([0:1000000]); m() cube(1);");
    CHECK(s.roots.empty());
    REQUIRE(s.evalDiags.size() == 1);
    CHECK(s.evalDiags[0].message ==
          "Bad range parameter for children: too many elements (1000001)");
}

// ---------------------------------------------------------------------------
// Recursion that needs more stack than there is (#152). Both take well over
// 8 MiB before they get to the limits on nested calls.
// ---------------------------------------------------------------------------
static std::string repeat(std::string_view text, int count) {
    std::string out;
    for (int i = 0; i < count; ++i)
        out += text;
    return out;
}

// evaluate() with a stack of 8 MiB, whatever the system's limit is. On Windows, the
// executable has that much anyway.
static CsgScene evaluateWith8MiBStack(std::string_view src) {
    struct Job {
        ParseResult parsed;
        CsgScene scene;
    } job{parse(src), {}};
    auto run = [](void* arg) -> void* {
        Job& j = *static_cast<Job*>(arg);
        CsgEvaluator ev;
        j.scene = ev.evaluate(j.parsed);
        return nullptr;
    };
#ifdef _WIN32
    run(&job);
#else
    pthread_attr_t attr;
    REQUIRE(pthread_attr_init(&attr) == 0);
    REQUIRE(pthread_attr_setstacksize(&attr, 8 * 1024 * 1024) == 0);
    pthread_t thread;
    REQUIRE(pthread_create(&thread, &attr, run, &job) == 0);
    pthread_attr_destroy(&attr);
    REQUIRE(pthread_join(thread, nullptr) == 0);
#endif
    return std::move(job.scene);
}

TEST_CASE("CsgEval:recursion inside nested brackets is an error, not a crash", "[csg][issue152]") {
    const int depth = 300;
    const auto s = evaluateWith8MiBStack(
        "function f(n) = n <= 0 ? 0 : " + repeat("[", depth) + "f(n - 1)" + repeat("]", depth) +
        repeat("[0]", depth) + " + 1;\n" + "echo(f(290)); cube(1);");
    CHECK(s.roots.empty());
    CHECK(s.echoMessages.empty());
    REQUIRE(s.evalDiags.size() == 1);
    CHECK(s.evalDiags[0].message.starts_with("Recursion detected calling function 'f'\n"
                                             "TRACE: called by 'f'\nTRACE: called by 'f'\n"));
    CHECK(s.evalDiags[0].message.ends_with("TRACE: called by 'echo'"));
}

TEST_CASE("CsgEval:recursion inside nested blocks is an error, not a crash", "[csg][issue152]") {
    const auto s = evaluateWith8MiBStack("module m(n) if (n > 0) " + repeat("union() { ", 400) +
                                         "m(n - 1);" + repeat("}", 400) + "\nm(99); cube(1);");
    CHECK(s.roots.empty());
    REQUIRE(s.evalDiags.size() == 1);
    CHECK(s.evalDiags[0].message == "module recursion limit exceeded calling 'm'");
}

// ---------------------------------------------------------------------------
// child() (#159). As in OpenSCAD 2021.01.
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:child() is a single one of the children", "[csg][issue159]") {
    // Which of the children are there, going by their echo()
    auto drawn = [](const std::string& call) {
        return echoesOf("module m() { " + call +
                        "; } m() { echo(0) cube(1); echo(1) cube(1); echo(2) cube(1); }");
    };
    using Echoes = std::vector<std::string>;
    for (const char* call : {"child()", "child(0)", "child(0.9)", "child(-0.5)", "child(\"a\")",
                             "child(undef)", "child(true)", "child([1, 2])", "child([1:2])"}) {
        INFO(call);
        CHECK(drawn(call) == Echoes{"ECHO: 0"});
    }
    for (const char* call : {"child(1)", "child(index = 1)", "child(1, 2)",
                             "translate([1,0,0]) child(1)"}) {
        INFO(call);
        CHECK(drawn(call) == Echoes{"ECHO: 1"});
    }
    for (const char* call : {"child(3)", "child(-1)", "child(1 / 0)", "child(-1 / 0)",
                             "children(1 / 0)", "children([1 / 0, 0 / 0, 1e300])"}) {
        INFO(call);
        CHECK(drawn(call).empty());
    }
}

TEST_CASE("CsgEval:child() gives a warning, and can be replaced", "[csg][issue159]") {
    auto s = evaluate("module m() { child(); } m() cube(1); m() cube(1);");
    CHECK(s.roots.size() == 2);
    REQUIRE(s.evalDiags.size() == 1);
    CHECK(s.evalDiags[0].level == chisel::lang::DiagLevel::Warning);
    CHECK(s.evalDiags[0].message ==
          "DEPRECATED: child() will be removed in future releases. Use children() instead.");

    s = evaluate("module child() sphere(1); child();");
    CHECK(s.roots.size() == 1);
    CHECK(s.evalDiags.empty());

    // Like children(i), a missing child isn't an empty operand.
    s = evaluate("module m() intersection() { cube(1); child(4); } m() cube(1);");
    CHECK(s.roots.size() == 1);
}

TEST_CASE("CsgEval:using a list nested too deeply is an error, not a crash", "[csg][issue152]") {
    const std::string deep = "function f(n, a = []) = n == 0 ? a : f(n - 1, [a]);\n"
                             "a = f(900000); b = f(900000);\n";
    CHECK(echoesOf(deep + "echo(len(a));") == std::vector<std::string>{"ECHO: 1"});
    for (const char* use : {"echo(a);", "echo(str(a));", "echo(a == b);", "echo(-a);",
                            "echo(a + b);", "echo(2 * a);", "assert(false, a);"}) {
        INFO(use);
        const auto s = evaluateWith8MiBStack(deep + use + " cube(1);");
        CHECK(s.roots.empty());
        CHECK(s.echoMessages.empty());
        REQUIRE(s.evalDiags.size() == 1);
        const std::string message = s.evalDiags[0].message;
        CHECK((message == "List is nested too deeply" || message.starts_with("assert failed")));
    }
}

TEST_CASE("CsgEval:scale() leaves out axes that aren't given", "[csg][issue170]") {
    const auto s = evaluate("scale([2, 3]) cube(1); scale([]) cube(1);");
    REQUIRE(s.roots.size() == 2);
    const auto& scaled = std::get<CsgLeaf>(*s.roots[0]).transform;
    CHECK(scaled[0][0] == 2.0f);
    CHECK(scaled[1][1] == 3.0f);
    CHECK(scaled[2][2] == 1.0f);
    CHECK(std::get<CsgLeaf>(*s.roots[1]).transform == glm::dmat4(1.0f));
}

// ---------------------------------------------------------------------------
// Arguments that can't be used (#206)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:a transform with an argument that can't be used is ignored", "[csg][issue206]") {
    for (const char* call :
         {"translate(5)", "translate([1, \"a\", 2])", "translate([1, undef])",
          "translate([1/0, 0])", "translate([1e39, 0])", "translate([1, 2, 3, 4])",
          "translate(\"a\")", "rotate(\"a\")", "rotate([45, \"a\", 45])", "rotate(1/0)",
          "scale(\"a\")", "scale([2, true])", "scale(0/0)", "multmatrix(3)", "multmatrix([1])",
          "multmatrix([[\"a\"]])", "multmatrix([[2,0,0,0], [0,2,0,0], [0,0,2,0], [0,0,0,0]])"}) {
        INFO(call);
        // In a loop, but it's only reported once
        const auto s = evaluate(std::string("for (i = [0, 1]) ") + call + " cube(1);");
        const auto& cube = asLeaf(asBool(s.roots.at(0)).children.at(0));
        CHECK(cube.transform == glm::dmat4(1.0f));
        REQUIRE(s.evalDiags.size() == 1);
        CHECK(s.evalDiags[0].level == chisel::lang::DiagLevel::Warning);
        CHECK(s.evalDiags[0].message.ends_with("; ignoring it"));
        CHECK(s.evalDiags[0].loc.col == 17);
    }
    for (const char* call : {"translate(undef)", "translate([])", "rotate(undef)", "scale(undef)",
                             "multmatrix(undef)", "multmatrix([])", "translate()"}) {
        INFO(call);
        const auto s = evaluate(std::string(call) + " cube(1);");
        CHECK(asLeaf(s.roots.at(0)).transform == glm::dmat4(1.0f));
        CHECK(s.evalDiags.empty());
    }
}

TEST_CASE("CsgEval:mirror() and the axis of rotate() have defaults", "[csg][issue206]") {
    auto transformOf = [](const char* call, std::size_t warnings) {
        const auto s = evaluate(std::string(call) + " cube(1);");
        CHECK(s.evalDiags.size() == warnings);
        return asLeaf(s.roots.at(0)).transform;
    };
    CHECK(transformOf("mirror(\"a\")", 1) == transformOf("mirror([1, 0, 0])", 0));
    CHECK(transformOf("mirror(5)", 1) == transformOf("mirror()", 0));
    CHECK(transformOf("rotate(90, \"a\")", 1) == transformOf("rotate(90)", 0));
    CHECK(transformOf("rotate(90, undef)", 0) == transformOf("rotate([0, 0, 90])", 0));
}

TEST_CASE("CsgEval:the last number of a multmatrix() is a divisor", "[csg][issue206]") {
    const auto s =
        evaluate("multmatrix([[1, 0, 0, 6], [0, 1, 0, 0], [0, 0, 1, 0], [5, 5, 5, 2]]) cube(10);");
    CHECK(s.evalDiags.empty());
    const auto& m = asLeaf(s.roots.at(0)).transform;
    CHECK(m[0][0] == 0.5f);
    CHECK(m[1][1] == 0.5f);
    CHECK(m[3][0] == 3.0f);
    CHECK(m[0][3] == 0.0f); // the others in the last row have no effect
    CHECK(m[3][3] == 1.0f);
}

TEST_CASE("CsgEval:a wrong argument of a shape is reported", "[csg][issue206]") {
    for (const auto& [src, start] : std::initializer_list<std::pair<const char*, const char*>>{
             {"cube([1, 2, \"a\"]);", "cube(): size must be"},
             {"cube([1, 2]);", "cube(): size must be"},
             {"linear_extrude(1) square(\"a\");", "square(): size must be"},
             {"sphere(\"a\");", "sphere(): r must be a number, not string"},
             {"cylinder(h = [1]);", "cylinder(): h must be a number, not vector"},
             {"linear_extrude(\"a\") square(1);", "linear_extrude(): height must be"},
             {"linear_extrude(1, twist = \"a\") square(1);", "linear_extrude(): twist must be"},
             {"linear_extrude(1, scale = [1, 2, 3]) square(1);", "linear_extrude(): scale must"},
             {"linear_extrude(1, slices = 0/0) square(1);",
              "linear_extrude(): slices must be a number, not nan"},
             {"linear_extrude(1) offset(delta = \"a\") square(1);", "offset(): delta must be"},
             {"resize([5, \"a\"]) cube(1);", "resize(): newsize must be"},
             {"linear_extrude(1) text(\"a\", size = \"b\");", "text(): size must be"},
             {"color(\"nocolor\") cube(1);", "color(): the color must be"},
             {"color([1, \"a\", 0]) cube(1);", "color(): the color must be"},
             {"color(\"red\", \"a\") cube(1);", "color(): alpha must be"}}) {
        INFO(src);
        const auto s = evaluate(src);
        CHECK(s.roots.size() == 1);
        REQUIRE(s.evalDiags.size() == 1);
        CHECK(s.evalDiags[0].level == chisel::lang::DiagLevel::Warning);
        CHECK(s.evalDiags[0].message.starts_with(start));
    }
    // A module may pass on parameters that it didn't get.
    const auto s = evaluate("module m(h, t, s, c) color(c) linear_extrude(h, twist = t, scale = s)"
                            " offset(delta = h) square(1); m();");
    CHECK(s.evalDiags.empty());
    CHECK(asExtrusion(s.roots.at(0)).params.count("height") == 0);
    CHECK(asExtrusion(s.roots.at(0)).params.count("_pos0") == 0);
}

TEST_CASE("CsgEval:a failed assertion in an argument is the only error", "[csg][issue206]") {
    for (const char* src :
         {"translate([1, assert(false) 2]) cube(1);",
          "linear_extrude(1) polygon([[0, assert(false) 1]]);", "cube([1, 2, assert(false) 3]);"}) {
        INFO(src);
        const auto s = evaluate(src);
        CHECK(s.roots.empty());
        REQUIRE(s.evalDiags.size() == 1);
        CHECK(s.evalDiags[0].message == "assert failed");
    }
}

// ---------------------------------------------------------------------------
// polygon() (#212)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:a polygon() with wrong points or paths is left out", "[csg][issue212]") {
    for (const char* args :
         {"[[\"a\", \"b\"], [1, 0], [0, 1]]", "[[0, 0], [1e300, 0], [0, 1]]",
          "[[0, 0], [1e30, 0], [0, 1]]", "[[0, 0], [1, 0/0], [0, 1]]", "[[0], [1, 0], [0, 1]]",
          "[1, 2, 3]", "\"a\"", "[[0, 0], [1, 0], [0, 1]], [[0, 1, 3]]",
          "[[0, 0], [1, 0], [0, 1]], [[0, 1, -1]]", "[[0, 0], [1, 0], [0, 1]], [[0, 1, 0/0]]",
          "[[0, 0], [1, 0], [0, 1]], [[0, 1, 1e300]]", "[[0, 0], [1, 0], [0, 1]], [[0, 1, 2], 5]",
          "[[0, 0], [1, 0], [0, 1]], [[0, 1, \"a\"]]"}) {
        INFO(args);
        const auto s =
            evaluate(std::string("linear_extrude(1) { polygon(") + args + "); square(1); }");
        CHECK(asExtrusion(s.roots.at(0)).children.size() == 1);
        REQUIRE(s.evalDiags.size() == 1);
        CHECK(s.evalDiags[0].level == chisel::lang::DiagLevel::Warning);
        CHECK(s.evalDiags[0].message.starts_with("polygon(): "));
        CHECK(s.evalDiags[0].message.ends_with("; the polygon is left out"));
        CHECK(s.evalDiags[0].loc.col == 20);
    }
}

TEST_CASE("CsgEval:the paths of a polygon()", "[csg][issue212]") {
    auto pathsOf = [](const std::string& paths, std::size_t warnings) {
        const auto s =
            evaluate("linear_extrude(1) polygon([[0, 0], [1, 0], [0, 1], [1, 1]], " + paths + ");");
        CHECK(s.evalDiags.size() == warnings);
        return asLeaf(asExtrusion(s.roots.at(0)).children.at(0)).polyPaths;
    };
    using Paths = std::vector<std::vector<int>>;
    CHECK(pathsOf("[[0, 1, 2]]", 0) == Paths{{0, 1, 2}});
    CHECK(pathsOf("[0, 1, 2]", 0) == Paths{{0, 1, 2}}); // it can only mean one path
    CHECK(pathsOf("[[0, 1.7, 2]]", 0) == Paths{{0, 1, 2}});
    CHECK(pathsOf("undef", 0).empty());
    CHECK(pathsOf("[]", 0).empty());
    CHECK(pathsOf("5", 1).empty());
}

TEST_CASE("CsgEval:a point or face index of a polyhedron() must be a number",
          "[csg][issue207][issue212]") {
    for (const char* args : {"[[0, 0, 0], [1, 0, 0], [0, 1, 0]], [[0, 1, 0/0]]",
                             "[[0, 0, 0], [1, 0, 0], [0, 1, 0]], [[0, 1, 1e300]]",
                             "[[0, 0, 0], [1, 0, 0], [0, 1, \"a\"]], [[0, 1, 2]]"}) {
        INFO(args);
        const auto s = evaluate(std::string("polyhedron(") + args + ");");
        CHECK(s.roots.empty());
        CHECK(s.evalDiags.size() == 1);
    }
}

// ---------------------------------------------------------------------------
// 2D shapes in the model (#183)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:2D shapes that don't become part of the model are reported", "[csg][issue183]") {
    auto warnings = [](const char* src) {
        std::vector<std::string> out;
        for (const auto& d : evaluate(src).evalDiags)
            out.push_back(std::to_string(d.loc.col) + d.message.substr(0, 13));
        return out;
    };
    using W = std::vector<std::string>;
    CHECK(warnings("cube(1); square(1); circle(1);") == W{"92D shapes are"}); // only once
    CHECK(warnings("union() { cube(1); square(1); }") == W{"02D and 3D sha"});
    CHECK(warnings("cube(1); !offset(1) square(1);") == W{"102D shapes are"});
    CHECK(warnings("resize([1, 1]) projection() cube(1);") == W{"02D shapes are"});
    CHECK(warnings("cube(1); %square(1);").empty());
    CHECK(warnings("linear_extrude(1) square(1); !cube(1); square(1);").empty());
}

TEST_CASE("CsgEval:the number of segments of a sphere is limited", "[csg][issue210]") {
    for (const char* src : {"sphere(1, $fn = 70000);", "sphere(1, $fn = 1e9);",
                            "sphere(1e6, $fa = 0.01, $fs = 0.01);"}) {
        INFO(src);
        const auto s = evaluate(src);
        REQUIRE(s.evalDiags.size() == 1);
        CHECK(s.evalDiags[0].message.starts_with("sphere(): the number of segments"));
    }
    CHECK(evaluate("sphere(1, $fn = 1000); cylinder($fn = 5000);").evalDiags.empty());
}

TEST_CASE("CsgEval:a long trace is shortened", "[csg][issue192]") {
    const auto s = evaluate("function f(n) = 1 + f(n); module m() echo(f(0)); m();");
    REQUIRE(s.evalDiags.size() == 1);
    const std::string& msg = s.evalDiags[0].message;
    CHECK(std::count(msg.begin(), msg.end(), '\n') == 25);
    CHECK(msg.find("\nTRACE: *** Excluding ") != std::string::npos);
    CHECK(msg.ends_with("\nTRACE: called by 'echo'\nTRACE: called by 'm'"));
}

// ---------------------------------------------------------------------------
// Transforms apply to the combined children (#234)
// ---------------------------------------------------------------------------
TEST_CASE("CsgEval:background nodes inside hull() keep the transform around it",
          "[csg][issue234]") {
    for (const std::string outer : {"hull()", "linear_extrude(1)", "union()"}) {
        INFO(outer);
        const auto s = evaluate("translate([5, 0, 0]) " + outer +
                                " { square(1); %translate([0, 2]) square(3); }");
        REQUIRE(s.backgroundRoots.size() == 1);
        const glm::dmat4& transform = asLeaf(s.backgroundRoots[0]).transform;
        CHECK(transform[3][0] == 5.0);
        CHECK(transform[3][1] == 2.0);
    }
}

TEST_CASE("CsgEval:quarter turns are exact", "[csg][issue234]") {
    const auto s = evaluate("rotate([90, 180, 270]) translate([0.1, 0.2, 0.3]) cube(1);");
    REQUIRE(s.roots.size() == 1);
    const glm::dmat4& transform = asLeaf(s.roots[0]).transform;
    for (int column = 0; column < 3; ++column)
        for (int row = 0; row < 3; ++row)
            CHECK((transform[column][row] == 0.0 || std::fabs(transform[column][row]) == 1.0));
    // Four of them are no transform at all.
    const auto turned = evaluate("rotate(90) rotate(90) rotate(90) rotate(90) cube(1);");
    CHECK(asLeaf(turned.roots[0]).transform == glm::dmat4{1.0});
}
