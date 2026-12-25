#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include "lang/Lexer.h"
#include "lang/Parser.h"
#include "lang/AST.h"
#include "lang/Interpreter.h"

#include <set>
#include <string>

using namespace chisel::lang;
using Catch::Approx;

// Evaluate a primitive param ExprPtr to a double using a default interpreter.
static double paramVal(const PrimitiveNode& p, const std::string& name) {
    Interpreter interp;
    return interp.evalNumber(*p.params.at(name));
}

// Evaluate component i of a TransformNode's vec ExprPtr.
static double vecComp(const TransformNode& t, int i) {
    Interpreter interp;
    const auto& vlit = std::get<VectorLit>(*t.vec);
    return interp.evalNumber(*vlit.elements[static_cast<std::size_t>(i)].value);
}

// Helper: lex + parse, assert no errors, return result
static ParseResult parse(std::string_view src) {
    Lexer lexer(src);
    auto tokens = lexer.tokenize();
    REQUIRE_FALSE(lexer.hasErrors());
    Parser parser(std::move(tokens));
    auto result = parser.parse();
    REQUIRE_FALSE(parser.hasErrors());
    return result;
}

// Typed node accessors
static const PrimitiveNode& asPrim(const AstNodePtr& n) {
    return std::get<PrimitiveNode>(*n);
}
static const BooleanNode& asBool(const AstNodePtr& n) {
    return std::get<BooleanNode>(*n);
}
static const TransformNode& asTrans(const AstNodePtr& n) {
    return std::get<TransformNode>(*n);
}
static const ColorNode& asColor(const AstNodePtr& n) {
    return std::get<ColorNode>(*n);
}
static const AssignStmt& asAssign(const AstNodePtr& n) {
    return std::get<AssignStmt>(*n);
}

// ---------------------------------------------------------------------------
// Global special variables
// ---------------------------------------------------------------------------
TEST_CASE("Parser:global $fn", "[parser]") {
    auto r = parse("$fn = 48;");
    REQUIRE(r.globalFn == 48.0);
    REQUIRE(r.roots.empty());
}

TEST_CASE("Parser:non-literal $fn is deferred as a regular assignment, not discarded", "[parser]") {
    auto r = parse("$fn = 16*2;");
    // Not resolved at parse time (no variable environment available here)...
    REQUIRE_FALSE(r.globalFnSet);
    // ...but also not silently dropped: it's recorded for the Interpreter,
    // same as any other variable assignment.
    REQUIRE(r.assignments.size() == 1);
    REQUIRE(r.assignments[0].name == "$fn");
}

TEST_CASE("Parser:global $fs and $fa", "[parser]") {
    auto r = parse("$fs = 1.0; $fa = 6.0;");
    REQUIRE(r.globalFs == Approx(1.0));
    REQUIRE(r.globalFa == Approx(6.0));
}

// ---------------------------------------------------------------------------
// Primitives
// ---------------------------------------------------------------------------
TEST_CASE("Parser:cube with vector size", "[parser]") {
    auto r = parse("cube([10, 20, 30]);");
    REQUIRE(r.roots.size() == 1);
    auto& p = asPrim(r.roots[0]);
    REQUIRE(p.kind == PrimitiveNode::Kind::Cube);
    REQUIRE(p.params.size() == 1);
    Interpreter interp;
    const Value size = interp.evaluate(*p.params.at("size"));
    REQUIRE(size.isVector());
    REQUIRE(size.asVec().size() == 3);
    REQUIRE(size.asVec()[2].asNumber() == Approx(30.0));
}

// Positional arguments are stored under the declared parameter's name, by
// position alone (issue #122).
TEST_CASE("Parser:primitive positional args map to declared names", "[parser][issue122]") {
    auto keys = [](const char* src) {
        std::set<std::string> out;
        auto r = parse(src);
        for (const auto& param : asPrim(r.roots[0]).params)
            out.insert(param.first);
        return out;
    };
    using Keys = std::set<std::string>;
    CHECK(keys("cube([1, 2, 3], c);") == Keys{"size", "center"});
    CHECK(keys("cube(true);") == Keys{"size"});
    CHECK(keys("square(2, true);") == Keys{"size", "center"});
    CHECK(keys("cylinder(6, [1, 2], true, c);") == Keys{"h", "r1", "r2", "center"});
    CHECK(keys("sphere(3, true);") == Keys{"r"});
    CHECK(keys("circle($fn = 5, 3);") == Keys{"$fn", "r"});
    CHECK(keys("polygon([[0, 0], [1, 0], [0, 1]], $fn = 3);") == Keys{"points", "$fn"});
}

TEST_CASE("Parser:an argument given twice takes the later value", "[parser][issue122]") {
    auto a = parse("cylinder(h = 8, 5);");
    REQUIRE(paramVal(asPrim(a.roots[0]), "h") == Approx(5.0));
    auto b = parse("cylinder(5, h = 8);");
    REQUIRE(paramVal(asPrim(b.roots[0]), "h") == Approx(8.0));
}

TEST_CASE("Parser:sphere with r", "[parser]") {
    auto r = parse("sphere(r = 5);");
    auto& p = asPrim(r.roots[0]);
    REQUIRE(p.kind == PrimitiveNode::Kind::Sphere);
    REQUIRE(paramVal(p, "r") == Approx(5.0));
}

TEST_CASE("Parser:sphere with $fn override", "[parser]") {
    auto r = parse("sphere(r = 5, $fn = 8);");
    auto& p = asPrim(r.roots[0]);
    REQUIRE(paramVal(p, "r")   == Approx(5.0));
    REQUIRE(paramVal(p, "$fn") == Approx(8.0));
}

TEST_CASE("Parser:cylinder h and r", "[parser]") {
    auto r = parse("cylinder(h = 10, r = 5);");
    auto& p = asPrim(r.roots[0]);
    REQUIRE(p.kind == PrimitiveNode::Kind::Cylinder);
    REQUIRE(paramVal(p, "h") == Approx(10.0));
    REQUIRE(paramVal(p, "r") == Approx(5.0));
}

TEST_CASE("Parser:cylinder r1 r2 cone", "[parser]") {
    auto r = parse("cylinder(h = 12, r1 = 7, r2 = 1);");
    auto& p = asPrim(r.roots[0]);
    REQUIRE(paramVal(p, "h")  == Approx(12.0));
    REQUIRE(paramVal(p, "r1") == Approx(7.0));
    REQUIRE(paramVal(p, "r2") == Approx(1.0));
}

TEST_CASE("Parser:cylinder centered", "[parser]") {
    auto r = parse("cylinder(h = 10, r = 5, center = true);");
    REQUIRE(asPrim(r.roots[0]).params.count("center") == 1);
}

// ---------------------------------------------------------------------------
// Booleans
// ---------------------------------------------------------------------------
TEST_CASE("Parser:union with two children", "[parser]") {
    auto r = parse("union() { cube([5,5,5]); sphere(r=3); }");
    REQUIRE(r.roots.size() == 1);
    auto& b = asBool(r.roots[0]);
    REQUIRE(b.op == BooleanNode::Op::Union);
    REQUIRE(b.children.size() == 2);
    REQUIRE(asPrim(b.children[0]).kind == PrimitiveNode::Kind::Cube);
    REQUIRE(asPrim(b.children[1]).kind == PrimitiveNode::Kind::Sphere);
}

TEST_CASE("Parser:difference", "[parser]") {
    auto r = parse("difference() { cube([10,10,10]); sphere(r=6); }");
    auto& b = asBool(r.roots[0]);
    REQUIRE(b.op == BooleanNode::Op::Difference);
    REQUIRE(b.children.size() == 2);
}

TEST_CASE("Parser:intersection", "[parser]") {
    auto r = parse("intersection() { sphere(r=9); cube([15,15,15], center=true); }");
    auto& b = asBool(r.roots[0]);
    REQUIRE(b.op == BooleanNode::Op::Intersection);
    REQUIRE(b.children.size() == 2);
}

TEST_CASE("Parser:hull with two children", "[parser]") {
    auto r = parse("hull() { sphere(r=1); cube([2,2,2]); }");
    REQUIRE(r.roots.size() == 1);
    auto& b = asBool(r.roots[0]);
    REQUIRE(b.op == BooleanNode::Op::Hull);
    REQUIRE(b.children.size() == 2);
}

TEST_CASE("Parser:minkowski", "[parser]") {
    auto r = parse("minkowski() { cube([10,10,10]); sphere(r=1); }");
    REQUIRE(r.roots.size() == 1);
    auto& b = asBool(r.roots[0]);
    REQUIRE(b.op == BooleanNode::Op::Minkowski);
    REQUIRE(b.children.size() == 2);
}

TEST_CASE("Parser:minkowski(convexity=...) parses and discards the hint", "[parser][bugfix]") {
    // Real OpenSCAD's minkowski() accepts a convexity= preview hint (upstream
    // test corpus: `minkowski(convexity=2) { ... }`). Previously
    // parseBoolean unconditionally expected ')' immediately after '(' for
    // every boolean op, so any argument at all — even minkowski's legitimate
    // one — failed to parse. Parsed and discarded, same as render()'s
    // convexity, since ChiselCAD always fully evaluates.
    auto r = parse("minkowski(convexity=2) { cube(1); sphere(1); }");
    REQUIRE(r.roots.size() == 1);
    auto& b = asBool(r.roots[0]);
    REQUIRE(b.op == BooleanNode::Op::Minkowski);
    REQUIRE(b.children.size() == 2);
}

TEST_CASE("Parser:a leaf primitive tolerates a trailing child statement", "[parser][bugfix]") {
    // Every OpenSCAD module instantiation — including leaf primitives that
    // have no real use for children — syntactically accepts a trailing
    // child statement (upstream test corpus's scale-mirror2D-3D-tests.scad:
    // `module obj2D() polygon(...) square(...);`, where square() is
    // polygon()'s syntactic child and has no effect). Previously
    // parsePrimitive never called parseBody(), so a primitive followed by
    // anything other than ';' or end-of-block took the parse down.
    auto r = parse("cube(1) sphere(1);");
    REQUIRE(r.roots.size() == 1);
    auto& c = asPrim(r.roots[0]);
    REQUIRE(c.kind == PrimitiveNode::Kind::Cube);
}

TEST_CASE("Parser:hull empty", "[parser]") {
    auto r = parse("hull() {}");
    REQUIRE(r.roots.size() == 1);
    auto& b = asBool(r.roots[0]);
    REQUIRE(b.op == BooleanNode::Op::Hull);
    REQUIRE(b.children.empty());
}

TEST_CASE("Parser:empty union", "[parser]") {
    // edge case from chiselcad_test.scad line 305
    auto r = parse("union() {};");
    auto& b = asBool(r.roots[0]);
    REQUIRE(b.op == BooleanNode::Op::Union);
    REQUIRE(b.children.empty());
}

// ---------------------------------------------------------------------------
// Transforms
// ---------------------------------------------------------------------------
TEST_CASE("Parser:translate", "[parser]") {
    auto r = parse("translate([1, 2, 3]) cube([5,5,5]);");
    REQUIRE(r.roots.size() == 1);
    auto& t = asTrans(r.roots[0]);
    REQUIRE(t.kind == TransformNode::Kind::Translate);
    REQUIRE(vecComp(t, 0) == Approx(1.0));
    REQUIRE(vecComp(t, 1) == Approx(2.0));
    REQUIRE(vecComp(t, 2) == Approx(3.0));
    REQUIRE(t.children.size() == 1);
}

TEST_CASE("Parser:rotate", "[parser]") {
    auto r = parse("rotate([45, 0, 0]) cube([8,8,8], center=true);");
    auto& t = asTrans(r.roots[0]);
    REQUIRE(t.kind == TransformNode::Kind::Rotate);
    REQUIRE(vecComp(t, 0) == Approx(45.0));
    REQUIRE(vecComp(t, 1) == Approx(0.0));
    REQUIRE(vecComp(t, 2) == Approx(0.0));
}

TEST_CASE("Parser:rotate with negative angle", "[parser]") {
    // rotate([0, -30, 0]) from chiselcad_test.scad
    auto r = parse("rotate([0, -30, 0]) cube([6,8,5]);");
    auto& t = asTrans(r.roots[0]);
    REQUIRE(vecComp(t, 1) == Approx(-30.0));
}

TEST_CASE("Parser:scale", "[parser]") {
    auto r = parse("scale([1.8, 1.8, 1.8]) sphere(r=3);");
    auto& t = asTrans(r.roots[0]);
    REQUIRE(t.kind == TransformNode::Kind::Scale);
    REQUIRE(vecComp(t, 0) == Approx(1.8));
}

TEST_CASE("Parser:mirror", "[parser]") {
    auto r = parse("mirror([1, 0, 0]) sphere(r=3);");
    auto& t = asTrans(r.roots[0]);
    REQUIRE(t.kind == TransformNode::Kind::Mirror);
    REQUIRE(vecComp(t, 0) == Approx(1.0));
    REQUIRE(vecComp(t, 1) == Approx(0.0));
    REQUIRE(vecComp(t, 2) == Approx(0.0));
}

TEST_CASE("Parser:mirror identity [0,0,0]", "[parser]") {
    // edge case from chiselcad_test.scad line 303
    auto r = parse("mirror([0, 0, 0]) union() {};");
    auto& t = asTrans(r.roots[0]);
    REQUIRE(vecComp(t, 0) == Approx(0.0));
    REQUIRE(vecComp(t, 1) == Approx(0.0));
    REQUIRE(vecComp(t, 2) == Approx(0.0));
}

TEST_CASE("Parser:multmatrix", "[parser]") {
    auto r = parse(
        "multmatrix([[1,0,0,5],[0,1,0,0],[0,0,1,0],[0,0,0,1]]) cube([2,2,2]);"
    );
    auto& t = asTrans(r.roots[0]);
    REQUIRE(t.kind == TransformNode::Kind::Matrix);
    REQUIRE(t.children.size() == 1);

    Interpreter interp;
    Value m = interp.evaluate(*t.vec);
    REQUIRE(m.isVector());
    REQUIRE(m.asVec().size() == 4);
    REQUIRE(m.asVec()[0].asVec()[3].asNumber() == Approx(5.0));
}

TEST_CASE("Parser:render", "[parser]") {
    auto r = parse("render() { cube([3,3,3]); sphere(r=2); }");
    auto& t = asTrans(r.roots[0]);
    REQUIRE(t.kind == TransformNode::Kind::Identity);
    REQUIRE(t.children.size() == 2);
}

TEST_CASE("Parser:render with convexity arg", "[parser]") {
    // convexity is a preview-only hint in OpenSCAD; parsed and discarded.
    auto r = parse("render(convexity = 4) sphere(r=2);");
    auto& t = asTrans(r.roots[0]);
    REQUIRE(t.kind == TransformNode::Kind::Identity);
    REQUIRE(t.children.size() == 1);
}

TEST_CASE("Parser:color with string name", "[parser]") {
    auto r = parse("color(\"red\") cube([1,1,1]);");
    auto& c = asColor(r.roots[0]);
    REQUIRE(c.colorExpr != nullptr);
    REQUIRE(c.alphaExpr == nullptr);
    REQUIRE(c.children.size() == 1);

    Interpreter interp;
    Value v = interp.evaluate(*c.colorExpr);
    REQUIRE(v.isString());
    REQUIRE(v.asString() == "red");
}

TEST_CASE("Parser:color with vector and positional alpha", "[parser]") {
    auto r = parse("color([1,0,0], 0.5) sphere(r=2);");
    auto& c = asColor(r.roots[0]);
    REQUIRE(c.colorExpr != nullptr);
    REQUIRE(c.alphaExpr != nullptr);

    Interpreter interp;
    Value v = interp.evaluate(*c.colorExpr);
    REQUIRE(v.isVector());
    REQUIRE(v.asVec().size() == 3);
    REQUIRE(interp.evalNumber(*c.alphaExpr) == Approx(0.5));
}

TEST_CASE("Parser:color with named c and alpha args", "[parser]") {
    auto r = parse("color(alpha = 0.25, c = [0,1,0,1]) { cube([1,1,1]); sphere(r=1); }");
    auto& c = asColor(r.roots[0]);
    REQUIRE(c.colorExpr != nullptr);
    REQUIRE(c.alphaExpr != nullptr);
    REQUIRE(c.children.size() == 2);

    Interpreter interp;
    REQUIRE(interp.evalNumber(*c.alphaExpr) == Approx(0.25));
}

TEST_CASE("Parser:color accepts and discards a special-var override", "[parser]") {
    // color() has no use for $fn, but a stray override must be consumed
    // gracefully (consistent with parseParamList/parseExtrusionParams)
    // rather than becoming a parse error.
    auto r = parse("color($fn=8, \"red\") cube([1,1,1]);");
    auto& c = asColor(r.roots[0]);
    REQUIRE(c.colorExpr != nullptr);

    Interpreter interp;
    Value v = interp.evaluate(*c.colorExpr);
    REQUIRE(v.isString());
    REQUIRE(v.asString() == "red");
}

// ---------------------------------------------------------------------------
// Nested operations
// ---------------------------------------------------------------------------
TEST_CASE("Parser:translate wrapping difference", "[parser]") {
    auto r = parse(
        "translate([0, 0, 0])"
        "  difference() {"
        "    cube([13, 13, 13], center=true);"
        "    sphere(r=7);"
        "  }"
    );
    auto& t = asTrans(r.roots[0]);
    REQUIRE(t.kind == TransformNode::Kind::Translate);
    REQUIRE(t.children.size() == 1);
    auto& b = asBool(t.children[0]);
    REQUIRE(b.op == BooleanNode::Op::Difference);
    REQUIRE(b.children.size() == 2);
}

TEST_CASE("Parser:union inside difference", "[parser]") {
    auto r = parse(
        "difference() {"
        "  union() { cube([14,10,8]); cylinder(h=6, r=3); }"
        "  cylinder(h=16, r=2);"
        "}"
    );
    auto& outer = asBool(r.roots[0]);
    REQUIRE(outer.op == BooleanNode::Op::Difference);
    auto& inner = asBool(outer.children[0]);
    REQUIRE(inner.op == BooleanNode::Op::Union);
    REQUIRE(inner.children.size() == 2);
}

// ---------------------------------------------------------------------------
// Multiple top-level statements (as in chiselcad_test.scad)
// ---------------------------------------------------------------------------
TEST_CASE("Parser:multiple root statements", "[parser]") {
    auto r = parse(
        "$fn = 48;"
        "translate([0,0,0]) cube([10,10,10]);"
        "translate([18,0,0]) cube([10,10,10], center=true);"
    );
    REQUIRE(r.globalFn == 48.0);
    REQUIRE(r.roots.size() == 2);
}

// ---------------------------------------------------------------------------
// if / else
// ---------------------------------------------------------------------------
static const IfNode& asIf(const AstNodePtr& n) {
    return std::get<IfNode>(*n);
}

TEST_CASE("Parser:if with single then child", "[parser]") {
    auto r = parse("if (1) sphere(r=3);");
    REQUIRE(r.roots.size() == 1);
    auto& n = asIf(r.roots[0]);
    REQUIRE(n.thenChildren.size() == 1);
    REQUIRE(n.elseChildren.empty());
    REQUIRE(asPrim(n.thenChildren[0]).kind == PrimitiveNode::Kind::Sphere);
}

TEST_CASE("Parser:if with brace body", "[parser]") {
    auto r = parse("if (1) { cube([5,5,5]); sphere(r=2); }");
    auto& n = asIf(r.roots[0]);
    REQUIRE(n.thenChildren.size() == 2);
    REQUIRE(n.elseChildren.empty());
}

TEST_CASE("Parser:if-else both branches", "[parser]") {
    auto r = parse("if (0) sphere(r=3); else cube([4,4,4]);");
    auto& n = asIf(r.roots[0]);
    REQUIRE(n.thenChildren.size() == 1);
    REQUIRE(n.elseChildren.size() == 1);
    REQUIRE(asPrim(n.thenChildren[0]).kind == PrimitiveNode::Kind::Sphere);
    REQUIRE(asPrim(n.elseChildren[0]).kind == PrimitiveNode::Kind::Cube);
}

TEST_CASE("Parser:if-else chained", "[parser]") {
    // else branch is itself an if — chaining works naturally
    auto r = parse("if (0) sphere(r=1); else if (1) cube([2,2,2]);");
    auto& outer = asIf(r.roots[0]);
    REQUIRE(outer.elseChildren.size() == 1);
    auto& inner = asIf(outer.elseChildren[0]);
    REQUIRE(inner.thenChildren.size() == 1);
}

TEST_CASE("Parser:if condition is expression", "[parser]") {
    auto r = parse("if (3 > 2) sphere(r=1);");
    REQUIRE(r.roots.size() == 1);
    REQUIRE(std::holds_alternative<IfNode>(*r.roots[0]));
}

// ---------------------------------------------------------------------------
// for loops
// ---------------------------------------------------------------------------
static const ForNode& asFor(const AstNodePtr& n) {
    return std::get<ForNode>(*n);
}

TEST_CASE("Parser:for range [start:end]", "[parser]") {
    auto r = parse("for (i = [0:4]) sphere(r=1);");
    REQUIRE(r.roots.size() == 1);
    auto& f = asFor(r.roots[0]);
    REQUIRE(f.clauses.size() == 1);
    REQUIRE(f.clauses[0].var == "i");
    REQUIRE(std::get<RangeLit>(*f.clauses[0].source).step == nullptr); // implicit step
    REQUIRE(f.children.size() == 1);
}

TEST_CASE("Parser:for range [start:step:end]", "[parser]") {
    auto r = parse("for (i = [0:2:8]) sphere(r=1);");
    auto& f = asFor(r.roots[0]);
    REQUIRE(std::get<RangeLit>(*f.clauses[0].source).step != nullptr);
}

TEST_CASE("Parser:for list", "[parser]") {
    auto r = parse("for (v = [1, 3, 7]) sphere(r=1);");
    auto& f = asFor(r.roots[0]);
    REQUIRE(std::get<VectorLit>(*f.clauses[0].source).elements.size() == 3);
}

TEST_CASE("Parser:for with brace body", "[parser]") {
    auto r = parse("for (i = [0:2]) { cube([5,5,5]); sphere(r=2); }");
    auto& f = asFor(r.roots[0]);
    REQUIRE(f.children.size() == 2);
}

TEST_CASE("Parser:for() with no arguments parses with zero clauses", "[parser][bugfix]") {
    // Real OpenSCAD accepts a bare for() (seen in its own test corpus,
    // for-tests.scad's `for();`) — the argument list is a generic module-call
    // argument list, which is legitimately allowed to be empty. Previously
    // ChiselCAD's parser unconditionally expected an identifier right after
    // '(', so this failed to parse at all and took the whole file down with
    // it. node.clauses stays empty as the sentinel CsgEvaluator::evalFor
    // checks for zero-iterations.
    auto r = parse("for() sphere(r=1);");
    REQUIRE(r.roots.size() == 1);
    auto& f = asFor(r.roots[0]);
    REQUIRE(f.clauses.empty());
    REQUIRE(f.children.size() == 1);
}

TEST_CASE("Parser:multi-variable for() parses one clause per comma-separated binding",
          "[parser][bugfix]") {
    // `for (x = ..., y = ..., z = ...)` — real OpenSCAD's multi-variable
    // for-loop form (seen e.g. in the upstream test corpus's
    // for-nested-tests.scad/mirror-tests.scad/edge-cases.scad). Previously
    // Parser::parseFor only ever parsed a single `var = ...` clause and then
    // unconditionally expected ')', so a second comma-separated clause took
    // the whole file down with a parse error.
    auto r = parse("for (x = [0:3], y = [0:0.5:1], z = [0,2,3]) sphere(1);");
    REQUIRE(r.roots.size() == 1);
    auto& f = asFor(r.roots[0]);
    REQUIRE(f.clauses.size() == 3);
    REQUIRE(f.clauses[0].var == "x");
    REQUIRE(std::holds_alternative<RangeLit>(*f.clauses[0].source));
    REQUIRE(f.clauses[1].var == "y");
    REQUIRE(std::holds_alternative<RangeLit>(*f.clauses[1].source));
    REQUIRE(f.clauses[2].var == "z");
    REQUIRE(std::get<VectorLit>(*f.clauses[2].source).elements.size() == 3);
}

TEST_CASE("Parser:intersection_for parses like for() with isIntersection set",
          "[parser][bugfix]") {
    // intersection_for(i = ...) { ... } previously wasn't recognised as a
    // builtin at all — it fell through to parseModuleCall() looking for a
    // user-defined module named "intersection_for", which doesn't exist, so
    // the whole construct silently produced no geometry (issue #89).
    auto r = parse("intersection_for(i = [0:2]) { translate([i,0,0]) cube(10); }");
    REQUIRE(r.roots.size() == 1);
    auto& f = asFor(r.roots[0]);
    REQUIRE(f.isIntersection == true);
    REQUIRE(f.clauses.size() == 1);
    REQUIRE(f.clauses[0].var == "i");
    REQUIRE(f.children.size() == 1);
}

TEST_CASE("Parser:plain for() is not isIntersection", "[parser]") {
    auto r = parse("for (i = [0:2]) cube(10);");
    auto& f = asFor(r.roots[0]);
    REQUIRE(f.isIntersection == false);
}

TEST_CASE("Parser:assign() parses as the deprecated statement form of let()",
          "[parser][bugfix]") {
    // assign(x = ..., ...) { ... } previously wasn't recognised as a builtin
    // either, for the same reason as intersection_for above — it fell
    // through to an undefined module call named "assign" (issue #89).
    auto r = parse("assign(x = 1, y = x + 1) { cube(y); }");
    REQUIRE(r.roots.size() == 1);
    const auto& letNode = std::get<LetNode>(*r.roots[0]);
    REQUIRE(letNode.bindings.size() == 2);
    REQUIRE(letNode.bindings[0].first == "x");
    REQUIRE(letNode.bindings[1].first == "y");
    REQUIRE(letNode.children.size() == 1);
}

TEST_CASE("Parser:rotate() with no arguments parses", "[parser][bugfix]") {
    // Real OpenSCAD accepts a bare rotate() (seen in the upstream test
    // corpus's rotate-parameters.scad: "rotate() //same as undef").
    // Previously Parser::parseTransform unconditionally called parseExpr()
    // for exactly one required argument, so this failed to parse.
    auto r = parse("rotate() cube(1);");
    REQUIRE(r.roots.size() == 1);
    auto& t = asTrans(r.roots[0]);
    REQUIRE(t.vec == nullptr);
}

TEST_CASE("Parser:rotate(a, v) two-positional-argument form parses", "[parser][bugfix]") {
    // rotate(angle, axis) — real OpenSCAD's arbitrary-axis rotation form
    // (upstream corpus rotate-parameters.scad: "rotate(30,[0,1,0])").
    // Previously unparseable: parseTransform's single parseExpr() consumed
    // just the angle, then expected ')' but found ',' next.
    auto r = parse("rotate(30,[0,1,0]) cube(1);");
    REQUIRE(r.roots.size() == 1);
    auto& t = asTrans(r.roots[0]);
    REQUIRE(t.vec != nullptr);
    REQUIRE(t.axis != nullptr);
}

TEST_CASE("Parser:rotate(v=..., a=...) named-argument form parses in either order",
          "[parser][bugfix]") {
    // Upstream corpus transform-tests.scad: "rotate(v=[-1,0,0], a=45)".
    auto r1 = parse("rotate(v=[-1,0,0], a=45) cube(1);");
    auto& t1 = asTrans(r1.roots[0]);
    REQUIRE(t1.vec != nullptr);
    REQUIRE(t1.axis != nullptr);

    auto r2 = parse("rotate(a=45, v=[-1,0,0]) cube(1);");
    auto& t2 = asTrans(r2.roots[0]);
    REQUIRE(t2.vec != nullptr);
    REQUIRE(t2.axis != nullptr);
}

TEST_CASE("Parser:mirror() with no arguments parses", "[parser][bugfix]") {
    // Upstream corpus scale-mirror2D-3D-tests.scad: "mirror() obj2D();".
    auto r = parse("mirror() cube(1);");
    REQUIRE(r.roots.size() == 1);
    auto& t = asTrans(r.roots[0]);
    REQUIRE(t.vec == nullptr);
}

// ---------------------------------------------------------------------------
// General range-literal expressions (usable outside `for`)
// ---------------------------------------------------------------------------
TEST_CASE("Parser:range literal [start:end] outside for is a RangeLit assignment", "[parser][bugfix]") {
    auto r = parse("x = [0:5];");
    REQUIRE(r.assignments.size() == 1);
    const auto& range = std::get<RangeLit>(*r.assignments[0].value);
    REQUIRE(range.step == nullptr);
    Interpreter interp;
    REQUIRE(interp.evalNumber(*range.start) == Approx(0.0));
    REQUIRE(interp.evalNumber(*range.end) == Approx(5.0));
}

TEST_CASE("Parser:range literal [start:step:end] outside for is a RangeLit assignment", "[parser][bugfix]") {
    auto r = parse("x = [0:2:10];");
    REQUIRE(r.assignments.size() == 1);
    const auto& range = std::get<RangeLit>(*r.assignments[0].value);
    REQUIRE(range.step != nullptr);
    Interpreter interp;
    REQUIRE(interp.evalNumber(*range.step) == Approx(2.0));
    REQUIRE(interp.evalNumber(*range.end) == Approx(10.0));
}

TEST_CASE("Parser:a plain vector literal is still a VectorLit, not a range", "[parser]") {
    auto r = parse("x = [1, 2, 3];");
    REQUIRE(r.assignments.size() == 1);
    const auto& vlit = std::get<VectorLit>(*r.assignments[0].value);
    REQUIRE(vlit.elements.size() == 3);
}

TEST_CASE("Parser:an empty vector literal still parses", "[parser]") {
    auto r = parse("x = [];");
    REQUIRE(r.assignments.size() == 1);
    const auto& vlit = std::get<VectorLit>(*r.assignments[0].value);
    REQUIRE(vlit.elements.empty());
}

TEST_CASE("Parser:range literal as a function argument", "[parser]") {
    auto r = parse("echo([0:3]);");
    REQUIRE(r.roots.size() == 1);
    const auto& call = std::get<ModuleCallNode>(*r.roots[0]);
    REQUIRE(call.args.size() == 1);
    REQUIRE(std::holds_alternative<RangeLit>(*call.args[0].value));
}

// ---------------------------------------------------------------------------
// Function literals: function(params) expr
// ---------------------------------------------------------------------------
TEST_CASE("Parser:function literal assigned to a variable", "[parser][v36]") {
    auto r = parse("f = function(x) x * 2;");
    REQUIRE(r.assignments.size() == 1);
    const auto& lit = std::get<FunctionLit>(*r.assignments[0].value);
    REQUIRE(lit.params.size() == 1);
    REQUIRE(lit.params[0].name == "x");
    REQUIRE(lit.params[0].defaultVal == nullptr);
    REQUIRE(std::holds_alternative<BinaryExpr>(*lit.body));
}

TEST_CASE("Parser:function literal with multiple params and a default value", "[parser][v36]") {
    auto r = parse("f = function(x, y=10) x + y;");
    const auto& lit = std::get<FunctionLit>(*r.assignments[0].value);
    REQUIRE(lit.params.size() == 2);
    REQUIRE(lit.params[0].name == "x");
    REQUIRE(lit.params[0].defaultVal == nullptr);
    REQUIRE(lit.params[1].name == "y");
    REQUIRE(lit.params[1].defaultVal != nullptr);
}

TEST_CASE("Parser:function literal passed directly as a call argument", "[parser][v36]") {
    auto r = parse("y = apply(function(x) x + 1, 10);");
    REQUIRE(r.assignments.size() == 1);
    const auto& call = std::get<FunctionCall>(*r.assignments[0].value);
    REQUIRE(call.args.size() == 2);
    REQUIRE(std::holds_alternative<FunctionLit>(*call.args[0].value));
}

TEST_CASE("Parser:calling a parenthesised function-literal expression directly (IIFE)", "[parser][currying]") {
    auto r = parse("y = (function(x) x + 1)(10);");
    REQUIRE(r.assignments.size() == 1);
    const auto& call = std::get<CallExpr>(*r.assignments[0].value);
    REQUIRE(call.args.size() == 1);
    REQUIRE(std::holds_alternative<FunctionLit>(*call.callee));
}

TEST_CASE("Parser:chained calls on a curried function literal's result", "[parser][currying]") {
    // (function(x) function(y) x + y)(2)(5) — a curried IIFE: the outer
    // call's result (itself a closure) gets called again with (5).
    auto r = parse("jj = (function(x) function(y) x + y)(2)(5);");
    REQUIRE(r.assignments.size() == 1);
    const auto& outerCall = std::get<CallExpr>(*r.assignments[0].value);
    REQUIRE(outerCall.args.size() == 1);
    const auto& innerCall = std::get<CallExpr>(*outerCall.callee);
    REQUIRE(innerCall.args.size() == 1);
    REQUIRE(std::holds_alternative<FunctionLit>(*innerCall.callee));
}

TEST_CASE("Parser:named function definition is unaffected by function-literal parsing", "[parser][v36]") {
    // Statement-level `function name(...) = expr;` must still work exactly
    // as before now that `function` also starts an expression-level literal.
    auto r = parse("function double(x) = x * 2;");
    REQUIRE(r.functionDefs.size() == 1);
    REQUIRE(r.functionDefs[0].name == "double");
}

// ---------------------------------------------------------------------------
// List comprehensions and `each`
// ---------------------------------------------------------------------------
TEST_CASE("Parser:basic list comprehension", "[parser]") {
    auto r = parse("x = [for (i = [0:3]) i * 2];");
    REQUIRE(r.assignments.size() == 1);
    const auto& comp = std::get<ListCompExpr>(*r.assignments[0].value);
    REQUIRE(comp.body->kind == ListCompBody::Kind::For);
    REQUIRE(comp.body->bindings.size() == 1);
    REQUIRE(comp.body->bindings[0].first == "i");
    REQUIRE(std::holds_alternative<RangeLit>(*comp.body->bindings[0].second));
    REQUIRE(comp.body->body->kind == ListCompBody::Kind::Expr);
}

TEST_CASE("Parser:list comprehension with if filter", "[parser]") {
    auto r = parse("x = [for (i = [0:5]) if (i % 2 == 0) i];");
    REQUIRE(r.assignments.size() == 1);
    const auto& comp = std::get<ListCompExpr>(*r.assignments[0].value);
    REQUIRE(comp.body->body->kind == ListCompBody::Kind::If);
    REQUIRE(comp.body->body->thenBody->kind == ListCompBody::Kind::Expr);
    REQUIRE(comp.body->body->elseBody == nullptr);
}

TEST_CASE("Parser:list comprehension with if/else", "[parser]") {
    auto r = parse("x = [for (i = [0:5]) if (i % 2 == 0) i else -i];");
    const auto& comp = std::get<ListCompExpr>(*r.assignments[0].value);
    REQUIRE(comp.body->body->kind == ListCompBody::Kind::If);
    REQUIRE(comp.body->body->elseBody != nullptr);
    REQUIRE(comp.body->body->elseBody->kind == ListCompBody::Kind::Expr);
}

TEST_CASE("Parser:list comprehension with each in the body", "[parser]") {
    auto r = parse("x = [for (i = [0:2]) each [i, i]];");
    const auto& comp = std::get<ListCompExpr>(*r.assignments[0].value);
    REQUIRE(comp.body->body->kind == ListCompBody::Kind::Each);
}

TEST_CASE("Parser:each as a plain list element", "[parser]") {
    auto r = parse("x = [each [1, 2], 3];");
    REQUIRE(r.assignments.size() == 1);
    const auto& vlit = std::get<VectorLit>(*r.assignments[0].value);
    REQUIRE(vlit.elements.size() == 2);
    REQUIRE(vlit.elements[0].isEach == true);
    REQUIRE(vlit.elements[1].isEach == false);
}

TEST_CASE("Parser:a plain vector element defaults to isEach = false", "[parser]") {
    auto r = parse("x = [1, 2, 3];");
    const auto& vlit = std::get<VectorLit>(*r.assignments[0].value);
    for (const auto& elem : vlit.elements)
        REQUIRE(elem.isEach == false);
}

// ---------------------------------------------------------------------------
// Module definitions and calls
// ---------------------------------------------------------------------------
static const ModuleCallNode& asModuleCall(const AstNodePtr& n) {
    return std::get<ModuleCallNode>(*n);
}

TEST_CASE("Parser:module definition stored in moduleDefs", "[parser]") {
    auto r = parse("module my_box(w, h) { cube([w, h, h]); }");
    REQUIRE(r.roots.empty());
    REQUIRE(r.moduleDefs.size() == 1);
    REQUIRE(r.moduleDefs[0].name == "my_box");
    REQUIRE(r.moduleDefs[0].params.size() == 2);
    REQUIRE(r.moduleDefs[0].params[0].name == "w");
    REQUIRE(r.moduleDefs[0].params[1].name == "h");
    REQUIRE(r.moduleDefs[0].body.size() == 1);
}

TEST_CASE("Parser:module definition with a single-statement body (no braces)",
          "[parser][bugfix]") {
    // Real OpenSCAD allows a module body to be one statement with no braces
    // at all — an extremely common one-liner idiom (upstream test corpus:
    // `module obj3D() cylinder(r=1, center=true, $fn=8);`). Previously
    // parseModuleDefCore hard-required a '{' for every module body, which
    // rejected this outright even though every other body (for/if/
    // transform/boolean/...) already accepted it via parseBody().
    auto r = parse("module obj3D() cylinder(r=1, center=true, $fn=8);");
    REQUIRE(r.moduleDefs.size() == 1);
    REQUIRE(r.moduleDefs[0].name == "obj3D");
    REQUIRE(r.moduleDefs[0].body.size() == 1);
    auto& c = asPrim(r.moduleDefs[0].body[0]);
    REQUIRE(c.kind == PrimitiveNode::Kind::Cylinder);
}

TEST_CASE("Parser:module-local variable assignment is kept, not discarded", "[parser][bugfix]") {
    auto r = parse("module box(r) { d = r * 2; cube(d); }");
    REQUIRE(r.moduleDefs.size() == 1);
    const auto& body = r.moduleDefs[0].body;
    REQUIRE(body.size() == 2);
    REQUIRE(asAssign(body[0]).name == "d");
    Interpreter interp;
    interp.setVar("r", Value::fromNumber(3.0));
    REQUIRE(interp.evalNumber(*asAssign(body[0]).value) == Approx(6.0));
    REQUIRE(asPrim(body[1]).kind == PrimitiveNode::Kind::Cube);
}

TEST_CASE("Parser:local variable assignment inside a for-body is kept", "[parser][bugfix]") {
    auto r = parse("for (i = [0:2]) { x = i * 2; cube(x); }");
    REQUIRE(r.roots.size() == 1);
    const auto& forBody = std::get<ForNode>(*r.roots[0]).children;
    REQUIRE(forBody.size() == 2);
    REQUIRE(asAssign(forBody[0]).name == "x");
}

TEST_CASE("Parser:module param with default value", "[parser]") {
    auto r = parse("module pill(r = 2, h = 5) { cylinder(r=r, h=h); }");
    REQUIRE(r.moduleDefs.size() == 1);
    REQUIRE(r.moduleDefs[0].params[0].name == "r");
    REQUIRE(r.moduleDefs[0].params[0].defaultVal != nullptr);
    REQUIRE(r.moduleDefs[0].params[1].name == "h");
}

TEST_CASE("Parser:module call positional args", "[parser]") {
    auto r = parse(
        "module box(w, h) { cube([w, h, h]); }"
        "box(10, 5);"
    );
    REQUIRE(r.moduleDefs.size() == 1);
    REQUIRE(r.roots.size() == 1);
    auto& c = asModuleCall(r.roots[0]);
    REQUIRE(c.name == "box");
    REQUIRE(c.args.size() == 2);
    REQUIRE(c.args[0].name.empty()); // positional
    REQUIRE(c.args[1].name.empty());
}

TEST_CASE("Parser:module call named args", "[parser]") {
    auto r = parse(
        "module pill(r, h) { cylinder(r=r, h=h); }"
        "pill(h = 10, r = 3);"
    );
    REQUIRE(r.roots.size() == 1);
    auto& c = asModuleCall(r.roots[0]);
    REQUIRE(c.args.size() == 2);
    REQUIRE(c.args[0].name == "h");
    REQUIRE(c.args[1].name == "r");
}

TEST_CASE("Parser:multiple module defs", "[parser]") {
    auto r = parse(
        "module a() { sphere(r=1); }"
        "module b() { cube([2,2,2]); }"
        "a(); b();"
    );
    REQUIRE(r.moduleDefs.size() == 2);
    REQUIRE(r.roots.size() == 2);
}

// ---------------------------------------------------------------------------
// Error recovery
// ---------------------------------------------------------------------------
TEST_CASE("Parser:recovers from missing paren", "[parser]") {
    Lexer lexer("cube [10,10,10];"); // missing ( before [
    auto tokens = lexer.tokenize();
    Parser parser(std::move(tokens));
    auto r = parser.parse();
    REQUIRE(parser.hasErrors());
    // Should still produce a node (partial parse)
    // The important thing is it doesn't crash or hang
}

// ---------------------------------------------------------------------------
// Tier 4 — 2-D primitives and extrusions
// ---------------------------------------------------------------------------
static const ExtrusionNode& asExtrude(const AstNodePtr& n) {
    return std::get<ExtrusionNode>(*n);
}

TEST_CASE("Parser:square positional vector", "[parser]") {
    auto r = parse("square([10, 5]);");
    REQUIRE(r.roots.size() == 1);
    const auto& p = asPrim(r.roots[0]);
    REQUIRE(p.kind == PrimitiveNode::Kind::Square2D);
    REQUIRE(p.params.count("size") == 1);
}

TEST_CASE("Parser:square named size scalar", "[parser]") {
    auto r = parse("square(size=8);");
    REQUIRE(r.roots.size() == 1);
    const auto& p = asPrim(r.roots[0]);
    REQUIRE(p.kind == PrimitiveNode::Kind::Square2D);
    REQUIRE(p.params.count("size") == 1);
}

TEST_CASE("Parser:circle named r", "[parser]") {
    auto r = parse("circle(r=5);");
    REQUIRE(r.roots.size() == 1);
    const auto& p = asPrim(r.roots[0]);
    REQUIRE(p.kind == PrimitiveNode::Kind::Circle2D);
    REQUIRE(paramVal(p, "r") == Approx(5.0));
}

TEST_CASE("Parser:circle positional radius", "[parser]") {
    auto r = parse("circle(3);");
    const auto& p = asPrim(r.roots[0]);
    REQUIRE(p.kind == PrimitiveNode::Kind::Circle2D);
    REQUIRE(paramVal(p, "r") == Approx(3.0));
}

TEST_CASE("Parser:multiple positional args indexed distinctly", "[parser]") {
    auto r = parse("cylinder(10, 5);");
    const auto& p = asPrim(r.roots[0]);
    REQUIRE(p.kind == PrimitiveNode::Kind::Cylinder);
    REQUIRE(paramVal(p, "h") == Approx(10.0));
    REQUIRE(paramVal(p, "r1") == Approx(5.0));
}

TEST_CASE("Parser:polygon with points", "[parser]") {
    auto r = parse("polygon(points=[[0,0],[10,0],[5,8]]);");
    REQUIRE(r.roots.size() == 1);
    const auto& p = asPrim(r.roots[0]);
    REQUIRE(p.kind == PrimitiveNode::Kind::Polygon2D);
    REQUIRE(p.params.count("points") == 1);
}

TEST_CASE("Parser:polygon with a positional (unnamed) points list of any length",
          "[parser][bugfix]") {
    // parseParamList's generic "positional vector [x,y,z]" case (used by
    // cube/square/etc.) assumed a bracketed positional argument was a
    // <=3-element x/y/z triple and decomposed it into "x"/"y"/"z" keys —
    // completely wrong for polygon()'s positional points list, which
    // CsgEvaluator needs intact under the "points" key. A 3-point polygon
    // silently ended up with no "points" key at all (points landed under
    // "x"/"y"/"z" instead, never read); a 4+ point polygon (the overwhelming
    // common case — upstream test corpus's scale-mirror2D-3D-tests.scad
    // uses a 4-point positional polygon) failed to parse outright, since the
    // old loop's hardcoded 3-element cap left a dangling ',' where ']' was
    // expected.
    auto r3 = parse("polygon([[0,0],[10,0],[5,8]]);");
    const auto& p3 = asPrim(r3.roots[0]);
    REQUIRE(p3.params.count("points") == 1);

    auto r4 = parse("polygon([[-0.5,-0.5],[1,-0.5],[1,1],[-0.5,0.5]]);");
    REQUIRE(r4.roots.size() == 1);
    const auto& p4 = asPrim(r4.roots[0]);
    REQUIRE(p4.kind == PrimitiveNode::Kind::Polygon2D);
    REQUIRE(p4.params.count("points") == 1);
    Interpreter interp;
    Value pts = interp.evaluate(*p4.params.at("points"));
    REQUIRE(pts.isVector());
    REQUIRE(pts.asVec().size() == 4);
}

TEST_CASE("Parser:polygon with positional points and paths", "[parser][bugfix]") {
    // polygon(points, paths, convexity) — real OpenSCAD's declared
    // positional argument order; the third (convexity) is a preview-only
    // hint, parsed and discarded like render()'s.
    auto r = parse("polygon([[0,0],[1,0],[1,1],[0,1]], [[0,1,2,3]], 4);");
    const auto& p = asPrim(r.roots[0]);
    REQUIRE(p.params.count("points") == 1);
    REQUIRE(p.params.count("paths") == 1);
}

TEST_CASE("Parser:linear_extrude with height", "[parser]") {
    auto r = parse("linear_extrude(height=10) { circle(r=5); }");
    REQUIRE(r.roots.size() == 1);
    const auto& e = asExtrude(r.roots[0]);
    REQUIRE(e.kind == ExtrusionNode::Kind::Linear);
    REQUIRE(e.params.count("height") == 1);
    REQUIRE(e.children.size() == 1);
}

TEST_CASE("Parser:linear_extrude positional height", "[parser]") {
    auto r = parse("linear_extrude(15) square([4,4]);");
    const auto& e = asExtrude(r.roots[0]);
    REQUIRE(e.kind == ExtrusionNode::Kind::Linear);
    REQUIRE(e.params.count("_pos0") == 1);
    REQUIRE(e.children.size() == 1);
}

TEST_CASE("Parser:rotate_extrude with angle", "[parser]") {
    auto r = parse("rotate_extrude(angle=180) circle(r=3);");
    REQUIRE(r.roots.size() == 1);
    const auto& e = asExtrude(r.roots[0]);
    REQUIRE(e.kind == ExtrusionNode::Kind::Rotate);
    REQUIRE(e.params.count("angle") == 1);
    REQUIRE(e.children.size() == 1);
}

TEST_CASE("Parser:linear_extrude with twist and center", "[parser]") {
    auto r = parse("linear_extrude(height=20, twist=90, center=true) square([5,5]);");
    const auto& e = asExtrude(r.roots[0]);
    REQUIRE(e.params.count("height") == 1);
    REQUIRE(e.params.count("twist")  == 1);
    REQUIRE(e.params.count("center") == 1);
}

// ---------------------------------------------------------------------------
// offset()
// ---------------------------------------------------------------------------
static const OffsetNode& asOffset(const AstNodePtr& n) {
    return std::get<OffsetNode>(*n);
}

TEST_CASE("Parser:offset with rounded radius", "[parser]") {
    auto r = parse("offset(r=2) circle(r=5);");
    REQUIRE(r.roots.size() == 1);
    const auto& o = asOffset(r.roots[0]);
    REQUIRE(o.params.count("r") == 1);
    REQUIRE(o.children.size() == 1);

    Interpreter interp;
    REQUIRE(interp.evalNumber(*o.params.at("r")) == Approx(2.0));
}

TEST_CASE("Parser:offset with delta and chamfer", "[parser]") {
    auto r = parse("offset(delta=1, chamfer=true) square([10,10]);");
    const auto& o = asOffset(r.roots[0]);
    REQUIRE(o.params.count("delta")   == 1);
    REQUIRE(o.params.count("chamfer") == 1);

    Interpreter interp;
    REQUIRE(interp.evalNumber(*o.params.at("delta")) == Approx(1.0));
    Value cv = interp.evaluate(*o.params.at("chamfer"));
    REQUIRE(bool(cv) == true);
}

TEST_CASE("Parser:offset wraps multiple children", "[parser]") {
    auto r = parse("offset(r=-1) { square([5,5]); circle(r=3); }");
    const auto& o = asOffset(r.roots[0]);
    REQUIRE(o.children.size() == 2);
}

// ---------------------------------------------------------------------------
// projection()
// ---------------------------------------------------------------------------
static const ProjectionNode& asProjection(const AstNodePtr& n) {
    return std::get<ProjectionNode>(*n);
}

TEST_CASE("Parser:projection defaults with no args", "[parser]") {
    auto r = parse("projection() cube([2,2,2]);");
    REQUIRE(r.roots.size() == 1);
    const auto& p = asProjection(r.roots[0]);
    REQUIRE(p.params.count("cut") == 0);
    REQUIRE(p.children.size() == 1);
}

TEST_CASE("Parser:projection with cut=true", "[parser]") {
    auto r = parse("projection(cut = true) sphere(r=5);");
    const auto& p = asProjection(r.roots[0]);
    REQUIRE(p.params.count("cut") == 1);

    Interpreter interp;
    Value cv = interp.evaluate(*p.params.at("cut"));
    REQUIRE(bool(cv) == true);
}

TEST_CASE("Parser:projection wraps multiple children", "[parser]") {
    auto r = parse("projection() { cube([2,2,2]); sphere(r=1); }");
    const auto& p = asProjection(r.roots[0]);
    REQUIRE(p.children.size() == 2);
}

// ---------------------------------------------------------------------------
// include<>/use<> — the Parser only records these; SourceLoader (tested
// separately in test_source_loader.cpp) resolves them against the filesystem.
// ---------------------------------------------------------------------------
TEST_CASE("Parser:include records path and kind", "[parser][tier-e]") {
    auto r = parse("include <shapes.scad>\ncube(1);");
    REQUIRE(r.includes.size() == 1);
    REQUIRE(r.includes[0].kind == IncludeStmt::Kind::Include);
    REQUIRE(r.includes[0].path == "shapes.scad");
    // The geometry statement after it still parses normally.
    REQUIRE(r.roots.size() == 1);
}

TEST_CASE("Parser:use records path and kind", "[parser][tier-e]") {
    auto r = parse("use <lib.scad>");
    REQUIRE(r.includes.size() == 1);
    REQUIRE(r.includes[0].kind == IncludeStmt::Kind::Use);
    REQUIRE(r.includes[0].path == "lib.scad");
}

TEST_CASE("Parser:multiple include/use directives keep source order", "[parser][tier-e]") {
    auto r = parse("include <a.scad>\nuse <b.scad>\ninclude <c.scad>");
    REQUIRE(r.includes.size() == 3);
    REQUIRE(r.includes[0].path == "a.scad");
    REQUIRE(r.includes[1].path == "b.scad");
    REQUIRE(r.includes[2].path == "c.scad");
    REQUIRE(r.includes[0].kind == IncludeStmt::Kind::Include);
    REQUIRE(r.includes[1].kind == IncludeStmt::Kind::Use);
    REQUIRE(r.includes[2].kind == IncludeStmt::Kind::Include);
}

TEST_CASE("Parser:include missing path is a parse error", "[parser][tier-e]") {
    Lexer lexer("include ;");
    auto tokens = lexer.tokenize();
    Parser parser(std::move(tokens));
    parser.parse();
    REQUIRE(parser.hasErrors());
}

TEST_CASE("Parser:include records position for splicing", "[parser][tier-e]") {
    auto r = parse("x = 1;\ninclude <lib.scad>\ny = 2;");
    REQUIRE(r.includes.size() == 1);
    // One assignment (x=1) existed before the include; the second (y=2)
    // comes after — SourceLoader relies on this to splice at the right spot.
    REQUIRE(r.includes[0].assignIndex == 1);
}

TEST_CASE("Parser:include inside a block is a parse error, not silently dropped", "[parser][tier-e]") {
    Lexer lexer("union() { include <bar.scad>; cube(1); }");
    auto tokens = lexer.tokenize();
    Parser parser(std::move(tokens));
    auto r = parser.parse();
    REQUIRE(parser.hasErrors());
    // The rest of the block still parses: the enclosing union() with its cube().
    REQUIRE(r.roots.size() == 1);
    const auto& u = std::get<BooleanNode>(*r.roots[0]);
    REQUIRE(u.children.size() == 1);
}

// ---------------------------------------------------------------------------
// Diagnostics for otherwise-silent parse gaps
// ---------------------------------------------------------------------------
TEST_CASE("Parser:unrecognized top-level statement reports an error", "[parser]") {
    // A bare identifier not followed by '(' or '=' is not a valid statement
    // and must not be silently skipped.
    Lexer lexer("y;");
    auto tokens = lexer.tokenize();
    Parser parser(std::move(tokens));
    auto r = parser.parse();
    REQUIRE(parser.hasErrors());
    REQUIRE(r.roots.empty());
}

TEST_CASE("Parser:numeric token as a named-param name is a parse error", "[parser]") {
    // `3=5` must not be silently accepted as a named param keyed "3".
    Lexer lexer("cube(3=5);");
    auto tokens = lexer.tokenize();
    Parser parser(std::move(tokens));
    parser.parse();
    REQUIRE(parser.hasErrors());
}

TEST_CASE("Parser:keyword-named param still parses as a named param", "[parser]") {
    // Regression guard: the numeric-token fix must not break keyword-named
    // params like 'scale=' (a keyword token, not Number/String).
    auto r = parse("linear_extrude(height=5, scale=2) square(1);");
    REQUIRE(r.roots.size() == 1);
}

// ---------------------------------------------------------------------------
// v3 Phase 2: CSG modifier characters (# % ! *)
// ---------------------------------------------------------------------------
TEST_CASE("Parser:each modifier character tags the following primitive", "[parser]") {
    REQUIRE((asPrim(parse("#cube(1);").roots[0]).modifiers & ModHighlight) != 0);
    REQUIRE((asPrim(parse("%cube(1);").roots[0]).modifiers & ModBackground) != 0);
    REQUIRE((asPrim(parse("*cube(1);").roots[0]).modifiers & ModDisable) != 0);
    REQUIRE((asPrim(parse("!cube(1);").roots[0]).modifiers & ModRoot) != 0);
}

TEST_CASE("Parser:no modifier characters means modifiers is ModNone", "[parser]") {
    REQUIRE(asPrim(parse("cube(1);").roots[0]).modifiers == ModNone);
}

TEST_CASE("Parser:stacked modifier characters combine into one bitmask", "[parser]") {
    auto mods = asPrim(parse("#!cube(1);").roots[0]).modifiers;
    REQUIRE((mods & ModHighlight) != 0);
    REQUIRE((mods & ModRoot) != 0);
    REQUIRE((mods & ModBackground) == 0);
    REQUIRE((mods & ModDisable) == 0);
}

TEST_CASE("Parser:modifier character tags a boolean/group node", "[parser]") {
    auto r = parse("%union() { cube(1); sphere(1); }");
    REQUIRE((asBool(r.roots[0]).modifiers & ModBackground) != 0);
}

TEST_CASE("Parser:modifier character tags a transform node", "[parser]") {
    auto r = parse("#translate([1,0,0]) cube(1);");
    REQUIRE((asTrans(r.roots[0]).modifiers & ModHighlight) != 0);
}

TEST_CASE("Parser:modifier character works on a statement nested in a block", "[parser]") {
    auto r = parse("union() { *cube(1); sphere(1); }");
    const auto& u = asBool(r.roots[0]);
    REQUIRE(u.children.size() == 2);
    REQUIRE((asPrim(u.children[0]).modifiers & ModDisable) != 0);
    REQUIRE(asPrim(u.children[1]).modifiers == ModNone);
}

TEST_CASE("Parser:percent/star/bang still work as expression operators", "[parser]") {
    // These characters only mean CSG modifiers at statement-start;
    // parseNode() never fires mid-expression, so ordinary arithmetic/
    // logical-not usage inside a param expression must be unaffected.
    auto r = parse("x = 5 % 2;\ny = 3 * 4;\nz = !true;");
    REQUIRE(r.assignments.size() == 3);
}

// ---------------------------------------------------------------------------
// Regression (PR #69 review): a modifier-prefixed *assignment* must not
// silently reroute through result.roots — it has to stay on the same
// hoisted result.assignments path as a plain top-level assignment, since
// mixing the two paths broke "last assignment wins" ordering. OpenSCAD's
// grammar doesn't allow modifiers on assignments at all, so this is also a
// parse error.
// ---------------------------------------------------------------------------
TEST_CASE("Parser:modifier before a top-level assignment is a parse error and still hoists", "[parser]") {
    Lexer lexer("#x = 2;");
    auto tokens = lexer.tokenize();
    Parser parser(std::move(tokens));
    auto r = parser.parse();
    REQUIRE(parser.hasErrors());
    // Must land in result.assignments (hoisted), not result.roots.
    REQUIRE(r.roots.empty());
    REQUIRE(r.assignments.size() == 1);
    REQUIRE(r.assignments[0].name == "x");
}

TEST_CASE("Parser:modifier-prefixed and plain top-level assignments hoist in file order", "[parser]") {
    // Regression for the exact scenario from the review comment: without the
    // fix, `#x = 2;` took a different (non-hoisted) path than `x = 1;`, so
    // the interpreter saw x=2 last instead of x=1 (file-order last-write).
    Lexer lexer("#x = 2;\nx = 1;\ncube(x);");
    auto tokens = lexer.tokenize();
    Parser parser(std::move(tokens));
    auto r = parser.parse();
    REQUIRE(parser.hasErrors()); // the '#' itself is still diagnosed
    REQUIRE(r.assignments.size() == 2);
    REQUIRE(r.roots.size() == 1); // just the cube — no phantom assignment root

    Interpreter interp;
    interp.loadAssignments(r);
    REQUIRE(interp.getVar("x").asNumber() == Approx(1.0)); // last one in file order wins
}

TEST_CASE("Parser:modifier before a nested (block-scoped) assignment is a parse error", "[parser]") {
    Lexer lexer("union() { #x = 2; sphere(1); }");
    auto tokens = lexer.tokenize();
    Parser parser(std::move(tokens));
    auto r = parser.parse();
    REQUIRE(parser.hasErrors());
    REQUIRE(r.roots.size() == 1);
    const auto& u = asBool(r.roots[0]);
    REQUIRE(u.children.size() == 2);
    REQUIRE(asAssign(u.children[0]).name == "x");
    REQUIRE(asAssign(u.children[0]).modifiers == ModNone); // rejected, not silently tagged
}

// ---------------------------------------------------------------------------
// v3.5 deferred item: builtin module/function names (cube, translate, scale,
// ...) are not reserved lexer keywords, so a script can use one as an
// ordinary variable/parameter/loop-variable name — matching real OpenSCAD,
// where builtins and variables live in separate namespaces.
// ---------------------------------------------------------------------------
TEST_CASE("Parser:builtin primitive name usable as a top-level variable", "[parser]") {
    auto r = parse("cube = 5;\nsphere(cube);");
    REQUIRE(r.assignments.size() == 1);
    REQUIRE(r.assignments[0].name == "cube");
    REQUIRE(r.roots.size() == 1);
    const auto& p = asPrim(r.roots[0]);
    REQUIRE(p.kind == PrimitiveNode::Kind::Sphere);

    Interpreter interp;
    interp.loadAssignments(r);
    REQUIRE(interp.getVar("cube").asNumber() == Approx(5.0));
    REQUIRE(interp.evalNumber(*p.params.at("r")) == Approx(5.0));
}

TEST_CASE("Parser:builtin transform name usable as a variable, still callable as a transform", "[parser]") {
    // 'scale' is both a variable (assigned above) and a module invocation
    // (translate(...)) below — separate namespaces, exactly like OpenSCAD.
    auto r = parse("scale = 2;\ntranslate([scale, 0, 0]) cube(1);");
    REQUIRE(r.assignments.size() == 1);
    REQUIRE(r.assignments[0].name == "scale");
    REQUIRE(r.roots.size() == 1);
    const auto& t = asTrans(r.roots[0]);
    REQUIRE(t.kind == TransformNode::Kind::Translate);
    REQUIRE(t.children.size() == 1);

    Interpreter interp;
    interp.loadAssignments(r);
    const auto& vlit = std::get<VectorLit>(*t.vec);
    REQUIRE(interp.evalNumber(*vlit.elements[0].value) == Approx(2.0));
}

TEST_CASE("Parser:module parameter named after a builtin transform", "[parser]") {
    auto r = parse("module box(scale) { cylinder(h=scale, r=1); }\nbox(3);");
    REQUIRE(r.moduleDefs.size() == 1);
    REQUIRE(r.moduleDefs[0].params.size() == 1);
    REQUIRE(r.moduleDefs[0].params[0].name == "scale");
    REQUIRE(r.roots.size() == 1);
    auto& c = asModuleCall(r.roots[0]);
    REQUIRE(c.name == "box");
}

TEST_CASE("Parser:for-loop variable named after a builtin primitive", "[parser]") {
    auto r = parse("for (cube = [0:2]) { translate([cube, 0, 0]) sphere(1); }");
    REQUIRE(r.roots.size() == 1);
    const auto& f = asFor(r.roots[0]);
    REQUIRE(f.clauses[0].var == "cube");
}

TEST_CASE("Parser:let binding named after a builtin boolean op", "[parser]") {
    auto r = parse("let(union = 4) sphere(union);");
    REQUIRE(r.roots.size() == 1);
    const auto& letNode = std::get<LetNode>(*r.roots[0]);
    REQUIRE(letNode.bindings.size() == 1);
    REQUIRE(letNode.bindings[0].first == "union");
    REQUIRE(letNode.children.size() == 1);
}

TEST_CASE("Parser:let statement binding a $special variable", "[parser][bugfix]") {
    // let($fn=...) { ... } previously failed with "expected variable name"
    // — parseLetNode only accepted TokenKind::Ident, not SpecialVar, the
    // same gap parseLetExpr had (see the matching Interp test).
    auto r = parse("let($fn = 64) sphere(1);");
    REQUIRE(r.roots.size() == 1);
    const auto& letNode = std::get<LetNode>(*r.roots[0]);
    REQUIRE(letNode.bindings.size() == 1);
    REQUIRE(letNode.bindings[0].first == "$fn");
    REQUIRE(letNode.children.size() == 1);
}

TEST_CASE("Parser:module definition with a $special parameter", "[parser][bugfix]") {
    // module m($b) { ... } previously failed with "expected parameter name"
    // — same gap as let($x=...), this time in parseModuleDefCore's
    // parameter list. Found via OpenSCAD's own variable-scope-tests.scad
    // corpus file (a "user-defined special variables as parameter" test).
    auto r = parse("module m($b) { echo($b); }");
    REQUIRE(r.moduleDefs.size() == 1);
    REQUIRE(r.moduleDefs[0].params.size() == 1);
    REQUIRE(r.moduleDefs[0].params[0].name == "$b");
}

TEST_CASE("Parser:function definition with a $special parameter", "[parser][bugfix]") {
    auto r = parse("function f($b) = $b * 2;");
    REQUIRE(r.functionDefs.size() == 1);
    REQUIRE(r.functionDefs[0].params.size() == 1);
    REQUIRE(r.functionDefs[0].params[0].name == "$b");
}

TEST_CASE("Parser:nested module definition inside another module's body", "[parser][bugfix]") {
    // module xxx() { ... } nested inside module test() { ... } previously
    // fell through parseNodeInner's default case and got silently
    // synchronize()'d away — found via OpenSCAD's own
    // parent_module-tests.scad/redefinition.scad corpus files.
    auto r = parse("module test() { module xxx() { echo(\"x\"); } xxx(); }");
    REQUIRE(r.moduleDefs.size() == 1);
    REQUIRE(r.moduleDefs[0].name == "test");
    REQUIRE(r.moduleDefs[0].body.size() == 2);
    const auto& localDef = std::get<LocalModuleDefStmt>(*r.moduleDefs[0].body[0]);
    REQUIRE(localDef.def.name == "xxx");
}

TEST_CASE("Parser:nested function definition inside a module's body", "[parser][bugfix]") {
    auto r = parse("module test() { function double(x) = x * 2; echo(double(1)); }");
    REQUIRE(r.moduleDefs.size() == 1);
    REQUIRE(r.moduleDefs[0].body.size() == 2);
    const auto& localDef = std::get<LocalFunctionDefStmt>(*r.moduleDefs[0].body[0]);
    REQUIRE(localDef.def.name == "double");
    REQUIRE(localDef.def.params.size() == 1);
}

TEST_CASE("Parser:named module-call argument named after a builtin transform", "[parser]") {
    // Previously 'scale=' here would fail to parse as a named argument
    // because 'scale' lexed as TokenKind::Scale, not Ident.
    auto r = parse("module box(scale) { cube(scale); }\nbox(scale = 4);");
    REQUIRE(r.roots.size() == 1);
    auto& c = asModuleCall(r.roots[0]);
    REQUIRE(c.args.size() == 1);
    REQUIRE(c.args[0].name == "scale");
}

TEST_CASE("Parser:$special = expr accepted as a named module-call argument", "[parser][v37]") {
    // Previously a $-prefixed name in a generic module-call argument list
    // (as opposed to a builtin primitive's dedicated param parser) wasn't
    // recognized as a named arg at all: the parser tried to parse `$fn` as a
    // positional expression, then choked on the following `=`, cascading
    // into a parse-error storm for the rest of the file — found via a
    // corpus comparison against OpenSCAD's own test suite (see
    // docs/roadmap.md v3.7).
    auto r = parse("module m(x) { echo(x); }\nm($fn = 64, 1);");
    REQUIRE(r.roots.size() == 1);
    auto& c = asModuleCall(r.roots[0]);
    REQUIRE(c.args.size() == 2);
    REQUIRE(c.args[0].name == "$fn");
    REQUIRE(c.args[1].name.empty());
}

TEST_CASE("Parser:$special = expr accepted as a named function-call argument", "[parser][v37]") {
    auto r = parse("function f(x) = x;\ny = f($fn = 64, 1);");
    REQUIRE(r.assignments.size() == 1);
    auto& fc = std::get<FunctionCall>(*r.assignments[0].value);
    REQUIRE(fc.args.size() == 2);
    REQUIRE(fc.args[0].name == "$fn");
}

// ---------------------------------------------------------------------------
// assert()/echo() as chainable expressions (issue #109)
// ---------------------------------------------------------------------------
TEST_CASE("Parser:assert(...) expression takes everything to its right as its body",
          "[parser][issue109]") {
    auto r = parse("function f(x) = assert(x > 0, \"must be positive\") x * 2 + 1;");
    REQUIRE(r.functionDefs.size() == 1);
    auto& a = std::get<AssertExpr>(*r.functionDefs[0].body);
    REQUIRE(a.args.size() == 2);
    REQUIRE(a.body);
    REQUIRE(std::get<BinaryExpr>(*a.body).op == BinaryExpr::Op::Add);
}

TEST_CASE("Parser:echo(...) expression keeps argument names and chains", "[parser][issue109]") {
    auto r = parse("y = echo(\"v\", n = 3) assert(true) let(a = 1) a ? 2 : 3;");
    REQUIRE(r.assignments.size() == 1);
    auto& e = std::get<EchoExpr>(*r.assignments[0].value);
    REQUIRE(e.args.size() == 2);
    REQUIRE(e.args[0].name.empty());
    REQUIRE(e.args[1].name == "n");
    auto& a = std::get<AssertExpr>(*e.body);
    auto& l = std::get<LetExpr>(*a.body);
    REQUIRE(std::holds_alternative<TernaryExpr>(*l.body));
}

TEST_CASE("Parser:assert/echo expression body is optional", "[parser][issue109]") {
    auto r = parse("a = assert(true); b = [echo(1), 2]; c = true ? assert(true) : (echo(2));");
    REQUIRE(r.assignments.size() == 3);
    REQUIRE_FALSE(std::get<AssertExpr>(*r.assignments[0].value).body);
    auto& vec = std::get<VectorLit>(*r.assignments[1].value);
    REQUIRE(vec.elements.size() == 2);
    REQUIRE_FALSE(std::get<EchoExpr>(*vec.elements[0].value).body);
    auto& t = std::get<TernaryExpr>(*r.assignments[2].value);
    REQUIRE_FALSE(std::get<AssertExpr>(*t.then).body);
    REQUIRE_FALSE(std::get<EchoExpr>(*t.else_).body);
}

TEST_CASE("Parser:a bracket, paren or minus after assert(...) starts its body",
          "[parser][issue109]") {
    auto r = parse("a = assert(true)[1, 2]; b = assert(true)(7); c = assert(true) -4;");
    REQUIRE(r.assignments.size() == 3);
    auto body = [&](std::size_t i) -> const ExprNode& {
        return *std::get<AssertExpr>(*r.assignments[i].value).body;
    };
    REQUIRE(std::holds_alternative<VectorLit>(body(0)));
    REQUIRE(std::holds_alternative<NumberLit>(body(1)));
    REQUIRE(std::holds_alternative<UnaryExpr>(body(2)));
}

TEST_CASE("Parser:statement-form echo/assert still parse as module calls", "[parser][issue109]") {
    auto r = parse("echo(\"a\"); assert(true, \"b\");");
    REQUIRE(r.roots.size() == 2);
    REQUIRE(asModuleCall(r.roots[0]).name == "echo");
    REQUIRE(asModuleCall(r.roots[1]).name == "assert");
}

TEST_CASE("Parser:a $special assignment inside a block is kept as a statement",
          "[parser][issue121]") {
    // Previously dropped without a diagnostic.
    auto r = parse("union() { $fn = 9; cube(1); $k = 2; }");
    REQUIRE(r.roots.size() == 1);
    const auto& children = std::get<BooleanNode>(*r.roots[0]).children;
    REQUIRE(children.size() == 3);
    REQUIRE(asAssign(children[0]).name == "$fn");
    REQUIRE(asAssign(children[2]).name == "$k");
    REQUIRE(r.assignments.empty()); // block-local, not file scope
}

TEST_CASE("Parser:an unclosed or modified bare block is an error", "[parser][issue132]") {
    for (const char* src : {"{ cube(1);", "module m() { { cube(1); }", "#{ cube(1); }"}) {
        INFO(src);
        Lexer lexer(src);
        Parser parser(lexer.tokenize());
        parser.parse();
        CHECK(parser.hasErrors());
    }
}

TEST_CASE("Parser:a transform warns about arguments it ignores", "[parser][issue131]") {
    auto warnings = [](const char* src) {
        Lexer lexer(src);
        Parser parser(lexer.tokenize());
        parser.parse();
        CHECK_FALSE(parser.hasErrors());
        std::vector<std::string> out;
        for (const auto& d : parser.diagnostics())
            if (d.level == DiagLevel::Warning)
                out.push_back(d.message);
        return out;
    };
    using Warnings = std::vector<std::string>;
    CHECK(warnings("translate([1,0,0], [5,5,5]) cube(1);") ==
          Warnings{"Too many unnamed arguments supplied to translate()"});
    CHECK(warnings("rotate(1, [0,0,1], 3) cube(1);") ==
          Warnings{"Too many unnamed arguments supplied to rotate()"});
    CHECK(warnings("translate(V = [1,2,3]) cube(1);") ==
          Warnings{"variable V not specified as parameter of translate()"});
    CHECK(warnings("rotate(a = 1, v = [0,0,1], $fn = 6) cube(1);").empty());
    CHECK(warnings("multmatrix(m = [[1]]) cube(1);").empty());
    CHECK(warnings("offset(1, 2) square(1);") ==
          Warnings{"Too many unnamed arguments supplied to offset()"});
    CHECK(warnings("offset(radius = 1) square(1);") ==
          Warnings{"variable radius not specified as parameter of offset()"});
    CHECK(warnings("offset(1, delta = 1, chamfer = true, $fn = 6) square(1);").empty());
}

TEST_CASE("Parser:a list comprehension clause is only valid in a list", "[parser][issue108]") {
    // Syntax errors in OpenSCAD 2021.01 as well.
    for (const char* src : {"x = [(for (i=[1,2]) i)];", "x = for (i=[1,2]) i;",
                            "x = [for (i=0; i<2) i];", "x = [for (i=[1,2]) i : 5];"}) {
        INFO(src);
        Lexer lexer(src);
        Parser parser(lexer.tokenize());
        parser.parse();
        CHECK(parser.hasErrors());
    }
}

TEST_CASE("Parser:definitions are only allowed in a module's body", "[parser][issue146]") {
    auto errors = [](const std::string& src) {
        INFO(src);
        Lexer lexer(src);
        Parser parser(lexer.tokenize());
        parser.parse();
        std::vector<std::string> out;
        for (const auto& d : parser.diagnostics())
            if (d.level == DiagLevel::Error)
                out.push_back(d.message);
        return out;
    };
    const std::string rest =
        " definitions are only allowed at file scope or directly in a module's body";
    for (const char* block : {"union()", "group()", "translate([1,0,0])", "if (true)",
                              "if (false) {} else", "for (i=[0:1])", "let (a=1)", "user()",
                              "color(\"red\")", "linear_extrude(1)", "offset(1)", "cube(1)"}) {
        INFO(block);
        const std::string mod = std::string(block) + " { module a() cube(2); a(); }";
        const std::string fun = std::string(block) + " { function f() = 2; cube(f()); }";
        CHECK(errors(mod) == std::vector{"module" + rest});
        CHECK(errors(fun) == std::vector{"function" + rest});
        CHECK(errors("module m() { " + mod + " }") == std::vector{"module" + rest});
    }
    CHECK(errors("union() { { module a() cube(2); } }") == std::vector{"module" + rest});

    for (const char* src :
         {"module m() { module a() cube(2); function f() = 1; a(); }", "module m() module a() cube(2);",
          "module m() { { module a() cube(2); } a(); }", "{ module a() cube(2); } a();",
          "module m() { union() cube(1); module a() cube(2); }",
          "module m() { module a() { module b() cube(1); b(); } a(); }"})
        CHECK(errors(src).empty());
}

// ---------------------------------------------------------------------------
// Builtin modules (issue #144)
// ---------------------------------------------------------------------------
TEST_CASE("Parser:echo, assert and for can't be redefined", "[parser][issue144]") {
    for (const char* src : {"module echo() {}", "module assert(a) cube(1);", "module for() {}",
                            "module m() { module echo() {} }"}) {
        INFO(src);
        Lexer lexer(src);
        Parser parser(lexer.tokenize());
        parser.parse();
        CHECK(parser.hasErrors());
    }
}

TEST_CASE("Parser:a builtin's arguments need commas between them", "[parser][issue144]") {
    for (const char* src : {"cube(1 center = true);", "translate([1, 0, 0] 2) cube(1);"}) {
        INFO(src);
        Lexer lexer(src);
        Parser parser(lexer.tokenize());
        parser.parse();
        CHECK(parser.hasErrors());
    }
}

TEST_CASE("Parser:values without a variable name", "[parser][issue153]") {
    auto levels = [](const std::string& src) {
        Lexer lexer(src);
        Parser parser(lexer.tokenize());
        parser.parse();
        std::vector<DiagLevel> out;
        for (const auto& d : parser.diagnostics())
            out.push_back(d.level);
        return out;
    };
    for (const char* src : {"for (5) cube(1);", "let (5) cube(1);", "intersection_for(5) cube(1);",
                            "assign(5) cube(1);", "x = let (5) 1;", "x = [for (5) 1];"}) {
        INFO(src);
        CHECK(levels(src) == std::vector{DiagLevel::Warning});
    }
    // Mistakes that aren't just a missing name.
    for (const char* src : {"for (i in [1,2]) cube(1);", "for (i [1:2]) cube(1);",
                            "for (i = [1:3] j = [1:2]) cube(1);", "x = [,1];"}) {
        INFO(src);
        const auto found = levels(src);
        CHECK(std::count(found.begin(), found.end(), DiagLevel::Error) > 0);
    }
}

// ---------------------------------------------------------------------------
// Code nested so deeply that there's no stack for it (#193)
// ---------------------------------------------------------------------------
TEST_CASE("Parser:code that is nested too deeply is one error, not a crash", "[parser][issue193]") {
    auto repeat = [](const std::string& s, int n) {
        std::string out;
        for (int i = 0; i < n; ++i)
            out += s;
        return out;
    };
    constexpr int n = 1'000'000;
    for (const std::string& src :
         {"x = " + repeat("[", n) + repeat("]", n) + ";", "x = " + repeat("(", n) + "1;",
          "x = " + repeat("-", n) + "1;", "x = 1" + repeat(" + 1", n) + ";",
          "x = [[1]]" + repeat("[0]", n) + ";", "x = [" + repeat("for (i = [0]) ", n) + "1];",
          "x = [" + repeat("if (1) ", n) + "1];", repeat("{", n) + repeat("}", n),
          repeat("translate([1, 0, 0]) ", n) + "cube(1);", repeat("union() {", n),
          repeat("if (true) ", n) + "cube(1);", repeat("if (0) cube(1); else ", n) + "cube(1);"}) {
        INFO(src.substr(0, 40));
        Lexer lexer(src);
        Parser parser(lexer.tokenize());
        parser.parse();
        REQUIRE(parser.diagnostics().size() == 1);
        CHECK(parser.diagnostics()[0].level == DiagLevel::Error);
        CHECK(parser.diagnostics()[0].message == "code is nested too deeply");
    }
}

TEST_CASE("Parser:long but reasonable code isn't nested too deeply", "[parser][issue193]") {
    std::string src = "x = 1";
    for (int i = 0; i < 1000; ++i)
        src += " + 1";
    src += "; if (x == 0) cube(1);";
    for (int i = 1; i < 300; ++i)
        src += " else if (x == " + std::to_string(i) + ") cube(1);";
    CHECK(parse(src).roots.size() == 1);
}
