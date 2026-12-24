#pragma once
#include "AST.h"
#include "Expr.h"
#include "Scope.h"
#include "Value.h"

#include <array>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace chisel::lang {

// Formats a value the way echo() prints it (strings quoted, ranges spelled
// `[start : step : end]`) — also used for assert() messages.
std::string formatEchoValue(const Value& v);

// ---------------------------------------------------------------------------
// Interpreter — evaluates ExprNode trees in the current scope.
// ---------------------------------------------------------------------------
class Interpreter {
public:
    Interpreter();

    // Runs the file-scope assignments.
    void loadAssignments(const ParseResult& result);

    // Runs all of one scope's assignments, given in source order, in the
    // current scope. A name assigned more than once is evaluated once:
    // at its first position, with its last value. Shared by file scope
    // (loadAssignments) and blocks (CsgEvaluator::enterBlock).
    void runAssignments(const std::vector<const AssignStmt*>& stmts);

    // Registers the user-defined functions, and the files that the script uses.
    // Neither is copied, so result must outlive this interpreter instance.
    void loadFunctions(const ParseResult& result);

    // Defines a function or module in the current scope, replacing any earlier
    // one of that name. def must outlive this interpreter instance.
    void defineFunction(const FunctionDef& def) { defs().functions[def.name] = &def; }
    void defineModule(const ModuleDef& def) { defs().modules[def.name] = &def; }

    // A used file. Its functions and modules see its own variables and
    // definitions, not those of the file using it.
    struct Library {
        const ParseResult* file = nullptr;
        std::shared_ptr<Scope::Defs> defs;
        // OpenSCAD runs a used file's assignments again for each call into it. If
        // that can't make a difference, later calls reuse the first one's file
        // scope, and the $-variables that the file assigns. Null until then.
        ScopePtr scope;
        std::vector<std::pair<std::string, Value>> specials;
    };

    // A definition, and where it's written: where to start a call.
    template <typename Def>
    struct Definition {
        const Def* def = nullptr; // null if there's none of that name
        ScopePtr scope;           // null for a library's definition
        Library* library = nullptr;
    };
    Definition<ModuleDef> findModule(const std::string& name);

    // Keeps a scope current for its own lifetime, and then goes back to the
    // previous one and to the $-variables as they were.
    class [[nodiscard]] ScopeGuard {
      public:
        // `ends`: whether the scope is over once this guard goes away.
        ScopeGuard(Interpreter& interp, ScopePtr scope, bool ends);
        ~ScopeGuard();
        ScopeGuard(const ScopeGuard&) = delete;
        ScopeGuard& operator=(const ScopeGuard&) = delete;

        // The position in the $-variable log at which this scope started:
        // see specialsSince().
        std::size_t mark() const { return m_mark; }

      private:
        Interpreter& m_interp;
        ScopePtr m_previous;
        std::size_t m_mark;
        std::size_t m_previousMark;
        bool m_ends;
    };

    // Starts a new scope inside the current one (a block, a let).
    ScopeGuard enterScope() { return ScopeGuard(*this, std::make_shared<Scope>(m_scope), true); }

    // The scope of a call: inside the one of the definition, because the callee
    // doesn't see its caller's variables, only its $-variables. Evaluate the
    // arguments first, in the caller's scope. A call into a library also enters
    // its file scope, which runs its assignments unless they can be reused.
    class [[nodiscard]] CallScope {
      public:
        template <typename Def>
        CallScope(Interpreter& interp, const Definition<Def>& callee)
            : CallScope(interp, callee.scope, callee.library) {}
        CallScope(Interpreter& interp, const ScopePtr& definedIn, Library* library = nullptr);

        // Like ScopeGuard::mark(). Includes the $-variables that a library assigns.
        std::size_t mark() const { return m_file ? m_file->mark() : m_call->mark(); }

      private:
        std::optional<ScopeGuard> m_file; // only for a library
        std::optional<ScopeGuard> m_call; // left before m_file
    };

    // Goes back into an existing scope, for a module's children.
    ScopeGuard reenterScope(const ScopePtr& scope) { return ScopeGuard(*this, scope, false); }
    const ScopePtr& currentScope() const { return m_scope; }

    // The $-variables set since a mark and still in effect, each once, with
    // the value it had before then (undef if none).
    std::vector<std::pair<std::string, Value>> specialsSince(std::size_t mark) const;

    // Evaluate an expression to a Value.
    Value evaluate(const ExprNode& expr);

    // One entry of a call chain — see m_callStack and EvalAbort::stack below.
    struct CallFrame {
        std::string name;
        SourceLoc loc;
    };

    // Why evaluation was abandoned. Every kind is fatal in real OpenSCAD, as
    // opposed to every *other* Interpreter failure mode, which degrades
    // gracefully to undef and keeps going:
    //  - Recursion: a recursion guard (kMaxCallDepth or evalFunctionBody's
    //    kMaxTailCalls) tripped — "Recursion detected calling function 'X'",
    //    verified against a live OpenSCAD 2021.01 binary and
    //    openscad/openscad's own FunctionCall::evaluate.
    //  - AssertFailed: an assert() failed, in statement or expression form.
    //  - Limit: a C-style `for` in a list comprehension didn't end, or a list
    //    got too long.
    struct EvalAbort {
        enum class Kind { Recursion, AssertFailed, Limit };
        Kind        kind = Kind::Recursion;
        SourceLoc   loc;
        std::string functionName; // Recursion: the function being called
        std::string message;      // AssertFailed: the formatted message, if any; Limit: the error
        // Recursion: the call chain *above* the abort site, innermost first —
        // used to build OpenSCAD's "TRACE: called by 'X' in file F, line L"
        // lines (one per frame; the abort site itself, functionName/loc, is
        // the implicit first TRACE line and isn't repeated in this list — see
        // CsgEvaluator::checkEvalAbort()).
        std::vector<CallFrame> stack;
    };

    // Set by the first fatal error and never overwritten by a later one. Once
    // set, evaluate() short-circuits to undef immediately (see its first
    // line) rather than doing any further work.
    //
    // Interpreter has no notion of "abort the whole script" on its own —
    // that's CsgEvaluator's m_aborted — so the caller driving evaluation is
    // expected to check this after every expression it evaluates directly.
    // See CsgEvaluator::checkEvalAbort().
    const std::optional<EvalAbort>& evalAbort() const { return m_abort; }

    // Shared implementation of echo() and assert() in both statement form
    // (ModuleArg, from CsgEvaluator) and expression form (FunctionArg).
    //
    // runEcho evaluates the arguments and logs one "ECHO: ..." line, or
    // nothing if evaluating an argument aborted.
    template <typename Arg>
    void runEcho(const std::vector<Arg>& args);
    // runAssert returns true if the script may continue; otherwise evalAbort()
    // is set. Arguments bind as assert(condition, message), by position or by
    // name. The message is evaluated even when the condition holds, and a
    // missing condition fails, both matching OpenSCAD 2021.01.
    template <typename Arg>
    bool runAssert(const std::vector<Arg>& args, const SourceLoc& loc);

    // Moves out every echo() line logged so far, in execution order. The log
    // lives here rather than in CsgEvaluator because top-level assignments
    // (`x = echo("hi") 1;`) run in loadAssignments(), before a scene exists.
    std::vector<std::string> takeEchoMessages() { return std::exchange(m_echoMessages, {}); }

    // A non-fatal problem found while evaluating an expression.
    struct Warning {
        SourceLoc   loc;
        std::string message;
    };
    // Logs a warning, once per source location.
    void warn(const SourceLoc& loc, std::string msg);
    // Moves out every warning so far; held here for the same reason as above.
    std::vector<Warning> takeWarnings() { return std::exchange(m_warnings, {}); }

    // Convenience: evaluate and coerce to double (undef → 0.0).
    double evalNumber(const ExprNode& expr);

    // Evaluate a VectorLit and return the first three elements as doubles.
    std::array<double, 3> evalVec3(const ExprNode& expr);

    // Reads a variable visible from the current scope; undef if there's none.
    Value       getVar(const std::string& name) const;
    // Sets a variable in the current scope, hiding any of that name in the
    // scopes around it.
    void        setVar(const std::string& name, Value val);

    // Sets `name` in the current scope to the value of valueExpr. A function
    // literal directly on the right-hand side also takes the name, for error
    // messages. It can call itself by that name because it's looked up in the
    // scope the literal shares.
    void assignVar(const std::string& name, const ExprNode& valueExpr);

    // How many values a range stands for: infinity if they never end, e.g. for
    // a step of 0.
    static double rangeLength(const Value::Range& range);

    // The values of a range. With kMaxRangeLength values or more, there's a
    // warning and no values at all, rather than only some of them. OpenSCAD does
    // the same, but in statements already from 10,000 values on. `user` completes
    // the warning, "Bad range parameter <user>: ...".
    static constexpr double kMaxRangeLength = 1'000'000;
    std::vector<Value> expandRange(const Value::Range& range, const SourceLoc& loc,
                                   const char* user = "in for statement");

    // Expands a value into the sequence of per-iteration values a for-loop
    // or list-comprehension for-clause visits for it: a Range expands via
    // expandRange(); a Vector iterates its own elements (`for (p = pts)`
    // visits each element of pts); a String iterates its characters; undef
    // is no iterations at all; anything else is a single iteration of that
    // value unchanged. Shared by CsgEvaluator::evalFor, `each` and
    // ListCompExpr below. loc is the loop's, for expandRange()'s warning.
    std::vector<Value> iterationValues(const Value& v, const SourceLoc& loc);

    // Module-call-name stack backing parent_module()/$parent_modules. Module
    // calls are evaluated by CsgEvaluator, not here, so CsgEvaluator pushes/
    // pops around each user-module call (mirroring how it already sets
    // $children) rather than this class tracking module calls itself.
    void pushModuleName(std::string name) { m_moduleNameStack.push_back(std::move(name)); }
    void popModuleName() { m_moduleNameStack.pop_back(); }

    // Sets $vpr/$vpt/$vpd/$vpf (viewport rotation/translation/distance/
    // field-of-view), backing those special variables' VarRef fallback
    // below. Left at their OpenSCAD-matching defaults (see member
    // initializers) unless the caller has real render-camera state to plumb
    // in (MeshBuilder does this, deriving vpr from Camera's yaw/pitch — see
    // MeshBuilder::buildOne); headless evaluation (tests, CLI use) just
    // keeps the defaults.
    void setViewport(double vprX, double vprY, double vprZ,
                     double vptX, double vptY, double vptZ,
                     double vpd, double vpf) {
        m_vpr = {vprX, vprY, vprZ};
        m_vpt = {vptX, vptY, vptZ};
        m_vpd = vpd;
        m_vpf = vpf;
    }

private:
    // Declared before every member that can hold a closure, so that it's
    // destroyed last.
    std::unique_ptr<CapturedScopes> m_captured = std::make_unique<CapturedScopes>();

    ScopePtr m_fileScope;
    ScopePtr m_scope; // the current one

    // The $-variables. They're dynamically scoped: a callee sees those of its
    // callers, so there's one set of current values. Each change is logged
    // with the value it replaced, for ScopeGuard to undo.
    std::unordered_map<std::string, Value> m_specials;
    std::vector<std::pair<std::string, std::optional<Value>>> m_specialsLog;
    std::size_t m_specialsMark = 0; // where the current scope's changes start

    std::unordered_map<const ParseResult*, Library> m_libraries;

    // The libraries whose assignments are running now, outermost first.
    struct LibraryRun {
        std::size_t mark;     // see ScopeGuard::mark()
        bool reusable = true; // whether another run would do just the same
    };
    // Mutable, because it's updated on reading a variable.
    mutable std::vector<LibraryRun> m_libraryRuns;
    void noteSpecialRead(const std::string& name) const;
    void noteNotReusable() const;

    Library& library(const ParseResult& file);
    // Sets up a library's variables, in its newly entered file scope.
    void startLibrary(Library& lib, std::size_t mark);

    Scope::Defs& defs();
    template <typename Def>
    Definition<Def> findDefinition(const std::string& name, Scope::DefMap<Def> Scope::Defs::*map);
    // The variable of that name visible from the current scope, or null.
    const Value* findVar(const std::string& name) const;
    Definition<FunctionDef> findFunction(const std::string& name);
    void setSpecial(const std::string& name, Value val);
    // Replaces the current scope with a new one inside `parent`.
    void replaceScope(const ScopePtr& parent);

    std::vector<std::string> m_moduleNameStack;

    // $vpr/$vpt/$vpd defaults match OpenSCAD's own defaults for a file with
    // no camera() statement and no GUI camera attached, so headless
    // evaluation reads sane numbers rather than undef.
    std::array<double, 3> m_vpr{55.0, 0.0, 25.0};
    std::array<double, 3> m_vpt{0.0, 0.0, 0.0};
    double m_vpd = 140.0;
    double m_vpf = 22.5;

    // Guards against unbounded recursion in user-defined functions (e.g. a
    // missing base case) blowing the native call stack. Silent cap, no
    // diagnostic, matching the existing `for`-loop kMaxIter convention.
    //
    // Kept conservative rather than generous: each recursive evaluate() call
    // carries several locals (arg vectors,
    // Value copies), and the smallest stack we need to fit under is MSVC's
    // default 1 MiB thread stack (Windows CI build has no custom /STACK).
    //
    // Re-measured for issue #83 (previous cap: 200) by driving unguarded
    // recursion (via a scratch copy of this file with kMaxCallDepth raised
    // to a no-op-large value) inside a pthread with an explicit 1 MiB stack,
    // GCC 13 -O3 -DNDEBUG, catching the resulting SIGSEGV to binary-search
    // the deepest surviving call. Two shapes were measured since per-call
    // frame cost varies a lot by body: a bare numeric recursion
    // (`f(n) = n<=0 ? 0 : f(n-1)`) survived to ~1180, while the heavier,
    // more representative "recursive list-building" idiom this issue calls
    // out (`f(n) = n<=0 ? [] : concat([n], f(n-1))`) only survived to ~680.
    // 300 keeps a >2x margin under that worse-case measurement — deeper
    // than the old 200, without eating into the safety margin the original
    // conservative choice was protecting — while leaving headroom for
    // MSVC's likely-larger per-frame footprint, which this pass could not
    // measure directly (no Windows toolchain available).
    //
    // This only needs to cover genuinely *non-tail* recursion now — see
    // evalFunctionBody()/kMaxTailCalls below for tail calls, which OpenSCAD's
    // own tail-recursion-tests.scad (fetched directly from openscad/openscad
    // to confirm, since it isn't in this repo) needs at depths from 2,000 to
    // 50,000 that no native-stack cap could satisfy. Checked against that
    // same file: its one genuinely non-tail-recursive case (`f3a`, `a + f3a
    // (a - 1)` — the recursive call is an operand of `+`, not the whole tail
    // expression) only goes to depth 100, well inside this cap either way.
    //
    // Recursion through the file-scope assignments of used files (two libraries
    // that each call the other there) takes more stack per call, because each
    // one also passes through startLibrary(): about 650 KiB for `1 + f()` at
    // this cap, against 500 KiB for plain functions (GCC 13 -O3, Linux).
    static constexpr int kMaxCallDepth = 300;
    int m_callDepth = 0;

    // Bounds evalFunctionBody()'s tail-call trampoline — see its own comment
    // for why a tail hop needs a completely different (much larger) budget
    // than kMaxCallDepth above: each hop is a plain loop iteration, not a
    // new native stack frame, so it costs no stack regardless of how large
    // this is. Matches real OpenSCAD's own tail-call iteration cap exactly
    // (`recursion_depth`'s 1,000,000 in FunctionCall::evaluate, upstream
    // src/core/Expression.cc) rather than picking an arbitrary round number
    // — confirmed empirically fast enough in practice (a few hundred ms) to
    // still terminate an unconditionally-recursive tail call like
    // `function f() = f();` promptly.
    static constexpr int kMaxTailCalls = 1'000'000;

    // Backing state for evalAbort() above. Never cleared automatically, since
    // an Interpreter is constructed fresh per build/evaluation (see
    // HeadlessBuild.cpp/CsgEvaluator.cpp) rather than reused across scripts.
    std::optional<EvalAbort> m_abort;

    // Records a recursion abort at one of the three guard trip sites.
    // skipInnermost drops m_callStack.back() from the captured chain — see
    // m_callStack below for when that's needed.
    void abortRecursion(const std::string& fnName, const SourceLoc& loc, bool skipInnermost = false);

    // Records an abort of kind Limit.
    void abortLimit(const SourceLoc& loc, std::string message);
    void abortListTooLong(const SourceLoc& loc);

    std::vector<std::string> m_echoMessages; // see takeEchoMessages()

    std::vector<Warning> m_warnings;

    // Active named-call frames, outermost first (m_callStack.back() is the
    // innermost/most-recently-entered call) — pushed just before a named
    // function/closure call's body starts evaluating and popped right after
    // it returns, in evaluate()'s FunctionCall case and in callClosure().
    // Copied into EvalAbort::stack (innermost first, i.e. reversed) at each
    // of the three recursion-abort trip sites: as a whole, for the
    // ordinary evaluate()/callClosure() kMaxCallDepth checks (nothing's been
    // pushed yet for the call that's about to be refused); with its own
    // back() dropped, for evalFunctionBody()'s kMaxTailCalls check (that
    // back() *is* the frame currently tail-hopping — already represented by
    // EvalAbort::functionName/loc — so including it too would duplicate the
    // trace's first line).
    std::vector<CallFrame> m_callStack;

    // The most elements a list comprehension or rands() may make. More are an
    // error: OpenSCAD has no such limit, and would run out of memory. A nested
    // comprehension's elements count as well, because
    // `[for (i=[0:99999]) [for (j=[0:99999]) i+j]]` has 1e10 of them with two
    // ranges of modest length. So m_listCompBudget is shared across an entire
    // comprehension: it's reset when the outermost one starts (m_listCompDepth ==
    // 0), and decremented for each element that collectListCompBody makes.
    static constexpr long long kMaxListElements = 10'000'000;
    long long m_listCompBudget = 0;
    int m_listCompDepth = 0;

    // A C-style `for` that hasn't ended by then never will: it's an error, as
    // in OpenSCAD, which has the same limit.
    static constexpr int kMaxCForIterations = 1'000'000;

    // Null if there's no such function.
    std::optional<Value> callBuiltin(const std::string& name, const std::vector<Value>& args,
                                     const SourceLoc& loc);

    // Invokes a closure Value (see Value::Tag::Function): binds fnVal's
    // params against orderedArgs the same way a named FunctionDef call does
    // (see bindOrderedArgs), in a new scope inside the one where
    // `function(...) ...` was written.
    //
    // callLoc is the *call* expression's own location (FunctionCall::loc or
    // CallExpr::loc at each of this function's two call sites) — deliberately
    // not the closure's def->loc (the closure literal's definition site):
    // a recursion abort's TRACE line for this frame must name where this
    // particular call was textually made, the same as the sibling
    // FunctionDef call path a few lines up in evaluate() (which pushes its
    // own node.loc, not the callee's def->loc either), not the one fixed
    // location every call of the same closure would otherwise share.
    Value callClosure(const Value& fnVal,
                      const std::vector<std::pair<std::string, Value>>& orderedArgs,
                      const SourceLoc& callLoc);

    // Evaluates a *named* user function's body, trampolining through any
    // call in tail position instead of recursing — the fix for issue #83's
    // real gap: OpenSCAD's own tail-recursion-tests.scad expects tail-
    // recursive functions to reach depths (2,000-50,000) no reasonable
    // native-stack cap could ever survive, because real OpenSCAD doesn't
    // recurse for these either (see FunctionCall::evaluate's trampoline loop
    // in openscad/openscad's src/core/Expression.cc, confirmed by reading
    // it directly — this mirrors that design, not a guess).
    //
    // "Tail position" here means: the entire value of the function body,
    // reachable by unwrapping only the chosen branch of a ternary and the
    // body of a let, assert or echo (matching upstream — e.g.
    // tail-recursion-tests.scad's ftail_mixed). Once unwrapping bottoms out
    // at a FunctionCall naming a user-defined function, that
    // call is resolved and looped into directly: no new evaluate() stack
    // frame, so m_callDepth is never touched by a tail hop — only
    // kMaxTailCalls bounds an unconditionally-recursive tail call (e.g.
    // `function f() = f();`) from looping forever. Anything else — a
    // variable bound to a function-literal value (which takes priority per
    // FunctionCall's own evaluate() case), a builtin, or any other
    // expression shape — isn't tail-simplifiable, so the
    // loop stops and defers to one ordinary (real, kMaxCallDepth-guarded)
    // evaluate() call, matching this function's pre-trampoline behavior
    // exactly for every case that isn't a bare tail call.
    Value evalFunctionBody(const ExprNode& body);

    // Binds `params` in the current scope by replaying orderedArgs
    // (pairs of arg-name/value in original call-site textual order; an
    // empty name means positional) in that order — a positional arg
    // advances an unconditional left-to-right counter that does NOT skip
    // slots already targeted by a named arg, and a named arg binds directly
    // by name, so whichever (named or positional) comes later in the call
    // wins for that slot. This mirrors OpenSCAD's actual argument-binding
    // rule (confirmed against OpenSCAD's own arg-permutations.scad test).
    // A named arg that matches neither a declared parameter nor a
    // $-prefixed special variable is discarded, not bound — an unmatched
    // ordinary named arg must NOT leak into the callee's scope, where it
    // would hide an unrelated same-named variable from the enclosing scope
    // for the duration of the call (e.g. `x = 100;
    // function f(a) = x; f(a=1, x=5)` must still see the outer `x = 100`,
    // not silently pick up `x=5`). $-prefixed names are the one deliberate
    // exception: those are genuinely dynamically-scoped special-variable
    // overrides, valid on any call regardless of whether the callee
    // declares a same-named parameter. Params untouched by any arg fall
    // back to their default expression, or undef.
    template <typename Param>
    void bindOrderedArgs(const std::vector<Param>& params,
                       const std::vector<std::pair<std::string, Value>>& orderedArgs) {
        auto isDeclaredParam = [&](const std::string& name) {
            for (const auto& p : params)
                if (p.name == name)
                    return true;
            return false;
        };
        std::size_t posIdx = 0;
        std::unordered_set<std::string> namedBound;
        for (const auto& [name, value] : orderedArgs) {
            if (name.empty()) {
                if (posIdx < params.size())
                    setVar(params[posIdx].name, value);
                ++posIdx;
            } else if (name[0] == '$') {
                setVar(name, value);
            } else if (isDeclaredParam(name)) {
                setVar(name, value);
                namedBound.insert(name);
            }
            // else: unmatched ordinary named arg — discarded (see comment above).
        }
        for (std::size_t i = 0; i < params.size(); ++i) {
            const auto& param = params[i];
            bool bound = (i < posIdx) || namedBound.count(param.name) != 0;
            if (!bound) {
                if (param.defaultVal)
                    setVar(param.name, evaluate(*param.defaultVal));
                else
                    setVar(param.name, Value::undef());
            }
        }
    }

    // Appends v's per-iteration values (see iterationValues()) onto out —
    // used by `each` in both a plain list literal and a list-comprehension
    // body.
    void flattenAppend(std::vector<Value>& out, const Value& v, const SourceLoc& loc);

    // Evaluates one list-comprehension body clause (see ListCompBody in
    // Expr.h), appending whatever it contributes onto out (subject to
    // m_listCompBudget). Recursive since if/else/each clauses can nest.
    void collectListCompBody(const ListCompBody& body, std::vector<Value>& out);
    void collectListCompFor(const ListCompBody& body, std::size_t idx, std::vector<Value>& out);
    void collectListCompCFor(const ListCompBody& body, std::vector<Value>& out);
};

} // namespace chisel::lang
