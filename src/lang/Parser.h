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

    // Parses a script that doesn't depend on any other file.
    ParseResult parse();

    // The same without telling builtin modules from user-defined ones. The
    // caller must call resolveBuiltins() (see Builtins.h) once it has added
    // the content of the files that this one includes or uses.
    ParseResult parseUnresolved();

    const DiagList& diagnostics() const { return m_diags; }
    bool hasErrors() const;

private:
    // ---- token navigation -------------------------------------------------
    const Token& peek(int offset = 0) const;
    const Token& advance();
    bool check(TokenKind k) const { return peek().kind == k; }
    bool match(TokenKind k);
    bool skipCommas(); // any number of them; returns whether there were any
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
    AstNodePtr parseIf();
    AstNodePtr parseFor();
    AstNodePtr parseModuleCall();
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
    AstNodePtr parseLetNode();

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
    // One element of a list, or what a comprehension clause applies to: a plain
    // expression, or another clause, which can be in parentheses if allowParens.
    ListCompBodyPtr parseListCompBody(bool allowParens);
    // Whether the tokens from this offset on start a comprehension clause
    // rather than an expression. Only needed after a '('.
    bool startsListCompClause(int offset) const;
    // name = expr, ... — for let(), for() and list comprehensions. A value
    // without a name gives a warning; it's only kept, with an empty name, for a
    // loop.
    ListCompBody::Bindings parseBindings(bool isLoop);

    // ---- argument helpers ------------------------------------------------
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
    // Whether there's too little stack left to go on, for the functions that call
    // themselves. If so, it reports that once and skips the rest of the file. `links`
    // is how many operators have been chained by a loop, as in 1 + 1 + 1: parsing them
    // takes no stack, but evaluating and freeing the resulting tree does.
    bool nestedTooDeeply(std::size_t links = 0);

    // ---- state ------------------------------------------------------------
    std::vector<Token> m_tokens;
    std::string        m_filePath;
    size_t             m_pos = 0;
    DiagList           m_diags;
    // Whether the statement being parsed is directly in a module's body.
    bool m_inModuleBody = false;
    bool m_gaveUp = false; // see nestedTooDeeply()
};

} // namespace chisel::lang
