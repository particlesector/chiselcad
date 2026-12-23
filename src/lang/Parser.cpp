#include "Parser.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <iterator>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace chisel::lang {

// Builtin module/function names (primitives, booleans, transforms, extrusion
// ops, ...) are NOT reserved lexer keywords — the Lexer always emits Ident
// for them, so a script is free to use `cube`, `scale`, etc. as an ordinary
// variable/parameter name, matching real OpenSCAD (where variables/functions
// and modules live in separate namespaces). This table is how the Parser
// still recognises `cube(...)`, `translate(...) { ... }`, etc. by name at
// statement-start position: the TokenKind values below are reused purely as
// an internal "which builtin is this" tag passed to the existing
// parsePrimitive/parseBoolean/parseTransform/parseExtrusion helpers — they
// are never produced by the Lexer itself anymore.
static const std::unordered_map<std::string_view, TokenKind> kBuiltinNodeNames = {
    {"cube", TokenKind::Cube},
    {"sphere", TokenKind::Sphere},
    {"cylinder", TokenKind::Cylinder},
    {"union", TokenKind::Union},
    {"difference", TokenKind::Difference},
    {"intersection", TokenKind::Intersection},
    {"hull", TokenKind::Hull},
    {"minkowski", TokenKind::Minkowski},
    {"translate", TokenKind::Translate},
    {"rotate", TokenKind::Rotate},
    {"scale", TokenKind::Scale},
    {"mirror", TokenKind::Mirror},
    {"multmatrix", TokenKind::Multmatrix},
    {"render", TokenKind::Render},
    {"color", TokenKind::Color},
    {"square", TokenKind::Square},
    {"circle", TokenKind::Circle},
    {"polygon", TokenKind::Polygon},
    {"linear_extrude", TokenKind::LinearExtrude},
    {"rotate_extrude", TokenKind::RotateExtrude},
    {"offset", TokenKind::Offset},
    {"projection", TokenKind::Projection},
    {"intersection_for", TokenKind::IntersectionFor},
    {"assign", TokenKind::Assign},
};

// A token can be used as a named-parameter name (e.g. `scale=`) if it's an
// identifier or a keyword scanned as one (both carry non-empty `.text`).
// Number/String literals also carry non-empty `.text` but must NOT be
// accepted as param names — `cube(3=5)` should be a syntax error, not a
// named param called "3".
static bool isParamNameToken(const Token& t) {
    return !t.text.empty() && t.kind != TokenKind::Number && t.kind != TokenKind::String &&
           t.kind != TokenKind::SpecialVar;
}

// A CSG modifier character (# % ! *) — only meaningful at statement-start,
// where Percent/Star/Bang double as this instead of their expression-operator
// meaning. Shared by parseNode() (consumes the run) and parseStatement()'s
// assignment lookahead (needs to see past it without consuming yet).
static bool isModifierToken(TokenKind k) {
    return k == TokenKind::Hash || k == TokenKind::Percent ||
           k == TokenKind::Star || k == TokenKind::Bang;
}

// A comprehension clause among other elements is an `each` of the list that it
// evaluates to.
static VectorElem toVectorElem(ListCompBodyPtr body) {
    if (body->isClause()) {
        const SourceLoc loc = body->loc;
        return {makeExpr(ListCompExpr{std::move(body), loc}), true};
    }
    if (body->kind == ListCompBody::Kind::Each)
        return {std::move(body->body->expr), true};
    return {std::move(body->expr), false};
}

// ---------------------------------------------------------------------------
// Constructor
// ---------------------------------------------------------------------------
Parser::Parser(std::vector<Token> tokens, std::string filePath)
    : m_tokens(std::move(tokens)), m_filePath(std::move(filePath)) {
    if (m_tokens.empty() || m_tokens.back().kind != TokenKind::Eof)
        m_tokens.push_back({TokenKind::Eof, {}, ""});
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
ParseResult Parser::parse() {
    ParseResult result;
    result.globalFs = 2.0;
    result.globalFa = 12.0;

    while (!atEnd()) {
        parseStatement(result);
    }
    return result;
}

bool Parser::hasErrors() const {
    for (const auto& d : m_diags)
        if (d.level == DiagLevel::Error) return true;
    return false;
}

// ---------------------------------------------------------------------------
// Token navigation
// ---------------------------------------------------------------------------
const Token& Parser::peek(int offset) const {
    size_t idx = m_pos + static_cast<size_t>(offset);
    if (idx >= m_tokens.size()) return m_tokens.back();
    return m_tokens[idx];
}

const Token& Parser::advance() {
    if (!atEnd()) ++m_pos;
    return m_tokens[m_pos - 1];
}

bool Parser::match(TokenKind k) {
    if (check(k)) { advance(); return true; }
    return false;
}

const Token& Parser::expect(TokenKind k, const char* msg) {
    if (check(k)) return advance();
    addError(msg, peek().loc);
    return peek();
}

// ---------------------------------------------------------------------------
// Top-level statement dispatch
// ---------------------------------------------------------------------------
void Parser::parseStatement(ParseResult& result) {
    // A bare block: { ... }. It isn't a scope of its own, so its statements
    // are simply file-scope ones.
    if (match(TokenKind::LBrace)) {
        while (!check(TokenKind::RBrace) && !atEnd())
            parseStatement(result);
        expect(TokenKind::RBrace, "expected '}' to close block");
        match(TokenKind::Semicolon);
        return;
    }

    // Special variable assignment: $fn = 48;
    if (check(TokenKind::SpecialVar)) {
        parseSpecialVarAssignment(result);
        return;
    }

    // Module definition: module name(...) { ... }
    if (check(TokenKind::Module)) {
        parseModuleDef(result);
        return;
    }

    // Function definition: function name(params) = expr;
    if (check(TokenKind::Function)) {
        parseFunctionDef(result);
        return;
    }

    // File inclusion: include <path>; / use <path>;
    if (check(TokenKind::Include) || check(TokenKind::Use)) {
        parseInclude(result);
        return;
    }

    // Variable assignment: ident = expr;  (no '(' follows the ident)
    if (check(TokenKind::Ident) && peek(1).kind == TokenKind::Equals) {
        parseAssignment(result);
        return;
    }

    // A leading run of CSG modifier characters (# % ! *) followed by an
    // assignment (`#x = 2;`) isn't valid OpenSCAD — modifiers only apply to
    // module instantiations — but falling through to parseNode() below would
    // still *perform* the assignment, just via result.roots (evaluated
    // in-place during the CSG tree walk) instead of result.assignments
    // (hoisted by Interpreter::loadAssignments() before any geometry runs).
    // That silently breaks "last assignment wins" ordering against a plain
    // top-level assignment of the same variable elsewhere in the file, so
    // detect it here and route it through the normal hoisted path instead,
    // with a diagnostic that the modifier itself has no effect.
    if (isModifierToken(peek().kind)) {
        size_t look = 0;
        while (isModifierToken(peek(static_cast<int>(look)).kind)) ++look;
        if (peek(static_cast<int>(look)).kind == TokenKind::Ident &&
            peek(static_cast<int>(look) + 1).kind == TokenKind::Equals) {
            SourceLoc modLoc = peek().loc;
            for (size_t i = 0; i < look; ++i) advance();
            addError("CSG modifier characters ('#', '%', '!', '*') cannot prefix a variable assignment", modLoc);
            parseAssignment(result);
            return;
        }
    }

    // Geometry node
    auto node = parseNode();
    if (node) {
        result.roots.push_back(std::move(node));
    } else if (!atEnd()) {
        addError("unexpected token '" + peek().text + "' at statement position", peek().loc);
        advance(); // skip unrecognised token
    }
    match(TokenKind::Semicolon);
}

void Parser::parseSpecialVarAssignment(ParseResult& result) {
    const Token& var = advance(); // $fn / $fs / $fa
    expect(TokenKind::Equals, "expected '=' after special variable");
    auto expr = parseExpr();
    match(TokenKind::Semicolon);

    // A literal also resolves immediately into globalFn/*Set, so
    // SourceLoader's cross-include merge (mergeGlobalQuality) can see it
    // without needing an Interpreter. This is a secondary/legacy view,
    // though: if the same special var is assigned more than once in one
    // file (e.g. `$fn = quality*4; $fn = 8;`), only the *last* literal
    // assignment before this point is reflected here — it is NOT
    // necessarily the last assignment overall (a later non-literal one
    // could follow it, or a non-literal one could precede a later literal).
    // CsgEvaluator ignores this field whenever result.assignments (below)
    // has a value for the same name, since that always reflects the true
    // last-assignment-wins order.
    if (auto* lit = std::get_if<NumberLit>(expr.get())) {
        if      (var.text == "$fn") { result.globalFn = lit->value; result.globalFnSet = true; }
        else if (var.text == "$fs") { result.globalFs = lit->value; result.globalFsSet = true; }
        else if (var.text == "$fa") { result.globalFa = lit->value; result.globalFaSet = true; }
    }

    // Always record the assignment in file order too — exactly like a
    // normal variable — so the Interpreter (which evaluates
    // result.assignments in order during loadAssignments()) gives correct
    // "last assignment wins" semantics when $fn/$fs/$fa is reassigned more
    // than once with a mix of literal and non-literal expressions. Without
    // this, a literal assignment followed by a non-literal one (or vice
    // versa) could have the wrong one win depending on which path
    // CsgEvaluator happened to read from.
    result.assignments.push_back({var.text, std::move(expr), var.loc});
}

void Parser::parseAssignment(ParseResult& result) {
    const Token& name_tok = advance(); // identifier
    advance();                         // consume '='
    auto value = parseExpr();
    match(TokenKind::Semicolon);
    result.assignments.push_back({name_tok.text, std::move(value), name_tok.loc});
}

// ---------------------------------------------------------------------------
// Local variable assignment inside a block: name = expr;
// Reached via parseNode(), so it's usable anywhere a geometry statement is —
// module/for/if/boolean/transform/... bodies — not just at file scope. Like
// the other parseNode() cases, the trailing ';' is left for the caller's
// body-parsing loop to consume (see parseBraceBlock()/parseBody()).
// ---------------------------------------------------------------------------
AstNodePtr Parser::parseAssignNode() {
    const Token& name_tok = advance(); // identifier or $special
    advance();                         // consume '='
    auto value = parseExpr();
    return makeAssign(AssignStmt{name_tok.text, std::move(value), name_tok.loc});
}

// ---------------------------------------------------------------------------
// include <path>; / use <path>; — no file I/O here (Parser is file-agnostic);
// this just records the directive for SourceLoader to resolve recursively.
// ---------------------------------------------------------------------------
void Parser::parseInclude(ParseResult& result) {
    const Token& kw = advance(); // 'include' or 'use'
    IncludeStmt inc;
    inc.kind = (kw.kind == TokenKind::Include) ? IncludeStmt::Kind::Include
                                                : IncludeStmt::Kind::Use;
    inc.loc  = kw.loc;

    if (check(TokenKind::AngledPath)) {
        inc.path = advance().text;
    } else {
        addError("expected '<path>' after 'include'/'use'", peek().loc);
    }
    match(TokenKind::Semicolon); // OpenSCAD doesn't require one; tolerate it if present

    // SourceLoader needs to know where in *this file's own* statement stream
    // the directive sat so it can splice the target's content in at the
    // right position instead of always appending it at the end.
    inc.rootsIndex    = result.roots.size();
    inc.assignIndex   = result.assignments.size();
    inc.moduleIndex   = result.moduleDefs.size();
    inc.functionIndex = result.functionDefs.size();

    result.includes.push_back(std::move(inc));
}

// ---------------------------------------------------------------------------
// Node dispatch
// ---------------------------------------------------------------------------
// A statement may be prefixed by any run of CSG modifier characters
// (# % ! *, in any order/repetition — OpenSCAD allows stacking them, e.g.
// `#!cube();`). None of the four are valid at statement-start any other
// way, so this is unambiguous with their operator meanings inside
// expressions (parseExpr() never calls parseNode()).
AstNodePtr Parser::parseNode() {
    uint8_t mods = ModNone;
    SourceLoc modLoc;
    while (isModifierToken(peek().kind)) {
        if (mods == ModNone) modLoc = peek().loc;
        switch (peek().kind) {
        case TokenKind::Hash:    mods |= ModHighlight;  break;
        case TokenKind::Percent: mods |= ModBackground; break;
        case TokenKind::Star:    mods |= ModDisable;    break;
        case TokenKind::Bang:    mods |= ModRoot;        break;
        default: break; // unreachable — isModifierToken() only allows the four above
        }
        advance();
    }

    AstNodePtr node = parseNodeInner();
    if (node && mods != ModNone) {
        // A block-scoped assignment (`union() { #x = 2; } `) reaches here via
        // the Ident+Equals case in parseNodeInner()'s switch — modifiers on
        // an assignment aren't valid OpenSCAD (they only apply to module
        // instantiations), so diagnose it and leave the assignment itself
        // untouched rather than silently tagging it with a meaningless flag.
        // (A *top-level* modifier-prefixed assignment never reaches this
        // function at all — parseStatement() intercepts it earlier so it
        // stays on the normal hoisted result.assignments path.)
        if (std::holds_alternative<AssignStmt>(*node))
            addError("CSG modifier characters ('#', '%', '!', '*') cannot prefix a variable assignment", modLoc);
        else
            setAstModifiers(*node, mods);
    }
    return node;
}

AstNodePtr Parser::parseNodeInner() {
    TokenKind k = peek().kind;

    switch (k) {
    case TokenKind::If:
        return parseIf();

    case TokenKind::For:
        return parseFor();

    case TokenKind::Let:
        return parseLetNode();

    // A module/function definition nested inside another module's body
    // (e.g. `module test() { module xxx() { ... } xxx(); }`) — see
    // LocalModuleDefStmt/LocalFunctionDefStmt in AST.h. The file-scope form
    // is intercepted earlier by parseStatement(), so reaching here always
    // means a nested definition. In any other block it's a syntax error in
    // OpenSCAD; parse it anyway, so that it's the only error.
    case TokenKind::Module:
    case TokenKind::Function: {
        const bool isModule = k == TokenKind::Module;
        if (!m_inModuleBody)
            addError(std::string(isModule ? "module" : "function") +
                         " definitions are only allowed at file scope or directly in a module's body",
                     peek().loc);
        return isModule ? parseLocalModuleDef() : parseLocalFunctionDef();
    }

    case TokenKind::Ident: {
        // Builtin construct called by name: cube(...), translate(...) {...},
        // etc. These names aren't reserved keywords (see kBuiltinNodeNames
        // above), so a same-named variable is legal elsewhere — but at
        // statement-start position followed by '(', OpenSCAD always resolves
        // the name as the builtin module, never as a variable reference.
        if (peek(1).kind == TokenKind::LParen) {
            auto it = kBuiltinNodeNames.find(peek().text);
            if (it != kBuiltinNodeNames.end()) {
                switch (it->second) {
                case TokenKind::Cube:
                case TokenKind::Sphere:
                case TokenKind::Cylinder:
                case TokenKind::Square:
                case TokenKind::Circle:
                case TokenKind::Polygon:
                    return parsePrimitive(it->second);
                case TokenKind::LinearExtrude:
                case TokenKind::RotateExtrude:
                    return parseExtrusion(it->second);
                case TokenKind::Offset:
                    return parseOffset();
                case TokenKind::Projection:
                    return parseProjection();
                case TokenKind::Union:
                case TokenKind::Difference:
                case TokenKind::Intersection:
                case TokenKind::Hull:
                case TokenKind::Minkowski:
                    return parseBoolean(it->second);
                case TokenKind::Translate:
                case TokenKind::Rotate:
                case TokenKind::Scale:
                case TokenKind::Mirror:
                case TokenKind::Multmatrix:
                    return parseTransform(it->second);
                case TokenKind::Render:
                    return parseRender();
                case TokenKind::Color:
                    return parseColor();
                case TokenKind::IntersectionFor:
                    return parseFor(/*isIntersection=*/true);
                case TokenKind::Assign:
                    // assign(x = ..., ...) { ... } is the deprecated
                    // statement form of let() — identical grammar and
                    // semantics (block-scoped bindings, children evaluated
                    // with those bindings in effect), so it reuses
                    // parseLetNode() outright.
                    return parseLetNode(/*isAssign=*/true);
                default:
                    // Every kBuiltinNodeNames value is handled above; reaching
                    // here means the map and this switch have diverged (a
                    // name was added to one but not the other). Fail loudly
                    // instead of silently falling through to parseModuleCall()
                    // below, which would misparse a builtin call as a
                    // user-defined module call with no diagnostic at all.
                    assert(false && "kBuiltinNodeNames entry with no matching parseNodeInner case");
                    break;
                }
            }
            // Not a builtin name: a user-defined module call.
            return parseModuleCall();
        }
        // Local variable assignment: name = expr; — valid as a statement in
        // any block (module/for/if/... body), not just at file scope.
        if (peek(1).kind == TokenKind::Equals)
            return parseAssignNode();
        return nullptr;
    }

    // Special variable assignment in a block: $fn = 48;
    case TokenKind::SpecialVar:
        return peek(1).kind == TokenKind::Equals ? parseAssignNode() : nullptr;

    case TokenKind::Include:
    case TokenKind::Use:
        // include/use are only resolved at file scope (Parser::parseStatement's
        // top-level loop, not here) since SourceLoader splices whole files in
        // relative to top-level statement position. Without this case, a
        // directive written inside a block would fall to `default` below and
        // synchronize() would eat it with no diagnostic at all — report it
        // explicitly instead of silently discarding the whole line.
        addError("include/use is only supported at file scope, not inside a block", peek().loc);
        advance(); // 'include' or 'use'
        if (check(TokenKind::AngledPath)) advance();
        // Deliberately leave a trailing ';' unconsumed: parseBody's caller
        // already treats a bare ';' after a null node as "end of statement"
        // and advances past it cleanly. Consuming it here instead would
        // remove the one delimiter synchronize() looks for, causing it to
        // eat the *next* statement too when there's no ';' immediately after.
        return nullptr;

    default:
        return nullptr;
    }
}

// ---------------------------------------------------------------------------
// Primitives
// ---------------------------------------------------------------------------
AstNodePtr Parser::parsePrimitive(TokenKind k) {
    const Token& kw = advance();
    PrimitiveNode node;
    node.loc = kw.loc;

    switch (k) {
    case TokenKind::Cube:     node.kind = PrimitiveNode::Kind::Cube;     break;
    case TokenKind::Sphere:   node.kind = PrimitiveNode::Kind::Sphere;   break;
    case TokenKind::Cylinder: node.kind = PrimitiveNode::Kind::Cylinder; break;
    case TokenKind::Square:   node.kind = PrimitiveNode::Kind::Square2D; break;
    case TokenKind::Circle:   node.kind = PrimitiveNode::Kind::Circle2D; break;
    case TokenKind::Polygon:  node.kind = PrimitiveNode::Kind::Polygon2D; break;
    default: break;
    }

    expect(TokenKind::LParen, "expected '(' after primitive name");
    switch (node.kind) {
    case PrimitiveNode::Kind::Cube:
    case PrimitiveNode::Kind::Square2D:
        parseParamList(node.params, {"size", "center"});
        break;
    case PrimitiveNode::Kind::Sphere:
    case PrimitiveNode::Kind::Circle2D:
        parseParamList(node.params, {"r"});
        break;
    case PrimitiveNode::Kind::Cylinder:
        parseParamList(node.params, {"h", "r1", "r2", "center"});
        break;
    case PrimitiveNode::Kind::Polygon2D:
        parseParamList(node.params, {"points", "paths"});
        break;
    }
    expect(TokenKind::RParen, "expected ')' after primitive arguments");

    // A leaf primitive can still be followed by a trailing child
    // statement/block syntactically — every OpenSCAD module instantiation
    // accepts one, even though a leaf primitive's own semantics have no use
    // for it (upstream test corpus's scale-mirror2D-3D-tests.scad:
    // `module obj2D() polygon(...) square(...);` — square() is bound as
    // polygon()'s syntactic child and simply has no effect). Parse and
    // discard it so the file keeps parsing instead of erroring out here —
    // matches how union()/translate()/etc. already tolerate a bare `;` with
    // no child via this same parseBody() call.
    parseBody();

    return makePrimitive(std::move(node));
}

// ---------------------------------------------------------------------------
// Booleans
// ---------------------------------------------------------------------------
AstNodePtr Parser::parseBoolean(TokenKind k) {
    const Token& kw = advance();
    BooleanNode node;
    node.loc = kw.loc;

    switch (k) {
    case TokenKind::Union:        node.op = BooleanNode::Op::Union;        break;
    case TokenKind::Difference:   node.op = BooleanNode::Op::Difference;   break;
    case TokenKind::Intersection: node.op = BooleanNode::Op::Intersection; break;
    case TokenKind::Hull:         node.op = BooleanNode::Op::Hull;         break;
    case TokenKind::Minkowski:    node.op = BooleanNode::Op::Minkowski;    break;
    default: break;
    }

    expect(TokenKind::LParen, "expected '(' after boolean operator");
    // union/difference/intersection/hull() take no arguments in real
    // OpenSCAD, but minkowski() accepts a `convexity=` hint (upstream test
    // corpus: `minkowski(convexity=2) { ... }`) — like render()'s
    // convexity, a preview-only concept ChiselCAD always fully evaluates
    // past, so accept whatever's given rather than requiring an empty
    // argument list outright.
    parseParamList(node.args, {});
    expect(TokenKind::RParen, "expected ')' after boolean operator");

    node.children = parseBody();
    return makeBoolean(std::move(node));
}

// ---------------------------------------------------------------------------
// Transforms
// ---------------------------------------------------------------------------
AstNodePtr Parser::parseTransform(TokenKind k) {
    const Token& kw = advance();
    TransformNode node;
    node.loc = kw.loc;

    switch (k) {
    case TokenKind::Translate:   node.kind = TransformNode::Kind::Translate; break;
    case TokenKind::Rotate:      node.kind = TransformNode::Kind::Rotate;    break;
    case TokenKind::Scale:       node.kind = TransformNode::Kind::Scale;     break;
    case TokenKind::Mirror:      node.kind = TransformNode::Kind::Mirror;    break;
    case TokenKind::Multmatrix:  node.kind = TransformNode::Kind::Matrix;    break;
    default: break;
    }

    expect(TokenKind::LParen, "expected '(' after transform name");

    // Every argument is optional: an empty list (e.g. mirror(), valid in
    // OpenSCAD) leaves node.vec unset, so CsgEvaluator::makeMatrix falls back
    // to each transform's own default. For rotate(), 'a' is the angle (scalar
    // degrees, or a 3-element [x,y,z] Euler-angle vector) and 'v' the axis,
    // only meaningful when 'a' is a scalar.
    auto take = [&](const char* name) {
        auto arg = node.args.extract(name);
        return arg ? std::move(arg.mapped()) : ExprPtr{};
    };
    bool surplus = false;
    if (node.kind == TransformNode::Kind::Rotate) {
        surplus = parseParamList(node.args, {"a", "v"});
        node.vec = take("a");
        node.axis = take("v");
    } else {
        const char* name = node.kind == TransformNode::Kind::Matrix ? "m" : "v";
        surplus = parseParamList(node.args, {name});
        node.vec = take(name);
    }

    warnIgnoredArgs(kw, surplus, node.args, {});

    expect(TokenKind::RParen, "expected ')' after transform argument");

    node.children = parseBody();
    return makeTransform(std::move(node));
}

// ---------------------------------------------------------------------------
// render() — groups children with no transform of its own. convexity (and
// any other named args) are preview-only hints in OpenSCAD; ChiselCAD always
// fully evaluates, so only $-variables have an effect.
// ---------------------------------------------------------------------------
AstNodePtr Parser::parseRender() {
    const Token& kw = advance();
    TransformNode node;
    node.loc  = kw.loc;
    node.kind = TransformNode::Kind::Identity;

    expect(TokenKind::LParen, "expected '(' after 'render'");
    parseParamList(node.args, {});
    expect(TokenKind::RParen, "expected ')' after 'render' arguments");

    node.children = parseBody();
    return makeTransform(std::move(node));
}

// ---------------------------------------------------------------------------
// color(c) / color(c, alpha) / color(c=..., alpha=...) — sets an inherited
// tint for its children. The first positional (or "c=") argument is the
// color value; a second positional (or "alpha=") argument overrides alpha.
// ---------------------------------------------------------------------------
AstNodePtr Parser::parseColor() {
    const Token& kw = advance();
    ColorNode node;
    node.loc = kw.loc;

    expect(TokenKind::LParen, "expected '(' after 'color'");

    bool sawPositional = false;
    while (!check(TokenKind::RParen) && !atEnd()) {
        const size_t prevPos = m_pos; // guard against zero-progress infinite loops

        // Special variable override: $fn = expr — for the children.
        if (check(TokenKind::SpecialVar)) {
            const std::string name = advance().text;
            expect(TokenKind::Equals, "expected '=' after special variable");
            node.args[name] = parseExpr();
            match(TokenKind::Comma);
            continue;
        }

        if (peek(1).kind == TokenKind::Equals && isParamNameToken(peek())) {
            std::string name = peek().text;
            advance(); // name
            advance(); // =
            if (name == "alpha") node.alphaExpr = parseExpr();
            else                 node.colorExpr = parseExpr(); // c=...
        } else if (!sawPositional) {
            node.colorExpr = parseExpr();
            sawPositional  = true;
        } else {
            node.alphaExpr = parseExpr();
        }

        match(TokenKind::Comma);
        if (m_pos == prevPos) break; // no token consumed — stop to avoid infinite loop
    }
    expect(TokenKind::RParen, "expected ')' after 'color' arguments");

    node.children = parseBody();
    return makeColorNode(std::move(node));
}

// ---------------------------------------------------------------------------
// if / else
// ---------------------------------------------------------------------------
AstNodePtr Parser::parseIf() {
    const Token& kw = advance(); // consume 'if'
    IfNode node;
    node.loc = kw.loc;

    expect(TokenKind::LParen, "expected '(' after 'if'");
    node.condition = parseExpr();
    expect(TokenKind::RParen, "expected ')' after condition");

    node.thenChildren = parseBody();

    if (check(TokenKind::Else)) {
        advance(); // consume 'else'
        node.hasElse = true;
        node.elseChildren = parseBody();
    }

    return makeIf(std::move(node));
}

// ---------------------------------------------------------------------------
// for — for (var = [start:step:end]) or for (var = [v0, v1, ...]), or the
// multi-variable form for (var1 = ..., var2 = ..., ...) — a comma-separated
// list of independent clauses evaluated as nested loops (Cartesian product,
// outermost = first clause; see ForClause in AST.h). `for()` with a
// completely empty argument list is also valid OpenSCAD (seen e.g. in the
// upstream test corpus's for-tests.scad) — node.clauses stays empty in that
// case.
// ---------------------------------------------------------------------------
AstNodePtr Parser::parseFor(bool isIntersection) {
    const Token& kw = advance(); // consume 'for' or 'intersection_for'
    ForNode node;
    node.loc = kw.loc;
    node.isIntersection = isIntersection;

    expect(TokenKind::LParen,
           isIntersection ? "expected '(' after 'intersection_for'" : "expected '(' after 'for'");

    while (!check(TokenKind::RParen) && !atEnd()) {
        const size_t prevPos = m_pos; // guard against zero-progress infinite loops

        ForClause clause;
        // `for ($i = ...)` is valid too, and lets children() see $i.
        clause.var = check(TokenKind::SpecialVar)
                         ? advance().text
                         : expect(TokenKind::Ident, "expected loop variable").text;
        expect(TokenKind::Equals, "expected '=' after loop variable");

        clause.source = parseExpr();

        node.clauses.push_back(std::move(clause));

        if (m_pos == prevPos) break; // no token consumed — stop to avoid infinite loop
        if (!match(TokenKind::Comma)) break;
    }

    expect(TokenKind::RParen, "expected ')' after for header");

    node.children = parseBody();
    return makeFor(std::move(node));
}

// ---------------------------------------------------------------------------
// parseParamList — named and positional params → ExprPtr map
//
// positionalNames are the module's declared parameters, in order. Like in
// OpenSCAD, each positional argument fills the next one whatever named ones
// surround it, and an argument given twice takes the later value:
// `cube(2, true)` is size=2, center=true, and `cylinder(h=8, 5)` is h=5.
// Every value stays an expression, to be type-checked once it's evaluated.
// Returns whether there were more positional arguments than names.
// ---------------------------------------------------------------------------
bool Parser::parseParamList(std::unordered_map<std::string, ExprPtr>& params,
                            std::initializer_list<const char*> positionalNames) {
    std::size_t posIdx = 0;

    while (!check(TokenKind::RParen) && !atEnd()) {
        const size_t prevPos = m_pos; // guard against zero-progress infinite loops

        // Named param: `$fn` etc., or any token (Ident or keyword like
        // 'scale') followed by '='
        if (peek(1).kind == TokenKind::Equals &&
            (check(TokenKind::SpecialVar) || isParamNameToken(peek()))) {
            std::string name = advance().text;
            advance(); // '='
            params[name] = parseExpr();
        } else {
            // Positional arguments beyond the declared ones are parsed and
            // discarded; the caller may warn about them.
            auto expr = parseExpr();
            if (posIdx < positionalNames.size())
                params[positionalNames.begin()[posIdx]] = std::move(expr);
            ++posIdx;
        }

        match(TokenKind::Comma);
        if (m_pos == prevPos) break; // no token consumed — stop to avoid infinite loop
    }
    return posIdx > positionalNames.size();
}

// ---------------------------------------------------------------------------
// Expression parser (Pratt / precedence climbing)
// ---------------------------------------------------------------------------
static int infixPrec(TokenKind k) {
    switch (k) {
    case TokenKind::PipePipe:    return 1;
    case TokenKind::AmpAmp:      return 2;
    case TokenKind::EqualEqual:
    case TokenKind::BangEqual:   return 3;
    case TokenKind::Less:
    case TokenKind::LessEqual:
    case TokenKind::Greater:
    case TokenKind::GreaterEqual: return 4;
    case TokenKind::Plus:
    case TokenKind::Minus:        return 5;
    case TokenKind::Star:
    case TokenKind::Slash:
    case TokenKind::Percent:      return 6;
    default: return -1;
    }
}

static BinaryExpr::Op tokenToBinaryOp(TokenKind k) {
    switch (k) {
    case TokenKind::Plus:         return BinaryExpr::Op::Add;
    case TokenKind::Minus:        return BinaryExpr::Op::Sub;
    case TokenKind::Star:         return BinaryExpr::Op::Mul;
    case TokenKind::Slash:        return BinaryExpr::Op::Div;
    case TokenKind::Percent:      return BinaryExpr::Op::Mod;
    case TokenKind::EqualEqual:   return BinaryExpr::Op::Eq;
    case TokenKind::BangEqual:    return BinaryExpr::Op::Ne;
    case TokenKind::Less:         return BinaryExpr::Op::Lt;
    case TokenKind::LessEqual:    return BinaryExpr::Op::Le;
    case TokenKind::Greater:      return BinaryExpr::Op::Gt;
    case TokenKind::GreaterEqual: return BinaryExpr::Op::Ge;
    case TokenKind::AmpAmp:       return BinaryExpr::Op::And;
    case TokenKind::PipePipe:     return BinaryExpr::Op::Or;
    default: return BinaryExpr::Op::Add; // unreachable
    }
}

ExprPtr Parser::parseExpr(int minPrec) {
    auto lhs = parseUnary();

    while (true) {
        int prec = infixPrec(peek().kind);
        if (prec < minPrec) break;

        const Token& op_tok = advance();
        SourceLoc    loc     = op_tok.loc;
        auto rhs = parseExpr(prec + 1); // left-associative

        BinaryExpr bin;
        bin.op    = tokenToBinaryOp(op_tok.kind);
        bin.left  = std::move(lhs);
        bin.right = std::move(rhs);
        bin.loc   = loc;
        lhs = makeExpr(std::move(bin));
    }

    // Ternary operator — lowest precedence, only at top level (minPrec == 0)
    if (minPrec == 0 && check(TokenKind::Question)) {
        const Token& q = advance(); // consume '?'
        auto thenExpr = parseExpr(0);
        expect(TokenKind::Colon, "expected ':' in ternary expression");
        auto elseExpr = parseExpr(0);
        TernaryExpr t;
        t.condition = std::move(lhs);
        t.then      = std::move(thenExpr);
        t.else_     = std::move(elseExpr);
        t.loc       = q.loc;
        lhs = makeExpr(std::move(t));
    }

    return lhs;
}

ExprPtr Parser::parseUnary() {
    if (check(TokenKind::Minus)) {
        const Token& tok = advance();
        auto operand = parseUnary();
        return makeExpr(UnaryExpr{UnaryExpr::Op::Neg, std::move(operand), tok.loc});
    }
    if (check(TokenKind::Bang)) {
        const Token& tok = advance();
        auto operand = parseUnary();
        return makeExpr(UnaryExpr{UnaryExpr::Op::Not, std::move(operand), tok.loc});
    }
    return parsePower();
}

// '^' binds tighter than a unary operator on its left (-2^2 is -4) but allows
// one on its right (2^-1). Taking the right side from parseUnary(), which
// leads back here, is also what makes it right-associative.
ExprPtr Parser::parsePower() {
    auto base = parsePostfix();
    if (!check(TokenKind::Caret)) return base;
    BinaryExpr bin;
    bin.op    = BinaryExpr::Op::Pow;
    bin.loc   = advance().loc;
    bin.left  = std::move(base);
    bin.right = parseUnary();
    return makeExpr(std::move(bin));
}

// Postfix operators applied to any primary: expr[index], expr.member, expr(args)
ExprPtr Parser::parsePostfix() {
    auto expr = parsePrimary();
    for (;;) {
        if (check(TokenKind::LBracket)) {
            SourceLoc loc = advance().loc; // consume '['
            auto idx = parseExpr();
            expect(TokenKind::RBracket, "expected ']' after index");
            IndexExpr ie;
            ie.target = std::move(expr);
            ie.index  = std::move(idx);
            ie.loc    = loc;
            expr = makeExpr(std::move(ie));
            continue;
        }
        if (check(TokenKind::Dot)) {
            SourceLoc loc = advance().loc; // consume '.'
            const Token& memberTok = expect(TokenKind::Ident, "expected member name after '.'");
            MemberExpr me;
            me.target = std::move(expr);
            me.member = memberTok.text;
            me.loc    = loc;
            expr = makeExpr(std::move(me));
            continue;
        }
        if (check(TokenKind::LParen)) {
            // Calling the result of an arbitrary expression — currying/IIFE
            // (e.g. `(function(x) ...)(2)(5)`, or `f(2)(5)` calling the
            // closure that `f(2)` returned). A bare `ident(...)` never
            // reaches here: parsePrimary's Ident branch already consumes its
            // own immediately-following '(' as a name-keyed FunctionCall, so
            // this only fires for a *second* call directly chained onto that
            // result, or a call following `[...]`/`.member`/`(...)`.
            SourceLoc loc = advance().loc; // consume '('
            CallExpr ce;
            ce.callee = std::move(expr);
            ce.args   = parseCallArgs();
            ce.loc    = loc;
            expr = makeExpr(std::move(ce));
            continue;
        }
        break;
    }
    return expr;
}

// Parses `arg, name=arg, ...)` — the '(' must already be consumed by the
// caller. Shared grammar for name-keyed FunctionCall (parsePrimary) and
// expression-keyed CallExpr (parsePostfix).
std::vector<FunctionArg> Parser::parseCallArgs() {
    std::vector<FunctionArg> args;
    while (!check(TokenKind::RParen) && !atEnd()) {
        FunctionArg arg;
        // Named arg: ident = expr, or $special = expr (e.g. f($fn=64, 1))
        // — a call-site special-variable override, valid on any call (not
        // just primitives), so must be recognized here rather than only
        // erroring out like an unrecognized token would.
        if ((check(TokenKind::Ident) || check(TokenKind::SpecialVar)) &&
            peek(1).kind == TokenKind::Equals) {
            arg.name = advance().text; // consume ident/$special
            advance();                 // consume '='
        }
        arg.value = parseExpr();
        args.push_back(std::move(arg));
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::RParen, "expected ')' after function arguments");
    return args;
}

ExprPtr Parser::parsePrimary() {
    // Number literal
    if (check(TokenKind::Number)) {
        const Token& tok = advance();
        return makeExpr(NumberLit{tok.numberValue(), tok.loc});
    }
    // String literal
    if (check(TokenKind::String)) {
        const Token& tok = advance();
        return makeExpr(StringLit{tok.text, tok.loc});
    }
    // Bool literals
    if (check(TokenKind::True)) {
        SourceLoc loc = advance().loc;
        return makeExpr(BoolLit{true, loc});
    }
    if (check(TokenKind::False)) {
        SourceLoc loc = advance().loc;
        return makeExpr(BoolLit{false, loc});
    }
    // undef literal
    if (check(TokenKind::Undef)) {
        SourceLoc loc = advance().loc;
        return makeExpr(UndefLit{loc});
    }
    // let expression: let(x = expr, ...) body
    if (check(TokenKind::Let)) {
        return parseLetExpr();
    }
    // Function literal: function(params) expr — a first-class function value.
    // Only reachable here (inside expression parsing); a bare `function` at
    // statement level is instead a named `function foo(...) = expr;`
    // definition, handled by parseFunctionDef before expression parsing ever
    // starts.
    if (check(TokenKind::Function)) {
        return parseFunctionLit();
    }
    // Parenthesised expression
    if (match(TokenKind::LParen)) {
        auto expr = parseExpr();
        expect(TokenKind::RParen, "expected ')'");
        return expr;
    }
    // Vector literal [e0, e1, ...], range literal [start:end]/[start:step:end],
    // or list comprehension [for (var = source) body].
    if (check(TokenKind::LBracket)) {
        SourceLoc loc = advance().loc; // consume [

        if (check(TokenKind::RBracket)) { // empty list: []
            advance();
            VectorLit vlit;
            vlit.loc = loc;
            return makeExpr(std::move(vlit));
        }

        // A comprehension clause can only be a list element, not the start of
        // a range.
        ListCompBodyPtr first = parseListCompBody(/*inClause=*/false);
        if (first->isClause() && check(TokenKind::RBracket)) {
            advance();
            return makeExpr(ListCompExpr{std::move(first), loc});
        }
        VectorElem firstElem = toVectorElem(std::move(first));

        if (!firstElem.isEach && check(TokenKind::Colon)) {
            // Range literal — same grammar as a `for` header's range form,
            // but usable as a general expression (see RangeLit in Expr.h).
            advance(); // consume ':'
            auto second = parseExpr();
            RangeLit range;
            range.loc = loc;
            if (check(TokenKind::Colon)) {
                advance(); // consume ':'
                range.start = std::move(firstElem.value);
                range.step  = std::move(second);
                range.end   = parseExpr();
            } else {
                range.start = std::move(firstElem.value);
                range.end   = std::move(second);
            }
            expect(TokenKind::RBracket, "expected ']' after range");
            return makeExpr(std::move(range));
        }

        VectorLit vlit;
        vlit.loc = loc;
        vlit.elements.push_back(std::move(firstElem));
        while (match(TokenKind::Comma)) {
            if (check(TokenKind::RBracket)) break;
            vlit.elements.push_back(toVectorElem(parseListCompBody(/*inClause=*/false)));
        }
        expect(TokenKind::RBracket, "expected ']'");
        return makeExpr(std::move(vlit));
    }
    // Special variable reference: $fn, $fs, $fa, $children, etc.
    if (check(TokenKind::SpecialVar)) {
        const Token& tok = advance();
        return makeExpr(VarRef{tok.text, tok.loc});
    }
    // Identifier — variable reference or function call
    if (check(TokenKind::Ident)) {
        // assert(...)/echo(...) are prefix forms with a trailing body, not
        // ordinary calls. Only the call shape is special, so a variable that
        // happens to be named `echo` still works.
        if (peek(1).kind == TokenKind::LParen) {
            if (peek().text == "assert") return parsePrefixCallExpr<AssertExpr>();
            if (peek().text == "echo")   return parsePrefixCallExpr<EchoExpr>();
        }
        const Token& name_tok = advance();
        if (match(TokenKind::LParen)) {
            // Function call: name(arg, name=arg, ...)
            FunctionCall fc;
            fc.name = name_tok.text;
            fc.loc  = name_tok.loc;
            fc.args = parseCallArgs();
            return makeExpr(std::move(fc));
        }
        return makeExpr(VarRef{name_tok.text, name_tok.loc});
    }
    addError("expected expression", peek().loc);
    return makeExpr(NumberLit{0.0, peek().loc});
}

// ---------------------------------------------------------------------------
// module — module name(param, param = default, ...) { body }
// ---------------------------------------------------------------------------
void Parser::parseModuleDef(ParseResult& result) {
    ModuleDef def = parseModuleDefCore();
    result.moduleDefs.push_back(std::move(def));
}

// AstNodePtr wrapper for parseModuleDefCore() — a module definition nested
// inside another module's body (see LocalModuleDefStmt in AST.h). Reachable
// from parseNodeInner() when a 'module' keyword appears inside a brace
// block; the file-scope form above (parseStatement()'s dispatch) intercepts
// 'module' before parseNodeInner ever sees it, so the two never collide.
AstNodePtr Parser::parseLocalModuleDef() {
    return makeLocalModuleDef(parseModuleDefCore());
}

ModuleDef Parser::parseModuleDefCore() {
    const Token& kw = advance(); // consume 'module'
    ModuleDef def;
    def.loc  = kw.loc;
    def.name = expect(TokenKind::Ident, "expected module name").text;

    expect(TokenKind::LParen, "expected '(' after module name");
    while (!check(TokenKind::RParen) && !atEnd()) {
        ModuleParam param;
        // Parameter name: ident or $special (e.g. module m($fn) { ... }) —
        // see the matching ModuleCallNode comment for why $special must be
        // accepted here too.
        param.name = (check(TokenKind::Ident) || check(TokenKind::SpecialVar))
            ? advance().text
            : expect(TokenKind::Ident, "expected parameter name").text;
        if (match(TokenKind::Equals))
            param.defaultVal = parseExpr();
        def.params.push_back(std::move(param));
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::RParen, "expected ')' after parameter list");

    // Module body: a brace block `{ ... }`, or — matching real OpenSCAD
    // (e.g. upstream test corpus's `module obj3D() cylinder(r=1, ...);`) —
    // a single statement with no braces at all. Every other body (for/if/
    // transform/boolean/...) already accepts both forms via parseBody();
    // module definitions had been hard-requiring a brace block, which
    // rejected this extremely common one-liner module idiom outright.
    def.body = parseBody(/*isModuleBody=*/true);

    return def;
}

// ---------------------------------------------------------------------------
// function definition — function name(params) = expr;
// ---------------------------------------------------------------------------
void Parser::parseFunctionDef(ParseResult& result) {
    FunctionDef def = parseFunctionDefCore();
    result.functionDefs.push_back(std::move(def));
}

// AstNodePtr wrapper for parseFunctionDefCore() — see parseLocalModuleDef's
// matching comment.
AstNodePtr Parser::parseLocalFunctionDef() {
    return makeLocalFunctionDef(parseFunctionDefCore());
}

FunctionDef Parser::parseFunctionDefCore() {
    const Token& kw = advance(); // consume 'function'
    FunctionDef def;
    def.loc  = kw.loc;
    def.name = expect(TokenKind::Ident, "expected function name").text;

    expect(TokenKind::LParen, "expected '(' after function name");
    while (!check(TokenKind::RParen) && !atEnd()) {
        FunctionParam param;
        // Parameter name: ident or $special — see parseModuleDef's matching
        // comment.
        param.name = (check(TokenKind::Ident) || check(TokenKind::SpecialVar))
            ? advance().text
            : expect(TokenKind::Ident, "expected parameter name").text;
        if (match(TokenKind::Equals))
            param.defaultVal = parseExpr();
        def.params.push_back(std::move(param));
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::RParen, "expected ')'");
    expect(TokenKind::Equals, "expected '=' in function definition");
    def.body = parseExpr();
    match(TokenKind::Semicolon);

    return def;
}

// ---------------------------------------------------------------------------
// function literal — function(params) expr, usable as a general expression
// (assigned to a variable, passed as an argument, returned from another
// function). Same parameter-list grammar as parseFunctionDef, minus the name
// and the `=`.
// ---------------------------------------------------------------------------
ExprPtr Parser::parseFunctionLit() {
    const Token& kw = advance(); // consume 'function'
    FunctionLit lit;
    lit.loc = kw.loc;

    expect(TokenKind::LParen, "expected '(' after 'function'");
    while (!check(TokenKind::RParen) && !atEnd()) {
        FunctionLitParam param;
        // Parameter name: ident or $special — see parseModuleDef's matching
        // comment.
        param.name = (check(TokenKind::Ident) || check(TokenKind::SpecialVar))
            ? advance().text
            : expect(TokenKind::Ident, "expected parameter name").text;
        if (match(TokenKind::Equals))
            param.defaultVal = parseExpr();
        lit.params.push_back(std::move(param));
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::RParen, "expected ')' after parameter list");
    lit.body = parseExpr();

    return makeExpr(std::move(lit));
}

// ---------------------------------------------------------------------------
// let statement — let(x = expr, ...) { children }
// Also reused for assign(x = expr, ...) { children }, the deprecated
// statement form of let() — identical grammar/semantics, see parseNodeInner.
// ---------------------------------------------------------------------------
AstNodePtr Parser::parseLetNode(bool isAssign) {
    const Token& kw = advance(); // consume 'let' or 'assign'
    LetNode node;
    node.loc = kw.loc;

    expect(TokenKind::LParen,
           isAssign ? "expected '(' after 'assign'" : "expected '(' after 'let'");
    while (!check(TokenKind::RParen) && !atEnd()) {
        // Binding name: ident or $special (e.g. let($fn=64) ...) — see the
        // matching ModuleCallNode comment for why $special must be accepted
        // here too.
        std::string name = (check(TokenKind::Ident) || check(TokenKind::SpecialVar))
            ? advance().text
            : expect(TokenKind::Ident, "expected variable name").text;
        expect(TokenKind::Equals, "expected '='");
        auto val = parseExpr();
        node.bindings.push_back({std::move(name), std::move(val)});
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::RParen, "expected ')'");

    node.children = parseBody();
    return makeLetNode(std::move(node));
}

// ---------------------------------------------------------------------------
// let expression — let(x = expr, ...) body_expr
// ---------------------------------------------------------------------------
ExprPtr Parser::parseLetExpr() {
    const Token& kw = advance(); // consume 'let'
    LetExpr expr;
    expr.loc = kw.loc;

    expect(TokenKind::LParen, "expected '(' after 'let'");
    expr.bindings = parseBindings("expected variable name");
    expect(TokenKind::RParen, "expected ')'");

    expr.body = parseExpr();
    return makeExpr(std::move(expr));
}

// ---------------------------------------------------------------------------
// parsePrefixCallExpr — `assert(args) [body]` / `echo(args) [body]`.
//
// The body is optional (`x = assert(c);`), so it's only parsed when the next
// token can start an expression. `(`, `[` and `-` count as starting one:
// `assert(c) [1, 2]` yields the vector rather than indexing assert's result,
// and `assert(c) -x` yields -x (both checked against OpenSCAD 2021.01).
// ---------------------------------------------------------------------------
static bool startsExpression(TokenKind k) {
    switch (k) {
    case TokenKind::Number:
    case TokenKind::String:
    case TokenKind::True:
    case TokenKind::False:
    case TokenKind::Undef:
    case TokenKind::Let:
    case TokenKind::Function:
    case TokenKind::LParen:
    case TokenKind::LBracket:
    case TokenKind::SpecialVar:
    case TokenKind::Ident:
    case TokenKind::Minus:
    case TokenKind::Bang:
        return true;
    default:
        return false;
    }
}

template <typename Node>
ExprPtr Parser::parsePrefixCallExpr() {
    Node expr;
    expr.loc = advance().loc; // consume 'assert'/'echo'
    advance();                // consume '(' (already confirmed by the caller)
    expr.args = parseCallArgs();
    if (startsExpression(peek().kind))
        expr.body = parseExpr();
    return makeExpr(std::move(expr));
}

// ---------------------------------------------------------------------------
// parseListCompBody — one element of a list, or the body of a clause:
//   expr | each body | if (cond) body [else body] | let (x = expr, ...) body
//   | for (x = source, ...) body | for (x = expr, ...; cond; x = expr, ...) body
// A clause that another one applies to may be in parentheses.
// ---------------------------------------------------------------------------
ListCompBodyPtr Parser::parseListCompBody(bool inClause) {
    if (inClause && check(TokenKind::LParen) && startsListCompClause(1)) {
        advance();
        auto inner = parseListCompBody(/*inClause=*/false);
        expect(TokenKind::RParen, "expected ')'");
        return inner;
    }

    using Kind = ListCompBody::Kind;
    auto body = std::make_unique<ListCompBody>();
    body->loc = peek().loc;

    if (match(TokenKind::If)) {
        body->kind = Kind::If;
        expect(TokenKind::LParen, "expected '(' after 'if'");
        body->condition = parseExpr();
        expect(TokenKind::RParen, "expected ')' after if-condition");
        body->thenBody = parseListCompBody(/*inClause=*/true);
        if (match(TokenKind::Else))
            body->elseBody = parseListCompBody(/*inClause=*/true);
        return body;
    }

    if (match(TokenKind::Each)) {
        body->kind = Kind::Each;
        body->body = parseListCompBody(/*inClause=*/true);
        return body;
    }

    if (match(TokenKind::Let)) {
        expect(TokenKind::LParen, "expected '(' after 'let'");
        auto bindings = parseBindings("expected variable name");
        expect(TokenKind::RParen, "expected ')'");
        auto inner = parseListCompBody(/*inClause=*/true);
        if (inner->kind == Kind::Expr) {
            // An ordinary let expression, which can also start a range.
            const SourceLoc loc = body->loc;
            body->expr = makeExpr(LetExpr{std::move(bindings), std::move(inner->expr), loc});
            return body;
        }
        body->kind = Kind::Let;
        body->bindings = std::move(bindings);
        body->body = std::move(inner);
        return body;
    }

    if (match(TokenKind::For)) {
        body->kind = Kind::For;
        expect(TokenKind::LParen, "expected '(' after 'for'");
        body->bindings = parseBindings("expected loop variable");
        if (match(TokenKind::Semicolon)) {
            body->kind = Kind::CFor;
            body->condition = parseExpr();
            expect(TokenKind::Semicolon, "expected ';' after loop condition");
            body->updates = parseBindings("expected loop variable");
        }
        expect(TokenKind::RParen, "expected ')' after for-clause");
        body->body = parseListCompBody(/*inClause=*/true);
        return body;
    }

    body->expr = parseExpr();
    return body;
}

bool Parser::startsListCompClause(int offset) const {
    while (peek(offset).kind == TokenKind::Let && peek(offset + 1).kind == TokenKind::LParen) {
        // It depends on what the let applies to.
        int depth = 0;
        ++offset;
        do {
            const TokenKind k = peek(offset++).kind;
            if (k == TokenKind::Eof)
                return false;
            depth += (k == TokenKind::LParen) - (k == TokenKind::RParen);
        } while (depth > 0);
    }
    const TokenKind k = peek(offset).kind;
    return k == TokenKind::For || k == TokenKind::If || k == TokenKind::Each;
}

ListCompBody::Bindings Parser::parseBindings(const char* what) {
    ListCompBody::Bindings bindings;
    while (!check(TokenKind::RParen) && !check(TokenKind::Semicolon) && !atEnd()) {
        // The name can be a $-variable too, e.g. let($fn = 64) ...
        std::string name = check(TokenKind::SpecialVar) ? advance().text
                                                        : expect(TokenKind::Ident, what).text;
        expect(TokenKind::Equals, "expected '='");
        bindings.emplace_back(std::move(name), parseExpr());
        if (!match(TokenKind::Comma))
            break;
    }
    return bindings;
}

// ---------------------------------------------------------------------------
// module call — name(arg, name = arg, ...) { optional children }
// ---------------------------------------------------------------------------
AstNodePtr Parser::parseModuleCall() {
    const Token& name_tok = advance(); // consume identifier
    ModuleCallNode node;
    node.loc  = name_tok.loc;
    node.name = name_tok.text;

    expect(TokenKind::LParen, "expected '(' in module call");
    while (!check(TokenKind::RParen) && !atEnd()) {
        ModuleArg arg;
        // Named argument: ident = expr, or $special = expr (e.g.
        // my_module($fn=64, x=1)) — see the matching FunctionCall comment in
        // parsePrimary for why $special must be accepted here too.
        if ((check(TokenKind::Ident) || check(TokenKind::SpecialVar)) &&
            peek(1).kind == TokenKind::Equals) {
            arg.name = advance().text; // ident/$special
            advance();                 // =
        }
        arg.value = parseExpr();
        node.args.push_back(std::move(arg));
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::RParen, "expected ')' after module arguments");

    // Optional children body
    if (check(TokenKind::LBrace) || (!check(TokenKind::Semicolon) && !atEnd() && peek().kind != TokenKind::RBrace)) {
        node.children = parseBody();
    } else {
        match(TokenKind::Semicolon);
    }

    return makeModuleCall(std::move(node));
}

// ---------------------------------------------------------------------------
// Extrusions — linear_extrude / rotate_extrude
// ---------------------------------------------------------------------------
AstNodePtr Parser::parseExtrusion(TokenKind k) {
    const Token& kw = advance();
    ExtrusionNode node;
    node.loc  = kw.loc;
    node.kind = (k == TokenKind::LinearExtrude) ? ExtrusionNode::Kind::Linear
                                                 : ExtrusionNode::Kind::Rotate;

    expect(TokenKind::LParen, "expected '(' after extrude keyword");
    parseExtrusionParams(node.params);
    expect(TokenKind::RParen, "expected ')' after extrude params");

    node.children = parseBody();
    return makeExtrusion(std::move(node));
}

// Parses key=value params for linear/rotate_extrude.  Unlike parseParamList,
// all values are kept as ExprPtr (including center and scale vectors).
void Parser::parseExtrusionParams(std::unordered_map<std::string, ExprPtr>& params) {
    int posIdx = 0;
    while (!check(TokenKind::RParen) && !atEnd()) {
        const size_t prevPos = m_pos;

        if (check(TokenKind::SpecialVar)) {
            std::string name = peek().text;
            advance();
            expect(TokenKind::Equals, "expected '='");
            params[name] = parseExpr();
            match(TokenKind::Comma);
            continue;
        }
        // Accept any token (Ident or keyword like 'scale') when followed by '='
        if (peek(1).kind == TokenKind::Equals && isParamNameToken(peek())) {
            std::string name = advance().text;
            advance(); // consume '='
            params[name] = parseExpr();
            match(TokenKind::Comma);
            continue;
        }
        // Positional scalar (height for linear_extrude) — indexed to avoid
        // multiple positional args colliding into a single key.
        if (!check(TokenKind::RParen)) {
            params["_pos" + std::to_string(posIdx++)] = parseExpr();
            match(TokenKind::Comma);
        }
        if (m_pos == prevPos) break;
    }
}

// ---------------------------------------------------------------------------
// offset(r=...) / offset(delta=..., chamfer=...) — grows/shrinks 2-D
// children. Params share parseExtrusionParams' generic key=value parsing
// (kept as raw ExprPtr; CsgEvaluator resolves r/delta/chamfer/$fn).
// ---------------------------------------------------------------------------
AstNodePtr Parser::parseOffset() {
    const Token& kw = advance();
    OffsetNode node;
    node.loc = kw.loc;

    expect(TokenKind::LParen, "expected '(' after 'offset'");
    const bool surplus = parseParamList(node.params, {"r"});
    warnIgnoredArgs(kw, surplus, node.params, {"r", "delta", "chamfer"});
    expect(TokenKind::RParen, "expected ')' after 'offset' arguments");

    node.children = parseBody();
    return makeOffset(std::move(node));
}

// ---------------------------------------------------------------------------
// projection(cut = false) — projects 3-D children onto the XY plane.
// Params share parseExtrusionParams' generic key=value parsing.
// ---------------------------------------------------------------------------
AstNodePtr Parser::parseProjection() {
    const Token& kw = advance();
    ProjectionNode node;
    node.loc = kw.loc;

    expect(TokenKind::LParen, "expected '(' after 'projection'");
    parseExtrusionParams(node.params);
    expect(TokenKind::RParen, "expected ')' after 'projection' arguments");

    node.children = parseBody();
    return makeProjection(std::move(node));
}

// ---------------------------------------------------------------------------
// parseBraceBlock: statements up to (not including) the closing '}' — each
// is either a geometry node or a local assignment (both come back from
// parseNode(), which now handles `name = expr;` as well as geometry).
//
// A bare `{ ... }` among them isn't a scope of its own in OpenSCAD, nor a
// child: its statements belong to the enclosing block.
// ---------------------------------------------------------------------------
std::vector<AstNodePtr> Parser::parseBraceBlock() {
    std::vector<AstNodePtr> children;
    while (!check(TokenKind::RBrace) && !atEnd()) {
        if (match(TokenKind::LBrace)) {
            auto inner = parseBraceBlock();
            std::move(inner.begin(), inner.end(), std::back_inserter(children));
            expect(TokenKind::RBrace, "expected '}' to close block");
            continue;
        }
        auto child = parseNode();
        if (child) {
            children.push_back(std::move(child));
        } else if (check(TokenKind::Semicolon)) {
            advance();
        } else if (!check(TokenKind::RBrace)) {
            synchronize();
        }
    }
    return children;
}

// ---------------------------------------------------------------------------
// parseBody: { children* } or single child node
// ---------------------------------------------------------------------------
std::vector<AstNodePtr> Parser::parseBody(bool isModuleBody) {
    const bool enclosing = std::exchange(m_inModuleBody, isModuleBody);
    std::vector<AstNodePtr> children;

    if (match(TokenKind::LBrace)) {
        children = parseBraceBlock();
        expect(TokenKind::RBrace, "expected '}' to close block");
        match(TokenKind::Semicolon);
    } else {
        auto child = parseNode();
        if (child) children.push_back(std::move(child));
        match(TokenKind::Semicolon);
    }

    m_inModuleBody = enclosing;
    return children;
}

// ---------------------------------------------------------------------------
// Error recovery
// ---------------------------------------------------------------------------
void Parser::synchronize() {
    while (!atEnd()) {
        TokenKind k = peek().kind;
        if (k == TokenKind::RBrace || k == TokenKind::Semicolon) return;
        advance();
    }
}

void Parser::warnIgnoredArgs(const Token& call, bool surplus,
                             const std::unordered_map<std::string, ExprPtr>& params,
                             std::initializer_list<std::string_view> known) {
    if (surplus)
        addWarning("Too many unnamed arguments supplied to " + call.text + "()", call.loc);
    for (const auto& [name, value] : params)
        if (name[0] != '$' && std::find(known.begin(), known.end(), name) == known.end())
            addWarning("variable " + name + " not specified as parameter of " + call.text + "()",
                       call.loc);
}

void Parser::addWarning(const std::string& msg, SourceLoc loc) {
    m_diags.push_back({DiagLevel::Warning, msg, loc, m_filePath});
}

void Parser::addError(const std::string& msg, SourceLoc loc) {
    m_diags.push_back({DiagLevel::Error, msg, loc, m_filePath});
}

} // namespace chisel::lang
