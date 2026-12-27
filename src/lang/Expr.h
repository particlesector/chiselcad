#pragma once
#include "Token.h"
#include "util/DeepDelete.h"

#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace chisel::lang {

// ---------------------------------------------------------------------------
// Forward declarations
// ---------------------------------------------------------------------------
struct NumberLit;
struct BoolLit;
struct UndefLit;
struct StringLit;
struct VectorLit;
struct VarRef;
struct BinaryExpr;
struct UnaryExpr;
struct TernaryExpr;
struct IndexExpr;
struct MemberExpr;
struct LetExpr;
struct AssertExpr;
struct EchoExpr;
struct FunctionCall;
struct CallExpr;
struct RangeLit;
struct ListCompExpr;
struct FunctionLit;

using ExprNode = std::variant<NumberLit, BoolLit, UndefLit, StringLit, VectorLit, VarRef,
                               BinaryExpr, UnaryExpr, TernaryExpr, IndexExpr, MemberExpr,
                               LetExpr, AssertExpr, EchoExpr, FunctionCall, CallExpr, RangeLit,
                               ListCompExpr, FunctionLit>;
using ExprPtr = util::DeepPtr<ExprNode>;

template<typename T>
inline ExprPtr makeExpr(T node) {
    return util::makeDeep<ExprNode>(std::move(node));
}

// ---------------------------------------------------------------------------
// Leaf nodes
// ---------------------------------------------------------------------------
struct NumberLit {
    double    value = 0.0;
    SourceLoc loc;
};

struct BoolLit {
    bool      value = false;
    SourceLoc loc;
};

struct UndefLit {
    SourceLoc loc;
};

struct StringLit {
    std::string value;
    SourceLoc   loc;
};

// One element of a vector/list literal: a plain expression, or `each expr`
// which flattens expr's elements into the surrounding list instead of
// nesting expr itself as a single element (e.g. `[each [1,2], 3] == [1,2,3]`).
struct VectorElem {
    ExprPtr value;
    bool    isEach = false;
};

struct VectorLit {
    std::vector<VectorElem> elements;
    SourceLoc loc;
};

struct VarRef {
    std::string name;
    SourceLoc   loc;
};

// ---------------------------------------------------------------------------
// Composite nodes
// ---------------------------------------------------------------------------
struct BinaryExpr {
    enum class Op {
        Add, Sub, Mul, Div, Mod, Pow,
        Eq,  Ne,
        Lt,  Le,  Gt,  Ge,
        And, Or
    };
    Op        op;
    ExprPtr   left;
    ExprPtr   right;
    SourceLoc loc;
};

struct UnaryExpr {
    enum class Op { Neg, Not };
    Op        op;
    ExprPtr   operand;
    SourceLoc loc;
};

// condition ? then : else_
struct TernaryExpr {
    ExprPtr   condition;
    ExprPtr   then;
    ExprPtr   else_;
    SourceLoc loc;
};

// target[index]
struct IndexExpr {
    ExprPtr   target;
    ExprPtr   index;
    SourceLoc loc;
};

// target.member — vector swizzling (.x/.y/.z/.w and multi-letter forms like
// .xyzw/.rgba/.xr/.rrrr) and range member access (.begin/.step/.end),
// OpenSCAD 2019.05+.
struct MemberExpr {
    ExprPtr     target;
    std::string member;
    SourceLoc   loc;
};

// let(x = expr, ...) body_expr
struct LetExpr {
    std::vector<std::pair<std::string, ExprPtr>> bindings;
    ExprPtr   body;
    SourceLoc loc;
};

// One argument in a function call — named or positional
struct FunctionArg {
    std::string name;  // empty = positional
    ExprPtr     value;
};

// assert(condition [, message]) [body] — OpenSCAD 2019.05+. Evaluates to
// `body` when the condition holds; otherwise aborts the whole script (see
// Interpreter::EvalAbort). `body` extends as far right as it can, like let()'s.
// It's nullptr when omitted (`x = assert(c);`), and the result is then undef.
struct AssertExpr {
    std::vector<FunctionArg> args;
    ExprPtr                  body;
    SourceLoc                loc;
};

// echo(args...) [body] — logs its arguments, then evaluates to `body`. Same
// grammar as AssertExpr, including the optional body.
struct EchoExpr {
    std::vector<FunctionArg> args;
    ExprPtr                  body;
    SourceLoc                loc;
};

struct FunctionCall {
    std::string              name;
    std::vector<FunctionArg> args;
    SourceLoc                loc;
};

// Calls the result of an arbitrary expression rather than a bare identifier
// — currying/IIFE, e.g. `(function(x) function(y) x + y)(2)(5)`. FunctionCall
// above only covers "call the thing named `name`" (reachable from a bare
// identifier token in parsePrimary); this covers "call this expression's
// result", produced by parsePostfix when `(args)` follows any primary
// expression. Evaluation requires callee to evaluate to a function (closure)
// value — there's no name to fall back to a builtin or `function` def by.
struct CallExpr {
    ExprPtr                  callee;
    std::vector<FunctionArg> args;
    SourceLoc                loc;
};

// ---------------------------------------------------------------------------
// Range literal — [start:end] or [start:step:end], usable as a general
// expression (assigned to a variable, passed as an argument, echoed, used as
// the source of a for loop or list comprehension), not just inside a `for`
// header. step is nullptr when omitted (defaults to 1 at evaluation time).
// ---------------------------------------------------------------------------
struct RangeLit {
    ExprPtr   start;
    ExprPtr   step; // nullptr means step of 1
    ExprPtr   end;
    SourceLoc loc;
};

// ---------------------------------------------------------------------------
// List comprehension — a list element that contributes any number of values,
// such as `for (i = source) expr`. The clauses nest in any combination, as in
// `for (i = a) let (b = i * 2) if (b > 2) each [i, b]`.
// ---------------------------------------------------------------------------
struct ListCompBody;
using ListCompBodyPtr = std::unique_ptr<ListCompBody>;

struct ListCompBody {
    enum class Kind {
        Expr, // expr — one element
        Each, // each body — the elements of every value that body contributes
        If,   // if (condition) thenBody [else elseBody]
        Let,  // let (bindings) body
        For,  // for (bindings) body — nested loops, the first binding outermost
        CFor  // for (bindings; condition; updates) body
    };
    using Bindings = std::vector<std::pair<std::string, ExprPtr>>;

    Kind      kind = Kind::Expr;
    SourceLoc loc;

    ExprPtr         expr;
    ExprPtr         condition;
    ListCompBodyPtr thenBody;
    ListCompBodyPtr elseBody; // nullptr when there's no else clause
    Bindings        bindings;
    Bindings        updates;
    ListCompBodyPtr body;

    // False for what a VectorElem can express: `expr` and `each expr`.
    bool isClause() const {
        return kind == Kind::Each ? body->kind != Kind::Expr : kind != Kind::Expr;
    }
};

// Evaluates to the list of everything that body contributes. A comprehension
// among other elements, as in `[0, for (i = a) i]`, is an `each` of one.
struct ListCompExpr {
    ListCompBodyPtr body;
    SourceLoc       loc;
};

// ---------------------------------------------------------------------------
// Function literal — `function(params) expr`, OpenSCAD 2019.05+.
//
// Unlike FunctionDef (AST.h) — a named `function foo(x) = expr;` declaration
// dispatched by name through FunctionCall — a FunctionLit is itself a
// first-class expression: it evaluates to a closure Value (see Value::Tag::
// Function) that can be assigned to a variable, stored in a list, passed as
// an argument, and returned from another function, then invoked later via
// ordinary call syntax (`f(...)`) wherever `f` names a variable holding one.
// ---------------------------------------------------------------------------
struct FunctionLitParam {
    std::string name;
    ExprPtr     defaultVal; // nullptr = no default (required)
};

struct FunctionLit {
    std::vector<FunctionLitParam> params;
    ExprPtr                       body;
    SourceLoc                     loc;
};

} // namespace chisel::lang
