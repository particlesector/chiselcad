#include "lang/Lexer.h"
#include "lang/Token.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>

using Catch::Approx;

using namespace chisel::lang;

// Helper: lex source and return tokens (excluding final Eof)
static std::vector<Token> lex(std::string_view src) {
    Lexer lexer(src);
    auto tokens = lexer.tokenize();
    REQUIRE_FALSE(lexer.hasErrors());
    // Drop the trailing Eof for most tests
    if (!tokens.empty() && tokens.back().kind == TokenKind::Eof)
        tokens.pop_back();
    return tokens;
}

// Helper: lex and return the kinds only
static std::vector<TokenKind> kinds(std::string_view src) {
    auto tokens = lex(src);
    std::vector<TokenKind> ks;
    ks.reserve(tokens.size());
    for (auto& t : tokens)
        ks.push_back(t.kind);
    return ks;
}

// ---------------------------------------------------------------------------
// Primitives — builtin module names are NOT reserved lexer keywords (unlike
// real keywords such as `if`/`module`), so they lex as plain Ident. They're
// recognised by name after parsing (see Builtins.h and Parser:builtin names
// usable as variables in test_parser.cpp).
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:primitive names lex as plain identifiers", "[lexer]") {
    REQUIRE(kinds("cube") == std::vector{TokenKind::Ident});
    REQUIRE(kinds("sphere") == std::vector{TokenKind::Ident});
    REQUIRE(kinds("cylinder") == std::vector{TokenKind::Ident});
}

// ---------------------------------------------------------------------------
// Boolean op names — also plain identifiers, not reserved keywords
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:boolean op names lex as plain identifiers", "[lexer]") {
    REQUIRE(kinds("union") == std::vector{TokenKind::Ident});
    REQUIRE(kinds("difference") == std::vector{TokenKind::Ident});
    REQUIRE(kinds("intersection") == std::vector{TokenKind::Ident});
}

TEST_CASE("Lexer:hull and minkowski names lex as plain identifiers", "[lexer]") {
    REQUIRE(kinds("hull") == std::vector{TokenKind::Ident});
    REQUIRE(kinds("minkowski") == std::vector{TokenKind::Ident});
}

TEST_CASE("Lexer:if and else keywords", "[lexer]") {
    REQUIRE(kinds("if") == std::vector{TokenKind::If});
    REQUIRE(kinds("else") == std::vector{TokenKind::Else});
}

TEST_CASE("Lexer:for keyword and colon", "[lexer]") {
    REQUIRE(kinds("for") == std::vector{TokenKind::For});
    REQUIRE(kinds(":") == std::vector{TokenKind::Colon});
}

TEST_CASE("Lexer:module keyword", "[lexer]") {
    REQUIRE(kinds("module") == std::vector{TokenKind::Module});
}

TEST_CASE("Lexer:module definition header", "[lexer]") {
    // module foo(r, h) {
    auto t = kinds("module foo(r, h) {");
    REQUIRE(t[0] == TokenKind::Module);
    REQUIRE(t[1] == TokenKind::Ident);
    REQUIRE(t[2] == TokenKind::LParen);
    REQUIRE(t[3] == TokenKind::Ident);
    REQUIRE(t[5] == TokenKind::Ident);
    REQUIRE(t[6] == TokenKind::RParen);
}

TEST_CASE("Lexer:for range tokens", "[lexer]") {
    // for (i = [0:5]) → for ( i = [ 0 : 5 ] )
    auto t = kinds("for (i = [0:5])");
    REQUIRE(t[0] == TokenKind::For);
    REQUIRE(t[4] == TokenKind::LBracket);
    REQUIRE(t[5] == TokenKind::Number);
    REQUIRE(t[6] == TokenKind::Colon);
    REQUIRE(t[7] == TokenKind::Number);
}

// ---------------------------------------------------------------------------
// Transform names — also plain identifiers, not reserved keywords
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:transform names lex as plain identifiers", "[lexer]") {
    REQUIRE(kinds("translate") == std::vector{TokenKind::Ident});
    REQUIRE(kinds("rotate") == std::vector{TokenKind::Ident});
    REQUIRE(kinds("scale") == std::vector{TokenKind::Ident});
    REQUIRE(kinds("mirror") == std::vector{TokenKind::Ident});
}

// ---------------------------------------------------------------------------
// Boolean literals
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:boolean literals", "[lexer]") {
    REQUIRE(kinds("true") == std::vector{TokenKind::True});
    REQUIRE(kinds("false") == std::vector{TokenKind::False});
}

// ---------------------------------------------------------------------------
// Numbers
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:integer", "[lexer]") {
    auto t = lex("48");
    REQUIRE(t.size() == 1);
    REQUIRE(t[0].kind == TokenKind::Number);
    REQUIRE(t[0].numberValue() == 48.0);
}

TEST_CASE("Lexer:float", "[lexer]") {
    auto t = lex("3.14");
    REQUIRE(t[0].kind == TokenKind::Number);
    REQUIRE(t[0].numberValue() == Approx(3.14));
}

TEST_CASE("Lexer:leading dot float", "[lexer]") {
    auto t = lex(".5");
    REQUIRE(t[0].kind == TokenKind::Number);
    REQUIRE(t[0].numberValue() == Approx(0.5));
}

TEST_CASE("Lexer:trailing dot float", "[lexer]") {
    auto t = lex("3.");
    REQUIRE(t.size() == 1);
    REQUIRE(t[0].kind == TokenKind::Number);
    REQUIRE(t[0].numberValue() == Approx(3.0));
}

TEST_CASE("Lexer:trailing dot float followed by comma", "[lexer]") {
    auto t = kinds("[3., 1, 1]");
    REQUIRE(t == std::vector{TokenKind::LBracket, TokenKind::Number, TokenKind::Comma,
                             TokenKind::Number, TokenKind::Comma, TokenKind::Number,
                             TokenKind::RBracket});
}

TEST_CASE("Lexer:exponent with digits", "[lexer]") {
    auto t = lex("5e3");
    REQUIRE(t.size() == 1);
    REQUIRE(t[0].kind == TokenKind::Number);
    REQUIRE(t[0].numberValue() == Approx(5000.0));
}

TEST_CASE("Lexer:exponent with signed digits", "[lexer]") {
    auto t = lex("5e+3");
    REQUIRE(t.size() == 1);
    REQUIRE(t[0].numberValue() == Approx(5000.0));
}

TEST_CASE("Lexer:out-of-range numeric literal saturates instead of throwing", "[lexer][bugfix]") {
    // Token::numberValue() used std::stod, which throws std::out_of_range
    // (uncaught -> process abort) for a literal like 1e400 that overflows
    // double range. strtod instead saturates to +/-HUGE_VAL, matching how
    // a real C/C++ number parser (and OpenSCAD's own lexer) handles this —
    // a malformed-but-syntactically-valid literal must never crash the
    // whole process.
    auto t = lex("1e400");
    REQUIRE(t.size() == 1);
    REQUIRE(t[0].kind == TokenKind::Number);
    REQUIRE(std::isinf(t[0].numberValue()));
    REQUIRE(t[0].numberValue() > 0.0);

    auto tNeg = lex("-1e400");
    REQUIRE(std::isinf(tNeg[1].numberValue()));
}

TEST_CASE("Lexer:exponent sign without digits does not eat a following operator", "[lexer]") {
    // Without digits after it, the 'e' isn't an exponent, so this is the name 2e
    // (see #160), a minus and an h. `2e-` used to be read as a number.
    auto t = kinds("2e-h");
    REQUIRE(t == std::vector{TokenKind::Ident, TokenKind::Minus, TokenKind::Ident});
}

TEST_CASE("Lexer:negative number", "[lexer]") {
    // '-' is now always a Minus token; negation is handled by the parser.
    auto t = lex("-1");
    REQUIRE(t.size() == 2);
    REQUIRE(t[0].kind == TokenKind::Minus);
    REQUIRE(t[1].kind == TokenKind::Number);
    REQUIRE(t[1].numberValue() == 1.0);
}

TEST_CASE("Lexer:negative float in vector context", "[lexer]") {
    // As seen in rotate([0, -30, 0]) — produces [ 0 , - 30 , 0 ]
    auto t = lex("[0, -30, 0]");
    REQUIRE(t[1].kind == TokenKind::Number); // 0
    REQUIRE(t[3].kind == TokenKind::Minus);  // - (unary, parsed by the expression parser)
    REQUIRE(t[4].kind == TokenKind::Number); // 30
    REQUIRE(t[4].numberValue() == 30.0);
}

// ---------------------------------------------------------------------------
// Special variables
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:special variables", "[lexer]") {
    auto fn = lex("$fn");
    REQUIRE(fn[0].kind == TokenKind::SpecialVar);
    REQUIRE(fn[0].text == "$fn");

    auto fs = lex("$fs");
    REQUIRE(fs[0].kind == TokenKind::SpecialVar);
    REQUIRE(fs[0].text == "$fs");

    auto fa = lex("$fa");
    REQUIRE(fa[0].kind == TokenKind::SpecialVar);
    REQUIRE(fa[0].text == "$fa");
}

TEST_CASE("Lexer:global $fn assignment", "[lexer]") {
    // $fn = 48;
    auto t = lex("$fn = 48;");
    REQUIRE(t[0].kind == TokenKind::SpecialVar);
    REQUIRE(t[1].kind == TokenKind::Equals);
    REQUIRE(t[2].kind == TokenKind::Number);
    REQUIRE(t[2].numberValue() == 48.0);
    REQUIRE(t[3].kind == TokenKind::Semicolon);
}

// ---------------------------------------------------------------------------
// Punctuation
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:punctuation", "[lexer]") {
    auto t = lex("(){},[];=");
    REQUIRE(t[0].kind == TokenKind::LParen);
    REQUIRE(t[1].kind == TokenKind::RParen);
    REQUIRE(t[2].kind == TokenKind::LBrace);
    REQUIRE(t[3].kind == TokenKind::RBrace);
    REQUIRE(t[4].kind == TokenKind::Comma);
    REQUIRE(t[5].kind == TokenKind::LBracket);
    REQUIRE(t[6].kind == TokenKind::RBracket);
    REQUIRE(t[7].kind == TokenKind::Semicolon);
    REQUIRE(t[8].kind == TokenKind::Equals);
}

// ---------------------------------------------------------------------------
// Comments
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:line comment skipped", "[lexer]") {
    REQUIRE(kinds("// this is a comment\ncube").back() == TokenKind::Ident);
    REQUIRE(kinds("cube // trailing comment") == std::vector{TokenKind::Ident});
}

TEST_CASE("Lexer:block comment skipped", "[lexer]") {
    REQUIRE(kinds("/* comment */ cube") == std::vector{TokenKind::Ident});
    // "cu" and "be" are separate idents — the comment is stripped mid-token
    REQUIRE(kinds("cu/* mid */be") == (std::vector{TokenKind::Ident, TokenKind::Ident}));
}

TEST_CASE("Lexer:unterminated block comment is a warning, not an error", "[lexer]") {
    Lexer lexer("cube /* never closed");
    lexer.tokenize();
    REQUIRE_FALSE(lexer.hasErrors());
    REQUIRE(lexer.diagnostics().size() == 1);
    REQUIRE(lexer.diagnostics()[0].level == DiagLevel::Warning);
}

// ---------------------------------------------------------------------------
// Identifiers (unrecognised words)
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:unknown identifier", "[lexer]") {
    auto t = lex("center");
    REQUIRE(t[0].kind == TokenKind::Ident);
    REQUIRE(t[0].text == "center");
}

// ---------------------------------------------------------------------------
// Source locations
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:source location line tracking", "[lexer]") {
    auto t = lex("cube\nsphere");
    REQUIRE(t[0].loc.line == 0);
    REQUIRE(t[1].loc.line == 1);
}

TEST_CASE("Lexer:source location column tracking", "[lexer]") {
    auto t = lex("cube sphere");
    REQUIRE(t[0].loc.col == 0);
    REQUIRE(t[1].loc.col == 5);
}

// ---------------------------------------------------------------------------
// Real snippet from chiselcad_test.scad
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:translate + cube call", "[lexer]") {
    // translate([0, 0, 0]) cube([10, 10, 10]);
    auto t = lex("translate([0, 0, 0])\n    cube([10, 10, 10]);");
    REQUIRE(t[0].kind == TokenKind::Ident);
    REQUIRE(t[1].kind == TokenKind::LParen);
    REQUIRE(t[2].kind == TokenKind::LBracket);
    REQUIRE(t[3].kind == TokenKind::Number);
    REQUIRE(t[3].numberValue() == 0.0);
}

TEST_CASE("Lexer:difference block header", "[lexer]") {
    // difference() {
    REQUIRE(kinds("difference() {") == std::vector{
                                           TokenKind::Ident,
                                           TokenKind::LParen,
                                           TokenKind::RParen,
                                           TokenKind::LBrace,
                                       });
}

TEST_CASE("Lexer:cylinder with named params", "[lexer]") {
    // cylinder(h = 10, r = 5, center = true)
    auto t = lex("cylinder(h = 10, r = 5, center = true)");
    REQUIRE(t[0].kind == TokenKind::Ident);
    REQUIRE(t[2].kind == TokenKind::Ident); // h
    REQUIRE(t[2].text == "h");
    REQUIRE(t[3].kind == TokenKind::Equals);
    REQUIRE(t[4].kind == TokenKind::Number);
    REQUIRE(t[4].numberValue() == 10.0);
}

TEST_CASE("Lexer:$fn per-primitive override", "[lexer]") {
    // sphere(r = 5, $fn = 8)
    // indices: 0=sphere 1=( 2=r 3== 4=5 5=, 6=$fn 7== 8=8 9=)
    auto t = lex("sphere(r = 5, $fn = 8)");
    REQUIRE(t[0].kind == TokenKind::Ident);
    REQUIRE(t[6].kind == TokenKind::SpecialVar);
    REQUIRE(t[6].text == "$fn");
    REQUIRE(t[8].numberValue() == 8.0);
}

TEST_CASE("Lexer:empty union (edge case from test file)", "[lexer]") {
    // union() {};
    REQUIRE(kinds("union() {};") == std::vector{
                                        TokenKind::Ident,
                                        TokenKind::LParen,
                                        TokenKind::RParen,
                                        TokenKind::LBrace,
                                        TokenKind::RBrace,
                                        TokenKind::Semicolon,
                                    });
}

TEST_CASE("Lexer:Eof token is always last", "[lexer]") {
    Lexer lexer("cube");
    auto tokens = lexer.tokenize();
    REQUIRE(tokens.back().kind == TokenKind::Eof);
}

// ---------------------------------------------------------------------------
// 2-D primitives and extrusion names (Tier 4) — also plain identifiers
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:2D primitive names lex as plain identifiers", "[lexer]") {
    REQUIRE(kinds("square") == std::vector{TokenKind::Ident});
    REQUIRE(kinds("circle") == std::vector{TokenKind::Ident});
    REQUIRE(kinds("polygon") == std::vector{TokenKind::Ident});
}

TEST_CASE("Lexer:extrusion names lex as plain identifiers", "[lexer]") {
    REQUIRE(kinds("linear_extrude") == std::vector{TokenKind::Ident});
    REQUIRE(kinds("rotate_extrude") == std::vector{TokenKind::Ident});
}

TEST_CASE("Lexer:linear_extrude with underscores tokenizes as a single identifier", "[lexer]") {
    auto t = lex("linear_extrude(height=10)");
    REQUIRE(t[0].kind == TokenKind::Ident);
    REQUIRE(t[0].text == "linear_extrude");
}

// ---------------------------------------------------------------------------
// Tier B: string literals
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:string literal basic", "[lexer][tier-b]") {
    auto t = lex("\"hello\"");
    REQUIRE(t.size() == 1);
    REQUIRE(t[0].kind == TokenKind::String);
    REQUIRE(t[0].text == "hello");
}

TEST_CASE("Lexer:string literal empty", "[lexer][tier-b]") {
    auto t = lex("\"\"");
    REQUIRE(t.size() == 1);
    REQUIRE(t[0].kind == TokenKind::String);
    REQUIRE(t[0].text.empty());
}

TEST_CASE("Lexer:string escape sequences", "[lexer][tier-b]") {
    auto t = lex("\"a\\\"b\\\\c\"");
    REQUIRE(t.size() == 1);
    REQUIRE(t[0].kind == TokenKind::String);
    REQUIRE(t[0].text == "a\"b\\c");
}

TEST_CASE("Lexer:string in assignment context", "[lexer][tier-b]") {
    auto t = kinds("s = \"world\";");
    REQUIRE(t[0] == TokenKind::Ident);
    REQUIRE(t[1] == TokenKind::Equals);
    REQUIRE(t[2] == TokenKind::String);
    REQUIRE(t[3] == TokenKind::Semicolon);
}

// ---------------------------------------------------------------------------
// Tier E: include<>/use<>
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:include with angled path", "[lexer][tier-e]") {
    auto t = lex("include <shapes.scad>");
    REQUIRE(t.size() == 2);
    REQUIRE(t[0].kind == TokenKind::Include);
    REQUIRE(t[1].kind == TokenKind::AngledPath);
    REQUIRE(t[1].text == "shapes.scad");
}

TEST_CASE("Lexer:use with angled path", "[lexer][tier-e]") {
    auto t = lex("use <lib/helpers.scad>");
    REQUIRE(t.size() == 2);
    REQUIRE(t[0].kind == TokenKind::Use);
    REQUIRE(t[1].kind == TokenKind::AngledPath);
    REQUIRE(t[1].text == "lib/helpers.scad");
}

TEST_CASE("Lexer:include path is not tokenized as expression operators", "[lexer][tier-e]") {
    // A naive lexer would see '<', 'shapes', '.', 'scad', '>' as separate
    // tokens (Less, Ident, ..., Greater). The angled-path scanner must
    // intercept it right after the Include/Use keyword instead.
    auto t = kinds("include <a.scad>");
    REQUIRE(t == std::vector{TokenKind::Include, TokenKind::AngledPath});
}

TEST_CASE("Lexer:unterminated angled path is a lex error", "[lexer][tier-e]") {
    Lexer lexer("include <a.scad");
    lexer.tokenize();
    REQUIRE(lexer.hasErrors());
}

TEST_CASE("Lexer:empty angled path is a lex error", "[lexer][tier-e]") {
    Lexer lexer("include <>");
    auto tokens = lexer.tokenize();
    REQUIRE(lexer.hasErrors());
    // Still emits a (empty-text) AngledPath token so the parser doesn't
    // additionally report "expected '<path>'" on top of the lexer's error.
    REQUIRE(tokens[1].kind == TokenKind::AngledPath);
    REQUIRE(tokens[1].text.empty());
}

TEST_CASE("Lexer:line comment between include and path is skipped", "[lexer][tier-e]") {
    auto t = lex("include // why\n<a.scad>");
    REQUIRE(t.size() == 2);
    REQUIRE(t[0].kind == TokenKind::Include);
    REQUIRE(t[1].kind == TokenKind::AngledPath);
    REQUIRE(t[1].text == "a.scad");
}

TEST_CASE("Lexer:block comment between use and path is skipped", "[lexer][tier-e]") {
    auto t = lex("use /* note */ <a.scad>");
    REQUIRE(t.size() == 2);
    REQUIRE(t[0].kind == TokenKind::Use);
    REQUIRE(t[1].kind == TokenKind::AngledPath);
    REQUIRE(t[1].text == "a.scad");
}

// ---------------------------------------------------------------------------
// v3 Phase 2: CSG modifier characters (# % ! *)
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:hash tokenizes as its own kind", "[lexer]") {
    REQUIRE(kinds("#") == std::vector{TokenKind::Hash});
    REQUIRE(kinds("#cube();") == std::vector{
                                     TokenKind::Hash,
                                     TokenKind::Ident,
                                     TokenKind::LParen,
                                     TokenKind::RParen,
                                     TokenKind::Semicolon,
                                 });
}

TEST_CASE("Lexer:percent/star/bang keep their existing operator token kinds", "[lexer]") {
    // These aren't new tokens — the Parser reinterprets Percent/Star/Bang as
    // modifiers only when found in statement-start position.
    REQUIRE(kinds("%cube();") == std::vector{
                                     TokenKind::Percent,
                                     TokenKind::Ident,
                                     TokenKind::LParen,
                                     TokenKind::RParen,
                                     TokenKind::Semicolon,
                                 });
    REQUIRE(kinds("*cube();") == std::vector{
                                     TokenKind::Star,
                                     TokenKind::Ident,
                                     TokenKind::LParen,
                                     TokenKind::RParen,
                                     TokenKind::Semicolon,
                                 });
    REQUIRE(kinds("!cube();") == std::vector{
                                     TokenKind::Bang,
                                     TokenKind::Ident,
                                     TokenKind::LParen,
                                     TokenKind::RParen,
                                     TokenKind::Semicolon,
                                 });
}

TEST_CASE("Lexer:stacked modifier characters", "[lexer]") {
    REQUIRE(kinds("#!cube();") == std::vector{
                                      TokenKind::Hash,
                                      TokenKind::Bang,
                                      TokenKind::Ident,
                                      TokenKind::LParen,
                                      TokenKind::RParen,
                                      TokenKind::Semicolon,
                                  });
}

// ---------------------------------------------------------------------------
// fileId — every token, regardless of which scanner produced it, must carry
// the fileId the Lexer was constructed with (v3 Phase 4: per-file
// diagnostics for code reached via include/use rely on this). scanNumber,
// scanIdentOrKeyword, scanSpecialVar, scanString, and scanAngledPath each
// build their own Token rather than going through makeToken(), so this
// exercises all five directly — a regression here previously left the
// fileId at 0 (single-char-punctuation tokens, built via makeToken(), were
// unaffected, which is why it only showed up on identifiers/keywords/
// numbers/strings/special-vars/angled-paths).
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:every token kind carries the constructor-supplied fileId", "[lexer]") {
    Lexer lexer(R"(include <lib.scad>
x = 3.14;
$fn = 8;
s = "hi";
cube(x);)",
                "whatever.scad", /*fileId=*/7);
    auto tokens = lexer.tokenize();
    REQUIRE_FALSE(lexer.hasErrors());
    for (const auto& t : tokens) {
        INFO("token text='" << t.text << "' kind=" << static_cast<int>(t.kind));
        REQUIRE(t.loc.fileId == 7);
    }
}

TEST_CASE("Lexer:unexpected characters are reported whole", "[lexer][issue148]") {
    auto messages = [](std::string_view src) {
        Lexer lexer(src);
        lexer.tokenize();
        std::vector<std::string> out;
        for (const auto& d : lexer.diagnostics())
            out.push_back(d.message);
        return out;
    };
    using Messages = std::vector<std::string>;
    CHECK(messages("a ~ b") == Messages{"unexpected character '~'"});
    CHECK(messages("é") == Messages{"unexpected character 'é'"});
    CHECK(messages("x = 1; €😀") ==
          Messages{"unexpected character '€'", "unexpected character '😀'"});
    CHECK(messages("\xE9 1") == Messages{"unexpected byte 0xE9 (the file isn't valid UTF-8)"});
    // A surrogate, an overlong form, and a number beyond the last codepoint.
    CHECK(messages("\xED\xA0\x80") ==
          Messages{"unexpected byte 0xED (the file isn't valid UTF-8)"});
    CHECK(messages("\xC0\x80") == Messages{"unexpected byte 0xC0 (the file isn't valid UTF-8)"});
    CHECK(messages("\xF7\xBF\xBF\xBF") ==
          Messages{"unexpected byte 0xF7 (the file isn't valid UTF-8)"});
    CHECK(messages("// \xE9\n1").empty());
    // Non-breaking spaces, in UTF-8 and Latin-1.
    CHECK(messages("a\xC2\xA0=\xC2\xA0 1;").empty());
    CHECK(messages("a\xA0= 1;").empty());
}

// Every result below was checked against OpenSCAD 2021.01.
TEST_CASE("Lexer:hexadecimal string escapes", "[lexer][issue150]") {
    auto text = [](std::string_view src) {
        auto tokens = lex(src);
        REQUIRE(tokens.size() == 1);
        return tokens[0].text;
    };
    CHECK(text(R"("\x41\x4a\x4A\x7f")") == "AJJ\x7f");
    CHECK(text(R"("\x4aa")") == "Ja");
    CHECK(text(R"("\u00e9\u2191")") == "\xC3\xA9\xE2\x86\x91");
    CHECK(text(R"("\U01f600\U000041")") == "\xF0\x9F\x98\x80" "A");
    // Not escapes: too few digits, too high for \x, or unknown.
    CHECK(text(R"("\x4z\x80\u21\U1f600\X41\q")") == "x4zx80u21U1f600X41q");
    // Not characters.
    CHECK(text(R"("\x00|\u0000|\ud83d|\U110000")") == " | | | ");
    CHECK(text("\"a\\\nb\"") == "ab");
    // OpenSCAD on Linux leaves a \r here, which is no use to anyone.
    CHECK(text("\"a\\\r\nb\"") == "ab");
    CHECK(text("\"a\\\rb\"") == "a\rb");
    // A line break is left out even without a backslash.
    CHECK(text("\"a\nb\r\nc\"") == "abc");
    CHECK(text(R"("\\x41")") == "\\x41");
}

// ---------------------------------------------------------------------------
// Names that start with a digit (#160). As in OpenSCAD 2021.01, but the warning
// is from later versions.
// ---------------------------------------------------------------------------
TEST_CASE("Lexer:names may start with a digit", "[lexer][issue160]") {
    for (const char* name : {"8a", "2x", "8bit_char", "1e", "1e3x", "0x10", "1_000", "3_"}) {
        INFO(name);
        Lexer lexer(name);
        const auto t = lexer.tokenize();
        REQUIRE(t.size() == 2);
        CHECK(t[0].kind == TokenKind::Ident);
        CHECK(t[0].text == name);
        CHECK_FALSE(lexer.hasErrors());
        REQUIRE(lexer.diagnostics().size() == 1);
        CHECK(lexer.diagnostics()[0].message ==
              std::string("DEPRECATED: Variable names starting with digits ('") + name +
                  "') will be removed in future releases");
    }

    Lexer repeated("8a + 8a");
    repeated.tokenize();
    CHECK(repeated.diagnostics().size() == 1);
}

TEST_CASE("Lexer:numbers are still numbers", "[lexer][issue160]") {
    for (const char* number : {"8", "007", "1e3", "1E+3", "1e-3", "1.", "1.5", "1.e2", ".5",
                               ".5e1"}) {
        INFO(number);
        Lexer lexer(number);
        const auto t = lexer.tokenize();
        REQUIRE(t.size() == 2);
        CHECK(t[0].kind == TokenKind::Number);
        CHECK(t[0].text == number);
        CHECK(lexer.diagnostics().empty());
    }
    // Two tokens each, and so a syntax error later on
    for (const char* src : {"1.5x", "1e-3x", ".5e", "1.x"}) {
        INFO(src);
        const auto t = lex(src);
        REQUIRE(t.size() == 2);
        CHECK(t[0].kind == TokenKind::Number);
        CHECK(t[1].kind == TokenKind::Ident);
    }
}
