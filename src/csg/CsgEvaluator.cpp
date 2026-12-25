#include "CsgEvaluator.h"

#include "import/AmfLoader.h"
#include "import/OffLoader.h"
#include "import/StlLoader.h"
#include "import/SurfaceLoader.h"
#include "import/TextLoader.h"
#include "import/ThreeMfLoader.h"
#include "Resolution.h"
#include "util/Numeric.h"
#include "util/PathSuffix.h"
#include "util/PathUtf8.h"
#include "util/PolygonMesh.h"
#include "util/ResourcePaths.h"
#include "util/Stack.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <glm/gtc/matrix_transform.hpp>
#include <limits>
#include <utility>

namespace chisel::csg {

using namespace chisel::lang;

static constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;

// Whether the value can be used as a coordinate. Manifold and the matrices work with
// floats, in which a large double is infinite.
static bool isUsable(double v) {
    return std::fabs(v) <= static_cast<double>(std::numeric_limits<float>::max());
}
static bool isUsable(const Value& v) {
    return v.isNumber() && isUsable(v.asNumber());
}

// What's wrong with a value where a usable number is expected, for a warning. The text
// has no details that differ from one iteration of a loop to the next, because the same
// warning is only given once.
static std::string describeUnusable(const Value& v) {
    if (v.isNumber() && !isUsable(v))
        return std::isnan(v.asNumber()) ? "nan" : "a number that is too large";
    return typeName(v);
}

// The 2D formats of import()
static bool isOutlineFile(const std::filesystem::path& path) {
    return util::hasSuffixCI(path, ".dxf") || util::hasSuffixCI(path, ".svg");
}

// Bundled fallback used by text() when its `font` argument is omitted/empty.
// Not baseDir-relative — this is a build-time resource path, not a
// .scad-file-relative user path (see resolveFilePathArg()).
static std::filesystem::path defaultFontPath() {
    return chisel::util::resolveResourceDir() / "fonts" / "Roboto-Regular.ttf";
}

// ---------------------------------------------------------------------------
// Public entry points
// ---------------------------------------------------------------------------
CsgScene CsgEvaluator::evaluate(const ParseResult& result) {
    Interpreter defaultInterp;
    defaultInterp.baseDir = baseDir;
    defaultInterp.fileTable = fileTable;
    defaultInterp.loadFunctions(result);
    defaultInterp.loadAssignments(result);
    return evaluate(result, defaultInterp);
}

CsgScene CsgEvaluator::evaluate(const ParseResult& result, Interpreter& interp) {
    m_interp = &interp;

    m_aborted = false;
    for (const auto& def : result.moduleDefs)
        interp.defineModule(def);

    CsgScene scene;
    m_scene = &scene;

    m_fonts = {};
    m_addedDefaultFont = false;
    for (const auto& font : result.fontFiles)
        if (const auto error = m_fonts.add(font.path); !error.empty())
            interp.warn(font.loc, "use: " + error);

    // $fn/$fs/$fa: every assignment (literal or not) is pushed onto
    // result.assignments in file order, same as any other variable, and
    // loadAssignments() (called by callers before reaching this function)
    // has already evaluated them in order into interp's env — so reading it
    // back here gives correct "last assignment wins" semantics even when a
    // script mixes literal and non-literal reassignments of the same
    // special var (e.g. `$fn = quality*4; $fn = 8;`). result.globalFn is
    // only a fallback for the (common) case where the var was never
    // assigned at all, or only Parser-visible cross-include merging
    // (SourceLoader::mergeGlobalQuality) applies.
    auto resolveGlobal = [&](const char* name, double parsedVal) {
        Value v = interp.getVar(name);
        return v.isNumber() ? v.asNumber() : parsedVal;
    };
    scene.globalFn = resolveGlobal("$fn", result.globalFn);
    scene.globalFs = resolveGlobal("$fs", result.globalFs);
    scene.globalFa = resolveGlobal("$fa", result.globalFa);

    // Make special variables readable in expression context
    interp.setVar("$fn", Value::fromNumber(scene.globalFn));
    interp.setVar("$fs", Value::fromNumber(scene.globalFs));
    interp.setVar("$fa", Value::fromNumber(scene.globalFa));

    const glm::mat4 identity{1.0f};
    const ColorAttr noColor{};
    std::vector<SourceLoc> rootLocs;
    for (const auto& root : result.roots) {
        if (auto node = evalNode(*root, identity, noColor)) {
            scene.roots.push_back(std::move(node));
            rootLocs.push_back(std::visit([](const auto& n) { return n.loc; }, *root));
        }
    }
    // evalNode() reports an abort raised while evaluating a node, but an
    // abort raised earlier, by a top-level assignment, would go unreported
    // in a file with no nodes to visit (e.g. a functions-only library).
    checkEvalAbort();
    // '!' (root/show-only): if any node anywhere in the tree carried it,
    // discard everything else — the marked subtree(s) become the entire
    // output, exactly as if the file contained only them. Background roots
    // (from '%' elsewhere in the file) are discarded too, matching
    // OpenSCAD: '!' means *only* this, full stop.
    if (!m_rootOnlyNodes.empty()) {
        scene.roots = m_rootOnlyNodes;
        scene.backgroundRoots.clear();
        rootLocs = m_rootOnlyLocs;
    }
    warnAbout2D(scene.roots, rootLocs);
    scene.files.insert(interp.files().begin(), interp.files().end());

    scene.echoMessages = interp.takeEchoMessages();
    for (auto& w : interp.takeWarnings())
        scene.evalDiags.push_back(
            {lang::DiagLevel::Warning, std::move(w.message), w.loc, resolveFilePath(w.loc.fileId)});

    m_interp = nullptr;
    m_scene = nullptr;
    m_childrenStack.clear();
    m_ctxStack.clear();
    m_rootOnlyNodes.clear();
    m_rootOnlyLocs.clear();
    return scene;
}

void CsgEvaluator::warnAbout2D(const std::vector<CsgNodePtr>& roots,
                               const std::vector<SourceLoc>& locs) {
    bool warnedFlat = false; // once is enough for a whole drawing
    for (std::size_t i = 0; i < roots.size(); ++i) {
        const Dimensions dims = dimensionsOf(*roots[i]);
        if (dims.has2D && dims.has3D) {
            m_interp->warn(locs[i], "2D and 3D shapes can't be combined; the 2D ones are left out");
        } else if (dims.has2D && !std::exchange(warnedFlat, true)) {
            m_interp->warn(locs[i], "2D shapes are only shown as thin plates and aren't exported; "
                                    "use linear_extrude() to make them part of the model");
        }
    }
}

void CsgEvaluator::warnUnusable(const SourceLoc& loc, std::string msg) const {
    // After an abort, a value may only be wrong because its calculation was cut short.
    if (!m_interp->evalAbort())
        m_interp->warn(loc, std::move(msg));
}

std::optional<double> CsgEvaluator::numberArg(const Value& v, const SourceLoc& loc,
                                              const std::string& what) const {
    if (isUsable(v))
        return v.asNumber();
    if (!v.isUndef())
        warnUnusable(loc, what + " must be a number, not " + describeUnusable(v) + "; ignoring it");
    return std::nullopt;
}

std::optional<std::array<double, 3>> CsgEvaluator::vectorArg(const Value& v, const SourceLoc& loc,
                                                             const std::string& what,
                                                             double missing) const {
    if (v.isUndef())
        return std::nullopt;
    std::string problem;
    std::array<double, 3> out{missing, missing, missing};
    if (!v.isVector()) {
        problem = std::string("not ") + describeUnusable(v);
    } else if (v.asVec().size() > out.size()) {
        problem = "not more";
    } else {
        for (std::size_t i = 0; i < v.asVec().size(); ++i) {
            const Value& element = v.asVec()[i];
            if (!isUsable(element)) {
                problem = "but one of them is " + describeUnusable(element);
                break;
            }
            out[i] = element.asNumber();
        }
    }
    if (problem.empty())
        return out;
    warnUnusable(loc, what + " must be a list of up to 3 numbers, " + problem + "; ignoring it");
    return std::nullopt;
}

// Appends " in file X, line Y" to msg for loc, if loc's file is known —
// bare filename (not the full resolved path), 1-based line number (loc.line
// is 0-based internally) — matching OpenSCAD's exact wording. Shared by the
// ERROR line and every TRACE line checkEvalAbort() builds below.
void CsgEvaluator::appendFileLine(std::string& msg, const lang::SourceLoc& loc) const {
    std::string fp = resolveFilePath(loc.fileId);
    if (!fp.empty())
        msg += " in file " + util::pathToUtf8(util::utf8ToPath(fp).filename()) + ", line " +
               std::to_string(loc.line + 1);
}

void CsgEvaluator::abortStackFull(const AstNode& node) {
    m_aborted = true;
    lang::Diagnostic d;
    d.level = lang::DiagLevel::Error;
    d.loc = std::visit([](const auto& n) { return n.loc; }, node);
    d.message = "statements are nested too deeply";
    if (!m_ctxStack.empty()) {
        d.loc = m_ctxStack.back().loc;
        d.message = "module recursion limit exceeded calling '" + m_ctxStack.back().name + "'";
    }
    d.filePath = resolveFilePath(d.loc.fileId);
    if (m_scene)
        m_scene->evalDiags.push_back(std::move(d));
}

void CsgEvaluator::checkEvalAbort() {
    if (m_aborted || !m_interp || !m_interp->evalAbort()) return;
    const Interpreter::EvalAbort& abort = *m_interp->evalAbort();
    m_aborted = true;

    lang::Diagnostic d;
    d.level = lang::DiagLevel::Error;
    d.loc = abort.loc;
    d.filePath = resolveFilePath(d.loc.fileId);

    if (abort.kind == Interpreter::EvalAbort::Kind::AssertFailed) {
        d.message = "assert failed";
        if (!abort.message.empty())
            d.message += ": " + abort.message;
        if (m_scene) m_scene->evalDiags.push_back(std::move(d));
        return;
    }

    if (abort.kind == Interpreter::EvalAbort::Kind::Limit) {
        d.message = abort.message;
        if (m_scene) m_scene->evalDiags.push_back(std::move(d));
        return;
    }

    d.message = "Recursion detected calling function '" + abort.functionName + "'";
    appendFileLine(d.message, d.loc);

    // TRACE lines: real OpenSCAD's own diagnostic is this ERROR line
    // followed by one "TRACE: called by 'X' in file F, line L" per unwound
    // call frame, innermost first — reproduced here as more lines baked
    // into this same Diagnostic's message (there's no separate DiagLevel for
    // "trace"; every consumer that prints d.message verbatim, e.g.
    // tests/tools/scad_dump.cpp, reproduces OpenSCAD's multi-line block
    // as-is this way). The first TRACE line always mirrors the ERROR line
    // itself (OpenSCAD's exception is caught by the very call frame that
    // detected the recursion, which reports its own current call again) —
    // then each enclosing Interpreter-level function/closure call
    // (EvalAbort::stack), then each enclosing
    // CsgEvaluator-level module/builtin call (m_ctxStack — e.g. "echo", or a
    // user module several calls deep), both innermost to outermost.
    //
    // There can be thousands of them, nearly all the same, so only those at both
    // ends are shown.
    constexpr std::size_t kTraceEnd = 12;
    const std::size_t total = 1 + abort.stack.size() + m_ctxStack.size();
    std::size_t index = 0;
    auto appendTrace = [&](const std::string& name, const lang::SourceLoc& loc) {
        const std::size_t i = index++;
        if (total > 2 * kTraceEnd && i >= kTraceEnd && i < total - kTraceEnd) {
            if (i == kTraceEnd)
                d.message += "\nTRACE: *** Excluding " + std::to_string(total - 2 * kTraceEnd) +
                             " frames ***";
            return;
        }
        d.message += "\nTRACE: called by '" + name + "'";
        appendFileLine(d.message, loc);
    };
    appendTrace(abort.functionName, abort.loc);
    for (const auto& frame : abort.stack)
        appendTrace(frame.name, frame.loc);
    for (auto it = m_ctxStack.rbegin(); it != m_ctxStack.rend(); ++it)
        appendTrace(it->name, it->loc);

    if (m_scene) m_scene->evalDiags.push_back(std::move(d));
}

// ---------------------------------------------------------------------------
// Block scope
// ---------------------------------------------------------------------------
// Whether a statement in a module call's block is one of its children, as
// opposed to an assignment or a definition.
static bool isChild(const AstNode& node) {
    return !std::holds_alternative<AssignStmt>(node) &&
           !std::holds_alternative<LocalModuleDefStmt>(node) &&
           !std::holds_alternative<LocalFunctionDefStmt>(node);
}

static std::vector<const AssignStmt*> blockAssignments(const std::vector<AstNodePtr>& stmts) {
    std::vector<const AssignStmt*> out;
    for (const auto& stmt : stmts)
        if (const auto* assign = std::get_if<AssignStmt>(stmt.get()))
            out.push_back(assign);
    return out;
}

static bool isSpecial(const std::string& name) {
    return !name.empty() && name[0] == '$';
}

template <typename Args>
CsgEvaluator::Specials CsgEvaluator::evalSpecials(const Args& args) const {
    Specials out;
    for (const auto& [name, expr] : args)
        if (isSpecial(name))
            out.emplace_back(name, m_interp->evaluate(*expr));
    return out;
}

void CsgEvaluator::storeResolution(std::unordered_map<std::string, double>& params,
                                   const Specials& specials) const {
    for (const char* name : {"$fn", "$fs", "$fa"}) {
        Value v = m_interp->getVar(name);
        for (const auto& [n, own] : specials)
            if (n == name)
                v = own;
        params[name] = v.isNumber() ? v.asNumber() : 0.0;
    }
}

void CsgEvaluator::enterBlock(const std::vector<AstNodePtr>& stmts, const Specials& specials) {
    auto bindSpecials = [&] {
        for (const auto& [name, value] : specials)
            m_interp->setVar(name, value);
    };
    bindSpecials();
    const auto assignments = blockAssignments(stmts);
    if (assignments.empty())
        return;
    m_interp->runAssignments(assignments);
    bindSpecials(); // they win over the block's own assignments
    // Checked here so that the enclosing call is still on m_ctxStack and
    // gets its own TRACE line, even if the block has no other statements.
    checkEvalAbort();
}

static bool isEchoOrAssert(const ModuleCallNode& call) {
    return call.name == "echo" || call.name == "assert";
}

// ---------------------------------------------------------------------------
// Node dispatch
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalNode(const AstNode& node, const glm::mat4& xform,
                                  const ColorAttr& color, bool* instantiated) {
    if (instantiated)
        *instantiated = false;

    // A failed assert() or a recursion-detected abort (see
    // checkEvalAbort()) aborts the rest of the script (OpenSCAD
    // semantics): every remaining statement anywhere in the tree —
    // siblings, later module-body statements, later for-loop iterations,
    // etc. — funnels through this function, so bailing out here halts all
    // of them without needing a check in each individual loop.
    checkEvalAbort();
    if (m_aborted)
        return nullptr;

    // Leaves more than evaluate() does, so that deeply nested statements are
    // reported here, not as an error in one of their expressions.
    constexpr std::size_t kStackReserve = 192 * 1024;
    if (chisel::util::stackLeft() < kStackReserve) {
        abortStackFull(node);
        return nullptr;
    }

    // '*' (disable): the subtree is skipped entirely — not evaluated at all,
    // so nested echo()/assert() or expensive module calls inside it never
    // run, matching OpenSCAD's "as if this statement wasn't here" semantics.
    const uint8_t mods = astModifiers(node);
    if (mods & ModDisable)
        return nullptr;

    // Cleared by the few node kinds that may turn out not to be geometry
    // statements — see the declaration's comment.
    bool didInstantiate = true;
    CsgNodePtr result = std::visit(
        [&](const auto& n) -> CsgNodePtr {
            using T = std::decay_t<decltype(n)>;
            if constexpr (std::is_same_v<T, PrimitiveNode>)
                return evalPrimitive(n, xform, color);
            else if constexpr (std::is_same_v<T, BooleanNode>)
                return evalBoolean(n, xform, color);
            else if constexpr (std::is_same_v<T, TransformNode>)
                return evalTransform(n, xform, color);
            else if constexpr (std::is_same_v<T, IfNode>)
                return evalIf(n, xform, color, didInstantiate);
            else if constexpr (std::is_same_v<T, ForNode>)
                return evalFor(n, xform, color);
            else if constexpr (std::is_same_v<T, ModuleCallNode>)
                return isEchoOrAssert(n) ? evalEchoOrAssert(n, xform, color, didInstantiate)
                       : n.isBuiltin && n.name == "group"
                           ? evalGroup(n, xform, color)
                           : evalModuleCall(n, xform, color, didInstantiate);
            else if constexpr (std::is_same_v<T, ExtrusionNode>)
                return evalExtrusion(n, xform, color);
            else if constexpr (std::is_same_v<T, LetNode>)
                return evalLet(n, xform, color);
            else if constexpr (std::is_same_v<T, ColorNode>)
                return evalColor(n, xform, color);
            else if constexpr (std::is_same_v<T, OffsetNode>)
                return evalOffset(n, xform, color);
            else if constexpr (std::is_same_v<T, ProjectionNode>)
                return evalProjection(n, xform, color);
            else if constexpr (std::is_same_v<T, AssignStmt> ||
                               std::is_same_v<T, LocalModuleDefStmt> ||
                               std::is_same_v<T, LocalFunctionDefStmt>) {
                // No-op here: enterBlock() already ran the block's
                // assignments, and evalModuleCall's pre-pass over the
                // enclosing body registered every local def, both before
                // the block's first statement. Produces no geometry.
                didInstantiate = false;
                return nullptr;
            }
            return nullptr;
        },
        node);
    if (instantiated)
        *instantiated = didInstantiate;

    // An abort discovered anywhere during this node's own
    // evaluation — not just a nested child statement, but this node's own
    // parameter/argument evaluation (e.g. evalPrimitive's `cube(crash())`,
    // evalTransform's matrix params, a module call's own args) — must
    // discard whatever `result` was just built rather than let it become
    // part of the scene. Real OpenSCAD's exception-based unwind means the
    // triggering statement never produces geometry at all, not even a
    // degenerate leaf built from the resulting undef param. Without
    // this, the node would still contribute one partially-evaluated result
    // before the *next* evalNode() call caught the abort.
    checkEvalAbort();
    if (m_aborted)
        return nullptr;

    if (!result || mods == ModNone)
        return result;

    // '#' (highlight/debug): force a highlight tint on this node's own
    // subtree, exactly like an implicit color() wrapper — and like a nested
    // (non-root) color(), it only becomes visible once this node ends up as
    // (or inside) a CsgScene root, since Manifold's boolean merge discards
    // per-child color identity below that level (see ColorAttr's comment).
    if (mods & ModHighlight)
        std::visit([](auto& n) { n.color = ColorAttr{true, kHighlightColor}; }, *result);

    // '!' (root/show-only): stash this fully-evaluated subtree; evaluate()
    // swaps it in for the whole scene once the entire tree has been walked.
    if (mods & ModRoot) {
        m_rootOnlyNodes.push_back(result);
        m_rootOnlyLocs.push_back(std::visit([](const auto& n) { return n.loc; }, node));
    }

    // '%' (background): excluded from whatever boolean/group it's nested
    // in — returning nullptr here means the parent's own children/geometry
    // loop simply doesn't add it — and instead rendered as its own
    // independent, tinted reference root.
    if (mods & ModBackground) {
        std::visit([](auto& n) { n.color = ColorAttr{true, kBackgroundColor}; }, *result);
        if (m_scene)
            m_scene->backgroundRoots.push_back(result);
        return nullptr;
    }

    return result;
}

// ---------------------------------------------------------------------------
// Primitive — resolve ExprPtr params, bake the transform into the leaf
// ---------------------------------------------------------------------------
static const char* shapeName(PrimitiveNode::Kind kind) {
    switch (kind) {
    case PrimitiveNode::Kind::Cube:
        return "cube()";
    case PrimitiveNode::Kind::Sphere:
        return "sphere()";
    case PrimitiveNode::Kind::Cylinder:
        return "cylinder()";
    case PrimitiveNode::Kind::Square2D:
        return "square()";
    case PrimitiveNode::Kind::Circle2D:
        return "circle()";
    case PrimitiveNode::Kind::Polygon2D:
        return "polygon()";
    }
    return "";
}

CsgNodePtr CsgEvaluator::evalPrimitive(const PrimitiveNode& p, const glm::mat4& xform,
                                       const ColorAttr& color) {
    CsgLeaf leaf;
    leaf.transform = xform;
    leaf.color = color;

    auto param = [&](const char* name) -> Value {
        auto it = p.params.find(name);
        return it == p.params.end() ? Value::undef() : m_interp->evaluate(*it->second);
    };

    // Only an actual `true` centers: `center=1` doesn't in OpenSCAD.
    const Value center = param("center");
    leaf.center = center.isTrue();

    const std::string shape = shapeName(p.kind);

    const Specials specials = evalSpecials(p.params);

    // Copies the scalar params (r, h, ...) into the leaf. Anything but a
    // number counts as not given, so the defaults in PrimitiveGen apply. That's
    // normal for undef, e.g. a parameter passed through unset.
    //
    // A non-finite dimension (e.g. `sphere(1/0)`) is a number, though, and is
    // kept: PrimitiveGen makes no geometry for it (issue #88), rather than a
    // shape with some other size.
    auto copyScalars = [&] {
        for (const auto& [name, exprPtr] : p.params) {
            if (name == "size" || name == "center" || isSpecial(name))
                continue;
            if (const Value v = m_interp->evaluate(*exprPtr); v.isNumber())
                leaf.params[name] = v.asNumber();
            else
                numberArg(v, p.loc, shape + ": " + name);
        }
    };

    // size= for cube (3 dims) and square (2): one number for all of them, or
    // a list of exactly that many numbers. For any other value the size is 1.
    // If only some of the numbers can't be used, that goes for the first of those
    // and the ones after it, as in OpenSCAD.
    auto evalSize = [&](std::size_t dims) {
        std::array<double, 3> size{1.0, 1.0, 1.0};
        const Value v = param("size");
        if (v.isNumber()) {
            size.fill(v.asNumber());
            return size;
        }
        std::string problem;
        if (v.isVector() && v.asVec().size() == dims) {
            for (std::size_t i = 0; i < dims; ++i) {
                const Value& element = v.asVec()[i];
                if (!element.isNumber()) {
                    problem = std::string("but one of them is ") + typeName(element);
                    break;
                }
                size[i] = element.asNumber();
            }
        } else if (v.isVector()) {
            problem = "not a list of another length";
        } else if (!v.isUndef()) {
            problem = std::string("not ") + typeName(v);
        }
        if (!problem.empty())
            warnUnusable(p.loc, shape + ": size must be a number or a list of " +
                                    std::to_string(dims) + " numbers, " + problem +
                                    "; using 1 instead");
        return size;
    };

    switch (p.kind) {
    // ---- cube(size, center) -----------------------------------------------
    case PrimitiveNode::Kind::Cube: {
        leaf.kind = CsgLeaf::Kind::Cube;
        copyScalars();
        const auto size = evalSize(3);
        leaf.params["x"] = size[0];
        leaf.params["y"] = size[1];
        leaf.params["z"] = size[2];
        break;
    }

    // ---- sphere(r) / sphere(d) ---------------------------------------------
    case PrimitiveNode::Kind::Sphere:
        leaf.kind = CsgLeaf::Kind::Sphere;
        copyScalars();
        storeResolution(leaf.params, specials);
        // diameter → radius: d always wins over r when both are given
        // (order-independent — confirmed against real OpenSCAD, which
        // resolves d before r regardless of argument order), not just when
        // r is absent.
        if (leaf.params.count("d"))
            leaf.params["r"] = leaf.params["d"] * 0.5;
        if (const auto r = leaf.params.find("r");
            resolveSegments(r == leaf.params.end() ? 1.0 : r->second, leaf.params["$fn"],
                            leaf.params["$fa"], leaf.params["$fs"]) > kMaxSphereSegments)
            m_interp->warn(p.loc, "sphere(): the number of segments is limited to " +
                                      std::to_string(kMaxSphereSegments));
        break;

    // ---- cylinder(h, r1, r2, center) / cylinder(h=, r=/r1=/r2=/d=/d1=/d2=) -
    case PrimitiveNode::Kind::Cylinder:
        leaf.kind = CsgLeaf::Kind::Cylinder;
        copyScalars();
        storeResolution(leaf.params, specials);
        // diameter → radius conversions: d/d1/d2 always win over r/r1/r2
        // when both are given (see the sphere case above for why).
        if (leaf.params.count("d"))
            leaf.params["r"] = leaf.params["d"] * 0.5;
        if (leaf.params.count("d1"))
            leaf.params["r1"] = leaf.params["d1"] * 0.5;
        if (leaf.params.count("d2"))
            leaf.params["r2"] = leaf.params["d2"] * 0.5;
        break;

    // ---- square(size, center) ---------------------------------------------
    case PrimitiveNode::Kind::Square2D: {
        leaf.kind = CsgLeaf::Kind::Square2D;
        copyScalars();
        const auto size = evalSize(2);
        leaf.params["sx"] = size[0];
        leaf.params["sy"] = size[1];
        break;
    }

    // ---- circle(r) / circle(d) --------------------------------------------
    case PrimitiveNode::Kind::Circle2D:
        leaf.kind = CsgLeaf::Kind::Circle2D;
        copyScalars();
        storeResolution(leaf.params, specials);
        // diameter → radius: d always wins over r when both are given
        // (see the sphere case above for why).
        if (leaf.params.count("d"))
            leaf.params["r"] = leaf.params["d"] * 0.5;
        break;

    // ---- polygon(points=[[x,y],...], paths=[[i,j,...],...]) ---------------
    case PrimitiveNode::Kind::Polygon2D: {
        leaf.kind = CsgLeaf::Kind::Polygon2D;
        if (!resolvePolygon(param("points"), param("paths"), p.loc, leaf))
            return nullptr;
        break;
    }
    }

    // A size of 0 is a normal way to leave a part out, but the others that give no
    // geometry are probably mistakes.
    for (const char* name : {"x", "y", "z", "h", "r", "r1", "r2", "sx", "sy"})
        if (const auto it = leaf.params.find(name); it != leaf.params.end()) {
            const bool usable = isUsable(it->second);
            if (usable && it->second >= 0.0)
                continue;
            m_interp->warn(p.loc, shape + (usable ? ": a negative size gives no geometry"
                                                  : ": a size that isn't finite or is too large "
                                                    "gives no geometry"));
            break;
        }

    return makeLeaf(std::move(leaf));
}

bool CsgEvaluator::resolvePolygon(const Value& points, const Value& paths, const SourceLoc& loc,
                                  CsgLeaf& leaf) const {
    auto fail = [&](const std::string& problem) {
        warnUnusable(loc, "polygon(): " + problem + "; the polygon is left out");
        return false;
    };

    if (points.isUndef())
        return true; // an empty polygon
    if (!points.isVector())
        return fail(std::string("points must be a list of [x, y] points, not ") + typeName(points));
    leaf.polyPoints.reserve(points.asVec().size());
    for (const auto& pt : points.asVec()) {
        if (!pt.isVector() || pt.asVec().size() < 2)
            return fail("each point must be a list of 2 numbers");
        for (std::size_t i = 0; i < 2; ++i)
            if (!isUsable(pt.asVec()[i]))
                return fail("the coordinates of a point must be numbers, not " +
                            describeUnusable(pt.asVec()[i]));
        // About the largest that Clipper2, which builds the 2D shapes, can handle
        constexpr double kMaxCoordinate = 1e10;
        if (std::max(std::fabs(pt.asVec()[0].asNumber()), std::fabs(pt.asVec()[1].asNumber())) >
            kMaxCoordinate)
            return fail("the coordinates of a point must not be larger than 1e10");
        leaf.polyPoints.push_back({static_cast<float>(pt.asVec()[0].asNumber()),
                                   static_cast<float>(pt.asVec()[1].asNumber())});
    }

    // Without any paths, the points are the only one.
    if (paths.isUndef())
        return true;
    if (!paths.isVector()) {
        warnUnusable(loc, std::string("polygon(): paths must be a list of lists of point numbers, "
                                      "not ") +
                              typeName(paths) + "; ignoring it");
        return true;
    }
    auto addPath = [&](const std::vector<Value>& path) {
        std::vector<int> indices;
        indices.reserve(path.size());
        for (const auto& index : path) {
            if (!index.isNumber())
                return fail(std::string("a path must be a list of point numbers, but one is ") +
                            typeName(index));
            const auto i = util::saturate<long long>(index.asNumber());
            if (std::isnan(index.asNumber()) || i < 0 ||
                i >= static_cast<long long>(leaf.polyPoints.size()))
                return fail("a path uses a point that doesn't exist");
            indices.push_back(static_cast<int>(i));
        }
        leaf.polyPaths.push_back(std::move(indices));
        return true;
    };
    const auto& list = paths.asVec();
    if (!list.empty() &&
        std::none_of(list.begin(), list.end(), [](const Value& path) { return path.isVector(); }))
        return addPath(list); // paths=[0, 1, 2] can only mean this
    for (const auto& path : list) {
        if (!path.isVector())
            return fail(std::string("each path must be a list of point numbers, not ") +
                        typeName(path));
        if (!addPath(path.asVec()))
            return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Boolean — preserve the tree structure, pass xform down to children
// ---------------------------------------------------------------------------
// Whether a child for which evalNode() returned nullptr still counts as an
// operand, just an empty one.
//
// A child that wasn't a geometry statement in the first place (see evalNode's
// `instantiated`) doesn't: upstream's own corpus test says "Non-geometry
// (echo) statement as first child should be ignored", and the same goes for
// e.g. `if (false) cube(1);`. Neither does a '%'-backgrounded one, which isn't
// part of the main tree.
static bool isEmptyOperand(const AstNode& child, bool instantiated) {
    return instantiated && !(astModifiers(child) & ModBackground);
}

CsgNodePtr CsgEvaluator::evalBoolean(const BooleanNode& b, const glm::mat4& xform,
                                     const ColorAttr& color) {
    CsgBoolean bnode;
    bnode.color = color;
    switch (b.op) {
    case BooleanNode::Op::Union:
        bnode.op = CsgBoolean::Op::Union;
        break;
    case BooleanNode::Op::Difference:
        bnode.op = CsgBoolean::Op::Difference;
        break;
    case BooleanNode::Op::Intersection:
        bnode.op = CsgBoolean::Op::Intersection;
        break;
    case BooleanNode::Op::Hull:
        bnode.op = CsgBoolean::Op::Hull;
        break;
    case BooleanNode::Op::Minkowski:
        bnode.op = CsgBoolean::Op::Minkowski;
        break;
    }

    const bool isLocalSpaceOp =
        (bnode.op == CsgBoolean::Op::Hull || bnode.op == CsgBoolean::Op::Minkowski);
    const glm::mat4 childXform = isLocalSpaceOp ? glm::mat4{1.0f} : xform;
    if (isLocalSpaceOp)
        bnode.transform = xform;

    const auto scope = m_interp->enterScope();
    enterBlock(b.children, isLocalSpaceOp ? evalSpecials(b.args) : Specials{});
    // A child that produces no geometry (e.g. `render();`, `group();` or a
    // module that draws nothing) evaluates to nullptr. For union(), hull()
    // and later operands of difference(), leaving it out changes nothing. But
    // an intersection() with nothing is empty, and so is a difference() that
    // starts from nothing: the next child mustn't take the first one's place.
    // The other children are still evaluated, for their side effects.
    bool isFirst = true;
    bool isEmpty = false;
    for (const auto& child : b.children) {
        bool instantiated = false;
        if (auto c = evalNode(*child, childXform, color, &instantiated)) {
            bnode.children.push_back(std::move(c));
        } else if (isEmptyOperand(*child, instantiated)) {
            isEmpty = isEmpty || bnode.op == CsgBoolean::Op::Intersection ||
                      (bnode.op == CsgBoolean::Op::Difference && isFirst);
        } else {
            continue;
        }
        isFirst = false;
    }
    if (isEmpty)
        return nullptr;
    return makeBoolean(std::move(bnode));
}

// ---------------------------------------------------------------------------
// Transform — resolve the vec expression, multiply into the accumulated matrix
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalTransform(const TransformNode& t, const glm::mat4& xform,
                                       const ColorAttr& color) {
    const glm::mat4 combined = xform * makeMatrix(t);

    std::vector<CsgNodePtr> children;
    children.reserve(t.children.size());
    const auto scope = m_interp->enterScope();
    enterBlock(t.children, evalSpecials(t.args));
    for (const auto& child : t.children) {
        if (auto c = evalNode(*child, combined, color))
            children.push_back(std::move(c));
    }

    if (children.empty())
        return nullptr;
    if (children.size() == 1)
        return children[0];

    CsgBoolean u;
    u.op = CsgBoolean::Op::Union;
    u.color = color;
    u.children = std::move(children);
    return makeBoolean(std::move(u));
}

static const char* transformName(TransformNode::Kind kind) {
    switch (kind) {
    case TransformNode::Kind::Translate:
        return "translate()";
    case TransformNode::Kind::Rotate:
        return "rotate()";
    case TransformNode::Kind::Scale:
        return "scale()";
    case TransformNode::Kind::Mirror:
        return "mirror()";
    case TransformNode::Kind::Matrix:
        return "multmatrix()";
    case TransformNode::Kind::Identity:
        return "render()";
    }
    return "";
}

glm::mat4 CsgEvaluator::matrixArg(const Value& value, const SourceLoc& loc) const {
    const glm::mat4 identity{1.0f};
    if (value.isUndef())
        return identity;
    auto fail = [&](const std::string& problem) {
        warnUnusable(loc, "multmatrix(): " + problem + "; ignoring it");
        return identity;
    };
    if (!value.isVector())
        return fail(std::string("the matrix must be a list of rows, not ") + typeName(value));

    std::array<std::array<double, 4>, 4> m{
        {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
    const auto& rows = value.asVec();
    for (std::size_t row = 0; row < 4 && row < rows.size(); ++row) {
        if (!rows[row].isVector())
            return fail(std::string("a row of the matrix must be a list, not ") +
                        typeName(rows[row]));
        const auto& cols = rows[row].asVec();
        for (std::size_t col = 0; col < 4 && col < cols.size(); ++col) {
            if (!isUsable(cols[col]))
                return fail("the matrix must have only numbers, but one of them is " +
                            describeUnusable(cols[col]));
            m[row][col] = cols[col].asNumber();
        }
    }

    // The last element divides all the others. The rest of the last row has no effect.
    const double divisor = m[3][3];
    glm::mat4 out = identity;
    for (std::size_t row = 0; row < 3; ++row)
        for (std::size_t col = 0; col < 4; ++col) {
            const double v = m[row][col] / divisor;
            if (!isUsable(v))
                return fail("the last number of the matrix is a divisor and can't be 0");
            // glm's matrices have the column first
            out[static_cast<int>(col)][static_cast<int>(row)] = static_cast<float>(v);
        }
    return out;
}

// ---------------------------------------------------------------------------
// Build the local transform matrix — evaluates the vec3 expression.
// Rotation order: Z first, then Y, then X (OpenSCAD convention).
// ---------------------------------------------------------------------------
glm::mat4 CsgEvaluator::makeMatrix(const TransformNode& t) const {
    // render() has no argument of its own — just an identity matrix.
    if (t.kind == TransformNode::Kind::Identity)
        return glm::mat4{1.0f};

    // multmatrix(m) — m is a list of up to 4 rows of up to 4 numbers each
    // (OpenSCAD convention: missing trailing row defaults to [0,0,0,1],
    // missing trailing column in the top 3 rows defaults to 0).
    if (t.kind == TransformNode::Kind::Matrix)
        return matrixArg(t.vec ? m_interp->evaluate(*t.vec) : Value::undef(), t.loc);

    const std::string name = transformName(t.kind);

    // Evaluate once, share result. t.vec is null for a completely empty
    // argument list (e.g. bare `mirror()`/`rotate()`).
    const Value rotVal = t.vec ? m_interp->evaluate(*t.vec) : Value::undef();
    const auto vec = [&]() -> std::array<double, 3> {
        const bool isScale = t.kind == TransformNode::Kind::Scale;
        if (rotVal.isNumber() && (isScale || t.kind == TransformNode::Kind::Rotate)) {
            const double n =
                numberArg(rotVal, t.loc, name + ": the argument").value_or(isScale ? 1.0 : 0.0);
            // scale(2) scales all three axes, and rotate(2) turns around z
            // (or around `v`, see below).
            return isScale ? std::array{n, n, n} : std::array{0.0, 0.0, n};
        }
        // scale([2, 3]) leaves z as it is
        if (const auto v = vectorArg(rotVal, t.loc, name + ": the argument", isScale ? 1.0 : 0.0))
            return *v;
        // Without an argument, or with one that can't be used, only mirror()
        // does something: its normal is x by default.
        if (isScale)
            return {1.0, 1.0, 1.0};
        return {t.kind == TransformNode::Kind::Mirror ? 1.0 : 0.0, 0.0, 0.0};
    }();
    const double vx = vec[0], vy = vec[1], vz = vec[2];

    glm::mat4 m{1.0f};
    switch (t.kind) {

    case TransformNode::Kind::Translate:
        m = glm::translate(
            m, glm::vec3(static_cast<float>(vx), static_cast<float>(vy), static_cast<float>(vz)));
        break;

    case TransformNode::Kind::Rotate: {
        if (rotVal.isVector()) {
            // rotate([x,y,z]) (or a 1/2-element prefix of it) — XYZ Euler
            // angles; 'v' is ignored here, matching real OpenSCAD ("when
            // deg_a is an array, the 'v' argument is ignored").
            float rx = static_cast<float>(vx * kDeg2Rad);
            float ry = static_cast<float>(vy * kDeg2Rad);
            float rz = static_cast<float>(vz * kDeg2Rad);
            // Real OpenSCAD's rotate([x,y,z]) rotates about X, then Y, then
            // Z, in that order — i.e. a point is transformed as
            // Rz*(Ry*(Rx*p)), X innermost/first. glm::rotate(m, angle, axis)
            // post-multiplies (m*R), so to build up that composed matrix
            // (Rz*Ry*Rx) via successive post-multiplies from identity, the
            // *calls* must happen in the reverse order (Z, then Y, then X) —
            // confirmed against real OpenSCAD (docs/roadmap.md, issue #88's
            // module-recursion.scad corpus mismatch): `rotate([40,0,0])` and
            // `rotate([0,0,180])` alone each matched real OpenSCAD exactly,
            // but `rotate([40,0,180])` (both axes at once) didn't — only a
            // composition-order bug explains one-axis-at-a-time working
            // while the combination doesn't. Applying the calls in this
            // source order (rx, ry, rz) had been building Rx*Ry*Rz instead
            // (Z innermost) — the reverse of OpenSCAD's own order.
            m = glm::rotate(m, rz, glm::vec3(0.0f, 0.0f, 1.0f));
            m = glm::rotate(m, ry, glm::vec3(0.0f, 1.0f, 0.0f));
            m = glm::rotate(m, rx, glm::vec3(1.0f, 0.0f, 0.0f));
        } else {
            // rotate(a) / rotate(a, v) / rotate(a=..., v=...) / rotate() —
            // 'a' is a scalar angle in degrees (0 if absent or not a
            // number) around axis 'v' (default the Z axis if 'v' is absent
            // or degenerate), matching real OpenSCAD's
            // angle_axis_degrees(a, v) path. A scalar-only rotate(angle)
            // (no 'v') is the same rotation as the Z-axis case this used to
            // hard-code, so existing scalar callers are unaffected.
            const double angle = vz;
            glm::vec3 axis(0.0f, 0.0f, 1.0f);
            if (t.axis) {
                if (const auto a3 =
                        vectorArg(m_interp->evaluate(*t.axis), t.loc, name + ": v", 0.0)) {
                    const glm::vec3 candidate((*a3)[0], (*a3)[1], (*a3)[2]);
                    if (glm::dot(candidate, candidate) > 1e-12f)
                        axis = candidate;
                }
            }
            m = glm::rotate(m, static_cast<float>(angle * kDeg2Rad), glm::normalize(axis));
        }
        break;
    }

    case TransformNode::Kind::Scale:
        m = glm::scale(
            m, glm::vec3(static_cast<float>(vx), static_cast<float>(vy), static_cast<float>(vz)));
        break;

    case TransformNode::Kind::Mirror: {
        glm::vec3 n(static_cast<float>(vx), static_cast<float>(vy), static_cast<float>(vz));
        float len2 = glm::dot(n, n);
        if (len2 > 1e-12f) {
            n /= std::sqrt(len2);
            m[0][0] = 1.0f - 2.0f * n.x * n.x;
            m[1][0] = -2.0f * n.x * n.y;
            m[2][0] = -2.0f * n.x * n.z;
            m[0][1] = -2.0f * n.y * n.x;
            m[1][1] = 1.0f - 2.0f * n.y * n.y;
            m[2][1] = -2.0f * n.y * n.z;
            m[0][2] = -2.0f * n.z * n.x;
            m[1][2] = -2.0f * n.z * n.y;
            m[2][2] = 1.0f - 2.0f * n.z * n.z;
        }
        break;
    }

    case TransformNode::Kind::Matrix:
    case TransformNode::Kind::Identity:
        break; // handled by early return above; unreachable
    }
    return m;
}

// ---------------------------------------------------------------------------
// if/else — evaluate condition, walk the live branch
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalIf(const IfNode& node, const glm::mat4& xform,
                                const ColorAttr& color, bool& instantiated) {
    const bool cond = bool(m_interp->evaluate(*node.condition));
    // Taking a branch is enough, even one with nothing in it (`if (true) {}`).
    instantiated = cond || node.hasElse;
    bool ignored = false;
    return evalChildGroup(cond ? node.thenChildren : node.elseChildren, xform, color, ignored);
}

// ---------------------------------------------------------------------------
// Child group — a block's children as one implicit union, in their own scope
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalChildGroup(const std::vector<AstNodePtr>& nodes,
                                        const glm::mat4& xform, const ColorAttr& color,
                                        bool& anyInstantiated) {
    anyInstantiated = false;
    std::vector<CsgNodePtr> children;
    children.reserve(nodes.size());
    const auto scope = m_interp->enterScope();
    enterBlock(nodes);
    for (const auto& child : nodes) {
        bool instantiated = false;
        if (auto c = evalNode(*child, xform, color, &instantiated))
            children.push_back(std::move(c));
        anyInstantiated = anyInstantiated || instantiated;
    }

    if (children.empty())
        return nullptr;
    if (children.size() == 1)
        return children[0];

    CsgBoolean u;
    u.op = CsgBoolean::Op::Union;
    u.color = color;
    u.children = std::move(children);
    return makeBoolean(std::move(u));
}

// ---------------------------------------------------------------------------
// for — iterate range or list, union all child geometry
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalFor(const ForNode& node, const glm::mat4& xform,
                                 const ColorAttr& color) {
    // `for()` with no arguments at all (Parser::parseFor leaves node.clauses
    // empty in this case). Matches real OpenSCAD's builtin_for(), which
    // never instantiates the body when the module call's argument list is
    // empty — there's no iteration set for zero variables, not a single
    // vacuous pass.
    if (node.clauses.empty())
        return nullptr;

    std::vector<CsgNodePtr> all;
    bool isEmpty = false;

    // Multi-variable for (var1 = ..., var2 = ..., ...) iterates the
    // Cartesian product of all clauses as nested loops, outermost = first
    // clause (matches real OpenSCAD). Recurse one clause at a time so a
    // later clause's range expression can reference an earlier clause's
    // already-bound variable (e.g. `for (i = [0:3], j = [0:i])`) — each
    // clause's values are only computed once its own turn comes up, by
    // which point every outer clause's variable is already set.
    std::function<void(std::size_t)> runClause = [&](std::size_t idx) {
        if (idx == node.clauses.size()) {
            enterBlock(node.children); // once per iteration
            for (const auto& child : node.children) {
                bool instantiated = false;
                if (auto c = evalNode(*child, xform, color, &instantiated))
                    all.push_back(std::move(c));
                else if (node.isIntersection && isEmptyOperand(*child, instantiated))
                    isEmpty = true; // but run the other iterations, for their side effects
            }
            return;
        }

        const ForClause& clause = node.clauses[idx];

        const std::vector<Value> values =
            m_interp->iterationValues(m_interp->evaluate(*clause.source), node.loc);

        // Each iteration gets its own scope, like in OpenSCAD.
        for (const Value& v : values) {
            const auto scope = m_interp->enterScope();
            m_interp->setVar(clause.var, v);
            runClause(idx + 1);
        }
    };
    runClause(0);

    if (isEmpty || all.empty())
        return nullptr;
    if (all.size() == 1)
        return all[0];

    CsgBoolean u;
    // intersection_for(...) combines every iteration's children with
    // Intersection instead of Union — otherwise identical to for().
    u.op = node.isIntersection ? CsgBoolean::Op::Intersection : CsgBoolean::Op::Union;
    u.color = color;
    u.children = std::move(all);
    return makeBoolean(std::move(u));
}

// ---------------------------------------------------------------------------
// echo(...) / assert(cond [, msg]) statements, with optional children
//
// The children run after the echo/assert itself, as a plain group:
// `assert(x > 0) cube(x);` renders the cube, or nothing on failure.
//
// Separate from evalModuleCall() to keep that function's much larger stack
// frame out of the way: a recursive module may put several guards on every
// level, and how deep it can go depends on the stack that a level takes.
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalEchoOrAssert(const ModuleCallNode& call, const glm::mat4& xform,
                                          const ColorAttr& color, bool& instantiated) {
    CtxScope ctxScope(m_ctxStack, call);
    if (call.name == "echo")
        m_interp->runEcho(call.args);
    else
        m_interp->runAssert(call.args, call.loc);
    // Checked here, rather than left to evalNode(), so that this call is
    // still on m_ctxStack and gets its own TRACE line.
    checkEvalAbort();
    return m_aborted ? nullptr : evalChildGroup(call.children, xform, color, instantiated);
}

// ---------------------------------------------------------------------------
// group() { children } — a plain union
//
// OpenSCAD never evaluates the arguments, so $-variables among them have no
// effect. Separate from evalModuleCall() for the same reason as above.
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalGroup(const ModuleCallNode& call, const glm::mat4& xform,
                                   const ColorAttr& color) {
    CtxScope ctxScope(m_ctxStack, call);
    // It's a geometry node even if none of its children are: an empty group
    // empties an intersection.
    bool anyInstantiated = false;
    return evalChildGroup(call.children, xform, color, anyInstantiated);
}

// ---------------------------------------------------------------------------
// Module call — bind args, evaluate body
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalModuleCall(const ModuleCallNode& call, const glm::mat4& xform,
                                        const ColorAttr& color, bool& instantiated) {
    // Covers every call this function handles (children(), every other
    // builtin, every user module).
    CtxScope ctxScope(m_ctxStack, call);

    if (call.isBuiltin) {
        if (call.name == "children" || call.name == "child")
            return evalChildren(call, xform, color, instantiated);
        if (call.name == "import")
            return evalImport(call, xform, color);
        if (call.name == "surface")
            return evalSurface(call, xform, color);
        if (call.name == "text")
            return evalText(call, xform, color);
        if (call.name == "polyhedron")
            return evalPolyhedron(call, xform, color);
        if (call.name == "resize")
            return evalResize(call, xform, color);
    }

    const auto callee = m_interp->findModule(call.name);
    if (!callee.def) {
        m_interp->warn(call.loc, "Ignoring unknown module '" + call.name + "'");
        instantiated = false;
        return nullptr;
    }

    const ModuleDef& def = *callee.def;

    // The child block's assignments run once per call, before the arguments
    // and the body and whether or not the body uses children(). That timing
    // matches OpenSCAD 2021.01, but there the arguments also see these
    // assignments, and the body their $-variables. Here only the children do,
    // as in later versions of OpenSCAD (issue #135).
    ChildrenFrame frame;
    frame.scope = m_interp->currentScope();
    if (!blockAssignments(call.children).empty()) {
        const auto block = m_interp->enterScope();
        enterBlock(call.children);
        frame.scope = m_interp->currentScope();
        for (const auto& [name, previous] : m_interp->specialsSince(block.mark()))
            frame.specials.emplace_back(name, m_interp->getVar(name));
    }
    for (const auto& child : call.children)
        if (isChild(*child))
            frame.children.push_back(child.get());

    // Argument *values* are evaluated in the caller's scope (so e.g.
    // `foo(x)` sees the caller's local `x`), before entering the callee's.
    std::vector<std::pair<std::string, Value>> argValues;
    argValues.reserve(call.args.size());
    for (const auto& arg : call.args)
        argValues.push_back({arg.name, m_interp->evaluate(*arg.value)});

    const Interpreter::CallScope scope(*m_interp, callee);
    frame.mark = scope.mark();

    // Bind positional and named arguments to module parameters
    std::size_t posIdx = 0;
    for (std::size_t argI = 0; argI < call.args.size(); ++argI) {
        const auto& arg = call.args[argI];
        if (arg.name.empty()) {
            if (posIdx < def.params.size())
                m_interp->setVar(def.params[posIdx].name, argValues[argI].second);
            ++posIdx;
        } else {
            m_interp->setVar(arg.name, argValues[argI].second);
        }
    }

    // Fill in defaults for parameters not supplied; explicitly bind unbound
    // ones to undef, to hide any variable of that name around the module.
    for (std::size_t i = 0; i < def.params.size(); ++i) {
        const auto& param = def.params[i];
        bool alreadyBound = (i < posIdx);
        if (!alreadyBound) {
            for (const auto& arg : call.args)
                if (arg.name == param.name) {
                    alreadyBound = true;
                    break;
                }
        }
        if (!alreadyBound) {
            if (param.defaultVal)
                m_interp->setVar(param.name, m_interp->evaluate(*param.defaultVal));
            else
                m_interp->setVar(param.name, Value::undef());
        }
    }

    // Expose $children count and push the children context for children() access
    m_interp->setVar("$children", Value::fromNumber(static_cast<double>(frame.children.size())));
    m_childrenStack.push_back(std::move(frame));
    m_interp->pushModuleName(call.name);

    // Local module/function definitions (see LocalModuleDefStmt/
    // LocalFunctionDefStmt in AST.h) are hoisted: register every one found
    // directly in this body (last-wins for a duplicate name, same as
    // file-scope defs) *before* running the body, so a call earlier in the
    // body's textual order can still reach a def written later — matching
    // OpenSCAD (confirmed against parent_module-tests.scad/redefinition.scad
    // corpus files). Only descends into this body's own top-level
    // statements, not into nested if/for/etc. bodies within it.
    for (const auto& child : def.body) {
        if (auto* m = std::get_if<LocalModuleDefStmt>(child.get()))
            m_interp->defineModule(m->def);
        else if (auto* f = std::get_if<LocalFunctionDefStmt>(child.get()))
            m_interp->defineFunction(f->def);
    }

    // Evaluate the module body and collect geometry
    std::vector<CsgNodePtr> all;
    enterBlock(def.body); // after the local functions, which its assignments may call
    for (const auto& child : def.body) {
        if (auto c = evalNode(*child, xform, color))
            all.push_back(std::move(c));
    }

    m_interp->popModuleName();
    m_childrenStack.pop_back();

    if (all.empty())
        return nullptr;
    if (all.size() == 1)
        return all[0];

    CsgBoolean u;
    u.op = CsgBoolean::Op::Union;
    u.color = color;
    u.children = std::move(all);
    return makeBoolean(std::move(u));
}

// ---------------------------------------------------------------------------
// children() — evaluate the active module's children with correct nesting.
// Pops the stack before evaluating so any children() calls *inside* a child
// node see the grandparent module's children (correct OpenSCAD semantics).
//
// child(i) is the deprecated form for a single child. Without an index, or with
// one that isn't a number, it's the first.
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalChildren(const ModuleCallNode& call, const glm::mat4& xform,
                                      const ColorAttr& color, bool& instantiated) {
    const bool isChild = call.name == "child";
    if (isChild)
        m_interp->warn(call.loc, "DEPRECATED: child() will be removed in future releases. Use "
                                 "children() instead.");
    if (m_childrenStack.empty()) {
        instantiated = false; // not inside a module
        return nullptr;
    }

    // Pop current frame so nested children() calls see the parent context
    ChildrenFrame frame = std::move(m_childrenStack.back());
    m_childrenStack.pop_back();
    const auto& activeChildren = frame.children;

    // children(i)'s index expression is written in the *callee* module body,
    // so evaluate it in the callee's (still-active) scope, before switching
    // to the caller's scope for the child AST nodes themselves.
    //
    // The index argument can be a plain number (children(i)), a vector of
    // numbers (children([0,2])), or a range (children([0:2])) — collect
    // whichever form into a flat list of indices to evaluate below.
    //
    // children() and the list forms always make a group, even an empty one;
    // children(i) stands for that one child, so it's only instantiated if
    // that child exists and is instantiated itself.
    std::vector<std::size_t> indices;
    bool singleChild = isChild;
    auto addIndex = [&](double index) {
        if (index > -1.0 && index < static_cast<double>(activeChildren.size())) // not if it's nan
            indices.push_back(static_cast<std::size_t>(std::max(index, 0.0)));
    };
    if (isChild) {
        const Value idxVal =
            call.args.empty() ? Value::undef() : m_interp->evaluate(*call.args[0].value);
        addIndex(idxVal.asNumber());
    } else if (!call.args.empty()) {
        Value idxVal = m_interp->evaluate(*call.args[0].value);
        singleChild = !idxVal.isVector() && !idxVal.isRange();
        if (idxVal.isNumber()) {
            addIndex(idxVal.asNumber());
        } else if (idxVal.isVector()) {
            for (const auto& e : idxVal.asVec())
                if (e.isNumber())
                    addIndex(e.asNumber());
        } else if (idxVal.isRange()) {
            for (const auto& v : m_interp->expandRange(idxVal.asRange(), call.loc, "for children"))
                addIndex(v.asNumber());
        }
    }

    // The children were written at the call site, so they're evaluated in the
    // scope there. $-variables are dynamically scoped though, so those the
    // module has set since it was called stay in effect, and win over the
    // ones assigned in the child block. Except for $children, which is the
    // caller's: the children aren't part of the module's body.
    const auto setByModule = m_interp->specialsSince(frame.mark);
    const auto scope = m_interp->reenterScope(frame.scope);
    for (const auto& [name, value] : frame.specials) {
        const bool overridden = std::any_of(setByModule.begin(), setByModule.end(),
                                            [&, &n = name](const auto& s) { return s.first == n; });
        if (!overridden)
            m_interp->setVar(name, value);
    }
    for (const auto& [name, callersValue] : setByModule)
        if (name == "$children")
            m_interp->setVar(name, callersValue);

    std::vector<CsgNodePtr> all;

    if (call.args.empty() && !isChild) {
        // children() — evaluate all children
        for (const AstNode* child : activeChildren) {
            if (auto c = evalNode(*child, xform, color))
                all.push_back(std::move(c));
        }
    } else {
        // children(i) / children([...]) / children([a:b]) — evaluate each
        // requested index. Those out of range have been left out above, rather
        // than aborting the whole call.
        if (singleChild)
            instantiated = false;
        for (const std::size_t idx : indices) {
            const AstNode& child = *activeChildren[idx];
            if (auto c = evalNode(child, xform, color, singleChild ? &instantiated : nullptr))
                all.push_back(std::move(c));
        }
    }

    // Restore the frame
    m_childrenStack.push_back(std::move(frame));

    if (all.empty())
        return nullptr;
    if (all.size() == 1)
        return std::move(all[0]);

    CsgBoolean u;
    u.op = CsgBoolean::Op::Union;
    u.color = color;
    u.children = std::move(all);
    return makeBoolean(std::move(u));
}

// ---------------------------------------------------------------------------
// Extrusion — build a CsgExtrusion from an ExtrusionNode
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalExtrusion(const ExtrusionNode& e, const glm::mat4& xform,
                                       const ColorAttr& color) {
    CsgExtrusion ext;
    ext.kind = (e.kind == ExtrusionNode::Kind::Linear) ? CsgExtrusion::Kind::Linear
                                                       : CsgExtrusion::Kind::Rotate;
    ext.transform = xform;
    ext.color = color;

    const Specials specials = evalSpecials(e.params);
    storeResolution(ext.params, specials);

    const bool isLinear = ext.kind == CsgExtrusion::Kind::Linear;
    const std::string call = isLinear ? "linear_extrude()" : "rotate_extrude()";

    std::unordered_map<std::string, Value> args;
    for (const auto& [name, exprPtr] : e.params)
        if (!isSpecial(name))
            args[name] = m_interp->evaluate(*exprPtr); // also unused ones, for their echo()

    // The old form without children: linear_extrude(file = "a.dxf"). The file and the
    // others can also be given without names, in this order.
    if (const Value first = args["_pos0"];
        first.isString() && isOutlineFile(util::utf8ToPath(first.asString()))) {
        std::vector<const char*> names{"file", "layer", "origin", "scale"};
        if (isLinear)
            names = {"file", "layer", "height", "origin", "scale", "center", "twist", "slices"};
        // Nobody means the layer by linear_extrude("a.dxf", 5).
        if (isLinear && args["_pos1"].isNumber())
            names.erase(names.begin() + 1);
        for (std::size_t i = 0; i < names.size(); ++i)
            if (const auto value = args.extract("_pos" + std::to_string(i)); !value.empty())
                args.try_emplace(names[i], value.mapped()); // a name counts more
    }
    std::string file;
    if (const Value& v = args["file"]; v.isString())
        file = v.asString();
    else if (!v.isUndef())
        warnUnusable(e.loc, call + ": file must be a string, not " + describeUnusable(v) +
                                "; ignoring it");
    OutlineArgs outlineArgs;

    // Treats "scale" and "center" specially
    for (const auto& [name, v] : args) {
        // There's no top that a rotate_extrude() could scale, so it's the drawing's.
        if (name == "layer" || name == "origin" || (name == "scale" && !isLinear)) {
            if (!file.empty())
                outlineArgs.set(name, v, *this, e.loc, call);
            continue;
        }
        if (name == "scale") {
            // One number, or exactly 2. OpenSCAD ignores e.g. a list of 3, rather
            // than taking the first two (docs/roadmap.md v3.9). A non-finite scale
            // would give Manifold corrupt geometry (issue #105).
            if (isUsable(v)) {
                ext.params["scale_x"] = v.asNumber();
                ext.params["scale_y"] = v.asNumber();
            } else if (v.isVector() && v.asVec().size() == 2 && isUsable(v.asVec()[0]) &&
                       isUsable(v.asVec()[1])) {
                ext.params["scale_x"] = v.asVec()[0].asNumber();
                ext.params["scale_y"] = v.asVec()[1].asNumber();
            } else if (!v.isUndef()) {
                warnUnusable(e.loc, call + ": scale must be a number or a list of 2 numbers; "
                                           "ignoring it");
            }
        } else if (name == "center") {
            ext.params["center"] = v.isTrue() ? 1.0 : 0.0;
        } else if (isLinear ? name == "height" || name == "h" || name == "_pos0" ||
                                  name == "twist" || name == "slices"
                            : name == "angle") {
            // undef and unusable values are left out, so that MeshEvaluator uses
            // the default
            const std::string what = call + ": " + (name == "_pos0" ? "height" : name);
            if (const auto number = numberArg(v, e.loc, what))
                ext.params[name] = *number;
        }
    }

    if (isLinear)
        for (const char* name : {"height", "h", "_pos0"}) // the first one given counts
            if (const auto it = ext.params.find(name); it != ext.params.end()) {
                if (it->second < 0.0)
                    m_interp->warn(e.loc, "linear_extrude(): a negative height gives no geometry");
                break;
            }

    // Evaluate 2-D children in local space (identity xform)
    // The outer xform is stored in ext.transform and applied to the final solid.
    const glm::mat4 identity{1.0f};
    if (!file.empty()) {
        if (!e.children.empty())
            m_interp->warn(e.loc, call + ": the children are ignored because of the file");
        const auto path = resolveFile(file, e.loc, call);
        if (path && !isOutlineFile(*path))
            reportEvalError(e.loc, call + ": file must be a .dxf or .svg file");
        else if (path)
            if (auto outlines = importOutlines(*path, std::move(outlineArgs), ext.params, e.loc,
                                               call, identity, color))
                ext.children.push_back(std::move(outlines));
        return makeExtrusion(std::move(ext));
    }
    const auto scope = m_interp->enterScope();
    enterBlock(e.children, specials);
    for (const auto& child : e.children) {
        if (auto c = evalNode(*child, identity, color))
            ext.children.push_back(std::move(c));
    }

    return makeExtrusion(std::move(ext));
}

// ---------------------------------------------------------------------------
// offset() — resolve r/delta/chamfer/$fn to doubles; children are evaluated
// in local space (like extrusion/hull/minkowski) since offsetting isn't
// equivariant under arbitrary per-child transforms.
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalOffset(const OffsetNode& o, const glm::mat4& xform,
                                    const ColorAttr& color) {
    CsgOffset off;
    off.transform = xform;
    off.color = color;

    const Specials specials = evalSpecials(o.params);
    storeResolution(off.params, specials);

    for (const auto& [name, exprPtr] : o.params) {
        if (isSpecial(name))
            continue;
        if (name == "chamfer") {
            off.params["chamfer"] = m_interp->evaluate(*exprPtr).isTrue() ? 1.0 : 0.0;
        } else if (const auto number =
                       numberArg(m_interp->evaluate(*exprPtr), o.loc, "offset(): " + name)) {
            off.params[name] = *number;
        }
    }
    if (!off.params.count("r") && !off.params.count("delta"))
        off.params["r"] = 1.0;

    const glm::mat4 identity{1.0f};
    const auto scope = m_interp->enterScope();
    enterBlock(o.children, specials);
    for (const auto& child : o.children) {
        if (auto c = evalNode(*child, identity, color))
            off.children.push_back(std::move(c));
    }

    return makeOffset(std::move(off));
}

// ---------------------------------------------------------------------------
// projection() — resolve "cut" to a bool; children are 3-D geometry
// evaluated in local space (their own translate/rotate/scale still apply,
// but not whatever's wrapping the projection() call itself — that outer
// transform is stored on the node and applied to the 2-D result instead,
// same treatment as offset()/extrusion).
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalProjection(const ProjectionNode& p, const glm::mat4& xform,
                                        const ColorAttr& color) {
    CsgProjection proj;
    proj.transform = xform;
    proj.color = color;

    if (auto it = p.params.find("cut"); it != p.params.end())
        proj.cut = m_interp->evaluate(*it->second).isTrue();

    const glm::mat4 identity{1.0f};
    const auto scope = m_interp->enterScope();
    enterBlock(p.children, evalSpecials(p.params));
    for (const auto& child : p.children) {
        if (auto c = evalNode(*child, identity, color))
            proj.children.push_back(std::move(c));
    }

    return makeProjection(std::move(proj));
}

// ---------------------------------------------------------------------------
// Shared helpers for the file-loading builtins (import()/surface()). File IO
// happens eagerly in evalImport()/evalSurface() below (not deferred to
// PrimitiveGen) specifically so a missing file or unreadable/malformed data
// can surface as a Diagnostic instead of silently producing empty geometry;
// see CsgLeaf::meshPositions in CsgNode.h.
// ---------------------------------------------------------------------------
void CsgEvaluator::reportEvalError(const lang::SourceLoc& loc, std::string msg) {
    // If evaluating an argument aborted (`text(assert(false) "x")`), report
    // that instead of a misleading complaint about the resulting undef.
    checkEvalAbort();
    if (m_scene && !m_aborted) {
        lang::Diagnostic d;
        d.level = lang::DiagLevel::Error;
        d.loc = loc;
        d.filePath = resolveFilePath(loc.fileId);
        d.message = std::move(msg);
        m_scene->evalDiags.push_back(std::move(d));
    }
}

std::string CsgEvaluator::resolveFilePath(uint32_t fileId) const {
    if (fileTable && fileId < fileTable->size())
        return (*fileTable)[fileId];
    return {};
}

// Shared by import()/surface(): resolves the file-path argument (first
// positional argument wins if given at all, regardless of where among
// call.args it appears; file=/filename= is only a fallback for when no
// positional argument was given — a deliberate, order-independent
// precedence, since "whichever of a positional/named pair happens to come
// first in the source" would silently pick a different file depending on
// argument order alone), evaluates it, checks it's a string, and resolves
// it (if relative) against the directory of the file containing the call,
// falling back to baseDir. Reports a Diagnostic and returns std::nullopt on
// any failure.
std::optional<std::filesystem::path>
CsgEvaluator::resolveFilePathArg(const ModuleCallNode& call, std::string_view builtinName) {
    const lang::ExprNode* positional = nullptr;
    const lang::ExprNode* named = nullptr;
    for (const auto& arg : call.args) {
        if (arg.name.empty()) {
            if (!positional)
                positional = arg.value.get();
        } else if (arg.name == "file" || arg.name == "filename")
            named = arg.value.get();
    }
    const lang::ExprNode* pathNode = positional ? positional : named;
    if (!pathNode) {
        reportEvalError(call.loc, std::string(builtinName) + "() requires a file path");
        return std::nullopt;
    }

    Value pathVal = m_interp->evaluate(*pathNode);
    if (!pathVal.isString()) {
        reportEvalError(call.loc, std::string(builtinName) + "(): file path must be a string");
        return std::nullopt;
    }
    return resolveFile(pathVal.asString(), call.loc, std::string(builtinName) + "()");
}

std::optional<std::filesystem::path>
CsgEvaluator::resolveFile(const std::string& file, const SourceLoc& loc, const std::string& call) {
    // In a file that is reached through include/use, the path is relative to that file, as
    // in OpenSCAD.
    const std::filesystem::path path = lang::resolveCallPath(file, loc, fileTable, baseDir);
    if (m_scene)
        m_scene->files.insert(path);
    // Some streams throw when a folder is read, others just seem to be empty.
    if (std::error_code ec; std::filesystem::is_directory(path, ec)) {
        reportEvalError(loc, call + ": this is a folder, not a file: " + util::pathToUtf8(path));
        return std::nullopt;
    }
    return path;
}

bool CsgEvaluator::OutlineArgs::set(const std::string& name, const Value& v,
                                    const CsgEvaluator& evaluator, const SourceLoc& loc,
                                    const std::string& call) {
    if (name == "layer") {
        if (v.isString())
            dxf.layer = v.asString();
        else if (!v.isUndef())
            evaluator.warnUnusable(loc, call + ": layer must be a string, not " +
                                            describeUnusable(v) + "; ignoring it");
    } else if (name == "origin") {
        if (v.isVector() && v.asVec().size() == 2 && isUsable(v.asVec()[0]) &&
            isUsable(v.asVec()[1]))
            dxf.origin = {v.asVec()[0].asNumber(), v.asVec()[1].asNumber()};
        else if (!v.isUndef())
            evaluator.warnUnusable(loc, call + ": origin must be a list of 2 numbers; "
                                               "ignoring it");
    } else if (name == "scale") {
        if (isUsable(v) && v.asNumber() != 0.0)
            dxf.scale = v.asNumber();
        else if (!v.isUndef())
            evaluator.warnUnusable(loc, call + ": scale must be a number other than 0; "
                                               "ignoring it");
    } else {
        return false;
    }
    return true;
}

CsgNodePtr CsgEvaluator::importOutlines(const std::filesystem::path& path, OutlineArgs args,
                                        const std::unordered_map<std::string, double>& resolution,
                                        const SourceLoc& loc, const std::string& call,
                                        const glm::mat4& xform, const ColorAttr& color) {
    args.dxf.resolution = {resolution.at("$fn"), resolution.at("$fa"), resolution.at("$fs")};
    args.svg.resolution = args.dxf.resolution;
    io::RawPolygon2D poly = util::hasSuffixCI(path, ".dxf") ? io::loadDxfPaths(path, args.dxf)
                                                            : io::loadSvgPaths(path, args.svg);
    for (const auto& warning : poly.warnings)
        m_interp->warn(loc, call + ": " + warning);
    if (!poly.error.empty()) {
        reportEvalError(loc, call + ": " + poly.error);
        return nullptr;
    }

    CsgLeaf leaf;
    leaf.kind = CsgLeaf::Kind::Polygon2D;
    leaf.transform = xform;
    leaf.color = color;
    leaf.polyPoints = std::move(poly.points);
    leaf.polyPaths = std::move(poly.paths);
    return makeLeaf(std::move(leaf));
}

// import(file) / import(file="...") [, layer=, center=, dpi=] — loads external
// geometry into a Mesh or Polygon2D leaf. Dispatched by filename suffix
// (case-insensitive, via chisel::util::hasSuffixCI — not
// std::filesystem::path::extension(), which treats a file literally named
// e.g. ".stl" as having *no* extension per the standard's "dotfile" rule).
// .stl/.off/.3mf/.amf are 3-D triangle-soup formats -> Mesh; .dxf/.svg are
// 2-D outline formats -> Polygon2D, matching OpenSCAD's own format-determines-dimension
// behavior for import(). `layer=`, `origin=` and `scale=` are for DXF only, and `center=`
// and `dpi=` for SVG; every other format ignores them, matching OpenSCAD 2021.01.
CsgNodePtr CsgEvaluator::evalImport(const ModuleCallNode& call, const glm::mat4& xform,
                                    const ColorAttr& color) {
    auto filePath = resolveFilePathArg(call, "import");
    if (!filePath)
        return nullptr;

    if (isOutlineFile(*filePath)) {
        OutlineArgs args;
        // The order of the arguments without names, of which the first one is the file
        const std::vector<std::string> names{"file", "layer", "convexity", "origin", "scale"};
        std::size_t position = 0;
        for (const auto& arg : call.args) {
            std::string name = arg.name;
            if (name.empty() && position < names.size())
                name = names[position++];
            if (name.empty() || isSpecial(name) || name == "file" || name == "filename")
                continue;
            const Value v = m_interp->evaluate(*arg.value);
            if (args.set(name, v, *this, call.loc, "import()"))
                continue;
            if (name == "center") {
                args.svg.center = v.isTrue();
            } else if (name == "dpi") {
                const double dpi = numberArg(v, call.loc, "import(): dpi").value_or(args.svg.dpi);
                if (std::isfinite(dpi) && dpi >= 0.001)
                    args.svg.dpi = dpi;
                else
                    m_interp->warn(call.loc, "import(): dpi must be positive; using 72");
            }
        }
        std::unordered_map<std::string, double> resolution;
        storeResolution(resolution, evalSpecials(call.args));
        return importOutlines(*filePath, std::move(args), resolution, call.loc, "import()", xform,
                              color);
    }

    std::vector<glm::vec3> positions;
    std::vector<uint32_t> indices;

    if (chisel::util::hasSuffixCI(*filePath, ".stl")) {
        chisel::io::RawStlMesh mesh = chisel::io::loadStlRaw(*filePath);
        if (!mesh.error.empty()) {
            reportEvalError(call.loc, "import(): " + mesh.error);
            return nullptr;
        }
        positions = std::move(mesh.positions);
        indices = std::move(mesh.indices);
    } else if (chisel::util::hasSuffixCI(*filePath, ".off")) {
        chisel::io::RawOffMesh mesh = chisel::io::loadOffMesh(*filePath);
        if (!mesh.error.empty()) {
            reportEvalError(call.loc, "import(): " + mesh.error);
            return nullptr;
        }
        positions = std::move(mesh.positions);
        indices = std::move(mesh.indices);
    } else if (chisel::util::hasSuffixCI(*filePath, ".3mf")) {
        chisel::io::RawThreeMfMesh mesh = chisel::io::loadThreeMfMesh(*filePath);
        if (!mesh.error.empty()) {
            reportEvalError(call.loc, "import(): " + mesh.error);
            return nullptr;
        }
        positions = std::move(mesh.positions);
        indices = std::move(mesh.indices);
    } else if (chisel::util::hasSuffixCI(*filePath, ".amf")) {
        chisel::io::RawAmfMesh mesh = chisel::io::loadAmfMesh(*filePath);
        if (!mesh.error.empty()) {
            reportEvalError(call.loc, "import(): " + mesh.error);
            return nullptr;
        }
        positions = std::move(mesh.positions);
        indices = std::move(mesh.indices);
    } else {
        reportEvalError(
            call.loc, "import(): unsupported file format '" +
                          util::pathToUtf8(filePath->extension()) +
                          "'; only .stl, .off, .3mf, .amf, .dxf, and .svg are currently supported");
        return nullptr;
    }

    chisel::util::orientOutwards(positions, indices);

    CsgLeaf leaf;
    leaf.kind = CsgLeaf::Kind::Mesh;
    leaf.transform = xform;
    leaf.color = color;
    leaf.meshPositions = std::move(positions);
    leaf.meshIndices = std::move(indices);
    return makeLeaf(std::move(leaf));
}

// ---------------------------------------------------------------------------
// surface(file [, center=false] [, invert=false] [, convexity=]) — loads a
// text heightmap (.dat) into a Mesh leaf, exactly like import(); the actual
// grid parsing and solid triangulation lives in SurfaceLoader.h so this stays
// a thin orchestration layer (argument resolution + diagnostics), matching
// evalImport() above. `convexity` is a preview-only hint (like render()'s),
// parsed for compatibility and discarded.
//
// Unlike a user-defined module's arguments, center/invert are only matched
// by name here (not positionally) — real-world surface() calls essentially
// always name them, and adding full positional-parameter-list binding for
// one builtin isn't worth the complexity.
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalSurface(const ModuleCallNode& call, const glm::mat4& xform,
                                     const ColorAttr& color) {
    auto filePath = resolveFilePathArg(call, "surface");
    if (!filePath)
        return nullptr;

    bool center = false;
    bool invert = false;
    for (const auto& arg : call.args) {
        if (arg.name == "center")
            center = m_interp->evaluate(*arg.value).isTrue();
        else if (arg.name == "invert")
            invert = m_interp->evaluate(*arg.value).isTrue();
        // "file"/"filename" already consumed by resolveFilePathArg() above;
        // "convexity" and any other named arg: ignored.
    }

    chisel::io::RawSurfaceMesh mesh = chisel::io::loadSurfaceMesh(*filePath, center, invert);
    if (!mesh.error.empty()) {
        reportEvalError(call.loc, "surface(): " + mesh.error);
        return nullptr;
    }

    CsgLeaf leaf;
    leaf.kind = CsgLeaf::Kind::Mesh;
    leaf.transform = xform;
    leaf.color = color;
    leaf.meshPositions = std::move(mesh.positions);
    leaf.meshIndices = std::move(mesh.indices);
    return makeLeaf(std::move(leaf));
}

// `font` is the path of a font file, or a name for FontLibrary to look up. A name
// that isn't found gives the bundled font, as OpenSCAD substitutes some other one.
// A relative path is resolved like import()'s (see resolveFilePathArg()).
std::filesystem::path CsgEvaluator::findFont(const ModuleCallNode& call, const std::string& font) {
    if (font.empty())
        return defaultFontPath();

    const std::filesystem::path path = lang::resolveCallPath(font, call.loc, fileTable, baseDir);
    if (chisel::util::isFontFile(path))
        return path;

    // After the used fonts, so that one of those wins if it has the same name.
    if (!std::exchange(m_addedDefaultFont, true))
        m_fonts.add(defaultFontPath());

    const auto match = m_fonts.find(font);
    if (!match.missingStyle.empty())
        m_interp->warn(call.loc, "text(): font \"" + font + "\" has no style \"" +
                                     match.missingStyle + "\"; using its regular one");
    if (!match.path.empty())
        return match.path;

    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec))
        return path;
    m_interp->warn(call.loc, "text(): font \"" + font +
                                 "\" not found; using the default font. Add use <file.ttf> to "
                                 "select a font by its name");
    return defaultFontPath();
}

// ---------------------------------------------------------------------------
// text(t [, size=10] [, font=] [, halign="left"] [, valign="baseline"]
//      [, spacing=1] [, $fn=]) — builds a Polygon2D leaf from shaped glyph
//      outlines, exactly like polygon(): one path per glyph contour, filled by
//      the nonzero rule (CsgLeaf::nonZeroFill), which makes the counter of
//      an "O" a hole but not where two contours overlap. Font parsing
//      happens eagerly here (not deferred to PrimitiveGen), same rationale
//      as import()/surface() — see the comment above reportEvalError().
//
// `t` is matched positionally or via `text=` (that's OpenSCAD's actual
// keyword name for this parameter, unlike file/filename for import()/
// surface()). `font` defaults to the bundled Roboto (defaultFontPath())
// when omitted/empty; otherwise see findFont(). `direction`/
// `language`/`script` are accepted and discarded, like surface()'s
// `convexity` — see TextLoader.h for the full scope writeup (no ligatures/
// bidi/complex-script shaping in this first cut).
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalText(const ModuleCallNode& call, const glm::mat4& xform,
                                  const ColorAttr& color) {
    const lang::ExprNode* positional = nullptr;
    const lang::ExprNode* named = nullptr;
    for (const auto& arg : call.args) {
        if (arg.name.empty()) {
            if (!positional)
                positional = arg.value.get();
        } else if (arg.name == "text")
            named = arg.value.get();
    }
    const lang::ExprNode* textNode = positional ? positional : named;
    if (!textNode) {
        reportEvalError(call.loc, "text() requires a string");
        return nullptr;
    }

    Value textVal = m_interp->evaluate(*textNode);
    if (!textVal.isString()) {
        reportEvalError(call.loc, "text(): argument must be a string");
        return nullptr;
    }

    double size = 10.0, spacing = 1.0;
    std::unordered_map<std::string, double> resolution;
    storeResolution(resolution, evalSpecials(call.args));
    std::string font, halign = "left", valign = "baseline";
    for (const auto& arg : call.args) {
        if (arg.name == "size")
            size =
                numberArg(m_interp->evaluate(*arg.value), call.loc, "text(): size").value_or(size);
        else if (arg.name == "spacing")
            spacing = numberArg(m_interp->evaluate(*arg.value), call.loc, "text(): spacing")
                          .value_or(spacing);
        else if (arg.name == "font") {
            Value v = m_interp->evaluate(*arg.value);
            if (v.isString())
                font = v.asString();
        } else if (arg.name == "halign") {
            Value v = m_interp->evaluate(*arg.value);
            if (v.isString())
                halign = v.asString();
        } else if (arg.name == "valign") {
            Value v = m_interp->evaluate(*arg.value);
            if (v.isString())
                valign = v.asString();
        }
        // "text"/positional already consumed above; "direction"/"language"/
        // "script": accepted, discarded (see class comment above).
    }

    const std::filesystem::path fontPath = findFont(call, font);
    if (m_scene)
        m_scene->files.insert(fontPath);

    // OpenSCAD's rule: a glyph's curves are short, so each gets a fraction of
    // the segments of a full circle whose radius is `size`.
    const int circle =
        resolveSegments(size, resolution["$fn"], resolution["$fa"], resolution["$fs"]);
    const int segmentsPerCurve = std::max(circle / 8 + 1, 2);

    chisel::io::RawTextOutline outline = chisel::io::loadTextOutline(
        fontPath, textVal.asString(), size, halign, valign, spacing, segmentsPerCurve);
    if (!outline.error.empty()) {
        reportEvalError(call.loc, "text(): " + outline.error);
        return nullptr;
    }
    if (outline.points.empty())
        return nullptr; // e.g. text("") — no geometry, not an error

    CsgLeaf leaf;
    leaf.kind = CsgLeaf::Kind::Polygon2D;
    leaf.transform = xform;
    leaf.color = color;
    leaf.polyPoints = std::move(outline.points);
    leaf.polyPaths = std::move(outline.paths);
    leaf.nonZeroFill = true;
    return makeLeaf(std::move(leaf));
}

// ---------------------------------------------------------------------------
// polyhedron(points=[[x,y,z],...], faces=[[i,j,k,...],...]) — builds a Mesh-
// shaped leaf directly from caller-supplied vertices/faces, triangulating
// each (possibly concave) face; PrimitiveGen's existing
// Mesh/Polyhedron case (index-bounds checking + MeshGL::Merge() weld, see
// PrimitiveGen.cpp) handles the rest unchanged, same as import()/surface().
// `triangles=` is accepted as an alias for `faces=` (OpenSCAD's older name
// for the same argument). `convexity=` is accepted and discarded, like
// surface()'s.
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalPolyhedron(const ModuleCallNode& call, const glm::mat4& xform,
                                        const ColorAttr& color) {
    const lang::ExprNode* pointsExpr = nullptr;
    const lang::ExprNode* facesExpr = nullptr;
    for (const auto& arg : call.args) {
        if (arg.name == "points")
            pointsExpr = arg.value.get();
        else if (arg.name == "faces" || arg.name == "triangles")
            facesExpr = arg.value.get();
        else if (arg.name.empty()) {
            if (!pointsExpr)
                pointsExpr = arg.value.get();
            else if (!facesExpr)
                facesExpr = arg.value.get();
        }
    }
    if (!pointsExpr || !facesExpr) {
        reportEvalError(call.loc, "polyhedron() requires points= and faces=");
        return nullptr;
    }

    Value pointsVal = m_interp->evaluate(*pointsExpr);
    if (!pointsVal.isVector()) {
        reportEvalError(call.loc, "polyhedron(): points must be a vector of [x,y,z] points");
        return nullptr;
    }
    std::vector<glm::vec3> positions;
    positions.reserve(pointsVal.asVec().size());
    for (const auto& pt : pointsVal.asVec()) {
        if (!pt.isVector() || pt.asVec().size() < 3) {
            reportEvalError(call.loc, "polyhedron(): each point must be an [x,y,z] vector");
            return nullptr;
        }
        const auto& v = pt.asVec();
        for (std::size_t i = 0; i < 3; ++i)
            if (!isUsable(v[i])) {
                reportEvalError(call.loc,
                                "polyhedron(): the coordinates of a point must be numbers, not " +
                                    describeUnusable(v[i]));
                return nullptr;
            }
        positions.push_back({static_cast<float>(v[0].asNumber()),
                             static_cast<float>(v[1].asNumber()),
                             static_cast<float>(v[2].asNumber())});
    }

    Value facesVal = m_interp->evaluate(*facesExpr);
    if (!facesVal.isVector()) {
        reportEvalError(call.loc, "polyhedron(): faces must be a vector of index lists");
        return nullptr;
    }

    const std::size_t numPoints = positions.size();
    std::vector<uint32_t> indices;
    for (const auto& face : facesVal.asVec()) {
        if (!face.isVector() || face.asVec().size() < 3) {
            reportEvalError(call.loc, "polyhedron(): each face must list at least 3 point indices");
            return nullptr;
        }
        const auto& fv = face.asVec();
        const std::size_t firstIndex = indices.size();
        std::vector<uint32_t> faceIdx;
        faceIdx.reserve(fv.size());
        for (const auto& idxVal : fv) {
            if (!idxVal.isNumber()) {
                reportEvalError(call.loc, "polyhedron(): face indices must be numbers");
                return nullptr;
            }
            const auto i = util::saturate<long long>(idxVal.asNumber());
            if (std::isnan(idxVal.asNumber()) || i < 0 ||
                static_cast<std::size_t>(i) >= numPoints) {
                reportEvalError(call.loc,
                                "polyhedron(): face references an out-of-range point index");
                return nullptr;
            }
            faceIdx.push_back(static_cast<uint32_t>(i));
        }
        chisel::util::triangulateFace(positions, faceIdx, indices);
        // OpenSCAD's documented polyhedron() convention lists each face's
        // vertices clockwise as seen from outside the solid; Manifold (like
        // most engines) expects counter-clockwise from outside, so the last
        // two indices of each triangle are swapped — without this, every
        // polyhedron() came out with inverted normals and exactly negated
        // volume (confirmed via corpus comparison against real OpenSCAD's STL
        // export: see docs/roadmap.md v3.9).
        for (std::size_t i = firstIndex; i + 2 < indices.size(); i += 3)
            std::swap(indices[i + 1], indices[i + 2]);
    }
    if (chisel::util::orientOutwards(positions, indices))
        m_interp->warn(call.loc, "polyhedron(): all faces are the wrong way round; their points "
                                 "must be listed clockwise, seen from outside");

    CsgLeaf leaf;
    leaf.kind = CsgLeaf::Kind::Polyhedron;
    leaf.transform = xform;
    leaf.color = color;
    leaf.meshPositions = std::move(positions);
    leaf.meshIndices = std::move(indices);
    return makeLeaf(std::move(leaf));
}

// ---------------------------------------------------------------------------
// resize(newsize=[x,y,z] [, auto=false|[bx,by,bz]]) { children } — unlike
// scale() (a pure AST-time matrix fold), resize's scale factor depends on
// the tessellated bounding box of its children, which only exists once
// MeshEvaluator has an actual Manifold to measure — so this only resolves
// newsize/auto here and defers the bbox-driven scale computation to
// MeshEvaluator::evalResize(). Children are evaluated in local space and the
// outer transform stored separately, same treatment as offset()/
// projection()/hull()/minkowski().
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalResize(const ModuleCallNode& call, const glm::mat4& xform,
                                    const ColorAttr& color) {
    CsgResize r;
    r.transform = xform;
    r.color = color;

    const lang::ExprNode* newsizeExpr = nullptr;
    const lang::ExprNode* autoExpr = nullptr;
    for (const auto& arg : call.args) {
        if (arg.name == "newsize")
            newsizeExpr = arg.value.get();
        else if (arg.name == "auto")
            autoExpr = arg.value.get();
        else if (arg.name.empty()) {
            if (!newsizeExpr)
                newsizeExpr = arg.value.get();
            else if (!autoExpr)
                autoExpr = arg.value.get();
        }
    }

    if (newsizeExpr) {
        if (const auto size =
                vectorArg(m_interp->evaluate(*newsizeExpr), call.loc, "resize(): newsize", 0.0)) {
            r.newX = (*size)[0];
            r.newY = (*size)[1];
            r.newZ = (*size)[2];
        }
    }
    if (autoExpr) {
        Value av = m_interp->evaluate(*autoExpr);
        // OpenSCAD takes any truthy value inside the vector form, but only
        // `true` itself as a scalar.
        if (av.isVector()) {
            const auto& v = av.asVec();
            if (v.size() >= 1)
                r.autoX = bool(v[0]);
            if (v.size() >= 2)
                r.autoY = bool(v[1]);
            if (v.size() >= 3)
                r.autoZ = bool(v[2]);
        } else {
            r.autoX = r.autoY = r.autoZ = av.isTrue();
        }
    }

    const glm::mat4 identity{1.0f};
    const auto scope = m_interp->enterScope();
    enterBlock(call.children, evalSpecials(call.args));
    for (const auto& child : call.children) {
        if (auto c = evalNode(*child, identity, color))
            r.children.push_back(std::move(c));
    }

    return makeResize(std::move(r));
}

// ---------------------------------------------------------------------------
// let — bind variables in scope, evaluate children, restore
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalLet(const LetNode& node, const glm::mat4& xform,
                                 const ColorAttr& color) {
    const auto scope = m_interp->enterScope();
    for (const auto& [name, valExpr] : node.bindings)
        m_interp->assignVar(name, *valExpr);
    enterBlock(node.children);

    std::vector<CsgNodePtr> all;
    for (const auto& child : node.children) {
        if (auto c = evalNode(*child, xform, color))
            all.push_back(std::move(c));
    }

    if (all.empty())
        return nullptr;
    if (all.size() == 1)
        return std::move(all[0]);

    CsgBoolean u;
    u.op = CsgBoolean::Op::Union;
    u.color = color;
    u.children = std::move(all);
    return makeBoolean(std::move(u));
}

// ---------------------------------------------------------------------------
// color() — resolves its (optional) color/alpha expressions into a tint
// that overrides the inherited ColorAttr for this subtree only. A nested
// color() further inside always wins over this one for its own children.
// ---------------------------------------------------------------------------
CsgNodePtr CsgEvaluator::evalColor(const ColorNode& node, const glm::mat4& xform,
                                   const ColorAttr& color) {
    ColorAttr cur = color;

    if (node.colorExpr) {
        Value cv = m_interp->evaluate(*node.colorExpr);
        glm::vec4 rgba;
        if (resolveColor(cv, rgba)) {
            cur.has = true;
            cur.value = rgba;
        } else if (!cv.isUndef()) {
            warnUnusable(node.loc,
                         "color(): the color must be a known name, a \"#rrggbb\" string or "
                         "a list of 3 or 4 numbers; ignoring it");
        }
    }
    if (node.alphaExpr) {
        if (const auto alpha =
                numberArg(m_interp->evaluate(*node.alphaExpr), node.loc, "color(): alpha")) {
            cur.has = true;
            cur.value.a = static_cast<float>(*alpha);
        }
    }

    std::vector<CsgNodePtr> children;
    children.reserve(node.children.size());
    const auto scope = m_interp->enterScope();
    enterBlock(node.children, evalSpecials(node.args));
    for (const auto& child : node.children) {
        if (auto c = evalNode(*child, xform, cur))
            children.push_back(std::move(c));
    }

    if (children.empty())
        return nullptr;
    if (children.size() == 1)
        return children[0];

    CsgBoolean u;
    u.op = CsgBoolean::Op::Union;
    u.color = cur;
    u.children = std::move(children);
    return makeBoolean(std::move(u));
}

// ---------------------------------------------------------------------------
// resolveColor — turn a color() argument Value into an RGBA color.
// Accepts [r,g,b] / [r,g,b,a] vectors (components 0..1), "#rrggbb" /
// "#rrggbbaa" hex strings, and a set of common CSS/X11 color names.
// Returns false (leaving `out` untouched) for anything else.
// ---------------------------------------------------------------------------
bool CsgEvaluator::resolveColor(const Value& c, glm::vec4& out) const {
    if (c.isVector()) {
        const auto& v = c.asVec();
        if (v.size() < 3 || !std::all_of(v.begin(), v.begin() + (v.size() > 3 ? 4 : 3),
                                         [](const Value& e) { return isUsable(e); }))
            return false;
        out = glm::vec4(static_cast<float>(v[0].asNumber()), static_cast<float>(v[1].asNumber()),
                        static_cast<float>(v[2].asNumber()),
                        v.size() >= 4 ? static_cast<float>(v[3].asNumber()) : 1.0f);
        return true;
    }
    if (!c.isString())
        return false;
    const std::string& s = c.asString();

    if (!s.empty() && s[0] == '#') {
        auto hexDigit = [](char ch) -> int {
            if (ch >= '0' && ch <= '9')
                return ch - '0';
            if (ch >= 'a' && ch <= 'f')
                return ch - 'a' + 10;
            if (ch >= 'A' && ch <= 'F')
                return ch - 'A' + 10;
            return -1;
        };
        auto byteAt = [&](std::size_t i) -> int {
            int hi = hexDigit(s[i]), lo = hexDigit(s[i + 1]);
            return (hi < 0 || lo < 0) ? -1 : (hi << 4) | lo;
        };
        if (s.size() != 7 && s.size() != 9)
            return false;
        int r = byteAt(1), g = byteAt(3), b = byteAt(5);
        int a = (s.size() == 9) ? byteAt(7) : 255;
        if (r < 0 || g < 0 || b < 0 || a < 0)
            return false;
        out = glm::vec4(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
        return true;
    }

    static const std::unordered_map<std::string, glm::vec3> kNamedColors = {
        {"black", {0.00f, 0.00f, 0.00f}},     {"white", {1.00f, 1.00f, 1.00f}},
        {"red", {1.00f, 0.00f, 0.00f}},       {"lime", {0.00f, 1.00f, 0.00f}},
        {"green", {0.00f, 0.50f, 0.00f}},     {"blue", {0.00f, 0.00f, 1.00f}},
        {"yellow", {1.00f, 1.00f, 0.00f}},    {"cyan", {0.00f, 1.00f, 1.00f}},
        {"magenta", {1.00f, 0.00f, 1.00f}},   {"orange", {1.00f, 0.65f, 0.00f}},
        {"purple", {0.50f, 0.00f, 0.50f}},    {"pink", {1.00f, 0.75f, 0.80f}},
        {"gray", {0.50f, 0.50f, 0.50f}},      {"grey", {0.50f, 0.50f, 0.50f}},
        {"silver", {0.75f, 0.75f, 0.75f}},    {"gold", {1.00f, 0.84f, 0.00f}},
        {"brown", {0.65f, 0.16f, 0.16f}},     {"navy", {0.00f, 0.00f, 0.50f}},
        {"teal", {0.00f, 0.50f, 0.50f}},      {"maroon", {0.50f, 0.00f, 0.00f}},
        {"olive", {0.50f, 0.50f, 0.00f}},     {"indigo", {0.29f, 0.00f, 0.51f}},
        {"violet", {0.93f, 0.51f, 0.93f}},    {"coral", {1.00f, 0.50f, 0.31f}},
        {"salmon", {0.98f, 0.50f, 0.45f}},    {"khaki", {0.94f, 0.90f, 0.55f}},
        {"plum", {0.87f, 0.63f, 0.87f}},      {"orchid", {0.85f, 0.44f, 0.84f}},
        {"turquoise", {0.25f, 0.88f, 0.82f}}, {"tan", {0.82f, 0.71f, 0.55f}},
        {"beige", {0.96f, 0.96f, 0.86f}},     {"ivory", {1.00f, 1.00f, 0.94f}},
        {"crimson", {0.86f, 0.08f, 0.24f}},   {"chocolate", {0.82f, 0.41f, 0.12f}},
        {"lavender", {0.90f, 0.90f, 0.98f}},  {"skyblue", {0.53f, 0.81f, 0.92f}},
        {"lightblue", {0.68f, 0.85f, 0.90f}}, {"darkgray", {0.66f, 0.66f, 0.66f}},
        {"darkgrey", {0.66f, 0.66f, 0.66f}},  {"lightgray", {0.83f, 0.83f, 0.83f}},
        {"lightgrey", {0.83f, 0.83f, 0.83f}},
    };

    std::string lower;
    lower.reserve(s.size());
    for (char ch : s)
        lower += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

    auto it = kNamedColors.find(lower);
    if (it == kNamedColors.end())
        return false;
    out = glm::vec4(it->second, 1.0f);
    return true;
}

} // namespace chisel::csg
