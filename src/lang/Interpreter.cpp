#include "Interpreter.h"

#include "DegreeTrig.h"
#include "import/DxfLoader.h"
#include "util/Numeric.h"
#include "util/PathUtf8.h"
#include "util/Stack.h"
#include "util/Utf8.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <compare>
#include <cstdint>
#include <limits>
#include <optional>
#include <random>
#include <string_view>
#include <unordered_map>

static constexpr double kPi = 3.14159265358979323846;

namespace chisel::lang {

using chisel::util::decodeUtf8At;
using chisel::util::encodeUtf8;
using chisel::util::isCharacter;
using chisel::util::saturate;

// ---------------------------------------------------------------------------
// UTF-8 helpers backing len()/indexing on strings: OpenSCAD counts and indexes
// strings by Unicode codepoint, not by byte like std::string.
// ---------------------------------------------------------------------------
namespace {

// Number of Unicode codepoints in a UTF-8 string (OpenSCAD's len()/string
// indexing unit), not the byte count std::string::size() would give.
std::size_t utf8Length(const std::string& s) {
    std::size_t count = 0;
    std::size_t i = 0;
    while (i < s.size()) {
        decodeUtf8At(s, i);
        ++count;
    }
    return count;
}

// Returns the codepointIdx-th character (as its own UTF-8-encoded
// substring), or an empty string if out of range.
std::string utf8CharAt(const std::string& s, std::size_t codepointIdx) {
    std::size_t i = 0;
    std::size_t idx = 0;
    while (i < s.size()) {
        std::size_t start = i;
        decodeUtf8At(s, i);
        if (idx == codepointIdx) return s.substr(start, i - start);
        ++idx;
    }
    return {};
}

// Thrown by the functions below that go through nested lists, which may be nested
// too deeply for the stack: `function f(n, a = []) = n == 0 ? a : f(n - 1, [a]);`
// Interpreter turns it into an abort.
struct NestedTooDeeply {};
constexpr const char* kListNestedTooDeeply = "List is nested too deeply";
} // namespace

// More than enough for whatever runs until the next check of the stack. OpenSCAD
// keeps the same amount in reserve.
static constexpr std::size_t kStackReserve = 128 * 1024;

static void checkNesting() {
    if (chisel::util::stackLeft() < kStackReserve / 2) // evaluate() has left all of it
        throw NestedTooDeeply{};
}

// A number as echo() and str() print it: with six significant digits, and in full
// from 0.00001 up to 999999. The same as OpenSCAD 2021.01.
static std::string formatNumber(double n) {
    if (std::isnan(n))
        return "nan";
    if (std::isinf(n))
        return n < 0 ? "-inf" : "inf";
    if (n == 0.0)
        return "0"; // also for -0

    constexpr int kDigits = 6;
    // "d.ddde+dd", with that many decimals
    auto scientific = [](double v, int decimals) {
        std::array<char, 64> buf;
        const auto end = std::to_chars(buf.data(), buf.data() + buf.size(), v,
                                       std::chars_format::scientific, decimals);
        return std::string(buf.data(), end.ptr);
    };
    // OpenSCAD rounds a number exactly half-way between two others away from zero,
    // but to_chars() to the even one: 123456.5 becomes 123457, not 123456.
    std::string text = scientific(std::abs(n), 40);
    const std::string_view rest = std::string_view(text).substr(kDigits + 1, 41 - kDigits);
    double rounded = std::abs(n);
    if (rest[0] == '5' && rest.find_first_not_of('0', 1) == std::string_view::npos)
        rounded = std::nextafter(rounded, std::numeric_limits<double>::infinity());
    text = scientific(rounded, kDigits - 1);

    const std::size_t e = text.find('e');
    const int exponent = std::stoi(text.substr(e + 1));
    std::string digits = text.substr(0, 1) + text.substr(2, e - 2);
    digits.erase(digits.find_last_not_of('0') + 1);

    std::string out = n < 0 ? "-" : "";
    if (exponent < -5 || exponent >= kDigits) {
        out += digits.substr(0, 1);
        if (digits.size() > 1)
            out += "." + digits.substr(1);
        return out + (exponent < 0 ? "e-" : "e+") + std::to_string(std::abs(exponent));
    }
    if (exponent < 0)
        return out + "0." + std::string(static_cast<std::size_t>(-exponent - 1), '0') + digits;
    const std::size_t whole = static_cast<std::size_t>(exponent) + 1;
    if (digits.size() <= whole)
        return out + digits + std::string(whole - digits.size(), '0');
    return out + digits.substr(0, whole) + "." + digits.substr(whole);
}

// ---------------------------------------------------------------------------
// Expressions, as echo() prints the body of a function literal. The format is
// OpenSCAD 2021.01's: every operator with two or three operands is in parentheses.
// ---------------------------------------------------------------------------
static std::string formatExpr(const ExprNode& expr);

// "x, y = 2": works for arguments, parameters and the bindings of a let or for.
template <typename List, typename NameOf, typename ValueOf>
static std::string formatList(const List& list, NameOf nameOf, ValueOf valueOf) {
    std::string s;
    for (const auto& item : list) {
        if (!s.empty())
            s += ", ";
        const std::string& name = nameOf(item);
        const ExprPtr& value = valueOf(item);
        s += name;
        if (value)
            s += (name.empty() ? "" : " = ") + formatExpr(*value);
    }
    return s;
}

static std::string formatArgs(const std::vector<FunctionArg>& args) {
    return "(" +
           formatList(
               args, [](const auto& a) -> auto& { return a.name; },
               [](const auto& a) -> auto& { return a.value; }) +
           ")";
}

static std::string formatBindings(const ListCompBody::Bindings& bindings) {
    return formatList(
        bindings, [](const auto& b) -> auto& { return b.first; },
        [](const auto& b) -> auto& { return b.second; });
}

static std::string formatFunction(const FunctionLit& fn) {
    return "function(" +
           formatList(
               fn.params, [](const auto& p) -> auto& { return p.name; },
               [](const auto& p) -> auto& { return p.defaultVal; }) +
           ") " + formatExpr(*fn.body);
}

static std::string formatListComp(const ListCompBody& body) {
    checkNesting();
    using Kind = ListCompBody::Kind;
    switch (body.kind) {
    case Kind::Expr:
        return formatExpr(*body.expr);
    case Kind::Each:
        return "each (" + formatListComp(*body.body) + ")";
    case Kind::If:
        return "if(" + formatExpr(*body.condition) + ") (" + formatListComp(*body.thenBody) + ")" +
               (body.elseBody ? " else (" + formatListComp(*body.elseBody) + ")" : "");
    case Kind::Let:
        return "let(" + formatBindings(body.bindings) + ") (" + formatListComp(*body.body) + ")";
    case Kind::For:
        return "for(" + formatBindings(body.bindings) + ") (" + formatListComp(*body.body) + ")";
    case Kind::CFor:
        return "for(" + formatBindings(body.bindings) + ";" + formatExpr(*body.condition) + ";" +
               formatBindings(body.updates) + ") " + formatListComp(*body.body);
    }
    return {};
}

static const char* operatorText(BinaryExpr::Op op) {
    using Op = BinaryExpr::Op;
    switch (op) {
    case Op::Add:
        return "+";
    case Op::Sub:
        return "-";
    case Op::Mul:
        return "*";
    case Op::Div:
        return "/";
    case Op::Mod:
        return "%";
    case Op::Pow:
        return "^";
    case Op::Eq:
        return "==";
    case Op::Ne:
        return "!=";
    case Op::Lt:
        return "<";
    case Op::Le:
        return "<=";
    case Op::Gt:
        return ">";
    case Op::Ge:
        return ">=";
    case Op::And:
        return "&&";
    case Op::Or:
        return "||";
    }
    return "?";
}

static std::string formatExpr(const ExprNode& expr) {
    checkNesting();
    return std::visit(
        [](const auto& n) -> std::string {
            using T = std::decay_t<decltype(n)>;
            if constexpr (std::is_same_v<T, NumberLit>) {
                return formatNumber(n.value);
            } else if constexpr (std::is_same_v<T, BoolLit>) {
                return n.value ? "true" : "false";
            } else if constexpr (std::is_same_v<T, UndefLit>) {
                return "undef";
            } else if constexpr (std::is_same_v<T, StringLit>) {
                // As it's written in the script
                std::string s = "\"";
                for (const char c : n.value) {
                    switch (c) {
                    case '\n':
                        s += "\\n";
                        break;
                    case '\t':
                        s += "\\t";
                        break;
                    case '\r':
                        s += "\\r";
                        break;
                    case '"':
                    case '\\':
                        s += '\\';
                        [[fallthrough]];
                    default:
                        s += c;
                    }
                }
                return s + "\"";
            } else if constexpr (std::is_same_v<T, VectorLit>) {
                std::string s = "[";
                for (const VectorElem& e : n.elements) {
                    if (s.size() > 1)
                        s += ", ";
                    // toVectorElem() in Parser.cpp makes an `each` of any clause.
                    const auto* clause = std::get_if<ListCompExpr>(e.value.get());
                    if (e.isEach && clause)
                        s += formatListComp(*clause->body);
                    else
                        s +=
                            e.isEach ? "each (" + formatExpr(*e.value) + ")" : formatExpr(*e.value);
                }
                return s + "]";
            } else if constexpr (std::is_same_v<T, ListCompExpr>) {
                return "[" + formatListComp(*n.body) + "]";
            } else if constexpr (std::is_same_v<T, VarRef>) {
                return n.name;
            } else if constexpr (std::is_same_v<T, BinaryExpr>) {
                return "(" + formatExpr(*n.left) + " " + operatorText(n.op) + " " +
                       formatExpr(*n.right) + ")";
            } else if constexpr (std::is_same_v<T, UnaryExpr>) {
                return (n.op == UnaryExpr::Op::Neg ? "-" : "!") + formatExpr(*n.operand);
            } else if constexpr (std::is_same_v<T, TernaryExpr>) {
                return "(" + formatExpr(*n.condition) + " ? " + formatExpr(*n.then) + " : " +
                       formatExpr(*n.else_) + ")";
            } else if constexpr (std::is_same_v<T, IndexExpr>) {
                return formatExpr(*n.target) + "[" + formatExpr(*n.index) + "]";
            } else if constexpr (std::is_same_v<T, MemberExpr>) {
                return formatExpr(*n.target) + "." + n.member;
            } else if constexpr (std::is_same_v<T, LetExpr>) {
                return "let(" + formatBindings(n.bindings) + ") " + formatExpr(*n.body);
            } else if constexpr (std::is_same_v<T, AssertExpr> || std::is_same_v<T, EchoExpr>) {
                return (std::is_same_v<T, EchoExpr> ? "echo" : "assert") + formatArgs(n.args) +
                       (n.body ? " " + formatExpr(*n.body) : "");
            } else if constexpr (std::is_same_v<T, FunctionCall>) {
                return n.name + formatArgs(n.args);
            } else if constexpr (std::is_same_v<T, CallExpr>) {
                return "(" + formatExpr(*n.callee) + ")" + formatArgs(n.args);
            } else if constexpr (std::is_same_v<T, RangeLit>) {
                return "[" + formatExpr(*n.start) + " : " +
                       (n.step ? formatExpr(*n.step) + " : " : "") + formatExpr(*n.end) + "]";
            } else {
                static_assert(std::is_same_v<T, FunctionLit>, "unhandled ExprNode alternative");
                return formatFunction(n);
            }
        },
        expr);
}

// str() uses this as well, except for an argument that is a string itself: that's
// added without the quotes.
std::string formatEchoValue(const Value& v) {
    switch (v.tag()) {
    case Value::Tag::Number:
        return formatNumber(v.asNumber());
    case Value::Tag::Bool:
        return v.asBool() ? "true" : "false";
    case Value::Tag::String:
        return "\"" + v.asString() + "\"";
    case Value::Tag::Vector: {
        checkNesting();
        std::string s = "[";
        for (const Value& e : v.asVec()) {
            if (s.size() > 1)
                s += ", ";
            s += formatEchoValue(e);
        }
        return s + "]";
    }
    case Value::Tag::Range: {
        const auto& [start, step, end] = v.asRange();
        return "[" + formatNumber(start) + " : " + formatNumber(step) + " : " + formatNumber(end) +
               "]";
    }
    case Value::Tag::Function:
        return v.asClosure() && v.asClosure()->def ? formatFunction(*v.asClosure()->def)
                                                   : "function()";
    case Value::Tag::Undef:
        break;
    }
    return "undef";
}

// Structural equality used by the `==`/`!=` fallback for non-numeric,
// non-bool types (string content, and element-wise vector comparison).
static bool valEqRec(const Value& a, const Value& b) {
    if (a.tag() != b.tag()) return false;
    if (a.isNumber()) return a.asNumber() == b.asNumber();
    if (a.isBool())   return a.asBool()   == b.asBool();
    if (a.isString()) return a.asString() == b.asString();
    if (a.isVector()) {
        checkNesting();
        const auto& av = a.asVec();
        const auto& bv = b.asVec();
        if (av.size() != bv.size()) return false;
        for (std::size_t i = 0; i < av.size(); ++i)
            if (!valEqRec(av[i], bv[i])) return false;
        return true;
    }
    if (a.isRange())
        return a.asRange() == b.asRange();
    if (a.isFunction())
        return a.asClosure() == b.asClosure(); // identity: same closure instance
    return a.isUndef(); // both Undef, since tags already matched
}

// ---------------------------------------------------------------------------
// Ordering for <, <=, > and >=: strings by code point (which is the order of
// their UTF-8 bytes), false before true, lists and ranges by their first
// difference, and a list before a longer one that starts with it. A NaN is
// neither less than, equal to nor greater than anything. nullopt if the two
// can't be compared, e.g. a number with a string.
// ---------------------------------------------------------------------------
static std::optional<std::partial_ordering> compareValues(const Value& a, const Value& b) {
    if (a.tag() != b.tag())
        return std::nullopt;
    switch (a.tag()) {
    case Value::Tag::Number:
        return a.asNumber() <=> b.asNumber();
    case Value::Tag::Bool:
        return a.asBool() <=> b.asBool();
    case Value::Tag::String:
        return a.asString().compare(b.asString()) <=> 0;
    case Value::Tag::Range: {
        const Value::Range& x = a.asRange();
        const Value::Range& y = b.asRange();
        if (const auto order = x.start <=> y.start; order != 0)
            return order;
        if (const auto order = x.step <=> y.step; order != 0)
            return order;
        return x.end <=> y.end;
    }
    case Value::Tag::Vector: {
        checkNesting();
        const auto& x = a.asVec();
        const auto& y = b.asVec();
        for (std::size_t i = 0; i < std::min(x.size(), y.size()); ++i)
            if (const auto order = compareValues(x[i], y[i]); !order || *order != 0)
                return order;
        return x.size() <=> y.size();
    }
    case Value::Tag::Function:
    case Value::Tag::Undef:
        break;
    }
    return std::nullopt;
}

const char* typeName(const Value& v) {
    switch (v.tag()) {
    case Value::Tag::Number:
        return "number";
    case Value::Tag::Bool:
        return "bool";
    case Value::Tag::String:
        return "string";
    case Value::Tag::Range:
        return "range";
    case Value::Tag::Vector:
        return "vector";
    case Value::Tag::Function:
        return "function";
    case Value::Tag::Undef:
        break;
    }
    return "undefined";
}

// ---------------------------------------------------------------------------
// Arithmetic on Values, matching OpenSCAD 2021.01 except where noted: vectors
// nest to any depth for the element-wise operations, and an operand of the
// wrong type gives undef for that element only, not for the whole result.
// ---------------------------------------------------------------------------
static std::optional<std::vector<double>> toNumbers(const Value& v) {
    if (!v.isVector()) return std::nullopt;
    std::vector<double> out;
    out.reserve(v.asVec().size());
    for (const Value& e : v.asVec()) {
        if (!e.isNumber()) return std::nullopt;
        out.push_back(e.asNumber());
    }
    return out;
}

// Rows of a rectangular, all-number matrix; nullopt for anything else.
static std::optional<std::vector<std::vector<double>>> toMatrix(const Value& v) {
    if (!v.isVector()) return std::nullopt;
    std::vector<std::vector<double>> rows;
    rows.reserve(v.asVec().size());
    for (const Value& e : v.asVec()) {
        auto row = toNumbers(e);
        if (!row || (!rows.empty() && row->size() != rows.front().size())) return std::nullopt;
        rows.push_back(std::move(*row));
    }
    return rows;
}

// row × matrix. The caller guarantees row.size() == m.size() and m non-empty.
static Value rowTimesMatrix(const std::vector<double>&              row,
                            const std::vector<std::vector<double>>& m) {
    std::vector<Value> out;
    out.reserve(m.front().size());
    for (std::size_t col = 0; col < m.front().size(); ++col) {
        double sum = 0.0;
        for (std::size_t i = 0; i < row.size(); ++i) sum += row[i] * m[i][col];
        out.push_back(Value::fromNumber(sum));
    }
    return Value::fromVec(std::move(out));
}

static double dot(const std::vector<double>& a, const std::vector<double>& b) {
    double sum = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) sum += a[i] * b[i];
    return sum;
}

// vector × vector: dot product, matrix × vector, vector × matrix or
// matrix × matrix, depending on the operands. Mismatched sizes, ragged
// matrices, non-number elements and empty operands are all undef.
static Value multiplyVectors(const Value& a, const Value& b) {
    if (a.asVec().empty() || b.asVec().empty()) return Value::undef();

    const auto aRow = toNumbers(a);
    const auto bRow = toNumbers(b);
    if (aRow && bRow)
        return aRow->size() == bRow->size() ? Value::fromNumber(dot(*aRow, *bRow))
                                            : Value::undef();
    if (aRow) {
        const auto m = toMatrix(b);
        return m && aRow->size() == m->size() ? rowTimesMatrix(*aRow, *m) : Value::undef();
    }

    const auto m = toMatrix(a);
    if (!m) return Value::undef();
    std::vector<Value> out;
    out.reserve(m->size());
    if (bRow) {
        if (m->front().size() != bRow->size()) return Value::undef();
        for (const auto& row : *m) out.push_back(Value::fromNumber(dot(row, *bRow)));
        return Value::fromVec(std::move(out));
    }
    const auto n = toMatrix(b);
    if (!n || m->front().size() != n->size()) return Value::undef();
    for (const auto& row : *m) out.push_back(rowTimesMatrix(row, *n));
    return Value::fromVec(std::move(out));
}

static Value arithmetic(BinaryExpr::Op op, const Value& a, const Value& b) {
    if (a.isNumber() && b.isNumber()) {
        const double l = a.asNumber(), r = b.asNumber();
        switch (op) {
        case BinaryExpr::Op::Add: return Value::fromNumber(l + r);
        case BinaryExpr::Op::Sub: return Value::fromNumber(l - r);
        case BinaryExpr::Op::Mul: return Value::fromNumber(l * r);
        // IEEE 754 division/fmod already produce the right result for
        // r == 0 (+/-inf or nan) and non-finite operands — matching real
        // OpenSCAD, which lets these propagate as nan/inf rather than
        // collapsing them to undef.
        case BinaryExpr::Op::Div: return Value::fromNumber(l / r);
        case BinaryExpr::Op::Mod: return Value::fromNumber(std::fmod(l, r));
        case BinaryExpr::Op::Pow: return Value::fromNumber(std::pow(l, r));
        default: return Value::undef();
        }
    }

    checkNesting();
    const bool mul = op == BinaryExpr::Op::Mul;
    const bool div = op == BinaryExpr::Op::Div;
    std::vector<Value> out;
    if (a.isVector() && b.isVector()) {
        if (mul) return multiplyVectors(a, b);
        if (op != BinaryExpr::Op::Add && op != BinaryExpr::Op::Sub) return Value::undef();
        // Deliberately not OpenSCAD's behaviour, which silently drops the
        // extra elements of the longer vector (issue #45).
        if (a.asVec().size() != b.asVec().size()) return Value::undef();
        out.reserve(a.asVec().size());
        for (std::size_t i = 0; i < a.asVec().size(); ++i)
            out.push_back(arithmetic(op, a.asVec()[i], b.asVec()[i]));
    } else if (a.isVector() && b.isNumber() && (mul || div)) {
        out.reserve(a.asVec().size());
        for (const Value& e : a.asVec()) out.push_back(arithmetic(op, e, b));
    } else if (a.isNumber() && b.isVector() && (mul || div)) {
        out.reserve(b.asVec().size());
        for (const Value& e : b.asVec()) out.push_back(arithmetic(op, a, e));
    } else {
        return Value::undef();
    }
    return Value::fromVec(std::move(out));
}

static Value negate(const Value& v) {
    if (v.isNumber()) return Value::fromNumber(-v.asNumber());
    if (!v.isVector()) return Value::undef();
    checkNesting();
    std::vector<Value> out;
    out.reserve(v.asVec().size());
    for (const Value& e : v.asVec()) out.push_back(negate(e));
    return Value::fromVec(std::move(out));
}

// ---------------------------------------------------------------------------
// Environment loading
// ---------------------------------------------------------------------------
Interpreter::Interpreter() : m_fileScope(std::make_shared<Scope>(nullptr)), m_scope(m_fileScope) {}

void Interpreter::loadAssignments(const ParseResult& result) {
    std::vector<const AssignStmt*> stmts;
    stmts.reserve(result.assignments.size());
    for (const auto& stmt : result.assignments)
        stmts.push_back(&stmt);
    runAssignments(stmts);
}

void Interpreter::runAssignments(const std::vector<const AssignStmt*>& stmts) {
    // Redefinition within a scope is *not* plain sequential overwrite: a
    // variable reassigned more than once keeps its last RHS expression, but
    // that expression is evaluated "in place of" the first occurrence, not
    // where it's textually written — so it can't see any other variable's
    // own reassignment that comes later in the scope, even though that
    // reassignment is textually between the first and last occurrence.
    // Verified against a live OpenSCAD 2021.01 binary via
    // value-reassignment-tests.scad/value-reassignment-tests2.scad:
    //   myval=2; i=2;      myval=i*2;  // => myval=undef (i isn't visible
    //                                  //    yet at myval's first-occurrence
    //                                  //    position), i=2
    //   myval=2; i=myval;  myval=3;    // => myval=3, i=3 (myval's *last*
    //                                  //    RHS "3" replaces "2" in place,
    //                                  //    so i=myval sees 3)
    // Implemented as: reduce to one (name, last RHS) pair per name, keeping
    // each name's first-occurrence position, then evaluate that reduced
    // list in position order.
    std::vector<const AssignStmt*> reduced;
    reduced.reserve(stmts.size());
    std::unordered_map<std::string_view, std::size_t> indexOf;
    for (const auto* stmt : stmts) {
        auto [it, isNew] = indexOf.try_emplace(stmt->name, reduced.size());
        if (isNew)
            reduced.push_back(stmt);
        else
            reduced[it->second] = stmt;
    }
    for (const auto* stmt : reduced)
        assignVar(stmt->name, *stmt->value);
}

void Interpreter::loadFunctions(const ParseResult& result) {
    for (const auto& def : result.functionDefs)
        defineFunction(def);
    defs().uses = &result.uses;
}

// ---------------------------------------------------------------------------
// Scopes
// ---------------------------------------------------------------------------
static bool isSpecial(const std::string& name) {
    return !name.empty() && name[0] == '$';
}

Interpreter::ScopeGuard::ScopeGuard(Interpreter& interp, ScopePtr scope, bool ends)
    : m_interp(interp), m_previous(std::exchange(interp.m_scope, std::move(scope))),
      m_mark(interp.m_specialsLog.size()),
      m_previousMark(std::exchange(interp.m_specialsMark, m_mark)), m_ends(ends) {}

Interpreter::ScopeGuard::~ScopeGuard() {
    auto& log = m_interp.m_specialsLog;
    while (log.size() > m_mark) {
        auto& [name, previous] = log.back();
        if (previous)
            m_interp.m_specials[name] = std::move(*previous);
        else
            m_interp.m_specials.erase(name);
        log.pop_back();
    }
    m_interp.m_specialsMark = m_previousMark;
    ScopePtr left = std::exchange(m_interp.m_scope, std::move(m_previous));
    if (m_ends)
        CapturedScopes::reclaim(std::move(left));
}

// ---------------------------------------------------------------------------
// Libraries
// ---------------------------------------------------------------------------
Interpreter::CallScope::CallScope(Interpreter& interp, const ScopePtr& definedIn,
                                  Library* library) {
    if (library) {
        ScopePtr scope = library->scope;
        if (!scope) {
            scope = std::make_shared<Scope>(nullptr);
            scope->defs = library->defs;
        }
        m_file.emplace(interp, std::move(scope), true);
        interp.startLibrary(*library, m_file->mark());
    }
    m_call.emplace(interp, std::make_shared<Scope>(library ? interp.m_scope : definedIn), true);
}

Interpreter::Library& Interpreter::library(const ParseResult& file) {
    Library& lib = m_libraries[&file];
    if (!lib.file) {
        lib.file = &file;
        lib.defs = std::make_shared<Scope::Defs>();
        for (const auto& def : file.functionDefs)
            lib.defs->functions[def.name] = &def;
        for (const auto& def : file.moduleDefs)
            lib.defs->modules[def.name] = &def;
        lib.defs->uses = &file.uses;
    }
    return lib;
}

void Interpreter::startLibrary(Library& lib, std::size_t mark) {
    if (lib.scope) {
        for (const auto& [name, value] : lib.specials)
            setSpecial(name, value);
        return;
    }

    m_libraryRuns.push_back({mark});
    // Its list comprehensions aren't part of one that the call may be in, and
    // don't count towards that one's size.
    const int listCompDepth = std::exchange(m_listCompDepth, 0);
    const long long listCompBudget = m_listCompBudget;
    loadAssignments(*lib.file);
    m_listCompDepth = listCompDepth;
    m_listCompBudget = listCompBudget;
    const bool reusable = m_libraryRuns.back().reusable;
    m_libraryRuns.pop_back();

    if (reusable && !m_abort) {
        lib.specials.clear();
        for (const auto& [name, previous] : specialsSince(mark))
            lib.specials.emplace_back(name, getVar(name));
        lib.scope = m_scope;
    }
}

// A $-variable that a library reads but hasn't assigned is its caller's, and may
// differ in the next call.
void Interpreter::noteSpecialRead(const std::string& name) const {
    if (m_libraryRuns.empty())
        return;
    std::size_t end = m_specialsLog.size(); // just after the last change of `name`
    while (end > 0 && m_specialsLog[end - 1].first != name)
        --end;
    for (auto& run : m_libraryRuns)
        if (end <= run.mark)
            run.reusable = false;
}

void Interpreter::noteNotReusable() const {
    for (auto& run : m_libraryRuns)
        run.reusable = false;
}

void Interpreter::replaceScope(const ScopePtr& parent) {
    CapturedScopes::reclaim(std::exchange(m_scope, std::make_shared<Scope>(parent)));
}

Scope::Defs& Interpreter::defs() {
    if (!m_scope->defs)
        m_scope->defs = std::make_shared<Scope::Defs>();
    return *m_scope->defs;
}

template <typename Def>
Interpreter::Definition<Def> Interpreter::findDefinition(const std::string& name,
                                                         Scope::DefMap<Def> Scope::Defs::*map) {
    for (const ScopePtr* scope = &m_scope; *scope; scope = &(*scope)->parent) {
        const auto& defs = (*scope)->defs;
        if (!defs)
            continue;
        const auto& own = (*defs).*map;
        if (const auto it = own.find(name); it != own.end())
            return {it->second, *scope};
        if (!defs->uses)
            continue;
        for (auto file = defs->uses->rbegin(); file != defs->uses->rend(); ++file) {
            Library& lib = library(**file);
            const auto& used = (*lib.defs).*map;
            if (const auto it = used.find(name); it != used.end())
                return {it->second, nullptr, &lib};
        }
    }
    return {};
}

Interpreter::Definition<ModuleDef> Interpreter::findModule(const std::string& name) {
    return findDefinition(name, &Scope::Defs::modules);
}

Interpreter::Definition<FunctionDef> Interpreter::findFunction(const std::string& name) {
    return findDefinition(name, &Scope::Defs::functions);
}

const Value* Interpreter::findVar(const std::string& name) const {
    if (isSpecial(name)) {
        noteSpecialRead(name);
        const auto it = m_specials.find(name);
        return it != m_specials.end() ? &it->second : nullptr;
    }
    for (const Scope* scope = m_scope.get(); scope; scope = scope->parent.get())
        if (auto it = scope->vars.find(name); it != scope->vars.end())
            return &it->second;
    return nullptr;
}

void Interpreter::setSpecial(const std::string& name, Value val) {
    auto it = m_specials.find(name);
    // Only a scope's first change needs logging. That also keeps the log
    // short in a long chain of tail calls, which all share one ScopeGuard.
    const bool logged =
        std::any_of(m_specialsLog.begin() + static_cast<std::ptrdiff_t>(m_specialsMark),
                    m_specialsLog.end(), [&](const auto& change) { return change.first == name; });
    if (!logged)
        m_specialsLog.emplace_back(name, it != m_specials.end() ? std::optional<Value>(it->second)
                                                                : std::nullopt);
    if (it != m_specials.end())
        it->second = std::move(val);
    else
        m_specials.emplace(name, std::move(val));
}

std::vector<std::pair<std::string, Value>> Interpreter::specialsSince(std::size_t mark) const {
    std::vector<std::pair<std::string, Value>> out;
    for (std::size_t i = mark; i < m_specialsLog.size(); ++i) {
        const auto& [name, previous] = m_specialsLog[i];
        const bool seen = std::any_of(out.begin(), out.end(),
                                      [&, &n = name](const auto& s) { return s.first == n; });
        if (!seen)
            out.emplace_back(name, previous.value_or(Value::undef()));
    }
    return out;
}

void Interpreter::abortRecursion(const std::string& fnName, const SourceLoc& loc) {
    if (m_abort) return;
    EvalAbort abort;
    abort.kind         = EvalAbort::Kind::Recursion;
    abort.loc          = loc;
    abort.functionName = fnName;
    if (!m_callStack.empty())
        abort.stack.assign(m_callStack.rbegin() + 1, m_callStack.rend());
    m_abort = std::move(abort);
}

static SourceLoc locationOf(const ExprNode& expr) {
    return std::visit([](const auto& node) { return node.loc; }, expr);
}

std::string Interpreter::format(const Value& v, const SourceLoc& loc) {
    try {
        return formatEchoValue(v);
    } catch (const NestedTooDeeply&) {
        abortLimit(loc, kListNestedTooDeeply);
        return {};
    }
}

void Interpreter::abortStackFull(const ExprNode& expr) {
    if (m_callStack.empty()) {
        abortLimit(locationOf(expr), "Expression is nested too deeply");
        return;
    }
    // The innermost call is reported itself, so it's left out of the ones around it.
    const CallFrame call = m_callStack.back();
    abortRecursion(call.name, call.loc);
}

void Interpreter::abortLimit(const SourceLoc& loc, std::string message) {
    if (m_abort)
        return;
    EvalAbort abort;
    abort.kind = EvalAbort::Kind::Limit;
    abort.loc = loc;
    abort.message = std::move(message);
    m_abort = std::move(abort);
}

void Interpreter::abortListTooLong(const SourceLoc& loc) {
    abortLimit(loc, "List has more than " + std::to_string(kMaxListElements) + " elements");
}

void Interpreter::abortOutOfMemory(const SourceLoc& loc) {
    std::string message = "Lists and strings take more than 2 GiB of memory";
    if (!m_callStack.empty())
        message += "; does the recursion of function '" + m_callStack.back().name + "' end?";
    abortLimit(loc, std::move(message));
}

// ---------------------------------------------------------------------------
// echo() / assert() — shared by the statement and expression forms
// ---------------------------------------------------------------------------
void Interpreter::warn(const SourceLoc& loc, std::string msg) {
    // Once per place in the source, however often a loop or function gets there.
    const bool seen =
        std::any_of(m_warnings.begin(), m_warnings.end(),
                    [&](const Warning& w) { return w.loc == loc && w.message == msg; });
    if (!seen) m_warnings.push_back({loc, std::move(msg)});
}

template <typename Arg>
void Interpreter::runEcho(const std::vector<Arg>& args) {
    noteNotReusable(); // it's printed each time
    std::string msg   = "ECHO:";
    bool        first = true;
    for (const auto& arg : args) {
        Value v = evaluate(*arg.value);
        // An abort mid-argument suppresses this echo entirely (matches real
        // OpenSCAD: `echo(crash())` never prints anything, since evaluating
        // the argument never completes).
        if (m_abort) return;
        msg += first ? " " : ", ";
        first = false;
        if (!arg.name.empty()) msg += arg.name + " = ";
        msg += format(v, locationOf(*arg.value));
    }
    // Also reached with no arguments at all, possibly after an earlier abort.
    if (!m_abort) m_echoMessages.push_back(std::move(msg));
}

template <typename Arg>
bool Interpreter::runAssert(const std::vector<Arg>& args, const SourceLoc& loc) {
    Value                condition;
    std::optional<Value> message;
    std::size_t          posIdx = 0;
    // Same binding rule as bindOrderedArgs(): a named argument doesn't use up
    // a positional slot, and the later argument wins when two target one slot.
    for (const auto& arg : args) {
        Value v = evaluate(*arg.value);
        if (m_abort) return false;
        std::string_view slot = arg.name;
        if (slot.empty()) {
            slot = posIdx == 0 ? "condition" : posIdx == 1 ? "message" : "";
            ++posIdx;
        }
        if (slot == "condition")
            condition = std::move(v);
        else if (slot == "message")
            message = std::move(v);
    }
    if (m_abort) return false;
    if (bool(condition)) return true;

    EvalAbort abort;
    abort.kind = EvalAbort::Kind::AssertFailed;
    abort.loc  = loc;
    if (message) abort.message = format(*message, loc);
    m_abort = std::move(abort);
    return false;
}

template void Interpreter::runEcho(const std::vector<FunctionArg>&);
template void Interpreter::runEcho(const std::vector<ModuleArg>&);
template bool Interpreter::runAssert(const std::vector<FunctionArg>&, const SourceLoc&);
template bool Interpreter::runAssert(const std::vector<ModuleArg>&, const SourceLoc&);

Value Interpreter::evalFunctionBody(const ExprNode& startBody) {
    const ExprNode* body = &startBody;

    int calls = 0; // the ?:, let, assert and echo around them don't count
    for (;;) {
        // Without this, an aborted condition reads as undef/false and could
        // keep hopping down the else branch for kMaxTailCalls calls.
        if (m_abort) return Value::undef();
        if (auto* t = std::get_if<TernaryExpr>(body)) {
            body = (bool(evaluate(*t->condition)) ? t->then : t->else_).get();
            continue;
        }
        if (auto* let = std::get_if<LetExpr>(body)) {
            // Closures may still refer to the current scope, so the bindings
            // get their own. The caller's ScopeGuard cleans up.
            m_scope = std::make_shared<Scope>(m_scope);
            m_scope->endsWithParent = true;
            for (const auto& [name, valExpr] : let->bindings)
                assignVar(name, *valExpr);
            body = let->body.get();
            continue;
        }
        if (auto* asrt = std::get_if<AssertExpr>(body)) {
            if (!runAssert(asrt->args, asrt->loc) || !asrt->body) return Value::undef();
            body = asrt->body.get();
            continue;
        }
        if (auto* echo = std::get_if<EchoExpr>(body)) {
            runEcho(echo->args);
            if (!echo->body) return Value::undef();
            body = echo->body.get();
            continue;
        }
        if (auto* call = std::get_if<FunctionCall>(body)) {
            // A variable bound to a function-literal value takes priority
            // over a same-named `function` def (matches the ordinary
            // FunctionCall case in evaluate()) and isn't tail-hoppable here
            // — deferred to the terminal evaluate() call below instead.
            const Value* var = findVar(call->name);
            if (var && var->isFunction())
                break;
            const auto fn = findFunction(call->name);
            // A call into a library needs a scope for its $-variables as well.
            if (!fn.def || fn.library)
                break;

            if (calls++ == kMaxTailCalls) {
                // m_callStack.back() is this same tail-hopping call — see
                // m_callStack's own comment.
                abortRecursion(call->name, call->loc);
                return Value::undef();
            }

            std::vector<std::pair<std::string, Value>> orderedArgs;
            orderedArgs.reserve(call->args.size());
            for (const auto& arg : call->args)
                orderedArgs.push_back({arg.name, evaluate(*arg.value)});

            // Drops the previous hop's scope, so that a long chain of hops
            // doesn't accumulate any.
            replaceScope(fn.scope);
            bindOrderedArgs(fn.def->params, orderedArgs);
            body = fn.def->body.get();
            continue;
        }
        break;
    }

    return evaluate(*body);
}

// ---------------------------------------------------------------------------
// evaluate — dispatch on ExprNode variant
// ---------------------------------------------------------------------------
Value Interpreter::evaluate(const ExprNode& expr) {
    if (m_abort) return Value::undef();
    if (chisel::util::stackLeft() < kStackReserve) {
        abortStackFull(expr);
        return Value::undef();
    }
    if (Value::bytesInUse() > kMaxValueBytes) {
        abortOutOfMemory(locationOf(expr));
        return Value::undef();
    }
    try {
        return evaluateNode(expr);
    } catch (const NestedTooDeeply&) {
        abortLimit(locationOf(expr), kListNestedTooDeeply);
        return Value::undef();
    }
}

Value Interpreter::evaluateNode(const ExprNode& expr) {
    return std::visit([&](const auto& node) -> Value {
        using T = std::decay_t<decltype(node)>;

        // ---- Literals ----
        if constexpr (std::is_same_v<T, NumberLit>) {
            return Value::fromNumber(node.value);
        }
        else if constexpr (std::is_same_v<T, BoolLit>) {
            return Value::fromBool(node.value);
        }
        else if constexpr (std::is_same_v<T, UndefLit>) {
            return Value::undef();
        }
        else if constexpr (std::is_same_v<T, StringLit>) {
            return Value::fromString(node.value);
        }
        else if constexpr (std::is_same_v<T, VectorLit>) {
            std::vector<Value> elems;
            elems.reserve(node.elements.size());
            for (const auto& e : node.elements) {
                Value v = evaluate(*e.value);
                if (e.isEach) flattenAppend(elems, v, node.loc);
                else          elems.push_back(std::move(v));
            }
            return Value::fromVec(std::move(elems));
        }

        // ---- Variable reference ----
        else if constexpr (std::is_same_v<T, VarRef>) {
            if (const Value* var = findVar(node.name))
                return *var;
            // Predefined constants/special vars — checked only once the
            // environment lookup misses, so a user assignment of the same
            // name (e.g. `PI = 3;`) still wins, matching OpenSCAD (these
            // aren't protected keywords, just default values).
            if (node.name == "PI")       return Value::fromNumber(kPi);
            // Only for file-scope assignments: CsgEvaluator sets these three
            // before it runs anything else.
            if (node.name == "$fn")      return Value::fromNumber(0.0);
            if (node.name == "$fs")      return Value::fromNumber(2.0);
            if (node.name == "$fa")      return Value::fromNumber(12.0);
            if (node.name == "$preview") return Value::fromBool(true); // no separate export-render pass exists yet
            if (node.name == "$t")       return Value::fromNumber(0.0); // no animation/scrubbing yet (see roadmap v4)
            if (node.name == "$parent_modules")
                // The number of modules in the instantiation stack,
                // including the currently-running one (verified against a
                // live OpenSCAD 2021.01 binary via parent_module-tests.scad:
                // depth 2 inside a module called directly from another
                // module, not 1).
                return m_moduleNameStack.empty()
                           ? Value::undef()
                           : Value::fromNumber(static_cast<double>(m_moduleNameStack.size()));
            if (node.name == "$vpr")
                return Value::fromVec({Value::fromNumber(m_vpr[0]), Value::fromNumber(m_vpr[1]),
                                        Value::fromNumber(m_vpr[2])});
            if (node.name == "$vpt")
                return Value::fromVec({Value::fromNumber(m_vpt[0]), Value::fromNumber(m_vpt[1]),
                                        Value::fromNumber(m_vpt[2])});
            if (node.name == "$vpd")
                return Value::fromNumber(m_vpd);
            if (node.name == "$vpf")
                return Value::fromNumber(m_vpf);
            return Value::undef();
        }

        // ---- Binary expression ----
        else if constexpr (std::is_same_v<T, BinaryExpr>) {
            // && / || short-circuit: the right operand must not be evaluated
            // when the left operand already determines the result (this is
            // the only guard available in function bodies, which have no
            // `if` statement, so recursive functions rely on it to terminate).
            if (node.op == BinaryExpr::Op::And || node.op == BinaryExpr::Op::Or) {
                Value lv = evaluate(*node.left);
                bool lb = bool(lv);
                if (node.op == BinaryExpr::Op::And && !lb) return Value::fromBool(false);
                if (node.op == BinaryExpr::Op::Or  &&  lb) return Value::fromBool(true);
                return Value::fromBool(bool(evaluate(*node.right)));
            }

            Value lv = evaluate(*node.left);
            Value rv = evaluate(*node.right);

            switch (node.op) {
            case BinaryExpr::Op::Add:
            case BinaryExpr::Op::Sub:
            case BinaryExpr::Op::Mul:
            case BinaryExpr::Op::Div:
            case BinaryExpr::Op::Mod:
            case BinaryExpr::Op::Pow: return arithmetic(node.op, lv, rv);
            case BinaryExpr::Op::Eq:  return Value::fromBool(valEqRec(lv, rv));
            case BinaryExpr::Op::Ne:  return Value::fromBool(!valEqRec(lv, rv));
            default: break;
            }

            const auto order = compareValues(lv, rv);
            const char* symbol = "";
            switch (node.op) {
            case BinaryExpr::Op::Lt:
                if (order)
                    return Value::fromBool(*order < 0);
                symbol = "<";
                break;
            case BinaryExpr::Op::Le:
                if (order)
                    return Value::fromBool(*order <= 0);
                symbol = "<=";
                break;
            case BinaryExpr::Op::Gt:
                if (order)
                    return Value::fromBool(*order > 0);
                symbol = ">";
                break;
            case BinaryExpr::Op::Ge:
                if (order)
                    return Value::fromBool(*order >= 0);
                symbol = ">=";
                break;
            default:
                break;
            }
            warn(node.loc, std::string("undefined operation (") + typeName(lv) + " " + symbol +
                               " " + typeName(rv) + ")");
            return Value::undef();
        }

        // ---- Unary expression ----
        else if constexpr (std::is_same_v<T, UnaryExpr>) {
            Value v = evaluate(*node.operand);
            switch (node.op) {
            case UnaryExpr::Op::Neg:
                return negate(v);
            case UnaryExpr::Op::Not:
                return Value::fromBool(!bool(v));
            }
            return Value::undef();
        }

        // ---- Ternary expression ----
        else if constexpr (std::is_same_v<T, TernaryExpr>) {
            return bool(evaluate(*node.condition))
                   ? evaluate(*node.then)
                   : evaluate(*node.else_);
        }

        // ---- Index expression: target[index] ----
        else if constexpr (std::is_same_v<T, IndexExpr>) {
            Value target = evaluate(*node.target);
            Value idx    = evaluate(*node.index);
            if (!idx.isNumber()) return Value::undef();
            double idxNum = idx.asNumber();
            // Rounded towards 0, so that -0.5 is the first one as well
            if (!std::isfinite(idxNum) || idxNum <= -1 ||
                idxNum > static_cast<double>(std::numeric_limits<int>::max()))
                return Value::undef();
            int i = static_cast<int>(idxNum);
            if (target.isVector()) {
                if (static_cast<std::size_t>(i) >= target.asVec().size())
                    return Value::undef();
                return target.asVec()[static_cast<std::size_t>(i)];
            }
            if (target.isString()) {
                std::string ch = utf8CharAt(target.asString(), static_cast<std::size_t>(i));
                if (ch.empty()) return Value::undef();
                return Value::fromString(std::move(ch));
            }
            if (target.isRange()) {
                // Its three parts, not the values it stands for
                const Value::Range& range = target.asRange();
                switch (i) {
                case 0: return Value::fromNumber(range.start);
                case 1: return Value::fromNumber(range.step);
                case 2: return Value::fromNumber(range.end);
                default: return Value::undef();
                }
            }
            return Value::undef();
        }

        // ---- Member expression: target.member (vector swizzling, range
        // .begin/.step/.end) ----
        else if constexpr (std::is_same_v<T, MemberExpr>) {
            Value target = evaluate(*node.target);
            if (target.isRange()) {
                if (node.member == "begin") return Value::fromNumber(target.asRange().start);
                if (node.member == "step")  return Value::fromNumber(target.asRange().step);
                if (node.member == "end")   return Value::fromNumber(target.asRange().end);
                return Value::undef();
            }
            if (target.isVector()) {
                // x/y/z/w and rgba are two names for the same four slots —
                // matches OpenSCAD's vector-swizzling grammar.
                auto slotOf = [](char c) -> int {
                    switch (c) {
                    case 'x': case 'r': return 0;
                    case 'y': case 'g': return 1;
                    case 'z': case 'b': return 2;
                    case 'w': case 'a': return 3;
                    default:            return -1;
                    }
                };
                const auto& vec = target.asVec();
                if (node.member.size() == 1) {
                    int slot = slotOf(node.member[0]);
                    if (slot < 0 || static_cast<std::size_t>(slot) >= vec.size())
                        return Value::undef();
                    return vec[static_cast<std::size_t>(slot)];
                }
                // Multi-letter swizzle (.xyzw, .rgba, .xr, .rrrr, ...): one
                // output element per member letter, in the order written.
                std::vector<Value> out;
                out.reserve(node.member.size());
                for (char c : node.member) {
                    int slot = slotOf(c);
                    if (slot < 0 || static_cast<std::size_t>(slot) >= vec.size())
                        return Value::undef();
                    out.push_back(vec[static_cast<std::size_t>(slot)]);
                }
                return Value::fromVec(std::move(out));
            }
            return Value::undef();
        }

        // ---- Let expression: let(x = expr, ...) body ----
        else if constexpr (std::is_same_v<T, LetExpr>) {
            const auto scope = enterScope();
            for (const auto& [name, valExpr] : node.bindings)
                assignVar(name, *valExpr);
            return evaluate(*node.body);
        }

        // ---- assert(cond, msg) body / echo(args...) body ----
        else if constexpr (std::is_same_v<T, AssertExpr>) {
            if (!runAssert(node.args, node.loc) || !node.body) return Value::undef();
            return evaluate(*node.body);
        }
        else if constexpr (std::is_same_v<T, EchoExpr>) {
            runEcho(node.args);
            return node.body ? evaluate(*node.body) : Value::undef();
        }

        // ---- Range literal: [start:end] / [start:step:end] ----
        else if constexpr (std::is_same_v<T, RangeLit>) {
            const Value start = evaluate(*node.start);
            const Value step  = node.step ? evaluate(*node.step) : Value::fromNumber(1.0);
            const Value end   = evaluate(*node.end);
            if (!start.isNumber() || !step.isNumber() || !end.isNumber()) return Value::undef();

            // OpenSCAD swaps the bounds of [3:0], but only when no step is
            // written: [3:1:0] is empty.
            double lo = start.asNumber();
            double hi = end.asNumber();
            if (!node.step && lo > hi) {
                std::swap(lo, hi);
                warn(node.loc, "DEPRECATED: Using ranges of the form [begin:end] with begin "
                               "value greater than the end value is deprecated");
            }
            return Value::fromRange(lo, step.asNumber(), hi);
        }

        // ---- List comprehension ----
        else if constexpr (std::is_same_v<T, ListCompExpr>) {
            // Only the outermost comprehension in a (possibly nested) chain
            // resets the shared element budget — a nested one reuses
            // whatever the outer one has left, so that the total across all
            // nesting levels of this expression stays bounded.
            const bool isOutermost = (m_listCompDepth == 0);
            if (isOutermost) m_listCompBudget = kMaxListElements;
            ++m_listCompDepth;

            std::vector<Value> out;
            collectListCompBody(*node.body, out);

            --m_listCompDepth;
            return Value::fromVec(std::move(out));
        }

        // ---- Function literal: function(params) expr ----
        else if constexpr (std::is_same_v<T, FunctionLit>) {
            m_captured->add(m_scope);
            auto env = std::make_shared<ClosureEnv>();
            env->def = &node;
            env->scope = m_scope;
            return Value::fromClosure(std::move(env));
        }

        // ---- Function call ----
        else if constexpr (std::is_same_v<T, FunctionCall>) {
            // Evaluate args in their original call-site textual order,
            // preserving each one's name (empty = positional) — needed so
            // binding can replay OpenSCAD's actual left-to-right
            // interleaving rule (see bindOrderedArgs in Interpreter.h)
            // instead of treating "named" and "positional" as two separate
            // passes.
            std::vector<std::pair<std::string, Value>> orderedArgs;
            orderedArgs.reserve(node.args.size());
            for (const auto& arg : node.args)
                orderedArgs.push_back({arg.name, evaluate(*arg.value)});

            // A variable bound to a function-literal value takes priority
            // over a same-named `function` definition or builtin — mirrors
            // OpenSCAD: once `f = function(x) x*2;` exists, `f(3)` calls
            // that closure even if a builtin or `function f(...)` also
            // exists under that name.
            const Value* var = findVar(node.name);
            if (var && var->isFunction())
                return callClosure(*var, orderedArgs, node.loc);

            // Try user-defined function first
            if (const auto fn = findFunction(node.name); fn.def) {
                // Before the scope, because entering a library runs its
                // assignments, which may call the same function again. So may
                // the defaults of the parameters.
                m_callStack.push_back({node.name, node.loc});
                const CallScope scope(*this, fn);
                bindOrderedArgs(fn.def->params, orderedArgs);
                Value result = evalFunctionBody(*fn.def->body);
                m_callStack.pop_back();
                return result;
            }

            if (node.name == "dxf_dim" || node.name == "dxf_cross")
                return callDxfFunction(node.name, orderedArgs, node.loc);

            // Fall back to built-ins (positional args in order, then named
            // args in order — builtins have no declared parameter list to
            // bind named args against by position).
            std::vector<Value> allArgs;
            allArgs.reserve(orderedArgs.size());
            for (auto& [n, v] : orderedArgs) if (n.empty())  allArgs.push_back(v);
            for (auto& [n, v] : orderedArgs) if (!n.empty()) allArgs.push_back(v);
            if (auto result = callBuiltin(node.name, allArgs, node.loc))
                return std::move(*result);
            warn(node.loc, "Ignoring unknown function '" + node.name + "'");
            return Value::undef();
        }

        // ---- Call on an arbitrary expression's result (currying/IIFE) ----
        else {
            // Last alternative. Every branch above returns, so there's no
            // fallback after the chain (MSVC rejects one as unreachable) —
            // adding an ExprNode alternative without a branch fails here.
            static_assert(std::is_same_v<T, CallExpr>, "unhandled ExprNode alternative");
            Value callee = evaluate(*node.callee);

            // Args are always evaluated, even for a non-function callee —
            // matching FunctionCall above, which evaluates orderedArgs
            // unconditionally before any dispatch decision. Keeps a
            // side-effecting arg (assert()/echo() inside an expression)
            // consistent regardless of what's being called.
            std::vector<std::pair<std::string, Value>> orderedArgs;
            orderedArgs.reserve(node.args.size());
            for (const auto& arg : node.args)
                orderedArgs.push_back({arg.name, evaluate(*arg.value)});

            if (!callee.isFunction()) return Value::undef();
            return callClosure(callee, orderedArgs, node.loc);
        }
    }, expr);
}

// ---------------------------------------------------------------------------
// evalNumber — evaluate and coerce to double, for consumers that feed the
// result straight into geometry (CsgLeaf/extrusion params, range bounds):
// arithmetic can legitimately produce nan/inf as a real Number now (see
// evaluate()'s BinaryExpr::Div/Mod and callBuiltin()'s math functions,
// which match OpenSCAD's own IEEE 754 propagation), but those aren't safe
// to hand to Manifold or a range expansion, so this boundary — unlike
// evaluate() itself — folds them down to 0.0 same as any other non-number.
// ---------------------------------------------------------------------------
double Interpreter::evalNumber(const ExprNode& expr) {
    Value v = evaluate(expr);
    if (v.isNumber()) return std::isfinite(v.asNumber()) ? v.asNumber() : 0.0;
    if (v.isBool())   return v.asBool() ? 1.0 : 0.0;
    return 0.0;
}

// ---------------------------------------------------------------------------
// evalVec3 — evaluate and return first three elements as doubles
// ---------------------------------------------------------------------------
std::array<double, 3> Interpreter::evalVec3(const ExprNode& expr) {
    std::array<double, 3> result = {0.0, 0.0, 0.0};
    Value v = evaluate(expr);
    if (!v.isVector()) return result;
    for (std::size_t i = 0; i < 3 && i < v.asVec().size(); ++i) {
        const Value& elem = v.asVec()[i];
        if (elem.isNumber()) result[i] = elem.asNumber();
    }
    return result;
}

// ---------------------------------------------------------------------------
// rangeLength / expandRange — see Interpreter.h. Both like OpenSCAD's RangeType.
// ---------------------------------------------------------------------------
double Interpreter::rangeLength(const Value::Range& range) {
    const auto& [start, step, end] = range;
    if (std::isnan(start) || std::isnan(step) || std::isnan(end))
        return 0.0;
    if (step < 0.0 ? start < end : start > end)
        return 0.0;
    if (start == end)
        return step == 0.0 ? 0.0 : 1.0;
    if (std::isinf(step))
        return 1.0;
    constexpr double kInfinity = std::numeric_limits<double>::infinity();
    if (step == 0.0 || std::isinf(start) || std::isinf(end))
        return kInfinity;
    // 0.3 / 0.1 is just below 3, but [0:0.1:0.3] includes the 0.3.
    return std::floor(std::nextafter((end - start) / step, kInfinity)) + 1.0;
}

std::vector<Value> Interpreter::expandRange(const Value::Range& range, const SourceLoc& loc,
                                            const char* user) {
    const double length = rangeLength(range);
    if (length >= kMaxRangeLength) {
        // OpenSCAD's largest possible count stands for an infinite one, too.
        constexpr double kMaxReported = std::numeric_limits<std::uint32_t>::max();
        warn(loc, std::string("Bad range parameter ") + user + ": too many elements (" +
                      std::to_string(static_cast<std::uint32_t>(std::min(length, kMaxReported))) +
                      ")");
        return {};
    }
    std::vector<Value> values;
    values.reserve(static_cast<std::size_t>(length));
    // Not by adding up the steps, whose rounding errors would add up as well.
    for (int i = 0; i < length; ++i)
        values.push_back(Value::fromNumber(i == 0 ? range.start : range.start + i * range.step));
    return values;
}

// ---------------------------------------------------------------------------
// iterationValues / flattenAppend — see Interpreter.h
// ---------------------------------------------------------------------------
std::vector<Value> Interpreter::iterationValues(const Value& v, const SourceLoc& loc) {
    if (v.isVector()) return v.asVec();
    if (v.isRange())  return expandRange(v.asRange(), loc);
    if (v.isUndef())  return {};
    if (v.isString()) {
        std::vector<Value> chars;
        const std::string& s = v.asString();
        for (std::size_t i = 0; i < s.size();) {
            const std::size_t start = i;
            decodeUtf8At(s, i); // advances i past one character
            chars.push_back(Value::fromString(s.substr(start, i - start)));
        }
        return chars;
    }
    return {v};
}

void Interpreter::flattenAppend(std::vector<Value>& out, const Value& v, const SourceLoc& loc) {
    for (auto& e : iterationValues(v, loc)) out.push_back(std::move(e));
}

// ---------------------------------------------------------------------------
// collectListCompBody — one list-comprehension body clause; see
// ListCompBody in Expr.h for the grammar this mirrors.
// ---------------------------------------------------------------------------
void Interpreter::collectListCompBody(const ListCompBody& clause, std::vector<Value>& out) {
    // `if` clauses are followed without recursion, to save stack.
    const ListCompBody* selected = &clause;
    while (selected->kind == ListCompBody::Kind::If) {
        selected = bool(evaluate(*selected->condition)) ? selected->thenBody.get()
                                                        : selected->elseBody.get();
        if (!selected)
            return;
    }
    const ListCompBody& body = *selected;

    // Checked before evaluating body.expr at all (not just before pushing
    // the result) since a nested comprehension's expense is in evaluating
    // it, not in appending its already-computed result.
    if (m_listCompBudget <= 0) {
        abortListTooLong(body.loc);
        return;
    }

    switch (body.kind) {
    case ListCompBody::Kind::Expr:
        out.push_back(evaluate(*body.expr));
        --m_listCompBudget;
        break;
    case ListCompBody::Kind::Each: {
        std::vector<Value> values;
        const long long before = m_listCompBudget;
        if (body.body->kind == ListCompBody::Kind::Expr)
            values.push_back(evaluate(*body.body->expr));
        else
            collectListCompBody(*body.body, values);
        // Whatever a comprehension has just produced is paid for already.
        long long prepaid = before - m_listCompBudget;
        for (const auto& v : values)
            for (auto& e : iterationValues(v, body.loc)) {
                long long& budget = prepaid > 0 ? prepaid : m_listCompBudget;
                if (budget <= 0) {
                    abortListTooLong(body.loc);
                    return;
                }
                out.push_back(std::move(e));
                --budget;
            }
        break;
    }
    case ListCompBody::Kind::If:
        break; // handled above
    case ListCompBody::Kind::Let: {
        const auto scope = enterScope();
        for (const auto& [name, value] : body.bindings)
            assignVar(name, *value);
        collectListCompBody(*body.body, out);
        break;
    }
    case ListCompBody::Kind::For:
        collectListCompFor(body, 0, out);
        break;
    case ListCompBody::Kind::CFor:
        collectListCompCFor(body, out);
        break;
    }
}

// The loops from body.bindings[idx] on. Each source sees the variables of the
// loops around it. With no variables at all, `for ()` runs once, unlike the
// statement (both like OpenSCAD).
void Interpreter::collectListCompFor(const ListCompBody& body, std::size_t idx,
                                     std::vector<Value>& out) {
    if (idx == body.bindings.size()) {
        collectListCompBody(*body.body, out);
        return;
    }
    const auto& [name, source] = body.bindings[idx];
    const std::vector<Value> values = iterationValues(evaluate(*source), body.loc);
    const ScopePtr outer = m_scope;
    const auto scope = enterScope();
    for (const Value& v : values) {
        if (m_abort)
            break;
        // Function literals made in one iteration keep that iteration's
        // variable. (In OpenSCAD 2021.01 they all end up with the last one,
        // which is of no use to anyone.)
        if (m_scope->captured)
            replaceScope(outer);
        setVar(name, v);
        collectListCompFor(body, idx + 1, out);
    }
}

// for (bindings; condition; updates) body — the bindings and the updates each
// run in order, so that later ones see the new values of earlier ones.
void Interpreter::collectListCompCFor(const ListCompBody& body, std::vector<Value>& out) {
    const ScopePtr outer = m_scope;
    const auto scope = enterScope();
    for (const auto& [name, value] : body.bindings)
        assignVar(name, *value);

    for (int count = 0; bool(evaluate(*body.condition)) && !m_abort; ++count) {
        if (count == kMaxCForIterations) {
            abortLimit(body.loc, "For loop counter exceeded limit");
            return;
        }
        collectListCompBody(*body.body, out);
        if (m_scope->captured) {
            // As above, leave the function literals this iteration's values.
            auto vars = m_scope->vars;
            replaceScope(outer);
            m_scope->vars = std::move(vars);
        }
        for (const auto& [name, value] : body.updates)
            assignVar(name, *value);
    }
}

// ---------------------------------------------------------------------------
// getVar / setVar
// ---------------------------------------------------------------------------
Value Interpreter::getVar(const std::string& name) const {
    const Value* var = findVar(name);
    return var ? *var : Value::undef();
}

void Interpreter::setVar(const std::string& name, Value val) {
    if (isSpecial(name))
        setSpecial(name, std::move(val));
    else
        m_scope->vars[name] = std::move(val);
}

void Interpreter::assignVar(const std::string& name, const ExprNode& valueExpr) {
    Value v = evaluate(valueExpr);
    if (v.isFunction() && v.asClosure() && std::holds_alternative<FunctionLit>(valueExpr))
        v.asClosure()->name = name;
    setVar(name, std::move(v));
}

// ---------------------------------------------------------------------------
// callClosure — invoke a Value::Tag::Function closure
// ---------------------------------------------------------------------------
Value Interpreter::callClosure(const Value& fnVal,
                                const std::vector<std::pair<std::string, Value>>& orderedArgs,
                                const SourceLoc& callLoc) {
    // Keeps the closure alive during the call.
    const std::shared_ptr<ClosureEnv> closure = fnVal.asClosure();
    if (!closure || !closure->def) return Value::undef();
    const std::string name = closure->name.empty() ? "function" : closure->name;
    const FunctionLit& def = *closure->def;

    m_callStack.push_back({name, callLoc});
    const CallScope scope(*this, closure->scope);
    bindOrderedArgs(def.params, orderedArgs);
    Value result = evaluate(*def.body);
    m_callStack.pop_back();
    return result;
}

// ---------------------------------------------------------------------------
// rands() — the same numbers for a seed as OpenSCAD 2021.01, on every platform.
// The standard only specifies the generator itself, not how to seed it with a
// double or how to make a double in some range from its output.
// ---------------------------------------------------------------------------

// The number modulo the prime 2^31 - 1, which also works for fractions: dividing by
// 2 is multiplying by 2^30. (Python's hash() of a float is the same with another prime.)
static std::uint32_t seedFrom(double v) {
    constexpr std::int64_t kPrime = (std::int64_t{1} << 31) - 1;
    std::int64_t hash = 0;
    if (std::isinf(v)) {
        hash = 314159;
    } else if (!std::isnan(v)) {
        int exponent = 0;
        const double fraction = std::frexp(std::abs(v), &exponent);
        hash = static_cast<std::int64_t>(std::ldexp(fraction, 53)) % kPrime;
        // 2^31 is 1, so only the exponent's remainder counts.
        const int shift = ((exponent - 53) % 31 + 31) % 31;
        hash = (hash << shift) % kPrime;
    }
    return static_cast<std::uint32_t>(v < 0.0 ? -hash : hash);
}

// A random number from 0 up to but not including 1.
static double randomFraction(std::mt19937& rng) {
    const double low = static_cast<double>(rng());
    const double high = static_cast<double>(rng());
    return std::min(std::ldexp(low + std::ldexp(high, 32), -64), std::nextafter(1.0, 0.0));
}

// ---------------------------------------------------------------------------
// Built-in functions
// ---------------------------------------------------------------------------
std::filesystem::path resolveCallPath(const std::string& file, const SourceLoc& loc,
                                      const std::vector<std::string>* fileTable,
                                      const std::filesystem::path& baseDir) {
    std::filesystem::path path = util::utf8ToPath(file);
    if (!path.is_relative())
        return path;
    if (fileTable && loc.fileId < fileTable->size() && !(*fileTable)[loc.fileId].empty())
        return util::utf8ToPath((*fileTable)[loc.fileId]).parent_path() / path;
    return baseDir / path;
}

Value Interpreter::callDxfFunction(const std::string& name,
                                   const std::vector<std::pair<std::string, Value>>& args,
                                   const SourceLoc& loc) {
    const bool isDim = name == "dxf_dim";
    static const std::vector<std::string> kDimParams{"file", "layer", "name", "origin", "scale"};
    static const std::vector<std::string> kCrossParams{"file", "layer", "origin", "scale"};
    const auto& params = isDim ? kDimParams : kCrossParams;

    std::unordered_map<std::string, Value> values;
    std::size_t position = 0;
    for (const auto& [argName, value] : args) {
        if (!argName.empty())
            values[argName] = value;
        else if (position < params.size())
            values[params[position++]] = value;
    }

    // After an abort, a value may only be wrong because its calculation was cut short.
    const auto fail = [&](const std::string& problem) {
        if (!m_abort)
            warn(loc, name + "(): " + problem);
    };
    // undef is the same as not giving an argument.
    const auto text = [&](const std::string& param) -> std::string {
        const Value& v = values[param];
        if (v.isString())
            return v.asString();
        if (!v.isUndef())
            fail(param + " must be a string, not " + typeName(v) + "; ignoring it");
        return "";
    };

    io::DxfOptions options;
    options.layer = text("layer");
    if (const Value& v = values["origin"]; !v.isUndef()) {
        if (v.isVector() && v.asVec().size() == 2 && v.asVec()[0].isNumber() &&
            v.asVec()[1].isNumber() && std::isfinite(v.asVec()[0].asNumber()) &&
            std::isfinite(v.asVec()[1].asNumber()))
            options.origin = {v.asVec()[0].asNumber(), v.asVec()[1].asNumber()};
        else
            fail("origin must be a list of 2 numbers; ignoring it");
    }
    if (const Value& v = values["scale"]; !v.isUndef()) {
        if (v.isNumber() && std::isfinite(v.asNumber()) && v.asNumber() != 0.0)
            options.scale = v.asNumber();
        else
            fail("scale must be a number other than 0; ignoring it");
    }
    const std::string dimension = isDim ? text("name") : "";
    const std::string file = text("file");
    if (file.empty()) {
        fail("requires a file");
        return Value::undef();
    }

    const auto path = resolveCallPath(file, loc, fileTable, baseDir);
    m_files.insert(path);
    auto& drawing = m_drawings[path];
    if (!drawing)
        drawing = std::make_shared<io::DxfDrawing>(path);
    const std::string inFile = drawing->error().empty() ? " in '" + file + "'" : "";
    if (isDim) {
        const auto result = drawing->dimension(dimension, options);
        if (result.value)
            return Value::fromNumber(*result.value);
        fail(result.error + inFile);
    } else {
        const auto result = drawing->cross(options);
        if (result.value)
            return Value::fromVec(
                {Value::fromNumber(result.value->x), Value::fromNumber(result.value->y)});
        fail(result.error + inFile);
    }
    return Value::undef();
}

std::optional<Value> Interpreter::callBuiltin(const std::string& name,
                                              const std::vector<Value>& args,
                                              const SourceLoc& loc) {
    auto num = [&](std::size_t i) -> double {
        return (i < args.size() && args[i].isNumber()) ? args[i].asNumber() : 0.0;
    };
    // Whether the first `count` arguments are numbers, with a warning if not: a
    // misspelled variable would otherwise become 0 without a hint.
    auto areNumbers = [&](std::size_t count) {
        for (std::size_t i = 0; i < count; ++i) {
            if (i < args.size() && args[i].isNumber())
                continue;
            warn(loc,
                 name + "(): argument " + std::to_string(i + 1) +
                     (i < args.size() ? std::string(" must be a number, not ") + typeName(args[i])
                                      : std::string(" is missing")));
            return false;
        }
        return true;
    };

    // ---- Math and trig (degrees) ----
    // A domain-erroring math result (e.g. sqrt(-1), ln(0)) is a legitimate
    // nan/inf Number, not undef — matching real OpenSCAD, which lets these
    // propagate as IEEE 754 values (confirmed against a live 2021.01 build:
    // sqrt(-1) => nan, ln(0) => -inf, etc.), not collapse to undef.
    using Unary = double (*)(double);
    static const std::unordered_map<std::string_view, Unary> kUnary = {
        {"abs",
         [](double x) {
             return std::abs(x);
         }},
        {"sqrt",
         [](double x) {
             return std::sqrt(x);
         }},
        {"floor",
         [](double x) {
             return std::floor(x);
         }},
        {"ceil",
         [](double x) {
             return std::ceil(x);
         }},
        {"round",
         [](double x) {
             return std::round(x);
         }},
        {"exp",
         [](double x) {
             return std::exp(x);
         }},
        {"ln",
         [](double x) {
             return std::log(x);
         }},
        {"sign",
         [](double x) {
             return x > 0.0 ? 1.0 : x < 0.0 ? -1.0 : 0.0;
         }},
        {"sin",
         [](double x) {
             return sinDegrees(x);
         }},
        {"cos",
         [](double x) {
             return cosDegrees(x);
         }},
        {"tan",
         [](double x) {
             return tanDegrees(x);
         }},
        {"asin",
         [](double x) {
             return asinDegrees(x);
         }},
        {"acos",
         [](double x) {
             return acosDegrees(x);
         }},
        {"atan",
         [](double x) {
             return atanDegrees(x);
         }},
    };
    if (const auto it = kUnary.find(name); it != kUnary.end())
        return areNumbers(1) ? Value::fromNumber(it->second(num(0))) : Value::undef();
    if (name == "pow")
        return areNumbers(2) ? Value::fromNumber(std::pow(num(0), num(1))) : Value::undef();
    if (name == "atan2")
        return areNumbers(2) ? Value::fromNumber(atan2Degrees(num(0), num(1))) : Value::undef();
    // log(x) is base-10, unlike C's; the natural logarithm is ln().
    if (name == "log") {
        if (args.size() < 2)
            return areNumbers(1) ? Value::fromNumber(std::log10(num(0))) : Value::undef();
        if (!areNumbers(2))
            return Value::undef();
        // log(base, x). Rounding errors would make log(2, 8) slightly less than
        // 3 with some logarithms, and its floor() 2.
        const double base = num(0), x = num(1);
        return Value::fromNumber(base == 2.0 ? std::log2(x) : std::log10(x) / std::log10(base));
    }

    // ---- min/max — variadic ----
    if (name == "min" || name == "max") {
        if (args.empty()) return Value::undef();
        bool isMin = (name == "min");
        // If first arg is a vector, take min/max of its elements — but only
        // when it's the sole argument; a vector mixed with scalar args is a
        // likely authoring mistake, so treat it as an error rather than
        // silently discarding the vector.
        if (args.size() == 1 && args[0].isVector()) {
            const auto& v = args[0].asVec();
            if (v.empty() || !v[0].isNumber()) return Value::undef();
            double m = v[0].asNumber();
            for (std::size_t i = 1; i < v.size(); ++i) {
                if (!v[i].isNumber()) return Value::undef();
                double e = v[i].asNumber();
                m = isMin ? std::min(m, e) : std::max(m, e);
            }
            return Value::fromNumber(m);
        }
        if (args[0].isVector()) return Value::undef();
        if (!args[0].isNumber()) return Value::undef();
        double m = args[0].asNumber();
        for (std::size_t i = 1; i < args.size(); ++i) {
            if (!args[i].isNumber()) return Value::undef();
            double v = args[i].asNumber();
            m = isMin ? std::min(m, v) : std::max(m, v);
        }
        return Value::fromNumber(m);
    }

    // ---- Vector ----
    if (name == "norm") {
        // Every element must be a number (nan/inf are numbers and
        // contribute normally — only a non-number element like a string,
        // list, or range makes the whole result undef).
        if (args.size() >= 1 && args[0].isVector()) {
            double sum = 0.0;
            for (const auto& e : args[0].asVec()) {
                if (!e.isNumber()) return Value::undef();
                sum += e.asNumber() * e.asNumber();
            }
            return Value::fromNumber(std::sqrt(sum));
        }
        return Value::undef();
    }
    if (name == "cross") {
        // Unlike most arithmetic, cross() requires every component to be a
        // *finite* number — nan/inf components make the whole result undef
        // rather than propagating, matching OpenSCAD.
        auto finiteComponents = [](const std::vector<Value>& v, std::size_t n) {
            for (std::size_t i = 0; i < n; ++i)
                if (!v[i].isNumber() || !std::isfinite(v[i].asNumber())) return false;
            return true;
        };
        if (args.size() >= 2 && args[0].isVector() && args[1].isVector()) {
            const auto& a = args[0].asVec();
            const auto& b = args[1].asVec();
            if (a.size() == 3 && b.size() == 3 && finiteComponents(a, 3) && finiteComponents(b, 3)) {
                double ax = a[0].asNumber(), ay = a[1].asNumber(), az = a[2].asNumber();
                double bx = b[0].asNumber(), by = b[1].asNumber(), bz = b[2].asNumber();
                return Value::fromVec({
                    Value::fromNumber(ay * bz - az * by),
                    Value::fromNumber(az * bx - ax * bz),
                    Value::fromNumber(ax * by - ay * bx)
                });
            }
            // 2D cross product: a scalar, ax*by - ay*bx.
            if (a.size() == 2 && b.size() == 2 && finiteComponents(a, 2) && finiteComponents(b, 2)) {
                double ax = a[0].asNumber(), ay = a[1].asNumber();
                double bx = b[0].asNumber(), by = b[1].asNumber();
                return Value::fromNumber(ax * by - ay * bx);
            }
        }
        return Value::undef();
    }

    // ---- List ----
    if (name == "len") {
        if (args.size() >= 1) {
            if (args[0].isVector()) return Value::fromNumber(static_cast<double>(args[0].asVec().size()));
            if (args[0].isString()) return Value::fromNumber(static_cast<double>(utf8Length(args[0].asString())));
            if (args[0].isRange())
                return Value::fromNumber(rangeLength(args[0].asRange()));
        }
        return Value::undef();
    }
    if (name == "concat") {
        std::vector<Value> result;
        for (const auto& arg : args) {
            if (arg.isVector())
                for (const auto& elem : arg.asVec()) result.push_back(elem);
            else
                result.push_back(arg);
        }
        return Value::fromVec(std::move(result));
    }

    // ---- String ----
    if (name == "str") {
        std::string out;
        for (const auto& arg : args)
            out += arg.isString() ? arg.asString() : formatEchoValue(arg);
        return Value::fromString(std::move(out));
    }
    if (name == "chr") {
        // The characters of all arguments, including those in lists and ranges.
        // Anything that isn't a character is left out.
        std::string out;
        auto append = [&](const Value& v, const auto& self) -> void {
            if (v.isNumber()) {
                const double n = v.asNumber();
                if (n >= 1.0 && n < 0x110000 && isCharacter(static_cast<uint32_t>(n)))
                    out += encodeUtf8(static_cast<uint32_t>(n));
            } else if (v.isVector()) {
                checkNesting();
                for (const Value& e : v.asVec())
                    self(e, self);
            } else if (v.isRange()) {
                for (const Value& e : expandRange(v.asRange(), loc, "in chr()"))
                    self(e, self);
            }
        };
        for (const Value& arg : args)
            append(arg, append);
        return Value::fromString(std::move(out));
    }
    if (name == "ord") {
        if (args.size() >= 1 && args[0].isString() && !args[0].asString().empty()) {
            std::size_t i = 0;
            return Value::fromNumber(static_cast<double>(decodeUtf8At(args[0].asString(), i)));
        }
        return Value::undef();
    }

    // ---- rands(min, max, count [, seed]) ----
    if (name == "rands") {
        if (!areNumbers(3))
            return Value::undef();
        const auto [minVal, maxVal] = std::minmax({num(0), num(1)});
        const double countArg = num(2);
        if (!std::isfinite(minVal) || !std::isfinite(maxVal)) {
            warn(loc, "rands(): the limits must be finite");
            return Value::undef();
        }
        if (!std::isfinite(countArg) || countArg <= 0)
            return Value::fromVec({});
        if (countArg > static_cast<double>(kMaxListElements)) {
            abortListTooLong(loc);
            return Value::undef();
        }
        const int count = static_cast<int>(countArg);
        std::mt19937 rng;
        if (args.size() >= 4 && args[3].isNumber())
            rng.seed(seedFrom(args[3].asNumber()));
        else {
            noteNotReusable();
            rng.seed(std::random_device{}());
        }
        std::vector<Value> result;
        result.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i)
            result.push_back(Value::fromNumber(randomFraction(rng) * (maxVal - minVal) + minVal));
        return Value::fromVec(std::move(result));
    }

    // ---- lookup(key, [[k0,v0],[k1,v1],...]) ----
    if (name == "lookup") {
        if (args.size() < 2 || !args[0].isNumber() || !args[1].isVector()) return Value::undef();
        double key = args[0].asNumber();
        const auto& table = args[1].asVec();
        if (table.empty()) return Value::undef();

        // Collect valid [key, val] pairs
        std::vector<std::pair<double, double>> pairs;
        for (const auto& entry : table) {
            if (entry.isVector() && entry.asVec().size() >= 2 &&
                entry.asVec()[0].isNumber() && entry.asVec()[1].isNumber())
                pairs.push_back({entry.asVec()[0].asNumber(), entry.asVec()[1].asNumber()});
        }
        if (pairs.empty()) return Value::undef();
        std::sort(pairs.begin(), pairs.end(), [](const auto& a, const auto& b){ return a.first < b.first; });

        if (key <= pairs.front().first) return Value::fromNumber(pairs.front().second);
        if (key >= pairs.back().first)  return Value::fromNumber(pairs.back().second);

        for (std::size_t i = 1; i < pairs.size(); ++i) {
            if (key <= pairs[i].first) {
                double t = (key - pairs[i-1].first) / (pairs[i].first - pairs[i-1].first);
                return Value::fromNumber(pairs[i-1].second + t * (pairs[i].second - pairs[i-1].second));
            }
        }
        return Value::fromNumber(pairs.back().second);
    }

    // ---- Type predicates ----
    if (name == "is_undef")  return args.size() >= 1 ? Value::fromBool(args[0].isUndef())  : Value::undef();
    if (name == "is_bool")   return args.size() >= 1 ? Value::fromBool(args[0].isBool())   : Value::undef();
    if (name == "is_num")
        return args.size() >= 1
                   ? Value::fromBool(args[0].isNumber() && !std::isnan(args[0].asNumber()))
                   : Value::undef();
    if (name == "is_string") return args.size() >= 1 ? Value::fromBool(args[0].isString()) : Value::undef();
    if (name == "is_list")   return args.size() >= 1 ? Value::fromBool(args[0].isVector()) : Value::undef();
    if (name == "is_function") return args.size() >= 1 ? Value::fromBool(args[0].isFunction()) : Value::undef();

    // ---- version() / version_num() ----
    // ChiselCAD isn't OpenSCAD, so there's no real "version" to report; this
    // reports a fixed OpenSCAD-compatibility level instead, chosen to match
    // the newest feature this interpreter actually supports (general list
    // comprehensions/each, from OpenSCAD 2019.05) — real-world .scad files
    // commonly gate features with `if (version_num() >= 20190500)`, and this
    // makes them pick the modern branch. Don't bump this without confirming
    // the corresponding OpenSCAD-version feature is actually supported.
    if (name == "version")     return Value::fromVec({Value::fromNumber(2019),
                                                        Value::fromNumber(5),
                                                        Value::fromNumber(0)});
    if (name == "version_num") return Value::fromNumber(20190500);

    // ---- parent_module(idx) — name of the module idx levels up the current
    // module-call chain (0 = immediate caller). See m_moduleNameStack. ----
    if (name == "parent_module") {
        noteNotReusable();
        // idx=1 is the immediate caller of the currently-running module,
        // idx=2 its caller, etc. (idx=0 is the current module itself) —
        // verified against a live OpenSCAD 2021.01 binary via
        // parent_module-tests.scad, which 1-indexes from the caller, not
        // 0-indexes.
        if (args.size() >= 1 && args[0].isNumber() && !std::isnan(args[0].asNumber())) {
            const int idx = saturate<int>(args[0].asNumber());
            if (idx >= 0 && static_cast<std::size_t>(idx) < m_moduleNameStack.size())
                return Value::fromString(m_moduleNameStack.rbegin()[idx]);
        }
        return Value::undef();
    }

    // ---- search(match_value, string_or_vector, [num_returns_per_match=1], [index_col_num=0]) ----
    if (name == "search") {
        if (args.size() < 2) return Value::undef();
        const Value& target = args[1];
        if (!target.isString() && !target.isVector()) return Value::undef();

        int numReturns = 1;
        if (args.size() >= 3 && args[2].isNumber())
            numReturns = saturate<int>(args[2].asNumber());
        int indexCol = 0;
        if (args.size() >= 4 && args[3].isNumber())
            indexCol = saturate<int>(args[3].asNumber());

        // One value per character of a string, so that positions are the same as
        // in s[i] and len(s).
        const std::vector<Value> targetChars =
            target.isString() ? iterationValues(target, loc) : std::vector<Value>{};
        const std::size_t targetSize =
            target.isString() ? targetChars.size() : target.asVec().size();
        // needleIsVector: a vector needle (as opposed to a scalar/string
        // char) is compared against the *whole* row rather than a single
        // extracted column, even at the default index_col_num=0 — matching
        // OpenSCAD: search([[1,2]], [[0,1],[1,2],[2,3]]) finds [1,2] at
        // index 1 by comparing whole rows, not row[0].
        auto elementAt = [&](std::size_t i, bool needleIsVector) -> Value {
            if (target.isString())
                return targetChars[i];
            const Value& e = target.asVec()[i];
            if (e.isVector()) {
                if (indexCol == -1 || needleIsVector) return e; // compare against the whole row
                if (indexCol >= 0 && static_cast<std::size_t>(indexCol) < e.asVec().size())
                    return e.asVec()[static_cast<std::size_t>(indexCol)];
                return Value::undef();
            }
            return e;
        };
        auto searchOne = [&](const Value& needle) -> std::vector<Value> {
            std::vector<Value> matches;
            bool needleIsVector = needle.isVector();
            for (std::size_t i = 0; i < targetSize; ++i) {
                if (valEqRec(needle, elementAt(i, needleIsVector))) {
                    matches.push_back(Value::fromNumber(static_cast<double>(i)));
                    if (numReturns > 0 && static_cast<int>(matches.size()) >= numReturns) break;
                }
            }
            return matches;
        };

        const Value& matchVal = args[0];
        // A vector match_value always searches once per element, decomposed
        // into the outer result — even a single-element vector (verified
        // against a live OpenSCAD 2021.01 binary: search([[9,9]], table) ==
        // [[]], not []). A string only decomposes per-character when it's
        // either more than one character, or num_returns_per_match != 1: a
        // single-char string under the *default* num_returns_per_match (1)
        // instead takes the same flat path as a bare scalar match_value
        // (search("e", "abcdabcd") == [], not [[]] — same binary, confirmed
        // against search("e", "abcdabcd", 0) == [[]] for the nested case).
        //
        // With the default num_returns_per_match=1, each decomposed element's
        // result is inlined directly into the outer vector as the found index
        // (matching OpenSCAD: search("abe", table) == [0, 1, 8]). For an element
        // without a match, a list gives [] (search([1,3,1000], table) ==
        // [0, 1, []]), but a character of a string is left out
        // (search("az", [["a",1]]) == [0]). Any other num_returns_per_match
        // (0 = all matches, or >1) instead nests each element's matches in its
        // own sub-vector (search("abe", table, 0) == [[0,4,9,10], [1,5], [8]]).
        //
        // index_col_num == -1 is the exception: it means "compare match_value
        // whole against each entire row", specifically so a *vector*
        // match_value can be matched as one unit against table rows rather
        // than decomposed per-element — so the per-element decomposition
        // above must not kick in for it.
        const std::vector<Value> matchChars =
            matchVal.isString() ? iterationValues(matchVal, loc) : std::vector<Value>{};
        bool decomposeString = matchVal.isString() && (matchChars.size() > 1 || numReturns != 1);
        bool decompose = indexCol != -1 && (decomposeString || matchVal.isVector());
        if (decompose) {
            std::vector<Value> outer;
            auto pushNeedle = [&](const Value& needle) {
                auto matches = searchOne(needle);
                if (numReturns != 1)
                    outer.push_back(Value::fromVec(std::move(matches)));
                else if (!matches.empty())
                    outer.push_back(matches[0]);
                else if (!matchVal.isString())
                    outer.push_back(Value::fromVec({}));
            };
            for (const Value& needle : matchVal.isString() ? matchChars : matchVal.asVec())
                pushNeedle(needle);
            return Value::fromVec(std::move(outer));
        }
        return Value::fromVec(searchOne(matchVal));
    }

    return std::nullopt;
}

} // namespace chisel::lang
