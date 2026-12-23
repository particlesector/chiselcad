#pragma once
#include "AST.h"
#include "Diagnostic.h"
#include "Expr.h"
#include "Token.h"
#include <initializer_list>
#include <span>
#include <vector>

namespace chisel::lang {

class Parser {
public:
    explicit Parser(std::vector<Token> tokens, std::string filePath = "");

    ParseResult parse();

    const DiagList& diagnostics() const { return m_diags; }
    bool hasErrors() const;

private:
    // ---- token navigation -------------------------------------------------
    const Token& peek(int offset = 0) const;
    const Token& advance();
    bool check(TokenKind k) const { return peek().kind == k; }
    bool match(TokenKind k);
    const Token& expect(TokenKind k, const char* msg);
    bool atEnd() const { return peek().kind == TokenKind::Eof; }

    // ---- top-level --------------------------------------------------------
    void parseStatement(ParseResult& result);
    void parseSpecialVarAssignment(ParseResult& result);
    void parseAssignment(ParseResult& result);
    void parseInclude(ParseResult& result);

    // ---- geometry nodes ---------------------------------------------------
    AstNodePtr parseNode();
    // The dispatch previously done directly by parseNode(); parseNode() now
    // just consumes a leading # % ! * modifier run (if any) around this.
    AstNodePtr parseNodeInner();
    AstNodePtr parsePrimitive(TokenKind k);
    AstNodePtr parseBoolean(TokenKind k);
    AstNodePtr parseTransform(TokenKind k);
    AstNodePtr parseRender();
    AstNodePtr parseColor();
    AstNodePtr parseIf();
    // isIntersection: true for intersection_for(...) { ... }, which shares
    // for()'s entire grammar and only differs in how CsgEvaluator combines
    // the iterations' results (intersection instead of union).
    AstNodePtr parseFor(bool isIntersection = false);
    AstNodePtr parseModuleCall();
    AstNodePtr parseExtrusion(TokenKind k);
    AstNodePtr parseOffset();
    AstNodePtr parseProjection();
    AstNodePtr parseAssignNode(); // local assignment inside any block: name = expr;

    // ---- module / function definitions ------------------------------------
    void parseModuleDef(ParseResult& result);
    void parseFunctionDef(ParseResult& result);
    // Core parsing shared by the file-scope forms above (which push into
    // ParseResult) and the nested forms below (a module/function definition
    // appearing inside another module's body — see LocalModuleDefStmt/
    // LocalFunctionDefStmt in AST.h). The leading 'module'/'function' keyword
    // must not yet be consumed.
    ModuleDef   parseModuleDefCore();
    FunctionDef parseFunctionDefCore();
    AstNodePtr  parseLocalModuleDef();
    AstNodePtr  parseLocalFunctionDef();

    // ---- let statement ---------------------------------------------------
    // isAssign: true when reached via assign(...) { ... } — the deprecated
    // statement form of let() — so error messages can name the keyword the
    // caller actually wrote instead of always saying "let".
    AstNodePtr parseLetNode(bool isAssign = false);

    // ---- expressions (Pratt parser) --------------------------------------
    ExprPtr parseExpr(int minPrec = 0);
    ExprPtr parseUnary();
    ExprPtr parsePower();       // postfix ['^' unary], right-associative
    ExprPtr parsePostfix();     // handles postfix [idx] after primary
    ExprPtr parsePrimary();
    ExprPtr parseLetExpr();
    template <typename Node>
    ExprPtr parsePrefixCallExpr();          // assert(args) [body] / echo(args) [body]
    ExprPtr parseFunctionLit();             // function(params) expr — a function-literal value
    // One element of a list, or (if inClause) what a comprehension clause
    // applies to: a plain expression, or another clause.
    ListCompBodyPtr parseListCompBody(bool inClause);
    // Whether the tokens from this offset on start a comprehension clause
    // rather than an expression. Only needed after a '('.
    bool startsListCompClause(int offset) const;
    // name = expr, ... — for let() and for list comprehensions. `what` names
    // the variable in error messages.
    ListCompBody::Bindings parseBindings(const char* what);

    // ---- argument helpers ------------------------------------------------
    // positionalNames: the declared parameters that positional arguments
    // fill, in order.
    bool parseParamList(std::unordered_map<std::string, ExprPtr>& params,
                        std::initializer_list<const char*> positionalNames);
    // Warns about arguments that the builtin module `call` doesn't take:
    // positional ones beyond the declared parameters (see parseParamList),
    // and named ones among params that aren't known.
    void warnIgnoredArgs(const Token& call, bool surplus,
                         const std::unordered_map<std::string, ExprPtr>& params,
                         std::initializer_list<std::string_view> known);
    void parseExtrusionParams(std::unordered_map<std::string, ExprPtr>& params);
    // Parses `(arg, name=arg, ...)` up to and including the closing ')' —
    // shared by parsePrimary's `ident(...)` FunctionCall and parsePostfix's
    // `expr(...)` CallExpr, which accept the identical argument grammar
    // (including a call-site `$special=value` override).
    std::vector<FunctionArg> parseCallArgs();

    // ---- child body ------------------------------------------------------
    // isModuleBody: whether module and function definitions are allowed in it.
    std::vector<AstNodePtr> parseBody(bool isModuleBody = false);
    // Statements up to (not including) the closing '}' — shared by parseBody's
    // brace form and parseModuleDef, which also requires a brace block.
    std::vector<AstNodePtr> parseBraceBlock();

    // ---- error recovery --------------------------------------------------
    void synchronize();
    void addError(const std::string& msg, SourceLoc loc);
    void addWarning(const std::string& msg, SourceLoc loc);

    // ---- state ------------------------------------------------------------
    std::vector<Token> m_tokens;
    std::string        m_filePath;
    size_t             m_pos = 0;
    DiagList           m_diags;
    // Whether the statement being parsed is directly in a module's body.
    bool m_inModuleBody = false;
};

} // namespace chisel::lang
