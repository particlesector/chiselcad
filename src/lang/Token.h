#pragma once
#include <cstdint>
#include <cstdlib>
#include <string>

namespace chisel::lang {

// ---------------------------------------------------------------------------
// SourceLoc — zero-based line/column + byte offset into the source string
// ---------------------------------------------------------------------------
struct SourceLoc {
    uint32_t line = 0;   // 0-based
    uint32_t col = 0;    // 0-based
    uint32_t offset = 0; // byte offset from start of source
    // Index into the file table a Lexer/Parser pair was constructed with
    // (see SourceLoader.h's LoadedSource::files) — identifies which physical
    // file this location is in once include<>/use<> have spliced multiple
    // files' AST nodes into one merged ParseResult. 0 is both "unset" and
    // (by construction — SourceLoader assigns the root file id 0 first) the
    // root file, so a default-constructed SourceLoc still resolves sensibly.
    uint32_t fileId = 0;

    bool operator==(const SourceLoc&) const = default;
};

// ---------------------------------------------------------------------------
// TokenKind
// ---------------------------------------------------------------------------
enum class TokenKind : uint8_t {
    // Literals
    Number, // 3.14  .5  1e3
    String, // "hello"
    True,   // true
    False,  // false

    // Identifiers / special variables
    Ident,      // any unrecognised identifier — also every builtin module/
                // function name below (Cube, Translate, ...): unlike real
                // keywords, the Lexer never emits those kinds. They exist
                // purely as internal tags the Parser assigns by name lookup
                // (see kBuiltinNodeNames in Parser.cpp) when it recognises a
                // builtin construct at statement-start position, so that a
                // script remains free to use e.g. `cube` or `scale` as an
                // ordinary variable/parameter name — matching real OpenSCAD,
                // where builtins and variables live in separate namespaces.
    SpecialVar, // $fn  $fs  $fa

    // Primitives (see Ident above — not a Lexer-level keyword)
    Cube,
    Sphere,
    Cylinder,

    // Booleans (see Ident above — not a Lexer-level keyword)
    Union,
    Difference,
    Intersection,
    Hull,
    Minkowski,

    // Transforms (see Ident above — not a Lexer-level keyword)
    Translate,
    Rotate,
    Scale,
    Mirror,
    Multmatrix,
    Render,
    Color,

    // Control flow / definitions — genuine reserved keywords
    If,       // if
    Else,     // else
    For,      // for
    Each,     // each
    Module,   // module
    Function, // function
    Let,      // let

    // File inclusion — genuine reserved keywords
    Include,    // include
    Use,        // use
    AngledPath, // <path/to/file.scad> — raw text scanned right after Include/Use

    // Literals
    Undef, // undef — genuine reserved keyword

    // 2-D primitives (see Ident above — not a Lexer-level keyword)
    Square,
    Circle,
    Polygon,
    // Extrusion operations (see Ident above — not a Lexer-level keyword)
    LinearExtrude,
    RotateExtrude,
    // 2-D → 2-D operations (see Ident above — not a Lexer-level keyword)
    Offset,
    // 3-D → 2-D operations (see Ident above — not a Lexer-level keyword)
    Projection,

    // intersection_for(i = ...) { ... } — a for() variant that intersects
    // its iterations instead of unioning them; assign(x = ...) { ... } — the
    // deprecated statement form of let(). Neither is a Lexer-level keyword,
    // same as the other builtins above.
    IntersectionFor,
    Assign,

    // Range separator
    Colon, // :

    // Vector/range member access: v.x, v.xyz, range.begin
    Dot, // .

    // Arithmetic operators
    Plus,    // +
    Minus,   // -
    Star,    // *
    Slash,   // /
    Percent, // %
    Caret,   // ^

    // CSG modifier prefix — only '#' needs its own token; '%'/'*'/'!' above
    // double as this when the Parser finds them in statement-start position
    // (see Modifier in AST.h).
    Hash, // #

    // Comparison / equality
    EqualEqual,   // ==
    BangEqual,    // !=
    Less,         // <
    LessEqual,    // <=
    Greater,      // >
    GreaterEqual, // >=

    // Logical / ternary
    Bang,     // !
    AmpAmp,   // &&
    PipePipe, // ||
    Question, // ?

    // Punctuation
    LParen,    // (
    RParen,    // )
    LBrace,    // {
    RBrace,    // }
    LBracket,  // [
    RBracket,  // ]
    Comma,     // ,
    Semicolon, // ;
    Equals,    // =

    // End of file
    Eof,
};

// ---------------------------------------------------------------------------
// Token
// ---------------------------------------------------------------------------
struct Token {
    TokenKind kind;
    SourceLoc loc;
    std::string text; // raw source text of the token (number digits, ident name, etc.)

    // Convenience: return numeric value for Number tokens. Uses strtod
    // rather than std::stod: a literal outside double range (e.g. 1e400)
    // must saturate to +/-HUGE_VAL like real OpenSCAD's own lexer, not throw
    // std::out_of_range and crash the whole process.
    double numberValue() const { return std::strtod(text.c_str(), nullptr); }
};

} // namespace chisel::lang
