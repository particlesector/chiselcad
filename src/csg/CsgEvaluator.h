#pragma once
#include "CsgNode.h"
#include "lang/AST.h"
#include "lang/Interpreter.h"

#include <filesystem>
#include <glm/glm.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace chisel::csg {

// ---------------------------------------------------------------------------
// CsgEvaluator: walks a ParseResult and produces a CsgScene.
//
// The Interpreter resolves ExprPtr params to concrete doubles before the
// CSG IR is built. Transform nodes are folded into leaf matrices; color()
// nodes are folded the same way into each node's ColorAttr.
// ---------------------------------------------------------------------------
class CsgEvaluator {
  public:
    // Base directory for resolving relative import()/surface() paths when
    // the calling node's own file can't be determined (fileTable unset, or
    // the node's fileId is out of range). Set by the caller (MeshBuilder) to
    // the root .scad file's directory before calling evaluate(); defaults to
    // the process's current directory. When fileTable IS set, import()/
    // surface() instead resolve relative to the directory of the file that
    // actually contains the call — see resolveFilePathArg().
    std::filesystem::path baseDir;

    // fileId -> path table (SourceLoc::fileId indexes into this), as
    // produced by SourceLoader::loadSource()'s LoadedSource::files. Set by
    // the caller (MeshBuilder) before evaluate() so that: (1) eval-time
    // diagnostics (assert()/import()/surface()/text()/polyhedron() errors,
    // module recursion limit) carry the correct filePath for code reached
    // via include/use, matching lex/parse-time diagnostics, and (2) import()/
    // surface() resolve a relative path against the directory of the file
    // that actually contains the call, not always the root file's directory.
    // Left null (default), both fall back to their pre-existing behavior
    // (empty filePath / baseDir-relative resolution).
    const std::vector<std::string>* fileTable = nullptr;

    // Convenience overload: creates a default Interpreter internally.
    CsgScene evaluate(const chisel::lang::ParseResult& result);

    // Full overload: uses a pre-populated Interpreter (has assignments loaded).
    CsgScene evaluate(const chisel::lang::ParseResult& result, chisel::lang::Interpreter& interp);

  private:
    chisel::lang::Interpreter* m_interp = nullptr; // non-owning, set during evaluate()

    // Module definitions indexed by name — populated at evaluate() entry.
    std::unordered_map<std::string, const chisel::lang::ModuleDef*> m_moduleDefs;

    using Env = std::unordered_map<std::string, chisel::lang::Value>;
    using Specials = std::vector<std::pair<std::string, chisel::lang::Value>>;

    // Stack frame for children() access inside module bodies: the child
    // statements from the call site (without assignments and definitions,
    // which aren't children: $children doesn't count them and children(i)
    // can't pick them), plus the variable environment to evaluate them in —
    // the *caller's*, with the block's own assignments applied, rather than
    // the callee's parameter bindings.
    //
    // Both point at evalModuleCall's locals, which are declared before
    // this frame is pushed and not touched again until after the matching
    // pop — their lifetime strictly encloses the frame's time on the stack, so
    // a pointer avoids an env-map copy on every module call (only
    // children(), when actually invoked, pays for a copy).
    // callerEnv is the caller's environment without those assignments (the
    // same as env if there are none).
    struct ChildrenFrame {
        std::vector<const chisel::lang::AstNode*> children;
        const Env* env;
        const Env* callerEnv;
    };
    // Each user module call pushes its children; evalChildren pops/re-pushes for nesting.
    std::vector<ChildrenFrame> m_childrenStack;

    // One entry of the module/builtin-call chain currently active — pushed
    // at the top of evalEchoOrAssert()/evalModuleCall() for *every* call
    // (children(), echo, assert, every other builtin, and every user
    // module), popped when it returns. Lets checkEvalAbort() name the enclosing construct(s)
    // (e.g. "echo", or a user module several calls deep) in a recursion
    // abort's TRACE lines the same way Interpreter::m_callStack names the
    // enclosing function call(s) — see that member's own comment.
    struct CallCtxFrame {
        std::string name;
        chisel::lang::SourceLoc loc;
    };
    std::vector<CallCtxFrame> m_ctxStack;

    // Keeps one call on m_ctxStack for the lifetime of the scope.
    struct CtxScope {
        std::vector<CallCtxFrame>& stack;
        CtxScope(std::vector<CallCtxFrame>& s, const chisel::lang::ModuleCallNode& call)
            : stack(s) {
            stack.push_back({call.name, call.loc});
        }
        ~CtxScope() { stack.pop_back(); }
        CtxScope(const CtxScope&) = delete;
        CtxScope& operator=(const CtxScope&) = delete;
    };

    // Non-owning pointer to the scene being built — valid during evaluate().
    CsgScene* m_scene = nullptr;

    // Guards against unbounded recursion (missing base case, or mutual
    // recursion between modules) blowing the native call stack. Module-call
    // stack frames run larger than the Interpreter's function-call frames
    // (glm::mat4 passed by value, ColorAttr, CsgNodePtr vectors, ...), so
    // this cap is lower than kMaxCallDepth in Interpreter.h even though both
    // target the same worst-case 1 MiB MSVC default thread stack — see that
    // comment for the measurement methodology. Empirically this path
    // overflowed a 1 MiB stack between depth 500-600 in an unguarded GCC
    // Release build.
    static constexpr int kMaxModuleDepth = 100;
    int m_moduleDepth = 0;

    // Set by a failed assert() and checked at the top of evalNode(): matches
    // OpenSCAD's fatal "assert failure aborts the script" semantics by
    // short-circuiting every subsequent evalNode() call for the rest of the
    // evaluation (root loop, module bodies, for-loop bodies, boolean/
    // transform/offset/projection children, children() — all funnel through
    // evalNode, so a single guard there covers every nesting level).
    // Geometry already produced by statements before the failing assert()
    // is kept, matching in-order script execution up to the abort point.
    bool m_aborted = false;

    // Nodes tagged with the '!' (root/show-only) CSG modifier, collected as
    // they're encountered anywhere in the tree. If non-empty once the whole
    // tree has been walked, evaluate() replaces CsgScene::roots with exactly
    // this list, discarding everything else — matching OpenSCAD's "only show
    // this" semantics for `!`.
    std::vector<CsgNodePtr> m_rootOnlyNodes;

    // Folds a freshly-raised Interpreter::evalAbort() (a failed assert(), or
    // a tripped recursion guard) into this evaluator's own m_aborted: pushes
    // one Error diagnostic and halts the rest of the script. A no-op once
    // m_aborted is already true, so it's safe to call liberally after any
    // expression evaluation — called around every evalNode(), once more at
    // the end of evaluate() for scripts with no nodes at all, and wherever a
    // diagnostic is about to be built from a possibly-aborted value.
    void checkEvalAbort();

    // Appends " in file X, line Y" to msg for loc, if loc's file is known
    // — see definition.
    void appendFileLine(std::string& msg, const chisel::lang::SourceLoc& loc) const;

    // Enters a block: runs every assignment written directly in it, before
    // any of its other statements (see Interpreter::runAssignments for the
    // order). Call it once the block's scope is set up, and before visiting
    // its statements with evalNode(), which skips assignments. The caller
    // restores the environment afterwards.
    //
    // `specials` are the $-variables given as arguments to the call the block
    // belongs to. They're in effect for the whole block, even if it assigns
    // the same names itself.
    void enterBlock(const std::vector<chisel::lang::AstNodePtr>& stmts,
                    const Specials& specials = {});

    // Evaluates the $-variables among a call's arguments, in the current
    // environment and without binding them. Args is any container of
    // (name, ExprPtr) pairs.
    template <typename Args>
    Specials evalSpecials(const Args& args) const;

    // Stores the $fn, $fs and $fa in effect for a node into its params: the
    // node's own arguments if given, else the current environment's.
    void storeResolution(std::unordered_map<std::string, double>& params,
                         const Specials& specials) const;

    // Returns the environment for a module call's child block: the current
    // (caller's) one plus the block's own assignments, which run here.
    // nullopt if the block has none, so its environment is the caller's.
    std::optional<Env> childBlockEnv(const std::vector<chisel::lang::AstNodePtr>& stmts);

    // Returns the node's geometry, or nullptr if it has none. `instantiated`,
    // if given, tells apart the two kinds of nullptr: true for a geometry
    // statement that came out empty (`render();`), false for one that
    // created no node at all in OpenSCAD's terms — an assignment, a local
    // definition, an `if` with no branch to take, an echo()/assert() with
    // nothing instantiated inside. Only intersection() cares: the first
    // empties it, the second is skipped.
    CsgNodePtr evalNode(const chisel::lang::AstNode& node, const glm::mat4& xform,
                        const ColorAttr& color, bool* instantiated = nullptr);
    CsgNodePtr evalPrimitive(const chisel::lang::PrimitiveNode& p, const glm::mat4& xform,
                             const ColorAttr& color);
    CsgNodePtr evalBoolean(const chisel::lang::BooleanNode& b, const glm::mat4& xform,
                           const ColorAttr& color);
    CsgNodePtr evalTransform(const chisel::lang::TransformNode& t, const glm::mat4& xform,
                             const ColorAttr& color);
    // The `instantiated` out-parameters below are evalNode()'s.
    CsgNodePtr evalIf(const chisel::lang::IfNode& n, const glm::mat4& xform,
                      const ColorAttr& color, bool& instantiated);
    // Evaluates nodes in a child scope and unions whatever geometry they
    // produce (nullptr if none) — used for if/else branches and for the
    // children of echo()/assert(). anyInstantiated is set to whether at
    // least one of the nodes was instantiated.
    CsgNodePtr evalChildGroup(const std::vector<chisel::lang::AstNodePtr>& nodes,
                              const glm::mat4& xform, const ColorAttr& color,
                              bool& anyInstantiated);
    CsgNodePtr evalFor(const chisel::lang::ForNode& n, const glm::mat4& xform,
                       const ColorAttr& color);
    CsgNodePtr evalEchoOrAssert(const chisel::lang::ModuleCallNode& n, const glm::mat4& xform,
                                const ColorAttr& color, bool& instantiated);
    CsgNodePtr evalModuleCall(const chisel::lang::ModuleCallNode& n, const glm::mat4& xform,
                              const ColorAttr& color, bool& instantiated);
    CsgNodePtr evalChildren(const chisel::lang::ModuleCallNode& n, const glm::mat4& xform,
                            const ColorAttr& color, bool& instantiated);
    CsgNodePtr evalExtrusion(const chisel::lang::ExtrusionNode& e, const glm::mat4& xform,
                             const ColorAttr& color);
    CsgNodePtr evalLet(const chisel::lang::LetNode& n, const glm::mat4& xform,
                       const ColorAttr& color);
    CsgNodePtr evalColor(const chisel::lang::ColorNode& n, const glm::mat4& xform,
                         const ColorAttr& color);
    CsgNodePtr evalOffset(const chisel::lang::OffsetNode& n, const glm::mat4& xform,
                          const ColorAttr& color);
    CsgNodePtr evalProjection(const chisel::lang::ProjectionNode& n, const glm::mat4& xform,
                              const ColorAttr& color);
    CsgNodePtr evalImport(const chisel::lang::ModuleCallNode& call, const glm::mat4& xform,
                          const ColorAttr& color);
    CsgNodePtr evalSurface(const chisel::lang::ModuleCallNode& call, const glm::mat4& xform,
                           const ColorAttr& color);
    CsgNodePtr evalText(const chisel::lang::ModuleCallNode& call, const glm::mat4& xform,
                        const ColorAttr& color);
    CsgNodePtr evalPolyhedron(const chisel::lang::ModuleCallNode& call, const glm::mat4& xform,
                              const ColorAttr& color);
    CsgNodePtr evalResize(const chisel::lang::ModuleCallNode& call, const glm::mat4& xform,
                          const ColorAttr& color);

    // Shared by evalImport()/evalSurface(): pushes an error Diagnostic (if a
    // scene is being built) at the given source location.
    void reportEvalError(const chisel::lang::SourceLoc& loc, std::string msg);

    // Resolves a SourceLoc::fileId to a path via fileTable; "" if fileTable
    // is unset or fileId is out of range (e.g. a default-constructed loc).
    std::string resolveFilePath(uint32_t fileId) const;

    // Shared by evalImport()/evalSurface(): resolves and validates the
    // file-path argument common to both builtins. See definition for the
    // positional-vs-named precedence rule.
    std::optional<std::filesystem::path>
    resolveFilePathArg(const chisel::lang::ModuleCallNode& call, std::string_view builtinName);

    glm::mat4 makeMatrix(const chisel::lang::TransformNode& t) const;
    bool resolveColor(const chisel::lang::Value& c, glm::vec4& out) const;
};

} // namespace chisel::csg
