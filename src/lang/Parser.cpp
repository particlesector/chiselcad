#include "Parser.h"

#include "Builtins.h"
#include "util/Stack.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace chisel::lang {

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
    ParseResult result = parseUnresolved();
    for (auto& d : resolveBuiltins(result)) {
        d.filePath = m_filePath;
        m_diags.push_back(std::move(d));
    }
    return result;
}

ParseResult Parser::parseUnresolved() {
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

// Like in OpenSCAD, a comma may be repeated, or come before the first item of
// most lists. That doesn't add an item: f(1,,2) has two arguments.
bool Parser::skipCommas() {
    const bool found = check(TokenKind::Comma);
    while (match(TokenKind::Comma)) {
    }
    return found;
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
    if (nestedTooDeeply())
        return;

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
    if (nestedTooDeeply())
        return nullptr;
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
        // Whether the name is a builtin or a user-defined module is only
        // decided once everything has been parsed: see Builtins.h.
        if (peek(1).kind == TokenKind::LParen)
            return parseModuleCall();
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
AstNodePtr Parser::parseFor() {
    const Token& kw = advance(); // consume 'for'
    ForNode node;
    node.loc = kw.loc;

    expect(TokenKind::LParen, "expected '(' after 'for'");

    for (auto& [name, source] : parseBindings(/*isLoop=*/true))
        node.clauses.push_back({std::move(name), std::move(source)});
    expect(TokenKind::RParen, "expected ')' after for header");

    node.children = parseBody();
    return makeFor(std::move(node));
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
    if (nestedTooDeeply())
        return makeExpr(UndefLit{peek().loc});
    auto lhs = parseUnary();

    for (std::size_t links = 1;; ++links) {
        int prec = infixPrec(peek().kind);
        if (prec < minPrec || nestedTooDeeply(links))
            break;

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
    if (nestedTooDeeply())
        return makeExpr(UndefLit{peek().loc});
    // Unary plus gives back its operand, even if that isn't a number.
    if (match(TokenKind::Plus))
        return parseUnary();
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
    for (std::size_t links = 1; !nestedTooDeeply(links); ++links) {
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
    skipCommas();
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
        if (!skipCommas()) break;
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

        if (check(TokenKind::RBracket) || skipCommas()) { // empty list: [] or [,]
            expect(TokenKind::RBracket, "expected ']'");
            VectorLit vlit;
            vlit.loc = loc;
            return makeExpr(std::move(vlit));
        }

        // A comprehension clause can only be a list element, not the start of
        // a range.
        ListCompBodyPtr first = parseListCompBody(/*allowParens=*/false);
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
        while (skipCommas()) {
            if (check(TokenKind::RBracket)) break;
            vlit.elements.push_back(toVectorElem(parseListCompBody(/*allowParens=*/true)));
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
    if (isReservedModuleName(def.name))
        addError("'" + def.name + "' can't be redefined", def.loc);

    expect(TokenKind::LParen, "expected '(' after module name");
    skipCommas();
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
        if (!skipCommas()) break;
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
    skipCommas();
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
        if (!skipCommas()) break;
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
    skipCommas();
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
        if (!skipCommas()) break;
    }
    expect(TokenKind::RParen, "expected ')' after parameter list");
    lit.body = parseExpr();

    return makeExpr(std::move(lit));
}

// ---------------------------------------------------------------------------
// let statement — let(x = expr, ...) { children }
// ---------------------------------------------------------------------------
AstNodePtr Parser::parseLetNode() {
    const Token& kw = advance(); // consume 'let'
    LetNode node;
    node.loc = kw.loc;

    expect(TokenKind::LParen, "expected '(' after 'let'");
    node.bindings = parseBindings(/*isLoop=*/false);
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
    expr.bindings = parseBindings(/*isLoop=*/false);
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
// With allowParens, a clause may be in parentheses. That's the case when another
// clause applies to it, and for every element of a list but the first.
// ---------------------------------------------------------------------------
ListCompBodyPtr Parser::parseListCompBody(bool allowParens) {
    if (allowParens && check(TokenKind::LParen) && startsListCompClause(1)) {
        advance();
        auto inner = parseListCompBody(/*allowParens=*/false);
        expect(TokenKind::RParen, "expected ')'");
        return inner;
    }

    using Kind = ListCompBody::Kind;
    auto body = std::make_unique<ListCompBody>();
    body->loc = peek().loc;
    if (nestedTooDeeply()) {
        body->expr = makeExpr(UndefLit{body->loc});
        return body;
    }

    if (match(TokenKind::If)) {
        body->kind = Kind::If;
        expect(TokenKind::LParen, "expected '(' after 'if'");
        body->condition = parseExpr();
        expect(TokenKind::RParen, "expected ')' after if-condition");
        body->thenBody = parseListCompBody(/*allowParens=*/true);
        if (match(TokenKind::Else))
            body->elseBody = parseListCompBody(/*allowParens=*/true);
        return body;
    }

    if (match(TokenKind::Each)) {
        body->kind = Kind::Each;
        body->body = parseListCompBody(/*allowParens=*/true);
        return body;
    }

    if (match(TokenKind::Let)) {
        expect(TokenKind::LParen, "expected '(' after 'let'");
        auto bindings = parseBindings(/*isLoop=*/false);
        expect(TokenKind::RParen, "expected ')'");
        auto inner = parseListCompBody(/*allowParens=*/true);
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
        body->bindings = parseBindings(/*isLoop=*/true);
        if (match(TokenKind::Semicolon)) {
            body->kind = Kind::CFor;
            std::erase_if(body->bindings, [](const auto& b) { return b.first.empty(); });
            body->condition = parseExpr();
            expect(TokenKind::Semicolon, "expected ';' after loop condition");
            body->updates = parseBindings(/*isLoop=*/false);
        }
        expect(TokenKind::RParen, "expected ')' after for-clause");
        body->body = parseListCompBody(/*allowParens=*/true);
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

ListCompBody::Bindings Parser::parseBindings(bool isLoop) {
    ListCompBody::Bindings bindings;
    skipCommas();
    while (!check(TokenKind::RParen) && !check(TokenKind::Semicolon) && !atEnd()) {
        // The name can be a $-variable too, e.g. let($fn = 64) ...
        const SourceLoc loc = peek().loc;
        std::string name;
        if ((check(TokenKind::Ident) || check(TokenKind::SpecialVar)) &&
            peek(1).kind == TokenKind::Equals) {
            name = advance().text;
            advance(); // =
        }
        auto value = parseExpr();
        if (name.empty())
            m_diags.push_back({DiagLevel::Warning, kMissingVariableName, loc, m_filePath});
        // Without a name, for() still runs once per value.
        if (isLoop || !name.empty())
            bindings.emplace_back(std::move(name), std::move(value));
        if (!skipCommas())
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
    skipCommas();
    while (!check(TokenKind::RParen) && !atEnd()) {
        ModuleArg arg;
        // Named argument: ident = expr, or $special = expr (e.g.
        // my_module($fn=64, x=1)) — see the matching FunctionCall comment in
        // parsePrimary for why $special must be accepted here too.
        if ((check(TokenKind::SpecialVar) || isParamNameToken(peek())) &&
            peek(1).kind == TokenKind::Equals) {
            arg.name = advance().text; // ident/$special
            advance();                 // =
        }
        arg.value = parseExpr();
        node.args.push_back(std::move(arg));
        if (!skipCommas()) break;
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
// parseBraceBlock: statements up to (not including) the closing '}' — each
// is either a geometry node or a local assignment (both come back from
// parseNode(), which now handles `name = expr;` as well as geometry).
//
// A bare `{ ... }` among them isn't a scope of its own in OpenSCAD, nor a
// child: its statements belong to the enclosing block.
// ---------------------------------------------------------------------------
std::vector<AstNodePtr> Parser::parseBraceBlock() {
    std::vector<AstNodePtr> children;
    while (!check(TokenKind::RBrace) && !atEnd() && !nestedTooDeeply()) {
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

bool Parser::nestedTooDeeply(std::size_t links) {
    constexpr std::size_t kStackReserve = 64 * 1024;
    constexpr std::size_t kStackPerLink = 1024;
    if (chisel::util::stackLeft() >= kStackReserve + links * kStackPerLink)
        return false;
    addError("code is nested too deeply", peek().loc);
    m_gaveUp = true;
    m_pos = m_tokens.size() - 1;
    return true;
}

void Parser::addError(const std::string& msg, SourceLoc loc) {
    if (m_gaveUp) // what's missing now isn't the script's fault
        return;
    m_diags.push_back({DiagLevel::Error, msg, loc, m_filePath});
}

} // namespace chisel::lang
