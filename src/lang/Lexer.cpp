#include "Lexer.h"

#include "util/Utf8.h"


#include <cassert>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <unordered_map>
#include <utility>

namespace chisel::lang {

// ---------------------------------------------------------------------------
// Keyword table — maps source text to TokenKind
// ---------------------------------------------------------------------------
// Only genuine OpenSCAD grammar keywords go here. Builtin module/function
// names (cube, sphere, translate, union, offset, ...) are deliberately NOT
// reserved — matching real OpenSCAD, they lex as plain Ident and are
// recognised by name after parsing (see Builtins.h).
// That's what lets a script use `cube`, `scale`, etc. as an
// ordinary variable/parameter name; the two live in separate namespaces
// (variable/function vs. module), same as upstream OpenSCAD.
static const std::unordered_map<std::string_view, TokenKind> kKeywords = {
    {"true", TokenKind::True},
    {"false", TokenKind::False},
    {"if", TokenKind::If},
    {"else", TokenKind::Else},
    {"for", TokenKind::For},
    {"each", TokenKind::Each},
    {"module", TokenKind::Module},
    {"undef", TokenKind::Undef},
    {"function", TokenKind::Function},
    {"let", TokenKind::Let},
    {"include", TokenKind::Include},
    {"use", TokenKind::Use},
};

// ---------------------------------------------------------------------------
// Constructor
// ---------------------------------------------------------------------------
Lexer::Lexer(std::string_view source, std::string filePath, uint32_t fileId)
    : m_source(source), m_filePath(std::move(filePath)), m_fileId(fileId) {}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
std::vector<Token> Lexer::tokenize() {
    std::vector<Token> tokens;
    tokens.reserve(256);

    while (!atEnd()) {
        // Skip whitespace
        char c = peek();
        if (c == ' ' || c == '\t' || c == '\r') {
            advance();
            continue;
        }
        if (c == '\n') {
            advance();
            continue;
        }

        // A non-breaking space, as in code copied from a web page: C2 A0 in UTF-8,
        // or only A0 in Latin-1
        if (c == '\xA0' || (c == '\xC2' && peek(1) == '\xA0')) {
            advance();
            continue;
        }

        // Skip comments
        if (c == '/' && peek(1) == '/') {
            skipLineComment();
            continue;
        }
        if (c == '/' && peek(1) == '*') {
            skipBlockComment();
            continue;
        }

        uint32_t startOffset = static_cast<uint32_t>(m_pos);

        // String literals
        if (c == '"') {
            tokens.push_back(scanString(startOffset));
            continue;
        }

        // A name that starts with a digit
        if (std::isdigit(static_cast<unsigned char>(c)) && nameLength() > numberLength()) {
            Token name = scanIdentOrKeyword(startOffset);
            const std::string msg = "DEPRECATED: Variable names starting with digits ('" +
                                    name.text + "') will be removed in future releases";
            if (std::none_of(m_diags.begin(), m_diags.end(),
                             [&](const Diagnostic& d) { return d.message == msg; }))
                addWarning(msg, name.loc);
            tokens.push_back(std::move(name));
            continue;
        }

        // Numbers: digits or leading dot (e.g. .5)
        if (std::isdigit(static_cast<unsigned char>(c)) ||
            (c == '.' && std::isdigit(static_cast<unsigned char>(peek(1))))) {
            tokens.push_back(scanNumber(startOffset));
            continue;
        }

        // Special variables: $fn $fs $fa
        if (c == '$') {
            tokens.push_back(scanSpecialVar(startOffset));
            continue;
        }

        // Identifiers and keywords
        if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
            Token tok = scanIdentOrKeyword(startOffset);
            TokenKind kind = tok.kind;
            tokens.push_back(std::move(tok));

            // include <path> / use <path>: the path is scanned as a single
            // raw-text token, not the general expression grammar, since it
            // may contain characters ('.', '/') that aren't valid tokens.
            if (kind == TokenKind::Include || kind == TokenKind::Use) {
                // Skip whitespace and comments (both are legal here, same as
                // everywhere else in the grammar) before looking for '<'.
                for (;;) {
                    if (peek() == ' ' || peek() == '\t' || peek() == '\r' || peek() == '\n') {
                        advance();
                    } else if (peek() == '/' && peek(1) == '/') {
                        skipLineComment();
                    } else if (peek() == '/' && peek(1) == '*') {
                        skipBlockComment();
                    } else {
                        break;
                    }
                }
                if (peek() == '<')
                    tokens.push_back(scanAngledPath(static_cast<uint32_t>(m_pos)));
                // else: no '<' follows — leave it for the parser to report
                // "expected '<path>'" so the diagnostic points at the right place.
            }
            continue;
        }

        // Punctuation and operators
        advance();
        switch (c) {
        case '(':
            tokens.push_back(makeToken(TokenKind::LParen, startOffset));
            break;
        case ')':
            tokens.push_back(makeToken(TokenKind::RParen, startOffset));
            break;
        case '{':
            tokens.push_back(makeToken(TokenKind::LBrace, startOffset));
            break;
        case '}':
            tokens.push_back(makeToken(TokenKind::RBrace, startOffset));
            break;
        case '[':
            tokens.push_back(makeToken(TokenKind::LBracket, startOffset));
            break;
        case ']':
            tokens.push_back(makeToken(TokenKind::RBracket, startOffset));
            break;
        case ',':
            tokens.push_back(makeToken(TokenKind::Comma, startOffset));
            break;
        case ';':
            tokens.push_back(makeToken(TokenKind::Semicolon, startOffset));
            break;
        case ':':
            tokens.push_back(makeToken(TokenKind::Colon, startOffset));
            break;
        case '.':
            tokens.push_back(makeToken(TokenKind::Dot, startOffset));
            break;
        case '+':
            tokens.push_back(makeToken(TokenKind::Plus, startOffset));
            break;
        case '-':
            tokens.push_back(makeToken(TokenKind::Minus, startOffset));
            break;
        case '*':
            tokens.push_back(makeToken(TokenKind::Star, startOffset));
            break;
        case '/':
            tokens.push_back(makeToken(TokenKind::Slash, startOffset));
            break;
        case '%':
            tokens.push_back(makeToken(TokenKind::Percent, startOffset));
            break;
        case '^':
            tokens.push_back(makeToken(TokenKind::Caret, startOffset));
            break;
        case '#':
            tokens.push_back(makeToken(TokenKind::Hash, startOffset));
            break;
        case '!':
            if (match('='))
                tokens.push_back(makeToken(TokenKind::BangEqual, startOffset));
            else
                tokens.push_back(makeToken(TokenKind::Bang, startOffset));
            break;
        case '<':
            if (match('='))
                tokens.push_back(makeToken(TokenKind::LessEqual, startOffset));
            else
                tokens.push_back(makeToken(TokenKind::Less, startOffset));
            break;
        case '>':
            if (match('='))
                tokens.push_back(makeToken(TokenKind::GreaterEqual, startOffset));
            else
                tokens.push_back(makeToken(TokenKind::Greater, startOffset));
            break;
        case '=':
            if (match('='))
                tokens.push_back(makeToken(TokenKind::EqualEqual, startOffset));
            else
                tokens.push_back(makeToken(TokenKind::Equals, startOffset));
            break;
        case '?':
            tokens.push_back(makeToken(TokenKind::Question, startOffset));
            break;
        case '&':
            if (match('&'))
                tokens.push_back(makeToken(TokenKind::AmpAmp, startOffset));
            else
                addError("expected '&&'", makeToken(TokenKind::Eof, startOffset).loc);
            break;
        case '|':
            if (match('|'))
                tokens.push_back(makeToken(TokenKind::PipePipe, startOffset));
            else
                addError("expected '||'", makeToken(TokenKind::Eof, startOffset).loc);
            break;
        default:
            addUnexpectedCharacter(startOffset);
            break;
        }
    }

    tokens.push_back(makeToken(TokenKind::Eof, static_cast<uint32_t>(m_pos)));
    return tokens;
}

bool Lexer::hasErrors() const {
    for (const auto& d : m_diags)
        if (d.level == DiagLevel::Error)
            return true;
    return false;
}

// ---------------------------------------------------------------------------
// Source navigation
// ---------------------------------------------------------------------------
char Lexer::peek(int offset) const {
    size_t idx = m_pos + static_cast<size_t>(offset);
    if (idx >= m_source.size())
        return '\0';
    return m_source[idx];
}

char Lexer::advance() {
    char c = m_source[m_pos++];
    if (c == '\n') {
        ++m_line;
        m_col = 0;
    } else {
        ++m_col;
    }
    return c;
}

bool Lexer::match(char expected) {
    if (atEnd() || m_source[m_pos] != expected)
        return false;
    advance();
    return true;
}

// ---------------------------------------------------------------------------
// Token factories
// ---------------------------------------------------------------------------
Token Lexer::makeToken(TokenKind kind, uint32_t startOffset) const {
    // Recompute the column at startOffset by walking back — simple approach
    // for small tokens; the loc stored is the start of the token.
    Token t;
    t.kind = kind;
    t.loc.offset = startOffset;
    t.loc.fileId = m_fileId;
    // Line and col at startOffset: we track current position; for start we
    // need to account for chars consumed since startOffset.
    // We store current line/col which reflects the state *after* consuming.
    // For the token start we subtract the chars consumed in this token.
    // Simpler: store current m_line/m_col BEFORE advancing in each scanner.
    // Here we use a best-effort: the loc reflects where the token begins,
    // captured before advancing in each scan path.
    t.loc.line = m_line;
    t.loc.col =
        (m_col >= (m_pos - startOffset)) ? m_col - static_cast<uint32_t>(m_pos - startOffset) : 0;
    return t;
}

Token Lexer::makeToken(TokenKind kind, uint32_t startOffset, std::string text) const {
    Token t = makeToken(kind, startOffset);
    t.text = std::move(text);
    return t;
}

// ---------------------------------------------------------------------------
// Scanners
// ---------------------------------------------------------------------------
// The length of the letters, digits and underscores from here on.
std::size_t Lexer::nameLength() const {
    int n = 0;
    while (std::isalnum(static_cast<unsigned char>(peek(n))) || peek(n) == '_')
        ++n;
    return static_cast<std::size_t>(n);
}

// The length of the number that starts here.
std::size_t Lexer::numberLength() const {
    int n = 0;
    auto skipDigits = [&] {
        while (std::isdigit(static_cast<unsigned char>(peek(n))))
            ++n;
    };
    skipDigits();

    // Fractional part — OpenSCAD allows a trailing dot with no digits after
    // it (e.g. `3.`), so only require a leading digit before the dot.
    if (peek(n) == '.') {
        ++n;
        skipDigits();
    }

    // Exponent — only with at least one digit, so that a bare 'e'/'-'/'+' isn't
    // silently swallowed into a truncated number.
    if (peek(n) == 'e' || peek(n) == 'E') {
        const int sign = peek(n + 1) == '+' || peek(n + 1) == '-' ? 1 : 0;
        if (std::isdigit(static_cast<unsigned char>(peek(n + 1 + sign)))) {
            n += 1 + sign;
            skipDigits();
        }
    }
    return static_cast<std::size_t>(n);
}

Token Lexer::scanNumber(uint32_t startOffset) {
    // Capture line/col at start
    uint32_t startLine = m_line;
    uint32_t startCol = m_col;

    for (std::size_t n = numberLength(); n > 0; --n)
        advance();

    Token t;
    t.kind = TokenKind::Number;
    t.loc.offset = startOffset;
    t.loc.line = startLine;
    t.loc.col = startCol;
    t.loc.fileId = m_fileId;
    t.text = std::string(m_source.substr(startOffset, m_pos - startOffset));
    return t;
}

Token Lexer::scanIdentOrKeyword(uint32_t startOffset) {
    uint32_t startLine = m_line;
    uint32_t startCol = m_col;

    while (!atEnd() && (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_'))
        advance();

    std::string_view word = m_source.substr(startOffset, m_pos - startOffset);

    TokenKind kind = TokenKind::Ident;
    auto it = kKeywords.find(word);
    if (it != kKeywords.end())
        kind = it->second;

    Token t;
    t.kind = kind;
    t.loc.offset = startOffset;
    t.loc.line = startLine;
    t.loc.col = startCol;
    t.loc.fileId = m_fileId;
    // Store text for identifiers; keywords don't need it but it's harmless
    t.text = std::string(word);
    return t;
}

Token Lexer::scanSpecialVar(uint32_t startOffset) {
    uint32_t startLine = m_line;
    uint32_t startCol = m_col;

    advance(); // consume '$'
    while (!atEnd() && (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_'))
        advance();

    Token t;
    t.kind = TokenKind::SpecialVar;
    t.loc.offset = startOffset;
    t.loc.line = startLine;
    t.loc.col = startCol;
    t.loc.fileId = m_fileId;
    t.text = std::string(m_source.substr(startOffset, m_pos - startOffset));
    return t;
}

Token Lexer::scanString(uint32_t startOffset) {
    uint32_t startLine = m_line;
    uint32_t startCol = m_col;

    advance(); // consume opening '"'
    std::string value;
    while (!atEnd() && peek() != '"') {
        char ch = advance();
        if (ch == '\\') {
            if (atEnd())
                break;
            char esc = advance();
            switch (esc) {
            case '"':
                value += '"';
                break;
            case '\\':
                value += '\\';
                break;
            case 'n':
                value += '\n';
                break;
            case 't':
                value += '\t';
                break;
            case 'r':
                value += '\r';
                break;
            case 'x':
                // Only up to \x7f, so that it's always ASCII.
                if (peek() >= '0' && peek() <= '7')
                    appendHexEscape(value, esc, 2);
                else
                    value += esc;
                break;
            case 'u':
                appendHexEscape(value, esc, 4);
                break;
            case 'U':
                appendHexEscape(value, esc, 6);
                break;
            case '\r': // continues the string on the next line, like '\n'
                if (peek() == '\n')
                    advance();
                else
                    value += esc;
                break;
            case '\n':
                break;
            default:
                value += esc;
                break;
            }
        } else if (ch != '\n' && !(ch == '\r' && peek() == '\n')) {
            value += ch; // a line break is left out, like in OpenSCAD
        }
    }
    if (!atEnd())
        advance(); // consume closing '"'
    else
        addError("unterminated string literal", {startLine, startCol, startOffset, m_fileId});

    Token t;
    t.kind = TokenKind::String;
    t.loc.offset = startOffset;
    t.loc.line = startLine;
    t.loc.col = startCol;
    t.loc.fileId = m_fileId;
    t.text = std::move(value);
    return t;
}

// Reads the hex digits of a \x, \u or \U escape and appends their character.
// If there are too few digits it isn't an escape, and only loses its backslash.
void Lexer::appendHexEscape(std::string& value, char esc, int digits) {
    uint32_t codepoint = 0;
    for (int i = 0; i < digits; ++i) {
        const auto c = static_cast<unsigned char>(peek(i));
        if (!std::isxdigit(c)) {
            value += esc;
            return;
        }
        const int digit = std::isdigit(c) ? c - '0' : std::tolower(c) - 'a' + 10;
        codepoint = codepoint * 16 + static_cast<uint32_t>(digit);
    }
    for (int i = 0; i < digits; ++i)
        advance();

    // Like in OpenSCAD, what isn't a character becomes a space.
    if (codepoint == 0 || !chisel::util::isCharacter(codepoint))
        value += ' ';
    else
        value += chisel::util::encodeUtf8(codepoint);
}

Token Lexer::scanAngledPath(uint32_t startOffset) {
    uint32_t startLine = m_line;
    uint32_t startCol = m_col;

    advance(); // consume '<'
    std::string path;
    while (!atEnd() && peek() != '>' && peek() != '\n')
        path += advance();

    if (peek() == '>') {
        advance();
        if (path.empty())
            addError("empty include/use path — expected a filename between '<' and '>'",
                     {startLine, startCol, startOffset, m_fileId});
    } else {
        addError("unterminated include/use path — expected '>'",
                 {startLine, startCol, startOffset, m_fileId});
    }

    Token t;
    t.kind = TokenKind::AngledPath;
    t.loc.offset = startOffset;
    t.loc.line = startLine;
    t.loc.col = startCol;
    t.loc.fileId = m_fileId;
    t.text = std::move(path);
    return t;
}

void Lexer::skipLineComment() {
    // consume '//'
    advance();
    advance();
    while (!atEnd() && peek() != '\n')
        advance();
}

void Lexer::skipBlockComment() {
    // consume '/*'
    advance();
    advance();
    while (!atEnd()) {
        if (peek() == '*' && peek(1) == '/') {
            advance();
            advance();
            return;
        }
        advance();
    }
    // Unterminated block comment — not a fatal error, just note it
    SourceLoc loc;
    loc.line = m_line;
    loc.col = m_col;
    loc.offset = static_cast<uint32_t>(m_pos);
    loc.fileId = m_fileId;
    addWarning("unterminated block comment", loc);
}

// Reports the character at startOffset, whose first byte is already consumed,
// and skips the rest of it.
void Lexer::addUnexpectedCharacter(uint32_t startOffset) {
    const SourceLoc loc = makeToken(TokenKind::Eof, startOffset).loc;
    std::size_t end = startOffset;
    const uint32_t codepoint = chisel::util::decodeUtf8At(m_source, end);
    while (m_pos < end)
        advance();
    const auto text = std::string(m_source.substr(startOffset, end - startOffset));

    // A malformed character can't be shown. That includes one that's encoded in
    // more bytes than it needs.
    if (!chisel::util::isCharacter(codepoint) || chisel::util::encodeUtf8(codepoint) != text) {
        char hex[3];
        std::snprintf(hex, sizeof hex, "%02X", static_cast<unsigned char>(text[0]));
        addError(std::string("unexpected byte 0x") + hex + " (the file isn't valid UTF-8)", loc);
    } else {
        addError("unexpected character '" + text + "'", loc);
    }
}

void Lexer::addError(const std::string& msg, SourceLoc loc) {
    m_diags.push_back({DiagLevel::Error, msg, loc, m_filePath});
}

void Lexer::addWarning(const std::string& msg, SourceLoc loc) {
    m_diags.push_back({DiagLevel::Warning, msg, loc, m_filePath});
}

} // namespace chisel::lang
