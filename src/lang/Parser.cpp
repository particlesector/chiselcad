#include "Parser.h"
#include <cassert>
#include <cmath>
#include <stdexcept>
#include <unordered_map>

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
    const Token& name_tok = advance(); // identifier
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
    // means a nested definition.
    case TokenKind::Module:
        return parseLocalModuleDef();

    case TokenKind::Function:
        return parseLocalFunctionDef();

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
    if (node.kind == PrimitiveNode::Kind::Polygon2D)
        parsePolygonParams(node.params);
    else
        parseParamList(node.params, node.center);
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
    // past, so parse and discard whatever's given rather than requiring an
    // empty argument list outright.
    std::unordered_map<std::string, ExprPtr> discardedParams;
    bool unusedCenter = false;
    parseParamList(discardedParams, unusedCenter);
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

    if (node.kind == TransformNode::Kind::Rotate) {
        // rotate(a) / rotate(a, v) / rotate(a=..., v=...) / rotate() — 'a'
        // (angle: scalar degrees, or a 3-element [x,y,z] Euler-angle vector)
        // and 'v' (axis vector, only meaningful when 'a' is a scalar) bind
        // like any other named/positional OpenSCAD argument list, matching
        // real OpenSCAD's Parameters::parse(arguments, {"a", "v"}). Both are
        // optional: a bare rotate() is valid (identity — angle 0).
        bool sawPositional = false;
        while (!check(TokenKind::RParen) && !atEnd()) {
            const size_t prevPos = m_pos; // guard against zero-progress infinite loops

            if (peek(1).kind == TokenKind::Equals && isParamNameToken(peek())) {
                std::string name = peek().text;
                advance(); // name
                advance(); // '='
                if (name == "v") node.axis = parseExpr();
                else             node.vec  = parseExpr(); // "a" (or any other name — discarded)
            } else if (!sawPositional) {
                node.vec = parseExpr();
                sawPositional = true;
            } else {
                node.axis = parseExpr();
            }

            match(TokenKind::Comma);
            if (m_pos == prevPos) break;
        }
    } else if (!check(TokenKind::RParen)) {
        // translate([x,y,z]) / scale(...) / mirror([x,y,z]) / multmatrix(m)
        // — a single positional argument. An empty argument list (e.g.
        // mirror(), matching OpenSCAD) leaves node.vec unset, so
        // CsgEvaluator::makeMatrix falls back to each transform's own
        // OpenSCAD-documented default (translate: [0,0,0]; scale: [1,1,1];
        // mirror: [1,0,0]).
        node.vec = parseExpr(); // [x,y,z] literal, 4x4 matrix literal, or any expression yielding one
    }

    expect(TokenKind::RParen, "expected ')' after transform argument");

    node.children = parseBody();
    return makeTransform(std::move(node));
}

// ---------------------------------------------------------------------------
// render() — groups children with no transform of its own. convexity (and
// any other named args) are preview-only hints in OpenSCAD; ChiselCAD always
// fully evaluates, so they're parsed and discarded.
// ---------------------------------------------------------------------------
AstNodePtr Parser::parseRender() {
    const Token& kw = advance();
    TransformNode node;
    node.loc  = kw.loc;
    node.kind = TransformNode::Kind::Identity;

    expect(TokenKind::LParen, "expected '(' after 'render'");
    std::unordered_map<std::string, ExprPtr> discardedParams;
    bool unusedCenter = false;
    parseParamList(discardedParams, unusedCenter);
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

        // Special variable override: $fn = expr — color() has no use for
        // special vars, but accept and discard them (consistent with
        // parseParamList/parseExtrusionParams) rather than erroring.
        if (check(TokenKind::SpecialVar)) {
            advance();
            expect(TokenKind::Equals, "expected '=' after special variable");
            parseExpr();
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
        clause.var = expect(TokenKind::Ident, "expected loop variable").text;
        expect(TokenKind::Equals, "expected '=' after loop variable");

        if (check(TokenKind::LBracket)) {
            advance(); // consume '['

            // Parse first expression — determines range vs list form
            auto first = parseExpr();

            if (check(TokenKind::Colon)) {
                // Range form: [start : end] or [start : step : end]
                advance(); // consume ':'
                auto second = parseExpr();
                if (check(TokenKind::Colon)) {
                    advance(); // consume ':'
                    auto third = parseExpr();
                    clause.range.isRange = true;
                    clause.range.start   = std::move(first);
                    clause.range.step    = std::move(second);
                    clause.range.end     = std::move(third);
                } else {
                    clause.range.isRange = true;
                    clause.range.start   = std::move(first);
                    clause.range.end     = std::move(second);
                }
            } else {
                // List form: [first, ...]
                clause.range.isRange = false;
                clause.range.isBracketedList = true;
                clause.range.list.push_back(std::move(first));
                while (match(TokenKind::Comma)) {
                    if (check(TokenKind::RBracket)) break;
                    clause.range.list.push_back(parseExpr());
                }
            }
            expect(TokenKind::RBracket, "expected ']' after range/list");
        } else {
            // Expression form: for (var = expr) — expr must evaluate to a vector
            clause.range.isRange = false;
            clause.range.list.push_back(parseExpr());
        }

        node.clauses.push_back(std::move(clause));

        if (m_pos == prevPos) break; // no token consumed — stop to avoid infinite loop
        if (!match(TokenKind::Comma)) break;
    }

    expect(TokenKind::RParen, "expected ')' after for header");

    node.children = parseBody();
    return makeFor(std::move(node));
}

// ---------------------------------------------------------------------------
// parseParamList — named and positional params → ExprPtr map + center flag
// ---------------------------------------------------------------------------
void Parser::parseParamList(std::unordered_map<std::string, ExprPtr>& params,
                             bool& center) {
    center = false;
    int posIdx = 0;

    while (!check(TokenKind::RParen) && !atEnd()) {
        const size_t prevPos = m_pos; // guard against zero-progress infinite loops

        // Special variable override: $fn = expr
        if (check(TokenKind::SpecialVar)) {
            std::string name = peek().text;
            advance();
            expect(TokenKind::Equals, "expected '=' after special variable");
            params[name] = parseExpr();
            match(TokenKind::Comma);
            continue;
        }

        // Named param: any token (Ident or keyword like 'scale') followed by '='
        if (peek(1).kind == TokenKind::Equals && isParamNameToken(peek())) {
            std::string name = peek().text;
            advance(); // name token
            advance(); // =

            if (name == "center") {
                if (check(TokenKind::True))       { advance(); center = true;  }
                else if (check(TokenKind::False)) { advance(); center = false; }
                else {
                    // Expression — evaluate it; treat non-zero as true
                    auto expr = parseExpr();
                    if (auto* lit = std::get_if<NumberLit>(expr.get()))
                        center = (lit->value != 0.0);
                    else if (auto* bl = std::get_if<BoolLit>(expr.get()))
                        center = bl->value;
                }
            } else {
                params[name] = parseExpr();
            }
            match(TokenKind::Comma);
            continue;
        }

        // Positional vector [x, y, z] — store as "x","y","z" params
        if (check(TokenKind::LBracket)) {
            advance(); // [
            for (int i = 0; i < 3 && !check(TokenKind::RBracket); ++i) {
                static const char* keys[] = {"x", "y", "z"};
                params[keys[i]] = parseExpr();
                if (i < 2) match(TokenKind::Comma);
            }
            expect(TokenKind::RBracket, "expected ']'");
            match(TokenKind::Comma);
            continue;
        }

        // Positional `true`/`false` — every one of this function's callers
        // (cube/square's `center`) only ever takes a bare boolean literal
        // positionally for the `center` flag, so a literal `true`/`false`
        // token here is unambiguously that argument (mirrors the named
        // `center=true`/`center=false` handling above), not a numbered
        // positional param. Without this, `cube(2, true)` silently dropped
        // the `true` into `_pos1` — never read by any CsgEvaluator case —
        // so the cube came out uncentered.
        if (check(TokenKind::True) || check(TokenKind::False)) {
            center = (peek().kind == TokenKind::True);
            advance();
            match(TokenKind::Comma);
            continue;
        }

        // Positional number/expression — indexed _pos0, _pos1, ... so that
        // multiple positional args don't collide into a single key.
        if (!check(TokenKind::RParen)) {
            params["_pos" + std::to_string(posIdx++)] = parseExpr();
            match(TokenKind::Comma);
        }

        if (m_pos == prevPos) break; // no token consumed — stop to avoid infinite loop
    }
}

// ---------------------------------------------------------------------------
// parsePolygonParams — polygon(points, paths, convexity)
//
// parseParamList's generic "positional vector" case (used by cube/square/
// etc.) assumes a bracketed positional argument is an [x,y,z]-shaped triple
// and decomposes it into "x"/"y"/"z" keys, capping at 3 elements. polygon()'s
// positional arguments are structurally different — "points" is a whole
// list of [x,y] points (almost always more than 3 of them) and "paths" a
// whole list of index lists — that CsgEvaluator needs intact under the
// "points"/"paths" keys to evaluate as one vector value each. Reusing the
// generic case here silently broke every unnamed polygon() call: a point
// list with exactly 3 points parsed without error but the points ended up
// under "x"/"y"/"z" (never read by CsgEvaluator's polygon handling, which
// only looks at "points"), and 4+ points hit the loop's hardcoded 3-element
// cap and failed to parse at all ("expected ']'") — the latter is what
// upstream's scale-mirror2D-3D-tests.scad (issue #90) tripped over.
// ---------------------------------------------------------------------------
void Parser::parsePolygonParams(std::unordered_map<std::string, ExprPtr>& params) {
    static const char* posKeys[] = {"points", "paths"};
    int posIdx = 0;

    while (!check(TokenKind::RParen) && !atEnd()) {
        const size_t prevPos = m_pos; // guard against zero-progress infinite loops

        // Named param: any token (Ident or keyword) followed by '='
        if (peek(1).kind == TokenKind::Equals && isParamNameToken(peek())) {
            std::string name = advance().text;
            advance(); // '='
            params[name] = parseExpr();
        } else if (posIdx < 2) {
            // First positional = points, second = paths — matches real
            // OpenSCAD's declared polygon(points, paths, convexity) order.
            params[posKeys[posIdx++]] = parseExpr();
        } else {
            // Third positional (convexity) or beyond — a preview-only hint
            // ChiselCAD always fully evaluates past; parse and discard,
            // same as render()/minkowski()'s convexity.
            parseExpr();
        }

        match(TokenKind::Comma);
        if (m_pos == prevPos) break;
    }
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
    return parsePostfix();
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

        if (check(TokenKind::For))
            return parseListComp(loc);

        // A leading `each` can only start a list element, not a range
        // (`[each x : y]` isn't meaningful), so only try the range form
        // when the first element wasn't `each`.
        VectorElem firstElem = parseVectorElem();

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
            vlit.elements.push_back(parseVectorElem());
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
    def.body = parseBody();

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
    while (!check(TokenKind::RParen) && !atEnd()) {
        // Binding name: ident or $special (e.g. let($fn=64) ...) — see the
        // matching ModuleCallNode comment for why $special must be accepted
        // here too.
        std::string name = (check(TokenKind::Ident) || check(TokenKind::SpecialVar))
            ? advance().text
            : expect(TokenKind::Ident, "expected variable name").text;
        expect(TokenKind::Equals, "expected '='");
        auto val = parseExpr();
        expr.bindings.push_back({std::move(name), std::move(val)});
        if (!match(TokenKind::Comma)) break;
    }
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
// parseVectorElem — one element of a vector/list literal: `expr` or
// `each expr` (the latter flattens expr's own elements into the list).
// ---------------------------------------------------------------------------
VectorElem Parser::parseVectorElem() {
    if (check(TokenKind::Each)) {
        advance(); // consume 'each'
        return VectorElem{parseExpr(), true};
    }
    return VectorElem{parseExpr(), false};
}

// ---------------------------------------------------------------------------
// List comprehension — [for (var = source) body]. The leading '[' and the
// 'for' keyword have already been confirmed present (not yet consumed for
// 'for') by the caller; this owns everything through the closing ']'.
// ---------------------------------------------------------------------------
ExprPtr Parser::parseListComp(SourceLoc loc) {
    advance(); // consume 'for'
    expect(TokenKind::LParen, "expected '(' after 'for'");
    std::string var = expect(TokenKind::Ident, "expected loop variable").text;
    expect(TokenKind::Equals, "expected '=' after loop variable");
    auto source = parseExpr();
    expect(TokenKind::RParen, "expected ')' after for-clause");

    ListCompExpr comp;
    comp.var    = std::move(var);
    comp.source = std::move(source);
    comp.loc    = loc;
    comp.body   = parseListCompBody();

    expect(TokenKind::RBracket, "expected ']' after list comprehension");
    return makeExpr(std::move(comp));
}

// ---------------------------------------------------------------------------
// parseListCompBody — one body clause of a list comprehension:
//   expr | each expr | if (cond) body [else body]
// Recursive so if/else/each can nest (e.g. `if (cond) each a else b`).
// ---------------------------------------------------------------------------
ListCompBodyPtr Parser::parseListCompBody() {
    auto body = std::make_unique<ListCompBody>();

    if (check(TokenKind::If)) {
        advance(); // consume 'if'
        expect(TokenKind::LParen, "expected '(' after 'if'");
        body->kind      = ListCompBody::Kind::If;
        body->condition = parseExpr();
        expect(TokenKind::RParen, "expected ')' after if-condition");
        body->thenBody = parseListCompBody();
        if (check(TokenKind::Else)) {
            advance(); // consume 'else'
            body->elseBody = parseListCompBody();
        }
        return body;
    }

    if (check(TokenKind::Each)) {
        advance(); // consume 'each'
        body->kind = ListCompBody::Kind::Each;
        body->expr = parseExpr();
        return body;
    }

    body->kind = ListCompBody::Kind::Expr;
    body->expr = parseExpr();
    return body;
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

    // Optional children body (not yet used by the evaluator)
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
    parseExtrusionParams(node.params);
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
// ---------------------------------------------------------------------------
std::vector<AstNodePtr> Parser::parseBraceBlock() {
    std::vector<AstNodePtr> children;
    while (!check(TokenKind::RBrace) && !atEnd()) {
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
std::vector<AstNodePtr> Parser::parseBody() {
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

void Parser::addError(const std::string& msg, SourceLoc loc) {
    m_diags.push_back({DiagLevel::Error, msg, loc, m_filePath});
}

} // namespace chisel::lang
