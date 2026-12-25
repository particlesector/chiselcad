#include "lang/Interpreter.h"
#include "lang/Lexer.h"
#include "lang/Parser.h"
#include "util/Stack.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>
#include <memory>

using namespace chisel::lang;
using Catch::Approx;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// Parse a standalone expression (as dummy assignment _v = expr;) and evaluate.
static double evalNum(std::string_view src) {
    std::string full = "_v = ";
    full += src;
    full += ";";
    Lexer  lexer(full);
    auto   tokens = lexer.tokenize();
    REQUIRE_FALSE(lexer.hasErrors());
    Parser parser(std::move(tokens));
    auto   result = parser.parse();
    REQUIRE_FALSE(parser.hasErrors());
    REQUIRE(result.assignments.size() == 1);
    Interpreter interp;
    return interp.evalNumber(*result.assignments[0].value);
}

// Same as evalNum, but returns the raw Value instead of coercing to double
// via evalNumber's geometry-safe (finite-only) path — use this whenever the
// expected result may itself be nan/inf, a string, undef, etc.
static Value evalVal(std::string_view src) {
    std::string full = "_v = ";
    full += src;
    full += ";";
    Lexer  lexer(full);
    auto   tokens = lexer.tokenize();
    REQUIRE_FALSE(lexer.hasErrors());
    Parser parser(std::move(tokens));
    auto   result = parser.parse();
    REQUIRE_FALSE(parser.hasErrors());
    REQUIRE(result.assignments.size() == 1);
    Interpreter interp;
    return interp.evaluate(*result.assignments[0].value);
}

// Build an Interpreter with assignments loaded from src.
static Interpreter loadEnv(std::string_view src) {
    Lexer  lexer(src);
    auto   tokens = lexer.tokenize();
    Parser parser(std::move(tokens));
    auto   result = parser.parse();
    Interpreter interp;
    interp.loadAssignments(result);
    return interp;
}

// ---------------------------------------------------------------------------
// Literals and unary
// ---------------------------------------------------------------------------
TEST_CASE("Interp:integer literal", "[interp]") {
    REQUIRE(evalNum("42")  == Approx(42.0));
    REQUIRE(evalNum("0")   == Approx(0.0));
}

TEST_CASE("Interp:float literal", "[interp]") {
    REQUIRE(evalNum("3.14") == Approx(3.14));
    REQUIRE(evalNum(".5")   == Approx(0.5));
}

TEST_CASE("Interp:unary negate", "[interp]") {
    REQUIRE(evalNum("-7")  == Approx(-7.0));
    REQUIRE(evalNum("--3") == Approx(3.0));
}

// ---------------------------------------------------------------------------
// Arithmetic
// ---------------------------------------------------------------------------
TEST_CASE("Interp:addition", "[interp]") {
    REQUIRE(evalNum("1 + 2")    == Approx(3.0));
    REQUIRE(evalNum("10 + 0.5") == Approx(10.5));
}

TEST_CASE("Interp:subtraction", "[interp]") {
    REQUIRE(evalNum("5 - 3") == Approx(2.0));
    REQUIRE(evalNum("0 - 1") == Approx(-1.0));
}

TEST_CASE("Interp:multiplication", "[interp]") {
    REQUIRE(evalNum("3 * 4")   == Approx(12.0));
    REQUIRE(evalNum("2.5 * 2") == Approx(5.0));
}

TEST_CASE("Interp:division", "[interp]") {
    REQUIRE(evalNum("10 / 4") == Approx(2.5));
    REQUIRE(evalNum("1 / 0")  == Approx(0.0)); // div-by-zero → undef → 0
}

TEST_CASE("Interp:modulo", "[interp]") {
    REQUIRE(evalNum("10 % 3") == Approx(1.0));
    REQUIRE(evalNum("7 % 7")  == Approx(0.0));
}

TEST_CASE("Interp:operator precedence", "[interp]") {
    REQUIRE(evalNum("2 + 3 * 4")   == Approx(14.0)); // * before +
    REQUIRE(evalNum("(2 + 3) * 4") == Approx(20.0));
    REQUIRE(evalNum("10 - 2 - 3")  == Approx(5.0));  // left-associative
    REQUIRE(evalNum("20 / 4 / 2")  == Approx(2.5));  // (20/4)/2
}

// ---------------------------------------------------------------------------
// Comparison
// ---------------------------------------------------------------------------
TEST_CASE("Interp:comparison operators", "[interp]") {
    REQUIRE(evalNum("3 < 5")  == Approx(1.0));
    REQUIRE(evalNum("5 < 3")  == Approx(0.0));
    REQUIRE(evalNum("3 <= 3") == Approx(1.0));
    REQUIRE(evalNum("5 > 3")  == Approx(1.0));
    REQUIRE(evalNum("3 >= 4") == Approx(0.0));
    REQUIRE(evalNum("3 == 3") == Approx(1.0));
    REQUIRE(evalNum("3 != 4") == Approx(1.0));
    REQUIRE(evalNum("3 != 3") == Approx(0.0));
}

// ---------------------------------------------------------------------------
// Variables
// ---------------------------------------------------------------------------
TEST_CASE("Interp:variable reference", "[interp]") {
    auto interp = loadEnv("r = 5;");
    ExprNode e = VarRef{"r", {}};
    REQUIRE(interp.evalNumber(e) == Approx(5.0));
}

TEST_CASE("Interp:multiple variables", "[interp]") {
    auto interp = loadEnv("w = 10; h = 3;");
    ExprNode ew = VarRef{"w", {}};
    ExprNode eh = VarRef{"h", {}};
    REQUIRE(interp.evalNumber(ew) == Approx(10.0));
    REQUIRE(interp.evalNumber(eh) == Approx(3.0));
}

TEST_CASE("Interp:top-level variable redefinition uses the last RHS at the first occurrence's "
          "position, not sequential overwrite", "[interp][bugfix]") {
    // OpenSCAD's top-level (file-scope) redefinition is not plain sequential
    // execution: a name assigned more than once keeps only its *last* RHS
    // expression, but that expression is evaluated as if written at the
    // name's *first* occurrence — so it can't see another variable's own
    // reassignment that comes later in the file, even though that
    // reassignment sits textually between the first and last occurrence.
    // Verified against a live OpenSCAD 2021.01 binary via
    // value-reassignment-tests.scad/value-reassignment-tests2.scad.
    {
        // myval=2; i=2; myval=i*2;  =>  myval=undef (i isn't visible yet at
        // myval's first-occurrence position, before i=2), i=2.
        auto interp = loadEnv("myval = 2; i = 2; myval = i * 2;");
        ExprNode eMyval = VarRef{"myval", {}};
        ExprNode eI = VarRef{"i", {}};
        REQUIRE(interp.evaluate(eMyval).isUndef());
        REQUIRE(interp.evalNumber(eI) == Approx(2.0));
    }
    {
        // myval=2; i=myval; myval=3;  =>  myval=3 (last RHS "3" replaces "2"
        // in place, at myval's first-occurrence position), i=3 (i=myval,
        // evaluated after myval's reduced "3" is already bound).
        auto interp = loadEnv("myval = 2; i = myval; myval = 3;");
        REQUIRE(interp.evalNumber(VarRef{"myval", {}}) == Approx(3.0));
        REQUIRE(interp.evalNumber(VarRef{"i", {}}) == Approx(3.0));
    }
}

TEST_CASE("Interp:undefined variable returns 0", "[interp]") {
    Interpreter interp;
    ExprNode e = VarRef{"nothing", {}};
    REQUIRE(interp.evalNumber(e) == Approx(0.0));
}

// ---------------------------------------------------------------------------
// Built-in math functions
// ---------------------------------------------------------------------------
TEST_CASE("Interp:abs", "[interp]") {
    REQUIRE(evalNum("abs(-5)") == Approx(5.0));
    REQUIRE(evalNum("abs(3)")  == Approx(3.0));
}

TEST_CASE("Interp:sqrt", "[interp]") {
    REQUIRE(evalNum("sqrt(4)") == Approx(2.0));
    REQUIRE(evalNum("sqrt(9)") == Approx(3.0));
    REQUIRE(evalNum("sqrt(2)") == Approx(1.41421356).margin(1e-6));
}

TEST_CASE("Interp:trig in degrees", "[interp]") {
    REQUIRE(evalNum("sin(0)")  == Approx(0.0).margin(1e-9));
    REQUIRE(evalNum("sin(90)") == Approx(1.0).margin(1e-9));
    REQUIRE(evalNum("cos(0)")  == Approx(1.0).margin(1e-9));
    REQUIRE(evalNum("cos(90)") == Approx(0.0).margin(1e-9));
    REQUIRE(evalNum("tan(45)") == Approx(1.0).margin(1e-9));
}

TEST_CASE("Interp:pow", "[interp]") {
    REQUIRE(evalNum("pow(2, 10)") == Approx(1024.0));
    REQUIRE(evalNum("pow(3, 2)")  == Approx(9.0));
}

TEST_CASE("Interp:min max", "[interp]") {
    REQUIRE(evalNum("min(3, 7)") == Approx(3.0));
    REQUIRE(evalNum("max(3, 7)") == Approx(7.0));
    REQUIRE(evalNum("min(7, 3)") == Approx(3.0));
    REQUIRE(evalNum("max(7, 3)") == Approx(7.0));
}

TEST_CASE("Interp:floor ceil round", "[interp]") {
    REQUIRE(evalNum("floor(3.7)") == Approx(3.0));
    REQUIRE(evalNum("ceil(3.2)")  == Approx(4.0));
    REQUIRE(evalNum("round(3.5)") == Approx(4.0));
    REQUIRE(evalNum("round(3.4)") == Approx(3.0));
}

TEST_CASE("Interp:log exp ln", "[interp]") {
    REQUIRE(evalNum("exp(0)")      == Approx(1.0));
    // log() is base-10 in OpenSCAD; ln() is the natural logarithm.
    REQUIRE(evalNum("log(1)")      == Approx(0.0));
    REQUIRE(evalNum("log(100)")    == Approx(2.0));
    REQUIRE(evalNum("ln(1)")       == Approx(0.0));
    REQUIRE(evalNum("exp(ln(5))")  == Approx(5.0).margin(1e-9));
}

TEST_CASE("Interp:unknown function returns 0", "[interp]") {
    REQUIRE(evalNum("foobar(42)") == Approx(0.0));
}

// ---------------------------------------------------------------------------
// Integration: variable-driven primitive param (via CsgEvaluator path)
// ---------------------------------------------------------------------------
TEST_CASE("Interp:variable assignment chain", "[interp]") {
    // Parse script with variable assignments and check env values.
    auto interp = loadEnv("base = 10; factor = 2;");
    ExprNode eBase   = VarRef{"base",   {}};
    ExprNode eFactor = VarRef{"factor", {}};
    REQUIRE(interp.evalNumber(eBase)   == Approx(10.0));
    REQUIRE(interp.evalNumber(eFactor) == Approx(2.0));
}

// ---------------------------------------------------------------------------
// Tier A: undef literal
// ---------------------------------------------------------------------------
TEST_CASE("Interp:undef literal", "[interp][tier-a]") {
    std::string src = "_v = undef;";
    Lexer lexer(src); auto tokens = lexer.tokenize();
    Parser parser(std::move(tokens)); auto result = parser.parse();
    Interpreter interp;
    Value v = interp.evaluate(*result.assignments[0].value);
    REQUIRE(v.isUndef());
    REQUIRE(interp.evalNumber(*result.assignments[0].value) == Approx(0.0));
}

// ---------------------------------------------------------------------------
// Tier A: ternary operator
// ---------------------------------------------------------------------------
TEST_CASE("Interp:ternary true branch", "[interp][tier-a]") {
    REQUIRE(evalNum("true  ? 1 : 2") == Approx(1.0));
    REQUIRE(evalNum("false ? 1 : 2") == Approx(2.0));
    REQUIRE(evalNum("1 > 0 ? 10 : 20") == Approx(10.0));
    REQUIRE(evalNum("1 < 0 ? 10 : 20") == Approx(20.0));
}

TEST_CASE("Interp:nested ternary", "[interp][tier-a]") {
    REQUIRE(evalNum("1 == 1 ? (2 == 2 ? 42 : 0) : 0") == Approx(42.0));
}

// ---------------------------------------------------------------------------
// Tier A: list indexing
// ---------------------------------------------------------------------------
TEST_CASE("Interp:list index", "[interp][tier-a]") {
    REQUIRE(evalNum("[10, 20, 30][0]") == Approx(10.0));
    REQUIRE(evalNum("[10, 20, 30][1]") == Approx(20.0));
    REQUIRE(evalNum("[10, 20, 30][2]") == Approx(30.0));
}

TEST_CASE("Interp:list index out of bounds returns 0", "[interp][tier-a]") {
    REQUIRE(evalNum("[1, 2][5]") == Approx(0.0)); // undef → 0
}

TEST_CASE("Interp:chained index", "[interp][tier-a]") {
    REQUIRE(evalNum("[[1,2],[3,4]][1][0]") == Approx(3.0));
}

// ---------------------------------------------------------------------------
// Tier A: let expression
// ---------------------------------------------------------------------------
TEST_CASE("Interp:let expression", "[interp][tier-a]") {
    REQUIRE(evalNum("let(x=5) x * 2") == Approx(10.0));
    REQUIRE(evalNum("let(x=3, y=4) x + y") == Approx(7.0));
}

TEST_CASE("Interp:let binding a $special variable", "[interp][bugfix]") {
    // let($x=...) previously failed to parse at all — parseLetExpr/
    // parseLetNode only accepted TokenKind::Ident for a binding name, not
    // TokenKind::SpecialVar (e.g. $fn), the same gap the $special=value
    // call-argument fix already covered for module/function calls. Found
    // via OpenSCAD's own function-scope.scad corpus file, whose
    // scope_leak_config test chains let($x=33) let($x=42) ... .
    REQUIRE(evalNum("let($x=42) $x") == Approx(42.0));
    REQUIRE(evalNum("let($x=33) let($x=42) $x") == Approx(42.0));
}

TEST_CASE("Interp:let does not leak into outer scope", "[interp][tier-a]") {
    // after let expression, the outer scope is restored
    std::string src = "outer = 99; _v = let(outer = 1) outer;";
    Lexer lexer(src); auto tokens = lexer.tokenize();
    Parser parser(std::move(tokens)); auto result = parser.parse();
    Interpreter interp;
    interp.loadAssignments(result);
    // After loading, outer should still be 99
    ExprNode eOuter = VarRef{"outer", {}};
    REQUIRE(interp.evalNumber(eOuter) == Approx(99.0));
}

// ---------------------------------------------------------------------------
// Tier A: user-defined functions
// ---------------------------------------------------------------------------
// m_funcDefs stores non-owning pointers into ParseResult, so result must
// outlive the Interpreter. Return both together.
struct InterpCtx {
    ParseResult  result;
    Interpreter  interp;
};

static InterpCtx loadEnvWithFuncs(std::string_view src) {
    Lexer  lexer(src);
    auto   tokens = lexer.tokenize();
    Parser parser(std::move(tokens));
    InterpCtx ctx;
    ctx.result = parser.parse();
    ctx.interp.loadFunctions(ctx.result);
    ctx.interp.loadAssignments(ctx.result);
    return ctx;
}

// Helper: build a FunctionCall expression with positional number args
static ExprNode makeCall(std::string name, std::vector<double> nums) {
    FunctionCall fc;
    fc.name = std::move(name);
    for (double v : nums) {
        FunctionArg arg;
        arg.value = makeExpr(NumberLit{v, {}});
        fc.args.push_back(std::move(arg));
    }
    return fc;
}

// Helper: build a FunctionCall with args in a specific textual order — an
// empty name means positional — so tests can exercise named/positional
// interleaving order without going through the parser.
static ExprNode makeCallArgs(std::string name, std::vector<std::pair<std::string, double>> args) {
    FunctionCall fc;
    fc.name = std::move(name);
    for (auto& [argName, val] : args) {
        FunctionArg arg;
        arg.name = argName;
        arg.value = makeExpr(NumberLit{val, {}});
        fc.args.push_back(std::move(arg));
    }
    return fc;
}

TEST_CASE("Interp:user function basic", "[interp][tier-a]") {
    auto ctx = loadEnvWithFuncs("function double(x) = x * 2;");
    ExprNode call = makeCall("double", {5.0});
    REQUIRE(ctx.interp.evalNumber(call) == Approx(10.0));
}

TEST_CASE("Interp:user function with default param", "[interp][tier-a]") {
    auto ctx = loadEnvWithFuncs("function inc(x, step=1) = x + step;");
    ExprNode call1 = makeCall("inc", {10.0});
    REQUIRE(ctx.interp.evalNumber(call1) == Approx(11.0));
    ExprNode call2 = makeCall("inc", {10.0, 5.0});
    REQUIRE(ctx.interp.evalNumber(call2) == Approx(15.0));
}

TEST_CASE("Interp:recursive user function", "[interp][tier-a]") {
    auto ctx = loadEnvWithFuncs("function fact(n) = n <= 1 ? 1 : n * fact(n - 1);");
    ExprNode call = makeCall("fact", {5.0});
    REQUIRE(ctx.interp.evalNumber(call) == Approx(120.0));
}

TEST_CASE("Interp:unbound function parameter is undef, not the caller's same-named variable", "[interp][bugfix]") {
    auto ctx = loadEnvWithFuncs("x = 100; function f(x) = x;");
    ExprNode call = makeCall("f", {});
    // undef coerces to 0 via evalNumber, not the global x = 100.
    REQUIRE(ctx.interp.evalNumber(call) == Approx(0.0));
}

// ---------------------------------------------------------------------------
// Named/positional argument interleaving order (#81) — OpenSCAD's actual
// rule: a positional arg advances a plain left-to-right counter that does
// NOT skip slots already targeted by a named arg, and whichever of a named
// or positional binding to the same slot comes LATER in the textual arg
// list wins. Confirmed against OpenSCAD's own arg-permutations.scad test.
// ---------------------------------------------------------------------------
TEST_CASE("Interp:a later positional arg overwrites an earlier named arg to the same slot",
          "[interp][bugfix]") {
    auto ctx = loadEnvWithFuncs("function f(a=0, b=0, c=0) = [a, b, c];");
    ExprNode call = makeCallArgs("f", {{"a", 1.0}, {"", 2.0}});
    Value v = ctx.interp.evaluate(call);
    REQUIRE(v.isVector());
    REQUIRE(v.asVec()[0].asNumber() == Approx(2.0)); // positional overwrites named a=1
    REQUIRE(v.asVec()[1].asNumber() == Approx(0.0));
    REQUIRE(v.asVec()[2].asNumber() == Approx(0.0));
}

TEST_CASE("Interp:a later named arg overwrites an earlier positional arg to the same slot",
          "[interp][bugfix]") {
    auto ctx = loadEnvWithFuncs("function f(a=0, b=0, c=0) = [a, b, c];");
    ExprNode call = makeCallArgs("f", {{"", 2.0}, {"a", 1.0}});
    Value v = ctx.interp.evaluate(call);
    REQUIRE(v.isVector());
    REQUIRE(v.asVec()[0].asNumber() == Approx(1.0)); // named a=1 comes later, wins
    REQUIRE(v.asVec()[1].asNumber() == Approx(0.0));
    REQUIRE(v.asVec()[2].asNumber() == Approx(0.0));
}

TEST_CASE("Interp:argument interleaving order also applies to function-literal closures",
          "[interp][bugfix]") {
    auto ctx = loadEnvWithFuncs("g = function(a=0, b=0, c=0) [a, b, c];");
    ExprNode call = makeCallArgs("g", {{"a", 1.0}, {"", 2.0}});
    Value v = ctx.interp.evaluate(call);
    REQUIRE(v.isVector());
    REQUIRE(v.asVec()[0].asNumber() == Approx(2.0));
}

TEST_CASE("Interp:an unmatched named arg is discarded, not bound into the callee's scope",
          "[interp][bugfix]") {
    // x is unrelated to f's declared params — f(a=1, x=5) must not let f's
    // body see x=5 in place of the outer x=100. Only $-prefixed names are
    // meant to pass through as dynamically-scoped special-variable
    // overrides regardless of parameter match; an ordinary unmatched named
    // arg is simply discarded, matching real OpenSCAD.
    auto ctx = loadEnvWithFuncs(
        "x = 100;\n"
        "function f(a) = x;\n");
    ExprNode call = makeCallArgs("f", {{"a", 1.0}, {"x", 5.0}});
    REQUIRE(ctx.interp.evalNumber(call) == Approx(100.0));
}

TEST_CASE("Interp:an unmatched named arg is discarded, not bound into a closure's captured scope",
          "[interp][bugfix]") {
    auto ctx = loadEnvWithFuncs(
        "x = 100;\n"
        "g = function(a) x;\n");
    ExprNode call = makeCallArgs("g", {{"a", 1.0}, {"x", 5.0}});
    REQUIRE(ctx.interp.evalNumber(call) == Approx(100.0));
}

// ---------------------------------------------------------------------------
// && / || short-circuit (#28) and recursion-depth guard (#29)
// ---------------------------------------------------------------------------
TEST_CASE("Interp:&& short-circuits and does not evaluate right operand", "[interp][bugfix]") {
    // bad() has no base case; if `&&` evaluated both operands unconditionally,
    // this would recurse until the native stack overflows and crash the test.
    auto ctx = loadEnvWithFuncs(
        "function bad(x) = bad(x);\n"
        "function h(n) = (n > 0) && bad(n);");
    ExprNode call = makeCall("h", {-1.0});
    REQUIRE(bool(ctx.interp.evaluate(call)) == false);
}

TEST_CASE("Interp:|| short-circuits and does not evaluate right operand", "[interp][bugfix]") {
    auto ctx = loadEnvWithFuncs(
        "function bad(x) = bad(x);\n"
        "function h(n) = (n > 0) || bad(n);");
    ExprNode call = makeCall("h", {1.0});
    REQUIRE(bool(ctx.interp.evaluate(call)) == true);
}

TEST_CASE("Interp:|| short-circuit lets a guarded recursive function terminate", "[interp][bugfix]") {
    // Idiomatic recursion guard: functions have no `if`, so `n<=0 || f(n-1)`
    // relies entirely on `||` never evaluating its right side once n<=0.
    auto ctx = loadEnvWithFuncs("function f(n) = n <= 0 || f(n-1);");
    ExprNode call = makeCall("f", {3.0});
    REQUIRE(bool(ctx.interp.evaluate(call)) == true);
}

TEST_CASE("Interp:unbounded function recursion returns undef instead of crashing", "[interp][bugfix]") {
    auto ctx = loadEnvWithFuncs("function f(x) = f(x+1);");
    ExprNode call = makeCall("f", {0.0});
    Value r = ctx.interp.evaluate(call);
    REQUIRE(r.isUndef());
}

TEST_CASE("Interp:deep-but-bounded recursion still computes the correct result", "[interp][bugfix]") {
    // The recursion guard must not affect legitimate recursive functions.
    auto ctx = loadEnvWithFuncs("function sum(n) = n <= 0 ? 0 : n + sum(n - 1);");
    ExprNode call = makeCall("sum", {100.0});
    REQUIRE(ctx.interp.evalNumber(call) == Approx(5050.0));
}

TEST_CASE("Interp:recursion is only limited by the stack", "[interp][issue83][issue192]") {
    // There was a limit of 300 calls, however little stack they took.
    chisel::util::runWithStack(64 * 1024 * 1024, [] {
        auto ctx = loadEnvWithFuncs("function sum(n) = n <= 0 ? 0 : n + sum(n - 1);");
        ExprNode call = makeCall("sum", {5000.0});
        CHECK(ctx.interp.evalNumber(call) == Approx(5000.0 * 5001.0 / 2.0));
        CHECK_FALSE(ctx.interp.evalAbort());
    });
}

// ---------------------------------------------------------------------------
// Tail-call optimization (issue #83) — matches upstream OpenSCAD's own
// tests/data/scad/misc/tail-recursion-tests.scad, fetched directly from
// openscad/openscad and run through scad_dump against these exact depths to
// confirm parity (2000/50000 depths can only pass via a real trampoline, not
// with a larger stack — see evalFunctionBody()'s comment in
// Interpreter.h).
// ---------------------------------------------------------------------------
TEST_CASE("Interp:tail-recursive function reaches a depth no native stack could survive",
          "[interp][bugfix][tco]") {
    auto ctx = loadEnvWithFuncs("function f3c(a, ret = 0) = a <= 0 ? ret : f3c(a - 1, ret + a);");
    ExprNode call = makeCall("f3c", {2000.0});
    REQUIRE(ctx.interp.evalNumber(call) == Approx(2001000.0));
}

TEST_CASE("Interp:tail-recursive function builds a 50000-character string (upstream f2a)",
          "[interp][bugfix][tco]") {
    auto ctx = loadEnvWithFuncs(
        "function c(a, b) = chr(a % 26 + b);"
        "function f2a(x, y = 0, t = \"\") = x <= 0 ? t : f2a(x - 1, y + 2, str(t, c(y, 65)));");
    ExprNode call = makeCall("f2a", {50000.0});
    Value r = ctx.interp.evaluate(call);
    REQUIRE(r.isString());
    REQUIRE(r.asString().size() == 50000);
}

TEST_CASE("Interp:tail call to a different function still trampolines (mutual tail recursion)",
          "[interp][bugfix][tco]") {
    auto ctx = loadEnvWithFuncs(
        "function isEven(n) = n <= 0 ? true : isOdd(n - 1);"
        "function isOdd(n) = n <= 0 ? false : isEven(n - 1);");
    ExprNode call = makeCall("isEven", {10000.0});
    REQUIRE(bool(ctx.interp.evaluate(call)) == true);
}

TEST_CASE("Interp:non-tail recursion (f3a shape) is unaffected by the trampoline",
          "[interp][bugfix][tco]") {
    // The recursive call here is an operand of `+`, not the whole tail
    // expression, so this must still go through ordinary (stack-
    // guarded) recursion rather than the trampoline — regression check that
    // evalFunctionBody's terminal case still defers to plain evaluate().
    auto ctx = loadEnvWithFuncs("function f3a(a) = a <= 0 ? 0 : a + f3a(a - 1);");
    ExprNode call = makeCall("f3a", {100.0});
    REQUIRE(ctx.interp.evalNumber(call) == Approx(5050.0));
}

TEST_CASE("Interp:evalAbort() is set once an unconditional tail call exhausts kMaxTailCalls",
          "[interp][bugfix]") {
    // Matches upstream recursion-test-function.scad's `function crash() =
    // crash();` — a bare tail self-call with no base case ever hits
    // kMaxTailCalls (it never grows the native stack).
    auto ctx = loadEnvWithFuncs("function crash() = crash();");
    ExprNode call = makeCall("crash", {});
    Value r = ctx.interp.evaluate(call);
    REQUIRE(r.isUndef());
    REQUIRE(ctx.interp.evalAbort());
    REQUIRE(ctx.interp.evalAbort()->kind == Interpreter::EvalAbort::Kind::Recursion);
    REQUIRE(ctx.interp.evalAbort()->functionName == "crash");
}

TEST_CASE("Interp:evalAbort() is also set when a closure calls itself without end",
          "[interp][bugfix]") {
    // A closure bound to a variable name never goes through
    // evalFunctionBody()'s trampoline (only named m_funcDefs entries do —
    // see its own comment), so an unconditionally-recursive function
    // literal fills the stack, which evaluate() checks,
    // instead of reaching evalFunctionBody()'s kMaxTailCalls one.
    auto ctx = loadEnvWithFuncs("f = function(x) f(x);");
    ExprNode call = makeCall("f", {0.0});
    Value r = ctx.interp.evaluate(call);
    REQUIRE(r.isUndef());
    REQUIRE(ctx.interp.evalAbort());
    REQUIRE(ctx.interp.evalAbort()->kind == Interpreter::EvalAbort::Kind::Recursion);
    REQUIRE(ctx.interp.evalAbort()->functionName == "f");
}

// ---------------------------------------------------------------------------
// loadFunctions()/loadAssignments() ordering (found while verifying #83
// against upstream's tail-recursion-tests.scad, which assigns a tail-
// recursive call's result to a top-level variable — `s1 = f2a(50000);` —
// before echoing it). Previously every real call site (CsgEvaluator::
// evaluate's convenience overload, HeadlessBuild.cpp) called
// loadAssignments() before loadFunctions(), so a top-level assignment could
// never see any user-defined function and silently evaluated to undef.
// loadFunctions() only registers non-owning pointers (no evaluation), so
// swapping the order is strictly safe.
// ---------------------------------------------------------------------------
TEST_CASE("Interp:a top-level assignment can call a user-defined function", "[interp][bugfix]") {
    Lexer  lexer("function f(x) = x * 2; y = f(3);");
    auto   tokens = lexer.tokenize();
    Parser parser(std::move(tokens));
    auto   result = parser.parse();
    Interpreter interp;
    interp.loadFunctions(result);
    interp.loadAssignments(result);
    REQUIRE(interp.getVar("y").asNumber() == Approx(6.0));
}

// ---------------------------------------------------------------------------
// Tier A: concat
// ---------------------------------------------------------------------------
TEST_CASE("Interp:concat", "[interp][tier-a]") {
    REQUIRE(evalNum("len(concat([1,2],[3,4]))") == Approx(4.0));
    REQUIRE(evalNum("concat([1,2],[3,4])[2]")   == Approx(3.0));
}

// ---------------------------------------------------------------------------
// Tier A: new math — inverse trig, norm, cross, sign
// ---------------------------------------------------------------------------
TEST_CASE("Interp:inverse trig", "[interp][tier-a]") {
    REQUIRE(evalNum("asin(1)") == Approx(90.0).margin(1e-9));
    REQUIRE(evalNum("acos(1)") == Approx(0.0).margin(1e-9));
    REQUIRE(evalNum("atan(1)") == Approx(45.0).margin(1e-9));
    REQUIRE(evalNum("atan2(1,1)") == Approx(45.0).margin(1e-9));
}

TEST_CASE("Interp:norm", "[interp][tier-a]") {
    REQUIRE(evalNum("norm([3,4])") == Approx(5.0).margin(1e-9));
    REQUIRE(evalNum("norm([0,0,1])") == Approx(1.0));
}

TEST_CASE("Interp:norm requires every element to be a number", "[interp][bugfix]") {
    // norm() used to silently skip non-number elements instead of treating
    // the whole call as invalid (norm([1,2,"a"]) was computing norm([1,2])
    // == sqrt(5) instead of undef). Verified against OpenSCAD's own
    // norm-tests.scad regression file (live 2021.01 binary).
    REQUIRE(evalVal("norm([1, 2, \"a\"])").isUndef());
    REQUIRE(evalVal("norm([1, 2, []])").isUndef());
    REQUIRE(evalVal("norm([1, 2, [1]])").isUndef());
    // nan/inf elements *do* still contribute — only non-numbers are
    // rejected.
    REQUIRE(std::isnan(evalVal("norm([1, 2, 0/0])").asNumber()));
    REQUIRE(evalVal("norm([1, 2, 1/0])").asNumber() ==
            std::numeric_limits<double>::infinity());
}

TEST_CASE("Interp:sign", "[interp][tier-a]") {
    REQUIRE(evalNum("sign(5)")  == Approx(1.0));
    REQUIRE(evalNum("sign(-3)") == Approx(-1.0));
    REQUIRE(evalNum("sign(0)")  == Approx(0.0));
}

TEST_CASE("Interp:cross product", "[interp][tier-a]") {
    REQUIRE(evalNum("cross([1,0,0],[0,1,0])[2]") == Approx(1.0));
    REQUIRE(evalNum("cross([1,0,0],[0,1,0])[0]") == Approx(0.0));
}

TEST_CASE("Interp:cross product 2D", "[interp][bugfix]") {
    // cross([ax,ay],[bx,by]) == ax*by - ay*bx, a scalar — a distinct
    // OpenSCAD feature from the 3D vector cross product, previously
    // unimplemented entirely (verified against OpenSCAD's own
    // cross-tests.scad: cross([2,3],[5,6]) == -3).
    REQUIRE(evalNum("cross([2,3],[5,6])") == Approx(-3.0));
}

TEST_CASE("Interp:cross product rejects non-finite components", "[interp][bugfix]") {
    // Unlike plain arithmetic, cross() treats a nan/inf component as
    // invalid input (undef), not something to propagate — verified against
    // a live OpenSCAD 2021.01 binary via cross-tests.scad.
    REQUIRE(evalVal("cross([2, 0/0, -3], [0, 4, 5])").isUndef());
    REQUIRE(evalVal("cross([2, 1/0, -3], [0, 4, 5])").isUndef());
}

TEST_CASE("Interp:str function", "[interp][tier-a]") {
    REQUIRE(evalNum("len(str(42))")    == Approx(2.0));
    REQUIRE(evalNum("len(str(3.14))")  == Approx(4.0));
}

// ---------------------------------------------------------------------------
// Tier B: string literals
// ---------------------------------------------------------------------------
TEST_CASE("Interp:string literal basic", "[interp][tier-b]") {
    Value v = evalVal("\"hello\"");
    REQUIRE(v.isString());
    REQUIRE(v.asString() == "hello");
}

TEST_CASE("Interp:string literal escape sequences", "[interp][tier-b]") {
    Value v = evalVal("\"a\\\"b\"");
    REQUIRE(v.isString());
    REQUIRE(v.asString() == "a\"b");
}

TEST_CASE("Interp:string literal empty", "[interp][tier-b]") {
    Value v = evalVal("\"\"");
    REQUIRE(v.isString());
    REQUIRE(v.asString().empty());
}

TEST_CASE("Interp:len on string literal", "[interp][tier-b]") {
    REQUIRE(evalNum("len(\"hello\")") == Approx(5.0));
    REQUIRE(evalNum("len(\"\")") == Approx(0.0));
}

TEST_CASE("Interp:str concat with string literal", "[interp][tier-b]") {
    Value v = evalVal("str(\"x=\", 5)");
    REQUIRE(v.isString());
    REQUIRE(v.asString() == "x=5");
}

TEST_CASE("Interp:str formats vectors/ranges, quoting nested strings", "[interp]") {
    // A bare top-level string argument is unquoted, but the same string
    // nested inside a vector is quoted — matches OpenSCAD.
    REQUIRE(evalVal("str([1,2,3])").asString()      == "[1, 2, 3]");
    REQUIRE(evalVal("str([1, \"a\"])").asString()   == "[1, \"a\"]");
    REQUIRE(evalVal("str([0:2:6])").asString()      == "[0 : 2 : 6]");
    REQUIRE(evalVal("str([[1,2],[3,4]])").asString() == "[[1, 2], [3, 4]]");
}

TEST_CASE("Interp:index into string literal", "[interp][tier-b]") {
    Value v = evalVal("\"abc\"[1]");
    REQUIRE(v.isString());
    REQUIRE(v.asString() == "b");
}

TEST_CASE("Interp:chr and ord roundtrip", "[interp][tier-b]") {
    REQUIRE(evalNum("ord(\"A\")") == Approx(65.0));
    Value v = evalVal("chr(65)");
    REQUIRE(v.isString());
    REQUIRE(v.asString() == "A");
}

// ---------------------------------------------------------------------------
// Unicode strings: len()/indexing/chr()/ord() count and address codepoints,
// not UTF-8 bytes (issue #82).
// ---------------------------------------------------------------------------
TEST_CASE("Interp:len counts codepoints, not UTF-8 bytes", "[interp][unicode]") {
    // U+00E9 (é) is 2 bytes in UTF-8 but a single codepoint.
    REQUIRE(evalNum("len(\"\xC3\xA9\")") == Approx(1.0));
    // 3 codepoints, each multi-byte (U+00E9 x3 == 6 bytes total).
    REQUIRE(evalNum("len(\"\xC3\xA9\xC3\xA9\xC3\xA9\")") == Approx(3.0));
}

TEST_CASE("Interp:string indexing addresses codepoints, not bytes", "[interp][unicode]") {
    // "a" + é + "b": indices 0/1/2 are the three codepoints, not the four bytes.
    Value v0 = evalVal("\"a\xC3\xA9""b\"[0]");
    Value v1 = evalVal("\"a\xC3\xA9""b\"[1]");
    Value v2 = evalVal("\"a\xC3\xA9""b\"[2]");
    REQUIRE(v0.asString() == "a");
    REQUIRE(v1.asString() == "\xC3\xA9");
    REQUIRE(v2.asString() == "b");
    REQUIRE(evalVal("\"a\xC3\xA9""b\"[3]").isUndef());
}

TEST_CASE("Interp:ord/chr roundtrip non-ASCII codepoints", "[interp][unicode]") {
    REQUIRE(evalNum("ord(\"\xC3\xA9\")") == Approx(233.0)); // U+00E9
    REQUIRE(evalVal("chr(233)").asString() == "\xC3\xA9");
    // Astral codepoint (U+1F600, outside the old chr() 0-127 cap).
    REQUIRE(evalNum("ord(\"\xF0\x9F\x98\x80\")") == Approx(128512.0));
    REQUIRE(evalVal("chr(128512)").asString() == "\xF0\x9F\x98\x80");
}

// ---------------------------------------------------------------------------
// Tier B: rands
// ---------------------------------------------------------------------------
TEST_CASE("Interp:rands count", "[interp][tier-b]") {
    REQUIRE(evalNum("len(rands(0, 1, 5))") == Approx(5.0));
    REQUIRE(evalNum("len(rands(0, 1, 10))") == Approx(10.0));
}

TEST_CASE("Interp:rands range", "[interp][tier-b]") {
    // With a fixed seed, values should stay in [min,max]
    REQUIRE(evalNum("rands(2, 5, 1, 42)[0]") >= 2.0);
    REQUIRE(evalNum("rands(2, 5, 1, 42)[0]") <= 5.0);
}

TEST_CASE("Interp:rands seeded deterministic", "[interp][tier-b]") {
    double r1 = evalNum("rands(0, 100, 3, 99)[0]");
    double r2 = evalNum("rands(0, 100, 3, 99)[0]");
    REQUIRE(r1 == Approx(r2));
}

TEST_CASE("Interp:rands empty count", "[interp][tier-b]") {
    REQUIRE(evalNum("len(rands(0, 1, 0))") == Approx(0.0));
}

// ---------------------------------------------------------------------------
// Tier B: lookup
// ---------------------------------------------------------------------------
TEST_CASE("Interp:lookup exact match", "[interp][tier-b]") {
    REQUIRE(evalNum("lookup(0, [[0,10],[1,20]])") == Approx(10.0));
    REQUIRE(evalNum("lookup(1, [[0,10],[1,20]])") == Approx(20.0));
}

TEST_CASE("Interp:lookup interpolation", "[interp][tier-b]") {
    REQUIRE(evalNum("lookup(0.5, [[0,0],[1,10]])") == Approx(5.0));
    REQUIRE(evalNum("lookup(0.25, [[0,0],[1,100]])") == Approx(25.0));
}

TEST_CASE("Interp:lookup clamp below", "[interp][tier-b]") {
    REQUIRE(evalNum("lookup(-1, [[0,5],[1,10]])") == Approx(5.0));
}

TEST_CASE("Interp:lookup clamp above", "[interp][tier-b]") {
    REQUIRE(evalNum("lookup(99, [[0,5],[1,10]])") == Approx(10.0));
}

TEST_CASE("Interp:lookup unsorted table", "[interp][tier-b]") {
    // lookup must sort by key
    REQUIRE(evalNum("lookup(0.5, [[1,10],[0,0]])") == Approx(5.0));
}

// ---------------------------------------------------------------------------
// String/vector equality (issue #34)
// ---------------------------------------------------------------------------
TEST_CASE("Interp:string equality", "[interp]") {
    REQUIRE(evalVal("\"abc\" == \"abc\"").asBool() == true);
    REQUIRE(evalVal("\"abc\" == \"xyz\"").asBool() == false);
    REQUIRE(evalVal("\"abc\" != \"xyz\"").asBool() == true);
}

TEST_CASE("Interp:vector equality", "[interp]") {
    REQUIRE(evalVal("[1,2] == [1,2]").asBool() == true);
    REQUIRE(evalVal("[1,2] == [1,3]").asBool() == false);
    REQUIRE(evalVal("[1,2] == [1,2,3]").asBool() == false); // length mismatch
    REQUIRE(evalVal("[[1,2],3] == [[1,2],3]").asBool() == true); // nested vectors
}

// ---------------------------------------------------------------------------
// Vector and matrix arithmetic (issue #124). Every expected value below is
// what OpenSCAD 2021.01's echo() prints for the same expression, except where a
// test says otherwise.
// ---------------------------------------------------------------------------
struct ArithCase {
    const char* expr;
    const char* expected;
};

static void checkArith(const std::vector<ArithCase>& cases) {
    for (const auto& c : cases) {
        INFO(c.expr);
        CHECK(formatEchoValue(evalVal(c.expr)) == c.expected);
    }
}

TEST_CASE("Interp:scaling and dividing vectors is element-wise and nests", "[interp][issue124]") {
    checkArith({
        {"[1,2,3] * 2", "[2, 4, 6]"},
        {"2 * [1,2,3]", "[2, 4, 6]"},
        {"[1,2,3] / 2", "[0.5, 1, 1.5]"},
        {"2 / [1,2,4]", "[2, 1, 0.5]"},
        {"[[1,2],[3,4]] * 2", "[[2, 4], [6, 8]]"},
        {"[[1,2],[3,4]] / 2", "[[0.5, 1], [1.5, 2]]"},
        {"[1,[2,3]] * 2", "[2, [4, 6]]"},
        {"1 / [1,[2,0]]", "[1, [0.5, inf]]"},
        {"[1,2] / 0", "[inf, inf]"},
        {"[] * 2", "[]"},
        {"[1,\"a\"] * 2", "[2, undef]"},
        {"2 / [1,\"a\"]", "[2, undef]"},
        {"[1,[true]] * 2", "[2, [undef]]"},
    });
}

TEST_CASE("Interp:vector and matrix products", "[interp][issue124]") {
    checkArith({
        {"[1,2,3] * [1,2,3]", "14"},
        {"[[1,2],[3,4]] * [1,2]", "[5, 11]"},
        {"[1,2] * [[1,2],[3,4]]", "[7, 10]"},
        {"[[1,2],[3,4]] * [[1,2],[3,4]]", "[[7, 10], [15, 22]]"},
        // Non-square, so a swapped row/column index can't go unnoticed.
        {"[[1,2,3]] * [1,2,3]", "[14]"},
        {"[[1,2],[3,4]] * [[1],[2]]", "[[5], [11]]"},
        {"[[1],[2]] * [[1,2]]", "[[1, 2], [2, 4]]"},
        {"[1,2] * [[1,2,3],[4,5,6]]", "[9, 12, 15]"},
        {"[1,2] * [[],[]]", "[]"},
        {"[1/0,1] * [0,1]", "nan"},
    });
}

TEST_CASE("Interp:invalid vector and matrix products are undef", "[interp][issue124]") {
    checkArith({
        {"[1,2,3] * [1,2]", "undef"},             // sizes differ
        {"[[1,2],[3,4]] * [1,2,3]", "undef"},     // columns != size
        {"[1,2,3] * [[1,2],[3,4]]", "undef"},     // size != rows
        {"[[1,2]] * [[1,2]]", "undef"},           // columns != rows
        {"[[1,2],[3]] * [1,2]", "undef"},         // ragged
        {"[1,2] * [[1,2],[3]]", "undef"},         // ragged
        {"[[1,2],[3,4]] * [[1,2],[3]]", "undef"}, // ragged
        {"[[1,2],3] * [1,2]", "undef"},           // not a matrix
        {"[1,2] * [\"a\",2]", "undef"},
        {"[[1,2],[3,4]] * [1,\"a\"]", "undef"},
        {"[] * []", "undef"},
        {"[[]] * []", "undef"},
        {"[] * [[]]", "undef"},
        {"[[]] * [[]]", "undef"},
        {"[1,2] / [1,2]", "undef"},
        {"[1,2] % 2", "undef"},
        {"2 % [1,2]", "undef"},
        {"[1] + 1", "undef"},
        {"[1] * true", "undef"},
        {"[1] * undef", "undef"},
        {"[0:2] * 2", "undef"},
    });
}

TEST_CASE("Interp:the ^ operator's value, precedence and associativity", "[interp][issue126]") {
    checkArith({
        {"2^3", "8"},
        {"2^0.5 == sqrt(2)", "true"},
        {"2^3^2", "512"},  // right-associative
        {"-2^2", "-4"},    // tighter than a unary minus on its left...
        {"!2^2", "false"},
        {"(-2)^2", "4"},
        {"2^-1", "0.5"},   // ...but allows one on its right
        {"2^-1^2", "0.5"},
        {"-2^-2", "-0.25"},
        {"2 * 3^2", "18"}, // tighter than * and /
        {"2^3 * 2", "16"},
        {"1 / 2^2", "0.25"},
        {"2^3 == 8", "true"},
        {"[1,2,3][1]^2", "4"}, // looser than indexing
        {"[1,2,3].z^2", "9"},
        {"0^0", "1"},
        {"(-8)^(1/3)", "nan"},
        {"[1,2]^2", "undef"}, // numbers only
        {"2^[1,2]", "undef"},
        {"2^undef", "undef"},
        {"\"a\"^2", "undef"},
        {"2^true", "undef"},
    });
}

TEST_CASE("Interp:adding, subtracting and negating nest", "[interp][issue124]") {
    checkArith({
        {"[1,2,3] + [1,2,3]", "[2, 4, 6]"},
        {"[[1,2],[3,4]] + [[1,2],[3,4]]", "[[2, 4], [6, 8]]"},
        {"[[1,2],3] - [[1,1],1]", "[[0, 1], 2]"},
        {"-[[1,2],[3,4]]", "[[-1, -2], [-3, -4]]"},
        {"-[1,\"a\",[2]]", "[-1, undef, [-2]]"},
        {"[1,[2]] + [1,2]", "[2, undef]"},
        {"[1,\"a\"] + [1,\"b\"]", "[2, undef]"},
    });
}

TEST_CASE("Interp:vector add/sub length mismatch is undef", "[interp]") {
    // Unlike OpenSCAD, which truncates to the shorter vector (issue #45).
    checkArith({
        {"[1,2] + [1,2,3]", "undef"},
        {"[1,2,3] - [1,2]", "undef"},
        {"[[1,2],3] + [[1],3]", "[undef, 6]"},
    });
}

// ---------------------------------------------------------------------------
// Math domain errors propagate nan/inf like real OpenSCAD, not undef.
// Verified against a live OpenSCAD 2021.01 binary and OpenSCAD's own
// inf-tests.scad/norm-tests.scad/cross-tests.scad regression corpus: e.g.
// sqrt(-1) => nan, log(0) => -inf there, not undef.
// ---------------------------------------------------------------------------
TEST_CASE("Interp:math domain errors return nan/inf, matching OpenSCAD", "[interp]") {
    // evalVal (raw Value, as echo()/str() see it) — not evalNum, which
    // routes through evalNumber()'s deliberate finite-only clamp for
    // geometry-parameter consumers (see evalNumber's doc comment).
    REQUIRE(std::isnan(evalVal("sqrt(-1)").asNumber()));
    REQUIRE(std::isnan(evalVal("log(-1)").asNumber()));
    REQUIRE(evalVal("log(0)").asNumber() == -std::numeric_limits<double>::infinity());
    REQUIRE(std::isnan(evalVal("asin(2)").asNumber()));
    REQUIRE(std::isnan(evalVal("acos(2)").asNumber()));
    REQUIRE(evalNum("sqrt(4)") == Approx(2.0));
}

TEST_CASE("Interp:evalNumber (geometry-parameter path) folds nan/inf to 0.0", "[interp]") {
    // Unlike the raw language-level Value (previous test), a value consumed
    // as a CSG leaf/range parameter via evalNumber must never be nan/inf —
    // that would reach Manifold, which evalNumber's non-finite guard
    // exists specifically to prevent.
    REQUIRE(evalNum("sqrt(-1)") == 0.0);
    REQUIRE(evalNum("1/0") == 0.0);
    REQUIRE(evalNum("0/0") == 0.0);
}

// ---------------------------------------------------------------------------
// min/max no longer silently coerce bad args (issue #58)
// ---------------------------------------------------------------------------
TEST_CASE("Interp:min max reject non-numeric args", "[interp]") {
    REQUIRE(evalVal("max(3, \"abc\")").isUndef());
    REQUIRE(evalVal("min(3, \"abc\")").isUndef());
    REQUIRE(evalVal("max([1,2,3], 5)").isUndef()); // vector mixed with scalar
    REQUIRE(evalNum("max([1,2,3])") == Approx(3.0)); // sole vector arg still works
    REQUIRE(evalNum("min(3, 7)") == Approx(3.0));
}

// ---------------------------------------------------------------------------
// cross() validates element types like norm() (issue #57)
// ---------------------------------------------------------------------------
TEST_CASE("Interp:cross rejects non-numeric elements", "[interp]") {
    REQUIRE(evalVal("cross([\"a\",\"b\",\"c\"], [1,2,3])").isUndef());
    REQUIRE(evalNum("cross([1,0,0],[0,1,0])[2]") == Approx(1.0));
}

// ---------------------------------------------------------------------------
// Unchecked double->int casts no longer UB / leak "-nan" (issue #44)
// ---------------------------------------------------------------------------
TEST_CASE("Interp:index with huge index returns undef", "[interp]") {
    REQUIRE(evalVal("[1,2,3][1e20]").isUndef());
}

TEST_CASE("Interp:str never leaks nan text with a sign glitch", "[interp]") {
    // sqrt(-1) is a real nan Value (matching OpenSCAD), and str() must
    // print plain "nan" — never "-nan", which C++'s 0.0/0.0 can produce via
    // an implementation-defined negative sign bit that isn't meaningful for
    // NaN.
    REQUIRE(evalVal("str(sqrt(-1))").asString() == "nan");
    REQUIRE(evalVal("str(0/0)").asString() == "nan");
}

TEST_CASE("Interp:chr leaves out whatever isn't a character", "[interp][issue186]") {
    for (const char* expr : {"chr(1e20)", "chr(1/0)", "chr(0/0)", "chr(0)", "chr(-1)", "chr(55296)",
                             "chr(1114112)", "chr(\"a\")", "chr(undef)", "chr()", "chr([])"}) {
        INFO(expr);
        const Value v = evalVal(expr);
        REQUIRE(v.isString());
        CHECK(v.asString().empty());
    }
}

TEST_CASE("Interp:chr takes lists, ranges and several arguments", "[interp][issue186]") {
    CHECK(evalVal("chr([66, 67])").asString() == "BC");
    CHECK(evalVal("chr([65:70])").asString() == "ABCDEF");
    CHECK(evalVal("chr(65, 66)").asString() == "AB");
    CHECK(evalVal("chr(65, [66, [67:68], [\"x\", 233]])").asString() == "ABCD\xC3\xA9");
}

// ---------------------------------------------------------------------------
// General range-literal expressions (usable outside `for`)
// ---------------------------------------------------------------------------
TEST_CASE("Interp:range literal evaluates to a Range value, not a Vector", "[interp][bugfix]") {
    Value v = evalVal("[0:5]");
    REQUIRE(v.isRange());
    REQUIRE_FALSE(v.isVector());
    REQUIRE(v.asRange().start == Approx(0.0));
    REQUIRE(v.asRange().step == Approx(1.0)); // omitted step defaults to 1
    REQUIRE(v.asRange().end == Approx(5.0));
}

TEST_CASE("Interp:range literal with explicit step", "[interp][bugfix]") {
    Value v = evalVal("[0:2:10]");
    REQUIRE(v.isRange());
    REQUIRE(v.asRange().start == Approx(0.0));
    REQUIRE(v.asRange().step == Approx(2.0));
    REQUIRE(v.asRange().end == Approx(10.0));
}

TEST_CASE("Interp:range bounds can reference variables", "[interp][bugfix]") {
    Value v = evalVal("let (a = 2, b = 12) [a:2:b]");
    REQUIRE(v.isRange());
    REQUIRE(v.asRange().start == Approx(2.0));
    REQUIRE(v.asRange().step == Approx(2.0));
    REQUIRE(v.asRange().end == Approx(12.0));
}

TEST_CASE("Interp:expandRange produces the inclusive stepped sequence", "[interp][bugfix]") {
    Interpreter interp;
    auto vals = interp.expandRange({0.0, 2.0, 6.0}, {});
    REQUIRE(vals.size() == 4);
    REQUIRE(vals[0].asNumber() == Approx(0.0));
    REQUIRE(vals[1].asNumber() == Approx(2.0));
    REQUIRE(vals[2].asNumber() == Approx(4.0));
    REQUIRE(vals[3].asNumber() == Approx(6.0));
}

TEST_CASE("Interp:expandRange with negative step counts down", "[interp][bugfix]") {
    Interpreter interp;
    auto vals = interp.expandRange({10.0, -5.0, 0.0}, {});
    REQUIRE(vals.size() == 3);
    REQUIRE(vals[0].asNumber() == Approx(10.0));
    REQUIRE(vals[2].asNumber() == Approx(0.0));
}

TEST_CASE("Interp:expandRange with a zero step is empty, not infinite", "[interp][bugfix]") {
    Interpreter interp;
    REQUIRE(interp.expandRange({0.0, 0.0, 10.0}, {}).empty());
}

TEST_CASE("Interp:len() on a range counts its elements", "[interp][bugfix]") {
    REQUIRE(evalNum("len([0:2:10])") == Approx(6.0));
}

TEST_CASE("Interp:a range literal is truthy", "[interp][bugfix]") {
    REQUIRE(bool(evalVal("[0:5]")) == true);
}

// As in OpenSCAD 2021.01
TEST_CASE("Interp:indexing into a range yields its start, step and end", "[interp][bugfix]") {
    CHECK(evalNum("[5:2:20][0]") == 5);
    CHECK(evalNum("[5:2:20][1]") == 2);
    CHECK(evalNum("[5:2:20][2]") == 20);
    CHECK(evalNum("[1:3][1]") == 1);
    CHECK(evalNum("[5:2:20][2.9]") == 20);
    // Even if there are no values, or endless ones
    CHECK(evalNum("[3:1:0][2]") == 0);
    CHECK(evalVal("[0:1/0][2]").asNumber() == std::numeric_limits<double>::infinity());
    for (const char* index : {"3", "-1", "1/0", "0/0", "\"a\"", "true", "undef"}) {
        INFO(index);
        CHECK(evalVal(std::string("[5:2:20][") + index + "]").isUndef());
    }
}

TEST_CASE("Interp:an index is rounded towards 0", "[interp][bugfix]") {
    CHECK(evalNum("[5:2:20][-0.5]") == 5);
    CHECK(evalNum("[10, 11, 12][-0.5]") == 10);
    CHECK(evalNum("[10, 11, 12][1.9]") == 11);
    CHECK(evalVal("[10, 11, 12][-1]").isUndef());
    CHECK(evalVal("\"abc\"[-0.5]").asString() == "a");
}

// ---------------------------------------------------------------------------
// Vector/range dot-member access (.x/.y/.z/.w, swizzles, .begin/.step/.end)
// ---------------------------------------------------------------------------
TEST_CASE("Interp:vector .x/.y/.z/.w component access", "[interp][bugfix]") {
    REQUIRE(evalNum("[1,2,3].x") == Approx(1.0));
    REQUIRE(evalNum("[1,2,3].y") == Approx(2.0));
    REQUIRE(evalNum("[1,2,3].z") == Approx(3.0));
    REQUIRE(evalVal("[1,2,3].w").isUndef()); // only 3 elements
}

TEST_CASE("Interp:vector .r/.g/.b/.a are aliases for .x/.y/.z/.w", "[interp][bugfix]") {
    REQUIRE(evalNum("[1,2,3,4].r") == Approx(1.0));
    REQUIRE(evalNum("[1,2,3,4].g") == Approx(2.0));
    REQUIRE(evalNum("[1,2,3,4].b") == Approx(3.0));
    REQUIRE(evalNum("[1,2,3,4].a") == Approx(4.0));
}

TEST_CASE("Interp:multi-letter vector swizzle produces a vector in written order", "[interp][bugfix]") {
    Value v = evalVal("[1,2,3,4].xyzw");
    REQUIRE(v.isVector());
    REQUIRE(v.asVec().size() == 4);
    REQUIRE(v.asVec()[0].asNumber() == Approx(1.0));
    REQUIRE(v.asVec()[3].asNumber() == Approx(4.0));

    Value repeated = evalVal("[5,6,7].xr");
    REQUIRE(repeated.isVector());
    REQUIRE(repeated.asVec().size() == 2);
    REQUIRE(repeated.asVec()[0].asNumber() == Approx(5.0));
    REQUIRE(repeated.asVec()[1].asNumber() == Approx(5.0));

    Value rrrr = evalVal("[9,8,7].rrrr");
    REQUIRE(rrrr.isVector());
    REQUIRE(rrrr.asVec().size() == 4);
    for (const auto& e : rrrr.asVec())
        REQUIRE(e.asNumber() == Approx(9.0));
}

TEST_CASE("Interp:range .begin/.step/.end access", "[interp][bugfix]") {
    REQUIRE(evalNum("[1:2:10].begin") == Approx(1.0));
    REQUIRE(evalNum("[1:2:10].step")  == Approx(2.0));
    REQUIRE(evalNum("[1:2:10].end")   == Approx(10.0));
    REQUIRE(evalNum("[1:10].step")    == Approx(1.0)); // default step
}

TEST_CASE("Interp:member access on a non-vector/range value is undef", "[interp][bugfix]") {
    // `5.x` isn't used here: the lexer's number grammar allows a bare
    // trailing dot (`3.` is a valid float literal, matching OpenSCAD's own
    // number grammar), so "5.x" tokenizes as Number("5.") followed by a
    // separate Ident("x") rather than Number(5) Dot Ident(x) — an
    // inherent lexical ambiguity, not something a member-access feature can
    // resolve, and not how member access is ever written on a real
    // (non-literal) expression.
    REQUIRE(evalVal("let(n = 5) n.x").isUndef());
    REQUIRE(evalVal("\"abc\".x").isUndef());
}

TEST_CASE("Interp:chained member access", "[interp][bugfix]") {
    REQUIRE(evalNum("[[1,2,3],[4,5,6]][1].y") == Approx(5.0));
}

// ---------------------------------------------------------------------------
// List comprehensions and `each`
// ---------------------------------------------------------------------------
TEST_CASE("Interp:basic list comprehension over a range", "[interp][bugfix]") {
    Value v = evalVal("[for (i = [0:3]) i * 2]");
    REQUIRE(v.isVector());
    REQUIRE(v.asVec().size() == 4);
    REQUIRE(v.asVec()[0].asNumber() == Approx(0.0));
    REQUIRE(v.asVec()[1].asNumber() == Approx(2.0));
    REQUIRE(v.asVec()[2].asNumber() == Approx(4.0));
    REQUIRE(v.asVec()[3].asNumber() == Approx(6.0));
}

TEST_CASE("Interp:list comprehension over an existing vector variable", "[interp][bugfix]") {
    Value v = evalVal("let (pts = [10, 20, 30]) [for (p = pts) p + 1]");
    REQUIRE(v.isVector());
    REQUIRE(v.asVec().size() == 3);
    REQUIRE(v.asVec()[0].asNumber() == Approx(11.0));
    REQUIRE(v.asVec()[2].asNumber() == Approx(31.0));
}

TEST_CASE("Interp:list comprehension with if filter drops non-matching elements", "[interp][bugfix]") {
    Value v = evalVal("[for (i = [0:5]) if (i % 2 == 0) i]");
    REQUIRE(v.isVector());
    REQUIRE(v.asVec().size() == 3); // 0, 2, 4
    REQUIRE(v.asVec()[0].asNumber() == Approx(0.0));
    REQUIRE(v.asVec()[1].asNumber() == Approx(2.0));
    REQUIRE(v.asVec()[2].asNumber() == Approx(4.0));
}

TEST_CASE("Interp:list comprehension with if/else keeps one branch's value per iteration", "[interp][bugfix]") {
    Value v = evalVal("[for (i = [0:3]) if (i % 2 == 0) i else -i]");
    REQUIRE(v.asVec().size() == 4);
    REQUIRE(v.asVec()[0].asNumber() == Approx(0.0));
    REQUIRE(v.asVec()[1].asNumber() == Approx(-1.0));
    REQUIRE(v.asVec()[2].asNumber() == Approx(2.0));
    REQUIRE(v.asVec()[3].asNumber() == Approx(-3.0));
}

TEST_CASE("Interp:list comprehension each flattens a nested vector into the result", "[interp][bugfix]") {
    Value v = evalVal("[for (i = [0:2]) each [i, i]]");
    REQUIRE(v.asVec().size() == 6); // [0,0, 1,1, 2,2]
    REQUIRE(v.asVec()[0].asNumber() == Approx(0.0));
    REQUIRE(v.asVec()[1].asNumber() == Approx(0.0));
    REQUIRE(v.asVec()[2].asNumber() == Approx(1.0));
    REQUIRE(v.asVec()[5].asNumber() == Approx(2.0));
}

TEST_CASE("Interp:list comprehension each flattens a range", "[interp][bugfix]") {
    Value v = evalVal("[for (i = [0:1]) each [i:i+2]]");
    REQUIRE(v.asVec().size() == 6); // [0,1,2, 1,2,3]
    REQUIRE(v.asVec()[0].asNumber() == Approx(0.0));
    REQUIRE(v.asVec()[2].asNumber() == Approx(2.0));
    REQUIRE(v.asVec()[3].asNumber() == Approx(1.0));
}

TEST_CASE("Interp:list comprehension loop variable does not leak past the comprehension", "[interp][bugfix]") {
    Value v = evalVal("let (i = 99) [ [for (i = [0:1]) i], i ]");
    REQUIRE(v.isVector());
    REQUIRE(v.asVec().size() == 2);
    REQUIRE(v.asVec()[1].asNumber() == Approx(99.0)); // outer i restored
}

TEST_CASE("Interp:each as a plain list element flattens a vector", "[interp][bugfix]") {
    Value v = evalVal("[each [1, 2], 3]");
    REQUIRE(v.asVec().size() == 3);
    REQUIRE(v.asVec()[0].asNumber() == Approx(1.0));
    REQUIRE(v.asVec()[1].asNumber() == Approx(2.0));
    REQUIRE(v.asVec()[2].asNumber() == Approx(3.0));
}

TEST_CASE("Interp:each on a non-list value falls back to a single element", "[interp][bugfix]") {
    Value v = evalVal("[each 5, 6]");
    REQUIRE(v.asVec().size() == 2);
    REQUIRE(v.asVec()[0].asNumber() == Approx(5.0));
    REQUIRE(v.asVec()[1].asNumber() == Approx(6.0));
}

// ---------------------------------------------------------------------------
// Review follow-ups: range equality, and a joint budget across nested
// list comprehensions (PR #68 review)
// ---------------------------------------------------------------------------
TEST_CASE("Interp:two identical range literals compare equal", "[interp][bugfix]") {
    REQUIRE(bool(evalVal("[0:5] == [0:5]")) == true);
}

TEST_CASE("Interp:ranges with different bounds/step compare unequal", "[interp][bugfix]") {
    REQUIRE(bool(evalVal("[0:5] == [0:2:5]")) == false);
    REQUIRE(bool(evalVal("[0:5] == [0:6]")) == false);
}

TEST_CASE("Interp:a range is not equal to an expanded vector with the same values", "[interp][bugfix]") {
    // Different tags -> valEqRec's tag check fails before it even looks at
    // rangeStart/step/end, matching OpenSCAD treating range and list as
    // distinct types.
    REQUIRE(bool(evalVal("[0:2] == [0,1,2]")) == false);
}

// ---------------------------------------------------------------------------
// v3.5 — PI / $preview / $t
// ---------------------------------------------------------------------------
TEST_CASE("Interp:PI is a predefined constant", "[interp][v35]") {
    REQUIRE(evalNum("PI") == Approx(3.14159265358979323846));
    REQUIRE(evalNum("sin(PI / 2 * 180 / PI)") == Approx(1.0)); // sanity: usable in expressions
}

TEST_CASE("Interp:PI can be shadowed by a user assignment", "[interp][v35]") {
    // Matches OpenSCAD: PI is a default, not a protected keyword.
    Interpreter interp = loadEnv("PI = 3;");
    REQUIRE(interp.getVar("PI").asNumber() == Approx(3.0));
}

TEST_CASE("Interp:$preview and $t have sane defaults", "[interp][v35]") {
    REQUIRE(bool(evalVal("$preview")) == true);
    REQUIRE(evalNum("$t") == Approx(0.0));
}

// ---------------------------------------------------------------------------
// v3.5 (deferred) — $vpr / $vpt / $vpd
// ---------------------------------------------------------------------------
TEST_CASE("Interp:$vpr/$vpt/$vpd default to OpenSCAD's own defaults", "[interp][v35]") {
    Value vpr = evalVal("$vpr");
    REQUIRE(vpr.isVector());
    REQUIRE(vpr.asVec().size() == 3);
    REQUIRE(vpr.asVec()[0].asNumber() == Approx(55.0));
    REQUIRE(vpr.asVec()[1].asNumber() == Approx(0.0));
    REQUIRE(vpr.asVec()[2].asNumber() == Approx(25.0));

    Value vpt = evalVal("$vpt");
    REQUIRE(vpt.isVector());
    REQUIRE(vpt.asVec().size() == 3);
    REQUIRE(vpt.asVec()[0].asNumber() == Approx(0.0));
    REQUIRE(vpt.asVec()[1].asNumber() == Approx(0.0));
    REQUIRE(vpt.asVec()[2].asNumber() == Approx(0.0));

    REQUIRE(evalNum("$vpd") == Approx(140.0));
    REQUIRE(evalNum("$vpf") == Approx(22.5));
}

TEST_CASE("Interp:setViewport overrides $vpr/$vpt/$vpd/$vpf", "[interp][v35]") {
    Lexer  lexer("_a = $vpr; _b = $vpt; _c = $vpd; _d = $vpf;");
    auto   tokens = lexer.tokenize();
    Parser parser(std::move(tokens));
    auto   result = parser.parse();
    REQUIRE(result.assignments.size() == 4);

    Interpreter interp;
    interp.setViewport(10.0, 20.0, 30.0, 1.0, 2.0, 3.0, 99.0, 40.0);

    Value vpr = interp.evaluate(*result.assignments[0].value);
    REQUIRE(vpr.asVec()[0].asNumber() == Approx(10.0));
    REQUIRE(vpr.asVec()[1].asNumber() == Approx(20.0));
    REQUIRE(vpr.asVec()[2].asNumber() == Approx(30.0));

    Value vpt = interp.evaluate(*result.assignments[1].value);
    REQUIRE(vpt.asVec()[0].asNumber() == Approx(1.0));
    REQUIRE(vpt.asVec()[1].asNumber() == Approx(2.0));
    REQUIRE(vpt.asVec()[2].asNumber() == Approx(3.0));

    Value vpd = interp.evaluate(*result.assignments[2].value);
    REQUIRE(vpd.asNumber() == Approx(99.0));

    Value vpf = interp.evaluate(*result.assignments[3].value);
    REQUIRE(vpf.asNumber() == Approx(40.0));
}

TEST_CASE("Interp:$vpr/$vpt/$vpd can be shadowed by a user assignment", "[interp][v35]") {
    // Matches OpenSCAD: these are defaults, not protected keywords.
    Interpreter interp = loadEnv("$vpd = 7; $vpt = [1,1,1];");
    REQUIRE(interp.getVar("$vpd").asNumber() == Approx(7.0));
    REQUIRE(interp.getVar("$vpt").asVec()[0].asNumber() == Approx(1.0));
}

// ---------------------------------------------------------------------------
// v3.5 — is_undef / is_bool / is_num / is_string / is_list / is_function
// ---------------------------------------------------------------------------
TEST_CASE("Interp:is_undef distinguishes undef from other falsy values", "[interp][v35]") {
    REQUIRE(bool(evalVal("is_undef(undef)")) == true);
    REQUIRE(bool(evalVal("is_undef(some_never_declared_var)")) == true);
    REQUIRE(bool(evalVal("is_undef(0)")) == false);
    REQUIRE(bool(evalVal("is_undef(false)")) == false);
    REQUIRE(bool(evalVal("is_undef([])")) == false);
}

TEST_CASE("Interp:is_bool/is_num/is_string/is_list each match only their own type", "[interp][v35]") {
    REQUIRE(bool(evalVal("is_bool(true)")) == true);
    REQUIRE(bool(evalVal("is_bool(1)")) == false);
    REQUIRE(bool(evalVal("is_num(42)")) == true);
    REQUIRE(bool(evalVal("is_num(\"42\")")) == false);
    REQUIRE(bool(evalVal("is_string(\"hi\")")) == true);
    REQUIRE(bool(evalVal("is_string(5)")) == false);
    REQUIRE(bool(evalVal("is_list([1,2,3])")) == true);
    REQUIRE(bool(evalVal("is_list(\"abc\")")) == false);
}

TEST_CASE("Interp:is_function matches only function-literal values", "[interp][v35]") {
    REQUIRE(bool(evalVal("is_function(42)")) == false);
    REQUIRE(bool(evalVal("is_function(\"f\")")) == false);
}

// ---------------------------------------------------------------------------
// v3.6 — first-class function literals: `f = function(x) expr;`
// ---------------------------------------------------------------------------
TEST_CASE("Interp:function literal assigned to a variable is callable by name", "[interp][v36]") {
    auto ctx = loadEnvWithFuncs("f = function(x) x * 2;");
    REQUIRE(ctx.interp.getVar("f").isFunction());
    REQUIRE(bool(ctx.interp.getVar("f")) == true); // functions are always truthy
    ExprNode call = makeCall("f", {21.0});
    REQUIRE(ctx.interp.evalNumber(call) == Approx(42.0));
}

TEST_CASE("Interp:is_function recognizes a function-literal value", "[interp][v36]") {
    auto ctx = loadEnvWithFuncs("f = function(x) x;");
    REQUIRE(ctx.interp.getVar("f").isFunction());
    FunctionCall fc;
    fc.name = "is_function";
    FunctionArg arg;
    arg.value = makeExpr(VarRef{"f", {}});
    fc.args.push_back(std::move(arg));
    ExprNode isFnCall = std::move(fc);
    REQUIRE(bool(ctx.interp.evaluate(isFnCall)) == true);
}

TEST_CASE("Interp:function literal with a default parameter", "[interp][v36]") {
    auto ctx = loadEnvWithFuncs("f = function(x, y=10) x + y;");
    ExprNode call1 = makeCall("f", {5.0});
    REQUIRE(ctx.interp.evalNumber(call1) == Approx(15.0));
    ExprNode call2 = makeCall("f", {5.0, 1.0});
    REQUIRE(ctx.interp.evalNumber(call2) == Approx(6.0));
}

TEST_CASE("Interp:function literal closes over its defining scope", "[interp][v36]") {
    auto ctx = loadEnvWithFuncs("k = 100; f = function(x) x + k;");
    ExprNode call = makeCall("f", {5.0});
    REQUIRE(ctx.interp.evalNumber(call) == Approx(105.0));
}

TEST_CASE("Interp:function literal passed as a higher-order argument", "[interp][v36]") {
    auto ctx = loadEnvWithFuncs("function apply(f, x) = f(x); g = function(x) x + 1;");
    FunctionCall fc;
    fc.name = "apply";
    FunctionArg fArg; fArg.value = makeExpr(VarRef{"g", {}});
    FunctionArg xArg; xArg.value = makeExpr(NumberLit{10.0, {}});
    fc.args.push_back(std::move(fArg));
    fc.args.push_back(std::move(xArg));
    ExprNode call = std::move(fc);
    REQUIRE(ctx.interp.evalNumber(call) == Approx(11.0));
}

TEST_CASE("Interp:calling a parenthesised function-literal expression directly (IIFE)", "[interp][currying]") {
    auto ctx = loadEnvWithFuncs("y = (function(x) x + 1)(10);");
    REQUIRE(ctx.interp.getVar("y").asNumber() == Approx(11.0));
}

TEST_CASE("Interp:curried function literal invoked twice in one expression", "[interp][currying]") {
    // Mirrors OpenSCAD's own misc/allexpressions.scad regression case.
    auto ctx = loadEnvWithFuncs(
        "jj = (function(x) function(y) x + y)(2)(5);");
    REQUIRE(ctx.interp.getVar("jj").asNumber() == Approx(7.0));
}

TEST_CASE("Interp:calling the closure result of a named function call", "[interp][currying]") {
    // adder(2) itself returns a closure (not a number); adder(2)(5) calls
    // that result. Exercises CallExpr chained directly onto a FunctionCall,
    // not just onto a parenthesised FunctionLit. Built as a manual AST
    // (like the neighboring named-function tests above) rather than via a
    // source-level `jj = adder(2)(5);` assignment purely to stay consistent
    // with its sibling tests above/below — loadFunctions() now runs before
    // loadAssignments() (see loadEnvWithFuncs below), so a source-level
    // assignment calling a function works fine here too.
    auto ctx = loadEnvWithFuncs("function adder(x) = function(y) x + y;");

    FunctionCall innerCall;
    innerCall.name = "adder";
    FunctionArg xArg; xArg.value = makeExpr(NumberLit{2.0, {}});
    innerCall.args.push_back(std::move(xArg));

    CallExpr outerCall;
    outerCall.callee = makeExpr(std::move(innerCall));
    FunctionArg yArg; yArg.value = makeExpr(NumberLit{5.0, {}});
    outerCall.args.push_back(std::move(yArg));

    ExprNode call = std::move(outerCall);
    REQUIRE(ctx.interp.evalNumber(call) == Approx(7.0));
}

TEST_CASE("Interp:calling a non-function expression's result yields undef", "[interp][currying]") {
    auto ctx = loadEnvWithFuncs("y = (1 + 1)(5);");
    REQUIRE_FALSE(bool(ctx.interp.getVar("y")));
}

TEST_CASE("Interp:function literal bound directly to a name can recurse by that name", "[interp][v36]") {
    // `name = function(...) ... name(...) ...;` seeds the closure's own
    // captured environment with `name -> itself`, so this doesn't need a
    // named `function` def to recurse.
    auto ctx = loadEnvWithFuncs("fact = function(n) n <= 1 ? 1 : n * fact(n - 1);");
    ExprNode call = makeCall("fact", {6.0});
    REQUIRE(ctx.interp.evalNumber(call) == Approx(720.0));
}

TEST_CASE("Interp:$special named arg overrides a special var inside a named function call",
          "[interp][v37]") {
    // f($fn=64) makes $fn=64 visible inside f's body even though f doesn't
    // declare an $fn parameter — a dynamically-scoped special-variable
    // override, not an ordinary named argument (which OpenSCAD would
    // instead just discard if unmatched by a declared parameter). Found via
    // a corpus comparison against OpenSCAD's own test suite (see
    // docs/roadmap.md v3.7): the parser used to reject `$fn=` entirely in a
    // plain function-call argument list.
    auto ctx = loadEnvWithFuncs("function f() = $fn;");
    FunctionCall fc;
    fc.name = "f";
    FunctionArg dollarArg;
    dollarArg.name  = "$fn";
    dollarArg.value = makeExpr(NumberLit{64.0, {}});
    fc.args.push_back(std::move(dollarArg));
    ExprNode call = std::move(fc);
    REQUIRE(ctx.interp.evalNumber(call) == Approx(64.0));

    // Without the override, $fn falls back to whatever's in scope (0 here,
    // since none was ever set).
    ExprNode plainCall = makeCall("f", {});
    REQUIRE(ctx.interp.evalNumber(plainCall) == Approx(0.0));
}

TEST_CASE("Interp:$special named arg overrides a special var inside a function-literal call",
          "[interp][v37]") {
    // Same override as the named-function case above, but through
    // callClosure() instead of the named-FunctionDef path — a separate copy
    // of the same binding loop (Interpreter.cpp), so it needs its own
    // coverage rather than relying on the named-function test to catch a
    // regression here too (per PR #92 review).
    auto ctx = loadEnvWithFuncs("h = function() $fn;");
    FunctionCall fc;
    fc.name = "h";
    FunctionArg dollarArg;
    dollarArg.name  = "$fn";
    dollarArg.value = makeExpr(NumberLit{64.0, {}});
    fc.args.push_back(std::move(dollarArg));
    ExprNode call = std::move(fc);
    REQUIRE(ctx.interp.evalNumber(call) == Approx(64.0));

    // Without the override, $fn falls back to whatever's in scope (0 here).
    ExprNode plainCall = makeCall("h", {});
    REQUIRE(ctx.interp.evalNumber(plainCall) == Approx(0.0));
}

TEST_CASE("Interp:copying a function-literal variable does not leak into the original's scope", "[interp][v36]") {
    // `h = f;` is a plain copy, not a new literal — it must not retroactively
    // mutate f's captured environment (e.g. by injecting "h" as a self-ref).
    auto ctx = loadEnvWithFuncs("f = function(x) x + 1; h = f;");
    ExprNode callF = makeCall("f", {1.0});
    ExprNode callH = makeCall("h", {2.0});
    REQUIRE(ctx.interp.evalNumber(callF) == Approx(2.0));
    REQUIRE(ctx.interp.evalNumber(callH) == Approx(3.0));
}

TEST_CASE("Interp:self-recursive function literal does not leak a shared_ptr reference cycle",
          "[interp][v36][bugfix]") {
    // Regression test for a real bug: seeding recursion by storing a Value
    // that itself holds `closure` back into `closure->vars` would make
    // ClosureEnv reference itself through a shared_ptr cycle, which
    // shared_ptr can never collect — every self-recursive function literal
    // would leak its captured environment for the process lifetime.
    std::weak_ptr<ClosureEnv> weakClosure;
    {
        auto ctx = loadEnvWithFuncs("fact = function(n) n <= 1 ? 1 : n * fact(n - 1);");
        Value f = ctx.interp.getVar("fact");
        REQUIRE(f.isFunction());
        weakClosure = f.asClosure();
        REQUIRE_FALSE(weakClosure.expired());

        ExprNode call = makeCall("fact", {6.0});
        REQUIRE(ctx.interp.evalNumber(call) == Approx(720.0));
    }
    // ctx (and its Interpreter's env) and the local `f` are both gone now —
    // if the ClosureEnv were kept alive by a cycle, this would still be false.
    REQUIRE(weakClosure.expired());
}

// ---------------------------------------------------------------------------
// v3.5 — search()
// ---------------------------------------------------------------------------
TEST_CASE("Interp:search single character returns a flat index vector", "[interp][v35]") {
    Value v = evalVal("search(\"a\", \"abcdabcd\")");
    REQUIRE(v.isVector());
    REQUIRE(v.asVec().size() == 1);
    REQUIRE(v.asVec()[0].asNumber() == Approx(0.0));
}

TEST_CASE("Interp:search with num_returns_per_match=0 returns every match", "[interp][v35]") {
    // A non-default num_returns_per_match nests even a single-character
    // match_value's results in its own sub-vector (verified against a live
    // OpenSCAD 2021.01 binary: search("a", "abcdabcd", 0) == [[0, 4]]).
    Value v = evalVal("search(\"a\", \"abcdabcd\", 0)");
    REQUIRE(v.isVector());
    REQUIRE(v.asVec().size() == 1);
    REQUIRE(v.asVec()[0].isVector());
    REQUIRE(v.asVec()[0].asVec().size() == 2);
    REQUIRE(v.asVec()[0].asVec()[0].asNumber() == Approx(0.0));
    REQUIRE(v.asVec()[0].asVec()[1].asNumber() == Approx(4.0));
}

TEST_CASE("Interp:search with no match returns an empty vector", "[interp][v35]") {
    Value v = evalVal("search(\"e\", \"abcdabcd\")");
    REQUIRE(v.isVector());
    REQUIRE(v.asVec().empty());
}

TEST_CASE("Interp:search with a multi-character match_value inlines one index per character at the default num_returns_per_match", "[interp][v35]") {
    // At the default num_returns_per_match=1, each character's single match
    // is inlined directly into the outer vector, not nested in its own
    // sub-vector (verified against a live OpenSCAD 2021.01 binary:
    // search("abc", "abcdabcd") == [0, 1, 2], matching OpenSCAD's own
    // search-tests.scad regression file: search("abe", table) == [0, 1, 8]).
    Value v = evalVal("search(\"abc\", \"abcdabcd\")");
    REQUIRE(v.isVector());
    REQUIRE(v.asVec().size() == 3);
    REQUIRE(v.asVec()[0].asNumber() == Approx(0.0)); // 'a' -> 0
    REQUIRE(v.asVec()[1].asNumber() == Approx(1.0)); // 'b' -> 1
    REQUIRE(v.asVec()[2].asNumber() == Approx(2.0)); // 'c' -> 2
}

TEST_CASE("Interp:search with num_returns_per_match != 1 nests one sub-vector per character", "[interp][v35]") {
    Value v = evalVal("search(\"abc\", \"abcdabcd\", 0)");
    REQUIRE(v.isVector());
    REQUIRE(v.asVec().size() == 3);
    for (const auto& e : v.asVec()) REQUIRE(e.isVector());
    REQUIRE(v.asVec()[0].asVec()[0].asNumber() == Approx(0.0)); // 'a' -> [0]
    REQUIRE(v.asVec()[1].asVec()[0].asNumber() == Approx(1.0)); // 'b' -> [1]
    REQUIRE(v.asVec()[2].asVec()[0].asNumber() == Approx(2.0)); // 'c' -> [2]
}

TEST_CASE("Interp:search over a table uses index_col_num to pick the compared column", "[interp][v35]") {
    Value v = evalVal("search(3, [[1,\"x\"],[3,\"y\"],[3,\"z\"]], 0, 0)");
    REQUIRE(v.isVector());
    REQUIRE(v.asVec().size() == 2);
    REQUIRE(v.asVec()[0].asNumber() == Approx(1.0));
    REQUIRE(v.asVec()[1].asNumber() == Approx(2.0));
}

TEST_CASE("Interp:search with index_col_num=-1 compares a vector match_value against the whole row",
          "[interp][v35]") {
    // PR #72 review follow-up: -1 means "match_value matches the entire row
    // vector", not a specific column. It also suppresses the usual
    // per-element decomposition of a vector match_value (search() normally
    // treats a vector match_value as one needle per element), since here the
    // whole vector *is* the needle being compared row-by-row.
    Value v = evalVal("search([3,\"y\"], [[1,\"x\"],[3,\"y\"],[3,\"z\"]], 0, -1)");
    REQUIRE(v.isVector());
    REQUIRE(v.asVec().size() == 1);
    REQUIRE(v.asVec()[0].asNumber() == Approx(1.0));
}

TEST_CASE("Interp:search with a negative index_col_num other than -1 matches nothing", "[interp][v35]") {
    REQUIRE(evalVal("search(3, [[1,\"x\"],[3,\"y\"]], 0, -2)").asVec().empty());
}

// ---------------------------------------------------------------------------
// v3.5 — version() / version_num()
// ---------------------------------------------------------------------------
TEST_CASE("Interp:version_num reports a fixed OpenSCAD-compatibility level", "[interp][v35]") {
    REQUIRE(evalNum("version_num()") == Approx(20190500.0));
    REQUIRE(bool(evalVal("version_num() >= 20190500")) == true);
}

TEST_CASE("Interp:version returns a [major,minor,patch] vector matching version_num", "[interp][v35]") {
    Value v = evalVal("version()");
    REQUIRE(v.isVector());
    REQUIRE(v.asVec().size() == 3);
    REQUIRE(v.asVec()[0].asNumber() == Approx(2019.0));
    REQUIRE(v.asVec()[1].asNumber() == Approx(5.0));
    REQUIRE(v.asVec()[2].asNumber() == Approx(0.0));
}

// ---------------------------------------------------------------------------
// assert()/echo() as chainable expressions (issue #109). Expected values and
// echo order were checked against a live OpenSCAD 2021.01 binary.
// ---------------------------------------------------------------------------
using EchoLog = std::vector<std::string>;

TEST_CASE("Interp:passing assert expression evaluates to its body", "[interp][issue109]") {
    auto ctx = loadEnvWithFuncs("function f(x) = assert(x > 0, \"must be positive\") x * 2;"
                                "a = f(3); b = assert(true) 1 + 2 * 3; c = assert(true);"
                                "d = (assert(true) [1, 2])[1];");
    REQUIRE_FALSE(ctx.interp.evalAbort());
    REQUIRE(ctx.interp.getVar("a").asNumber() == Approx(6.0));
    REQUIRE(ctx.interp.getVar("b").asNumber() == Approx(7.0));
    REQUIRE(ctx.interp.getVar("c").isUndef());
    REQUIRE(ctx.interp.getVar("d").asNumber() == Approx(2.0));
}

TEST_CASE("Interp:failing assert expression aborts with its message", "[interp][issue109]") {
    auto ctx = loadEnvWithFuncs("function f(x) = assert(x > 0, \"must be positive\") x * 2;\n"
                                "a = f(-1); b = echo(\"unreachable\") 1;");
    REQUIRE(ctx.interp.evalAbort());
    const auto& abort = *ctx.interp.evalAbort();
    REQUIRE(abort.kind == Interpreter::EvalAbort::Kind::AssertFailed);
    REQUIRE(abort.message == "\"must be positive\"");
    REQUIRE(abort.loc.line == 0);
    REQUIRE(ctx.interp.getVar("a").isUndef());
    REQUIRE(ctx.interp.takeEchoMessages().empty());
}

TEST_CASE("Interp:assert binds condition/message by name and by position", "[interp][issue109]") {
    auto messageOf = [](std::string_view src) {
        auto ctx = loadEnvWithFuncs(src);
        return ctx.interp.evalAbort() ? ctx.interp.evalAbort()->message : std::string("passed");
    };
    REQUIRE(messageOf("a = assert(message = \"m\", condition = false) 1;") == "\"m\"");
    REQUIRE(messageOf("a = assert(message = \"m\", condition = true) 1;") == "passed");
    REQUIRE(messageOf("a = assert(message = \"m\", false) 1;") == "\"m\"");
    REQUIRE(messageOf("a = assert(1, 2, condition = false) 1;") == "2");
    REQUIRE(messageOf("a = assert(false) 1;") == "");
    REQUIRE(messageOf("a = assert(true, \"m\", \"extra\") 1;") == "passed");
    // No condition at all is a failure, not a vacuous pass.
    REQUIRE(messageOf("a = assert() 1;") == "");
}

TEST_CASE("Interp:assert evaluates its message even when the condition holds",
          "[interp][issue109]") {
    auto ctx = loadEnvWithFuncs("a = assert(true, echo(\"msg evaluated\") \"m\") 1;");
    REQUIRE_FALSE(ctx.interp.evalAbort());
    REQUIRE(ctx.interp.takeEchoMessages() == EchoLog{"ECHO: \"msg evaluated\""});
}

TEST_CASE("Interp:echo expression logs before evaluating its body", "[interp][issue109]") {
    auto ctx = loadEnvWithFuncs("a = echo(\"outer\", n = 3) echo([1, \"s\"]) 5; b = echo();");
    REQUIRE(ctx.interp.getVar("a").asNumber() == Approx(5.0));
    REQUIRE(ctx.interp.getVar("b").isUndef());
    REQUIRE(ctx.interp.takeEchoMessages() ==
            EchoLog{"ECHO: \"outer\", n = 3", "ECHO: [1, \"s\"]", "ECHO:"});
    REQUIRE(ctx.interp.takeEchoMessages().empty()); // taking drains the log
}

TEST_CASE("Interp:echo prints nothing when one of its arguments aborts", "[interp][issue109]") {
    auto ctx = loadEnvWithFuncs("a = echo(\"x\", assert(false) 1) 2;");
    REQUIRE(ctx.interp.evalAbort());
    REQUIRE(ctx.interp.takeEchoMessages().empty());
}

TEST_CASE("Interp:short-circuited and untaken assert/echo never run", "[interp][issue109]") {
    auto ctx = loadEnvWithFuncs("a = false && (assert(false) true);"
                                "b = true || (echo(\"no\") true);"
                                "c = true ? 1 : assert(false) echo(\"no\") 2;");
    REQUIRE_FALSE(ctx.interp.evalAbort());
    REQUIRE(ctx.interp.takeEchoMessages().empty());
    REQUIRE(ctx.interp.getVar("c").asNumber() == Approx(1.0));
}

TEST_CASE("Interp:assert/echo work in list comprehensions, closures and let",
          "[interp][issue109]") {
    auto ctx = loadEnvWithFuncs("a = [for (i = [0:2]) echo(i) i * 2];"
                                "g = function(x) assert(x > 0, x) x + 1;"
                                "b = let(k = 2) assert(k == 2) g(k);"
                                "c = g(0);");
    REQUIRE(ctx.interp.getVar("a").asVec().size() == 3);
    REQUIRE(ctx.interp.getVar("a").asVec()[2].asNumber() == Approx(4.0));
    REQUIRE(ctx.interp.getVar("b").asNumber() == Approx(3.0));
    REQUIRE(ctx.interp.takeEchoMessages() == EchoLog{"ECHO: 0", "ECHO: 1", "ECHO: 2"});
    REQUIRE(ctx.interp.evalAbort());
    REQUIRE(ctx.interp.evalAbort()->message == "0");
}

TEST_CASE("Interp:assert/echo keep a call in tail position", "[interp][issue109]") {
    // 50,000 calls is far more than the stack has room for, so this only works if
    // evalFunctionBody() looks through both forms.
    auto ctx = loadEnvWithFuncs("function f(n) = assert(n >= 0) n == 0 ? \"done\" : f(n - 1);"
                                "function g(n) = echo(n) n == 0 ? \"done\" : g(n - 1);"
                                "a = f(50000); b = g(1000);");
    REQUIRE_FALSE(ctx.interp.evalAbort());
    REQUIRE(ctx.interp.getVar("a").asString() == "done");
    REQUIRE(ctx.interp.getVar("b").asString() == "done");
    REQUIRE(ctx.interp.takeEchoMessages().size() == 1001);
}

TEST_CASE("Interp:the first abort wins over any later one", "[interp][issue109]") {
    // The aborted condition reads as undef (false), selecting the endlessly
    // tail-recursive else branch. That must stop at once and still report the
    // assert, not run on to a "recursion detected" abort.
    auto ctx = loadEnvWithFuncs("function f(n) = (assert(false, \"first\") true) ? 0 : f(n);"
                                "a = f(1); b = assert(false, \"second\") 1;");
    REQUIRE(ctx.interp.evalAbort());
    REQUIRE(ctx.interp.evalAbort()->kind == Interpreter::EvalAbort::Kind::AssertFailed);
    REQUIRE(ctx.interp.evalAbort()->message == "\"first\"");
}

// ---------------------------------------------------------------------------
// Scope lifetime: closures share their scope, which must not leak (issue #136)
// ---------------------------------------------------------------------------
TEST_CASE("Interpreter:scopes with function literals are freed", "[interpreter][issue136]") {
    for (const char* src :
         {"f = function(n) n == 0 ? 0 : f(n - 1); a = f(3);",
          "f = let(a = 1) function() a;", // stored outside the scope it's written in
          "function make(x) = function() x; a = make(1); b = [make(2), [a]];",
          "h = [for (i = [0:3]) let(g = function() i) [g, g]];",
          "a = function() b; b = function() a;"}) {
        INFO(src);
        std::weak_ptr<Scope> file;
        {
            Interpreter interp = loadEnv(src);
            file = interp.currentScope();
            CHECK_FALSE(file.expired());
        }
        CHECK(file.expired());
    }
}

TEST_CASE("Interpreter:a left scope is freed along with its closures", "[interpreter][issue136]") {
    // Within one build, not just at the end of it: a function may make
    // closures any number of times.
    auto isFreed = [](const char* src) {
        Lexer lexer(src);
        Parser parser(lexer.tokenize());
        const auto parsed = parser.parse();
        Interpreter interp;
        std::weak_ptr<Scope> weak;
        {
            const auto guard = interp.enterScope();
            weak = interp.currentScope();
            interp.loadAssignments(parsed);
        }
        return weak.expired();
    };
    CHECK(isFreed("x = 1;"));
    CHECK(isFreed("f = function(n) n == 0 ? 0 : f(n - 1);"));
    CHECK(isFreed("f = function() g; g = f; h = function() f;"));
}

TEST_CASE("Interpreter:a long chain of closures is freed without recursion",
          "[interpreter][issue136]") {
    Lexer lexer("function f(n, k) = n == 0 ? 1 : f(n - 1, function() k); a = f(200000, 0);");
    Parser parser(lexer.tokenize());
    const auto parsed = parser.parse();
    Interpreter interp;
    interp.loadFunctions(parsed);
    interp.loadAssignments(parsed);
    CHECK(interp.getVar("a").asNumber() == 1.0);
}

TEST_CASE("Interpreter:leaving a scope restores the $-variables", "[interpreter][issue136]") {
    Interpreter interp;
    interp.setVar("$a", Value::fromNumber(1));
    {
        const auto outer = interp.enterScope();
        interp.setVar("$a", Value::fromNumber(2));
        interp.setVar("$a", Value::fromNumber(3));
        {
            const auto inner = interp.enterScope();
            interp.setVar("$a", Value::fromNumber(4));
            interp.setVar("$b", Value::fromNumber(5));
            const auto changed = interp.specialsSince(outer.mark());
            REQUIRE(changed.size() == 2);
            CHECK(changed[0].first == "$a");
            CHECK(changed[0].second.asNumber() == 1.0);
            CHECK(changed[1].first == "$b");
            CHECK(changed[1].second.isUndef());
        }
        CHECK(interp.getVar("$a").asNumber() == 3.0);
        CHECK(interp.getVar("$b").isUndef());
    }
    CHECK(interp.getVar("$a").asNumber() == 1.0);
}

// ---------------------------------------------------------------------------
// List comprehension clauses (issue #108).
// Every expected value below was checked against OpenSCAD 2021.01.
// ---------------------------------------------------------------------------
static std::string listOf(std::string_view expr) {
    INFO(expr);
    auto ctx = loadEnvWithFuncs("function f(n) = n * 10; x = " + std::string(expr) + ";");
    REQUIRE_FALSE(ctx.interp.evalAbort());
    return formatEchoValue(ctx.interp.getVar("x"));
}

TEST_CASE("Interp:list comprehension with several variables", "[interpreter][issue108]") {
    CHECK(listOf("[for (i=[0:2], j=[0:2]) i*3+j]") == "[0, 1, 2, 3, 4, 5, 6, 7, 8]");
    CHECK(listOf("[for (i=[0:2], j=[0:i]) [i,j]]") ==
          "[[0, 0], [1, 0], [1, 1], [2, 0], [2, 1], [2, 2]]");
    CHECK(listOf("[for (i=[0:1], i=[5:6]) i]") == "[5, 6, 5, 6]");
    CHECK(listOf("[for (a=[1,2], b=a*10) [a,b]]") == "[[1, 10], [2, 20]]");
    CHECK(listOf("[for (i=[1,2], j=[]) i]") == "[]");
    CHECK(listOf("[for () 1]") == "[1]"); // unlike the statement
}

TEST_CASE("Interp:C-style for in a list comprehension", "[interpreter][issue108]") {
    CHECK(listOf("[for (i=0, x=1; i<5; i=i+1, x=x*2) x]") == "[1, 2, 4, 8, 16]");
    // Updates run in order: x sees the new i in the second one.
    CHECK(listOf("[for (i=0, x=0; i<4; x=x+i, i=i+1) [i,x]]") ==
          "[[0, 0], [1, 0], [2, 1], [3, 3]]");
    CHECK(listOf("[for (i=0, x=0; i<4; i=i+1, x=x+i) [i,x]]") ==
          "[[0, 0], [1, 1], [2, 3], [3, 6]]");
    CHECK(listOf("[for (;false;) 1]") == "[]");
    CHECK(listOf("let (x=5) [for (i=0, x=x+1; i<2; i=i+1) x]") == "[6, 6]");
    // The body can't change the loop variable.
    CHECK(listOf("[for (i=0; i<3; i=i+1) let (i=i*10) i]") == "[0, 10, 20]");
    CHECK(listOf("[for (i=0; i<3; i=i+1) if (i!=1) i else each [7,8]]") == "[0, 7, 8, 2]");
    CHECK(listOf("[for (i=0; i<3; i=i+1) for (j=0; j<i; j=j+1) [i,j]]") ==
          "[[1, 0], [2, 0], [2, 1]]");
    // Function literals keep their iteration's variables, unlike in OpenSCAD.
    CHECK(listOf("[for (g=[for (i=0, k=5; i<3; i=i+1) function() i+k]) g()]") == "[5, 6, 7]");
}

TEST_CASE("Interp:list comprehension clauses nest", "[interpreter][issue108]") {
    CHECK(listOf("[for (i=[1,2]) for (j=[10,20]) i+j]") == "[11, 21, 12, 22]");
    CHECK(listOf("[for (i=[1,2]) (for (j=[1,2]) j)]") == "[1, 2, 1, 2]");
    CHECK(listOf("[for (i=[1,2]) let(b=i) if (b>1) b]") == "[2]");
    CHECK(listOf("[for (a=[1,2]) each let(b=a) [b,b]]") == "[1, 1, 2, 2]");
    CHECK(listOf("[each for (i=[1,2]) [i,i]]") == "[1, 1, 2, 2]");
    CHECK(listOf("[for (i=[1]) each each [[1,2],[3]]]") == "[1, 2, 3]");
    CHECK(listOf("[for (i=[0:2]) (if (i>0) f(i))]") == "[10, 20]");
    CHECK(listOf("[for (i=[1,2]) (i)+1]") == "[2, 3]");
}

TEST_CASE("Interp:list comprehensions among other elements", "[interpreter][issue108]") {
    CHECK(listOf("[1, for (i=[1,2]) i, 9, for (i=[3,4]) i]") == "[1, 1, 2, 9, 3, 4]");
    CHECK(listOf("[if (true) 5, if (false) 6, if (false) 1 else 2]") == "[5, 2]");
    CHECK(listOf("[let(a=3) a, let(a=4) for (i=[0:1]) a+i]") == "[3, 4, 5]");
    CHECK(listOf("[[for (i=[1:2]) i], for (i=[1:2]) [i]]") == "[[1, 2], [1], [2]]");
    CHECK(listOf("[each if (true) [1,2]]") == "[1, 2]");
    // Any but the first can be in parentheses.
    CHECK(listOf("[0, (for (i=[1,2]) i), (each [3,4]), (let(a=5) if (true) a)]") ==
          "[0, 1, 2, 3, 4, 5]");
    CHECK(listOf("[0, (let(a=2) a)*3, (1)+2]") == "[0, 6, 3]");
    CHECK(listOf("[for (i=[let(a=1) a : 3]) i]") == "[1, 2, 3]"); // still a range
}

TEST_CASE("Interp:each doesn't count elements twice", "[interpreter][issue108]") {
    // 600,000 elements are within what 9,100,000 others leave of the limit of
    // 10,000,000, but not if they're counted twice.
    const std::string loop = "for (i=[0:599], j=[0:999])";
    for (const std::string& list :
         {"[each " + loop + " i]", "[" + loop + " each if (true) i]",
          "[each each " + loop + " i]", "[each [" + loop + " i]]",
          "[for (k=[0]) each [" + loop + " i]]", "[" + loop + " each [i]]"}) {
        INFO(list);
        CHECK(evalNum("let (r = rands(0, 1, 700000)) "
                      "len([for (once=[0]) [[for (k=[1:13]) each r], " +
                      list + "]][0][1])") == 600000);
    }
    // Elements inside others still count.
    auto ctx = loadEnvWithFuncs("x = [for (i=[0:100]) each [[for (j=[0:99999]) j], 0]];");
    REQUIRE(ctx.interp.evalAbort());
    CHECK(ctx.interp.evalAbort()->kind == Interpreter::EvalAbort::Kind::Limit);
}

TEST_CASE("Interp:a C-style for that never ends is an error", "[interpreter][issue108]") {
    for (const char* src : {"x = [for (i=0; true; i=i+1) if (false) i];", "x = [for (;true;) 1];"}) {
        INFO(src);
        auto ctx = loadEnvWithFuncs(src);
        REQUIRE(ctx.interp.evalAbort());
        CHECK(ctx.interp.evalAbort()->kind == Interpreter::EvalAbort::Kind::Limit);
    }
}

// ---------------------------------------------------------------------------
// Trigonometry in degrees (issue #151). Compared bit for bit with OpenSCAD
// 2021.01 when written, so none of these allow a tolerance.
// ---------------------------------------------------------------------------
TEST_CASE("Interp:trigonometry is exact at special angles", "[interp][issue151]") {
    for (const char* src : {
             "sin(30) == 0.5", "sin(0) == 0", "sin(90) == 1", "sin(180) == 0", "sin(-30) == -0.5",
             "sin(45) == sqrt(2) / 2", "sin(60) == sqrt(3) / 2", "sin(330) == -0.5",
             "sin(360 * 1000 + 30) == 0.5", "cos(60) == 0.5", "cos(90) == 0", "cos(270) == 0",
             "cos(180) == -1", "cos(120) == -0.5", "cos(-60) == 0.5", "tan(0) == 0",
             "tan(45) == 1", "tan(135) == -1", "tan(60) == sqrt(3)", "tan(90) == 1 / 0",
             "tan(-90) == -1 / 0", "tan(180) == 0", "asin(0.5) == 30", "asin(-1) == -90",
             "acos(0.5) == 60", "acos(-0.5) == 120", "atan(1) == 45", "atan(1 / 0) == 90",
             "atan2(1, 1) == 45", "atan2(-1, -1) == -135", "atan2(sqrt(3), 1) == 60",
         }) {
        INFO(src);
        CHECK(evalVal(src).asBool());
    }
    CHECK(evalNum("sin(20)") == Approx(0.3420201433));
    CHECK(evalNum("cos(200)") == Approx(-0.9396926208));
    CHECK(evalNum("asin(0.3)") == Approx(17.4576031237));
    for (const char* src : {"sin(1 / 0)", "cos(1e300)", "tan(-1 / 0)", "asin(2)", "acos(0 / 0)"}) {
        INFO(src);
        CHECK(std::isnan(evalVal(src).asNumber()));
    }
}

// ---------------------------------------------------------------------------
// Values share their contents (#162)
// ---------------------------------------------------------------------------
TEST_CASE("Interp:reading a list variable shares the list", "[interp][issue162]") {
    auto interp = loadEnv("v = [for (i = [0:999]) i]; w = v; x = [v, v]; s = \"text\"; t = s;");
    const Value v = interp.getVar("v");
    REQUIRE(v.asVec().size() == 1000);
    CHECK(&interp.getVar("v").asVec() == &v.asVec());
    CHECK(&interp.getVar("w").asVec() == &v.asVec());
    CHECK(&interp.getVar("x").asVec()[1].asVec() == &v.asVec());
    CHECK(&interp.getVar("s").asString() == &interp.getVar("t").asString());
}

TEST_CASE("Interp:accessors of another type are empty", "[interp][issue162]") {
    const Value n = Value::fromNumber(3);
    CHECK(n.asVec().empty());
    CHECK(n.asString().empty());
    CHECK_FALSE(n.asBool());
    CHECK(n.asClosure() == nullptr);
    CHECK(Value::fromBool(true).asNumber() == 0.0);

    Value list = Value::fromVec({n});
    const Value taken = std::move(list);
    CHECK(taken.asVec().size() == 1);
    CHECK(list.asVec().empty()); // NOLINT(bugprone-use-after-move): safe, but unspecified
}

TEST_CASE("Interp:a list nested very deeply is freed without recursion", "[interp][issue162]") {
    Value nested;
    for (int i = 0; i < 1'000'000; ++i)
        nested = Value::fromVec({nested, Value::fromNumber(i)});
    CHECK(nested.asVec().size() == 2);
}

TEST_CASE("Interp:only calls count towards the tail call limit", "[interp][issue164]") {
    // OpenSCAD 2021.01 has the same limit.
    auto ctx = loadEnvWithFuncs(
        "function s(n, a = 0) = n == 0 ? a : s(n - 1, a + 1);"
        "function t(n, a = 0) = let (b = a + 1) assert(true) n == 0 ? a : t(n - 1, b);");
    CHECK(ctx.interp.evalNumber(makeCall("s", {1'000'000.0})) == 1'000'000.0);
    CHECK(ctx.interp.evalNumber(makeCall("t", {400'000.0})) == 400'000.0);
    CHECK_FALSE(ctx.interp.evalAbort());

    CHECK(ctx.interp.evaluate(makeCall("s", {1'000'001.0})).isUndef());
    REQUIRE(ctx.interp.evalAbort());
    CHECK(ctx.interp.evalAbort()->kind == Interpreter::EvalAbort::Kind::Recursion);
}

// ---------------------------------------------------------------------------
// Long ranges and lists (#163)
// ---------------------------------------------------------------------------
// The value of an expression, and the warnings and the error it gives.
struct Outcome {
    Value value;
    std::vector<Interpreter::Warning> warnings;
    std::string error;
};
static Outcome run(std::string_view expr) {
    const std::string source = "v = " + std::string(expr) + ";";
    Lexer lexer(source);
    Parser parser(lexer.tokenize());
    const auto result = parser.parse();
    REQUIRE_FALSE(parser.hasErrors());
    Interpreter interp;
    interp.loadFunctions(result);
    interp.loadAssignments(result);
    return {interp.getVar("v"), interp.takeWarnings(),
            interp.evalAbort() ? interp.evalAbort()->message : ""};
}

TEST_CASE("Interp:long ranges and lists are complete", "[interp][issue163]") {
    CHECK(evalNum("len([for (i = [0:20000]) i])") == 20001);
    CHECK(evalNum("len([each [0:20000]])") == 20001);
    CHECK(evalNum("len([for (a = [0:1099], b = [0:999]) a])") == 1'100'000);
    CHECK(evalNum("len(rands(0, 1, 3000000))") == 3'000'000);
    CHECK(evalNum("len([0:20000])") == 20001);
    CHECK(evalNum("len([for (i = [0:999998]) i])") == 999'999);
    // Without adding up rounding errors
    CHECK(evalNum("[for (i = [0:0.1:50000]) i][500000]") == 50000);
}

TEST_CASE("Interp:a range that's too long gives a warning and no values", "[interp][issue163]") {
    // Like OpenSCAD 2021.01, including the counts
    for (const auto& [range, count] :
         {std::pair{"[0:999999]", "1000000"}, {"[0:-1:-2000000]", "2000001"},
          {"[0:0:5]", "4294967295"}, {"[0:1/0]", "4294967295"}, {"[0:1e300]", "4294967295"}}) {
        for (const char* form : {"for (i = R) i", "each R", "for (j = [1]) each R"}) {
            std::string expr = std::string("[") + form + "]";
            expr.replace(expr.find('R'), 1, range);
            INFO(expr);
            const Outcome o = run(expr);
            CHECK(o.value.isVector());
            CHECK(o.value.asVec().empty());
            REQUIRE(o.warnings.size() == 1);
            CHECK(o.warnings[0].message ==
                  std::string("Bad range parameter in for statement: too many elements (") + count +
                      ")");
        }
    }
}

TEST_CASE("Interp:the number of values in a range", "[interp][issue163]") {
    // All as in OpenSCAD 2021.01
    for (const auto& [range, count] :
         {std::pair{"[0:0.01:0.07]", 8}, {"[0:0.1:0.7]", 8}, {"[0:0.1:0.3]", 4}, {"[0:0.7:4.9]", 8},
          {"[1:0.1:1.9999999999]", 10}, {"[0:1/3:1]", 4}, {"[5:0:5]", 0}, {"[5:1/0:9]", 1},
          {"[5:-1/0:9]", 0}, {"[5:-1/0:0]", 1}, {"[5:-1:5]", 1}, {"[10:-0.1:0]", 101},
          {"[0:3:10]", 4}, {"[0:0/0:3]", 0}, {"[0:1:0/0]", 0}}) {
        INFO(range);
        const Outcome o = run(std::string("[for (i = ") + range + ") i]");
        CHECK(o.value.asVec().size() == static_cast<std::size_t>(count));
        CHECK(o.warnings.empty());
    }
}

TEST_CASE("Interp:a list that's far too long is an error", "[interp][issue163]") {
    for (const char* expr : {"[for (i = [0:99999]) [for (j = [0:99999]) 0]]",
                             "[for (i = [0:99999]) each [for (j = [0:99999]) 0]]",
                             "[for (i = [0:99999]) each [0:99999]]", "rands(0, 1, 10000001)"}) {
        INFO(expr);
        CHECK(run(expr).error == "List has more than 10000000 elements");
    }
}

// ---------------------------------------------------------------------------
// Number formatting (#155). All as in OpenSCAD 2021.01.
// ---------------------------------------------------------------------------
TEST_CASE("Interp:numbers are printed like in OpenSCAD", "[interp][issue155]") {
    for (const auto& [expr, text] : {
             std::pair{"0", "0"}, {"-0", "0"}, {"-1", "-1"}, {"0.1 + 0.2", "0.3"},
             {"100000", "100000"}, {"999999", "999999"}, {"999999.4", "999999"},
             {"999999.5", "1e+6"}, {"1000000", "1e+6"}, {"1234567", "1.23457e+6"},
             {"-12345678.9", "-1.23457e+7"}, {"1e100", "1e+100"}, {"1.5e300", "1.5e+300"},
             {"1e-5", "0.00001"}, {"9.9999999e-6", "0.00001"}, {"1.23456789e-5", "0.0000123457"},
             {"1.234e-6", "1.234e-6"}, {"1e-9", "1e-9"}, {"-1e-100", "-1e-100"},
             {"5e-324", "4.94066e-324"}, {"1.7976931348623157e308", "1.79769e+308"},
             // Exactly half-way
             {"100000.5", "100001"}, {"123456.5", "123457"}, {"-123456.5", "-123457"},
             {"1000005", "1.00001e+6"},
             // Only seemingly so
             {"12345.65", "12345.6"},
             {"1/0", "inf"}, {"-1/0", "-inf"}, {"0/0", "nan"},
             {"[1000000, [1e-9]]", "[1e+6, [1e-9]]"}, {"[0:1e-7:1e6]", "[0 : 1e-7 : 1e+6]"}}) {
        INFO(expr);
        CHECK(formatEchoValue(evalVal(expr)) == text);
        CHECK(evalVal(std::string("str(") + expr + ")").asString() == text);
    }
}

// ---------------------------------------------------------------------------
// Comparisons (#169) and builtins (#185, #187, #188, #189). The expected values
// are OpenSCAD 2021.01's, except where noted.
// ---------------------------------------------------------------------------
static std::string printed(std::string_view expr) {
    return evalVal("str(" + std::string(expr) + ")").asString();
}

TEST_CASE("Interp:strings, lists, booleans and ranges can be ordered", "[interp][issue169]") {
    for (const char* expr :
         {R"("a" < "b")", R"(!("b" < "a"))", R"("ab" > "a")", R"("a" <= "a")", R"("é" > "z")",
          "[1, 2] < [1, 3]", "[1] < [1, 0]", "[2] > [1, 9]", "[1, [2]] >= [1, [2]]", "!([] < [])",
          "false < true", "!(true < false)", "true >= true", "[1:3] < [1:4]", "[1:3] <= [1:3]",
          "[0:9] < [1:3]", "1 < 2", "!(0/0 < 1)", "!(0/0 >= 0/0)"}) {
        INFO(expr);
        const Outcome o = run(expr);
        CHECK(o.value.isTrue());
        CHECK(o.warnings.empty());
    }
    CHECK(printed(R"([for (w = ["pear", "fig"]) if (w < "m") w])") == R"(["fig"])");
}

TEST_CASE("Interp:comparing different types gives undef and a warning", "[interp][issue169]") {
    for (const auto& [expr, warning] :
         {std::pair<const char*, const char*>{"true < 2", "undefined operation (bool < number)"},
          {R"("a" >= 1)", "undefined operation (string >= number)"},
          {"undef > 1", "undefined operation (undefined > number)"},
          {R"([1] <= ["a"])", "undefined operation (vector <= vector)"}}) {
        INFO(expr);
        const Outcome o = run(expr);
        CHECK(o.value.isUndef());
        REQUIRE(o.warnings.size() == 1);
        CHECK(o.warnings[0].message == warning);
    }
}

TEST_CASE("Interp:log with a base", "[interp][issue185]") {
    CHECK(evalNum("log(100)") == Approx(2.0));
    CHECK(evalNum("log(3, 81)") == Approx(4.0));
    // Exact, so that floor() works; OpenSCAD gives 2.9999999999999996 for some.
    CHECK(evalNum("log(2, 8)") == 3.0);
    CHECK(evalNum("log(10, 1000)") == 3.0);
}

TEST_CASE("Interp:math functions need numbers", "[interp][issue187]") {
    for (const char* expr :
         {"abs(true)", "sqrt(undef)", R"(sin("30"))", "floor([1])", R"(round("x"))", R"(exp("a"))",
          R"(pow(2, "a"))", "atan2(1)", "sqrt()", R"(log(2, "a"))", R"(log("a", 2))"}) {
        INFO(expr);
        const Outcome o = run(expr);
        CHECK(o.value.isUndef());
        CHECK(o.warnings.size() == 1);
    }
    CHECK(run("sqrt(widht)").warnings[0].message ==
          "sqrt(): argument 1 must be a number, not undefined");
}

TEST_CASE("Interp:search counts characters, not bytes", "[interp][issue188]") {
    CHECK(printed(R"(search("é", "aébé", 0))") == "[[1, 3]]");
    CHECK(printed(R"(search("b", "éb"))") == "[1]");
    CHECK(printed(R"(search("é", [["é", 1]]))") == "[0]");
}

TEST_CASE("Interp:search leaves out characters without a match", "[interp][issue188]") {
    CHECK(printed(R"(search("az", [["a", 1]]))") == "[0]");
    CHECK(printed(R"(search("bb", "aaaa"))") == "[]");
    // But not the elements of a list, or with another number of matches
    CHECK(printed("search([1, 1000], [1, 2])") == "[0, []]");
    CHECK(printed(R"(search("az", [["a", 1]], 0))") == "[[0], []]");
}

TEST_CASE("Interp:is_num is false for a NaN", "[interp][issue189]") {
    CHECK_FALSE(evalVal("is_num(0/0)").isTrue());
    CHECK(evalVal("is_num(1/0)").isTrue());
    CHECK(evalVal("is_num(1)").isTrue());
}

// ---------------------------------------------------------------------------
// The values are those of OpenSCAD 2021.01.
// ---------------------------------------------------------------------------
TEST_CASE("Interp:rands() with a seed gives the numbers of OpenSCAD", "[interp][issue191]") {
    auto check = [](const std::string& call, std::initializer_list<double> expected) {
        INFO(call);
        const Value v = evalVal(call);
        REQUIRE(v.isVector());
        REQUIRE(v.asVec().size() == expected.size());
        std::size_t i = 0;
        for (const double e : expected)
            CHECK(v.asVec()[i++].asNumber() == Approx(e).epsilon(1e-5));
    };
    check("rands(0, 10, 3, 5)", {0.551801, 8.31328, 3.63737});
    check("rands(5, 1, 2, 5)", {1.22072, 4.32531}); // the limits are swapped
    check("rands(3, 3, 2, 1)", {3, 3});
    check("rands(0, 1, 3, -5)", {0.580706, 0.0114547, 0.632857});
    check("rands(0, 1, 2, 0)", {0.592845, 0.844266});
    check("rands(0, 1, 2, 0/0)", {0.592845, 0.844266});
    check("rands(0, 1, 2, 1.5)", {0.7768, 0.0249309});
    check("rands(0, 1, 1, -0.5)", {0.300641});
    check("rands(0, 1, 2, 1e300)", {0.73142, 0.800559});
    check("rands(0, 1, 2, 1/0)", {0.0776717, 0.997662});
    check("rands(0, 1, 2, -1/0)", {0.458262, 0.925352});
}

TEST_CASE("Interp:numbers that don't fit into an int", "[interp][issue207]") {
    CHECK(evalNum("len(search(\"a\", \"aaa\", 1/0)[0])") == 3.0);
    CHECK(evalNum("len(search(\"a\", \"aaa\", 0/0)[0])") == 3.0);
    CHECK(evalVal("search(\"a\", \"aaa\", 0, 1e20)").isVector());
    CHECK(evalVal("parent_module(1e300)").isUndef());
    CHECK(evalVal("parent_module(0/0)").isUndef());
}

TEST_CASE("Interp:a function is printed with its body", "[interp][issue190]") {
    for (const auto& [src, expected] : std::initializer_list<std::pair<const char*, const char*>>{
             {"function(x) x*2", "function(x) (x * 2)"},
             {"function(a, b=2, c) -a", "function(a, b = 2, c) -a"},
             {"function(x) !(x^2)", "function(x) !(x ^ 2)"},
             {"function(x) x ? 1 : \"q\\\"s\"", "function(x) (x ? 1 : \"q\\\"s\")"},
             {"function(x) [0:0.1:x]", "function(x) [0 : 0.1 : x]"},
             {"function() []", "function() []"},
             {"function(x) x[0].y", "function(x) x[0].y"},
             {"function(x) (function(y) y)(2)", "function(x) (function(y) y)(2)"},
             {"function(x) let(a=1,b=a) sin(a,b=3)", "function(x) let(a = 1, b = a) sin(a, b = 3)"},
             {"function(x) assert(x>0,\"m\") echo(\"h\",y=x) x",
              "function(x) assert((x > 0), \"m\") echo(\"h\", y = x) x"},
             {"function(x) [for(i=[0:3]) x*i]", "function(x) [for(i = [0 : 3]) ((x * i))]"},
             {"function(x) [for(i=[0:3]) if(i>1) i else -i]",
              "function(x) [for(i = [0 : 3]) (if((i > 1)) (i) else (-i))]"},
             {"function(x) [each x]", "function(x) [each (x)]"},
             {"function(x) [let(a=1) a]", "function(x) [let(a = 1) a]"},
             {"function(x) [for(i=0;i<3;i=i+1) i]",
              "function(x) [for(i = 0;(i < 3);i = (i + 1)) i]"}}) {
        CHECK(evalVal("str(" + std::string(src) + ")").asString() == expected);
    }
}

TEST_CASE("Interp:the memory of lists and strings is counted while they exist", "[interp]") {
    const auto before = Value::bytesInUse();
    {
        const Value text = Value::fromString(std::string(100'000, 'x'));
        CHECK(Value::bytesInUse() - before >= 100'000);
        const auto one = Value::bytesInUse();
        const Value copy = text; // shared
        CHECK(Value::bytesInUse() == one);
        Value nested;
        for (int i = 0; i < 1000; ++i) // deeper than a list frees recursively
            nested = Value::fromVec({nested, Value::fromNumber(i)});
        CHECK(Value::bytesInUse() - one >= 1000 * 2 * static_cast<int>(sizeof(Value)));
    }
    CHECK(Value::bytesInUse() == before);
}
