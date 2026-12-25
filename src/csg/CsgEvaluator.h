#pragma once
#include "CsgNode.h"
#include "import/DxfLoader.h"
#include "import/FontLibrary.h"
#include "import/SvgLoader.h"
#include "lang/AST.h"
#include "lang/Interpreter.h"

#include <array>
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

    using Specials = std::vector<std::pair<std::string, chisel::lang::Value>>;

    // Stack frame for children() access inside module bodies: the child
    // statements from the call site (without assignments and definitions,
    // which aren't children: $children doesn't count them and children(i)
    // can't pick them), plus what's needed to evaluate them there.
    struct ChildrenFrame {
        std::vector<const chisel::lang::AstNode*> children;
        // The caller's scope, or the child block's own one inside it if the
        // block has any assignments.
        chisel::lang::ScopePtr scope;
        // The $-variables assigned in the child block.
        Specials specials;
        // Where the callee's changes to the $-variables start: see
        // Interpreter::specialsSince().
        std::size_t mark = 0;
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

    // The fonts that text() can select by name. The bundled one is only added when
    // it's first needed.
    chisel::io::FontLibrary m_fonts;
    bool m_addedDefaultFont = false;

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
    std::vector<chisel::lang::SourceLoc> m_rootOnlyLocs; // where each of them is

    // Reports that modules or blocks are nested too deeply for the stack, and halts
    // the rest of the script.
    void abortStackFull(const chisel::lang::AstNode& node);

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
    // its statements with evalNode(), which skips assignments. Its
    // variables go away with the scope.
    //
    // `specials` are the $-variables given as arguments to the call the block
    // belongs to. They're in effect for the whole block, even if it assigns
    // the same names itself.
    void enterBlock(const std::vector<chisel::lang::AstNodePtr>& stmts,
                    const Specials& specials = {});

    // Evaluates the $-variables among a call's arguments, in the current
    // scope and without binding them. Args is any container of
    // (name, ExprPtr) pairs.
    template <typename Args>
    Specials evalSpecials(const Args& args) const;

    // Stores the $fn, $fs and $fa in effect for a node into its params: the
    // node's own arguments if given, else the current ones.
    void storeResolution(std::unordered_map<std::string, double>& params,
                         const Specials& specials) const;

    // Returns the node's geometry, or nullptr if it has none. `instantiated`,
    // if given, tells apart the two kinds of nullptr: true for a geometry
    // statement that came out empty (`render();`), false for one that
    // created no node at all in OpenSCAD's terms — an assignment, a local
    // definition, an `if` with no branch to take, an echo()/assert() with
    // nothing instantiated inside. Only intersection(), intersection_for() and
    // difference() care: see isEmptyOperand().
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
    CsgNodePtr evalGroup(const chisel::lang::ModuleCallNode& n, const glm::mat4& xform,
                         const ColorAttr& color);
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
    std::filesystem::path findFont(const chisel::lang::ModuleCallNode& call,
                                   const std::string& font);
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

    // Shared by everything that takes a file: the path for a name in the script, which
    // counts as read from then on. `call` begins the error if it's a folder.
    std::optional<std::filesystem::path> resolveFile(const std::string& file,
                                                     const chisel::lang::SourceLoc& loc,
                                                     const std::string& call);

    // The arguments that say how to read a 2D file, for import() and the extrusions.
    struct OutlineArgs {
        chisel::io::DxfOptions dxf;
        chisel::io::SvgOptions svg;

        // Sets layer=, origin= or scale=. Returns false for any other argument.
        bool set(const std::string& name, const chisel::lang::Value& v,
                 const CsgEvaluator& evaluator, const chisel::lang::SourceLoc& loc,
                 const std::string& call);
    };
    // The outlines of a DXF or SVG file as a leaf, or null after an error. `resolution` has
    // $fn, $fa and $fs.
    CsgNodePtr importOutlines(const std::filesystem::path& path, OutlineArgs args,
                              const std::unordered_map<std::string, double>& resolution,
                              const chisel::lang::SourceLoc& loc, const std::string& call,
                              const glm::mat4& xform, const ColorAttr& color);

    // Arguments that must be numbers. undef is the same as not giving the argument
    // at all, so that a module can pass on parameters that it didn't get. For any
    // other value that can't be used there's a warning, which begins with `what`, and
    // the argument is ignored: both give std::nullopt.
    std::optional<double> numberArg(const chisel::lang::Value& v,
                                    const chisel::lang::SourceLoc& loc,
                                    const std::string& what) const;
    // Up to 3 numbers; those not in the list are set to `missing`.
    std::optional<std::array<double, 3>> vectorArg(const chisel::lang::Value& v,
                                                   const chisel::lang::SourceLoc& loc,
                                                   const std::string& what, double missing) const;
    glm::mat4 matrixArg(const chisel::lang::Value& v, const chisel::lang::SourceLoc& loc) const;
    void warnUnusable(const chisel::lang::SourceLoc& loc, std::string msg) const;

    // Sets the points and paths of a polygon(). Returns false, after a warning, if they
    // can't be used.
    bool resolvePolygon(const chisel::lang::Value& points, const chisel::lang::Value& paths,
                        const chisel::lang::SourceLoc& loc, CsgLeaf& leaf) const;

    // Warns about the roots with 2D shapes, which don't become part of the model.
    void warnAbout2D(const std::vector<CsgNodePtr>& roots,
                     const std::vector<chisel::lang::SourceLoc>& locs);

    glm::mat4 makeMatrix(const chisel::lang::TransformNode& t) const;
    bool resolveColor(const chisel::lang::Value& c, glm::vec4& out) const;
};

} // namespace chisel::csg
