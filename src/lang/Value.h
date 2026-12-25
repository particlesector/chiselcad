#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace chisel::lang {

struct FunctionLit; // Expr.h — only referenced by pointer here
struct ClosureEnv;  // defined below, after Value
struct Scope;       // Scope.h

// ---------------------------------------------------------------------------
// Value — the runtime type produced by evaluating an expression.
//
// OpenSCAD types: number (double), bool, string, vector (list), range,
// function (closure), undef.
//
// Values are immutable. Lists, strings and ranges are shared, so that copying a
// Value takes constant time however long the list is: every read of a variable
// and every argument passed makes a copy.
// ---------------------------------------------------------------------------
struct Value {
    // In the order of the variant's alternatives below.
    enum class Tag { Undef, Number, Bool, Vector, String, Range, Function };

    // Kept as its bounds, not as a list: echo() prints "[a : b : c]", and a long
    // range takes no memory. See Interpreter::rangeLength() and expandRange().
    struct Range {
        double start = 0.0;
        double step = 1.0;
        double end = 0.0;
        bool operator==(const Range&) const = default;
    };

    // ---- Factories --------------------------------------------------------
    static Value fromNumber(double v) { return Value(Data(v)); }
    static Value fromBool(bool v) { return Value(Data(v)); }
    static Value fromVec(std::vector<Value> v);
    static Value fromString(std::string s);
    static Value fromRange(double start, double step, double end) {
        return Value(Data(std::make_shared<const Range>(Range{start, step, end})));
    }
    static Value fromClosure(std::shared_ptr<ClosureEnv> env) {
        return Value(Data(std::move(env)));
    }
    static Value undef() { return {}; }

    Value() = default;

    // About how many bytes the lists and strings made by the calling thread take at the
    // moment. What several values share counts once.
    static std::int64_t bytesInUse() { return s_bytesInUse; }

    // ---- Type queries -----------------------------------------------------
    Tag tag() const { return static_cast<Tag>(m_data.index()); }
    bool isNumber() const { return tag() == Tag::Number; }
    bool isBool() const { return tag() == Tag::Bool; }
    bool isVector() const { return tag() == Tag::Vector; }
    bool isString() const { return tag() == Tag::String; }
    bool isRange() const { return tag() == Tag::Range; }
    bool isFunction() const { return tag() == Tag::Function; }
    bool isUndef() const { return tag() == Tag::Undef; }

    // ---- Accessors --------------------------------------------------------
    // For a value of another type, these give 0, false or something empty.
    double asNumber() const {
        const double* v = std::get_if<double>(&m_data);
        return v ? *v : 0.0;
    }
    bool asBool() const {
        const bool* v = std::get_if<bool>(&m_data);
        return v && *v;
    }
    const std::vector<Value>& asVec() const;
    const std::string& asString() const;
    const Range& asRange() const { return shared<Range>(); }
    // Which FunctionLit to invoke, and the scope it was written in.
    const std::shared_ptr<ClosureEnv>& asClosure() const {
        static const std::shared_ptr<ClosureEnv> none;
        const auto* v = std::get_if<std::shared_ptr<ClosureEnv>>(&m_data);
        return v ? *v : none;
    }

    // The boolean `true` itself, not just something truthy. OpenSCAD reads the
    // flags of its builtins this way: center=1 does not center.
    bool isTrue() const { return asBool(); }

    // ---- Truthiness (OpenSCAD semantics) ----------------------------------
    // 0, empty vector, and undef are falsy; everything else truthy.
    explicit operator bool() const {
        switch (tag()) {
        case Tag::Number:
            return asNumber() != 0.0;
        case Tag::Bool:
            return asBool();
        case Tag::Vector:
            return !asVec().empty();
        case Tag::String:
            return !asString().empty();
        case Tag::Range:
        case Tag::Function:
            return true;
        case Tag::Undef:
            break;
        }
        return false;
    }

  private:
    // Adds to bytesInUse() while it exists.
    class Counted {
      public:
        explicit Counted(std::size_t bytes) : m_bytes(static_cast<std::int64_t>(bytes)) {
            s_bytesInUse += m_bytes;
        }
        ~Counted() { s_bytesInUse -= m_bytes; }
        Counted(const Counted&) = delete;
        Counted& operator=(const Counted&) = delete;

      private:
        std::int64_t m_bytes;
    };
    static inline thread_local std::int64_t s_bytesInUse = 0;

    struct List;
    struct Text;
    using Data = std::variant<std::monostate, double, bool, std::shared_ptr<const List>,
                              std::shared_ptr<const Text>, std::shared_ptr<const Range>,
                              std::shared_ptr<ClosureEnv>>;

    explicit Value(Data data) : m_data(std::move(data)) {}

    // The pointer is null in a value that has been moved from.
    template <typename T>
    const T& shared() const {
        static const T none{};
        const auto* v = std::get_if<std::shared_ptr<const T>>(&m_data);
        return v && *v ? **v : none;
    }

    Data m_data;
};

// A list's elements. Freed without unlimited recursion, because lists can be
// nested to any depth: `function f(n, a = []) = n == 0 ? a : f(n - 1, [a]);`
struct Value::List {
    std::vector<Value> items;

    Counted counted;

    explicit List(std::vector<Value> v)
        : items(std::move(v)), counted(sizeof(List) + items.capacity() * sizeof(Value)) {}
    ~List();
    List(const List&) = delete;
    List& operator=(const List&) = delete;
};

struct Value::Text {
    std::string chars;
    Counted counted;

    explicit Text(std::string s) : chars(std::move(s)), counted(sizeof(Text) + chars.capacity()) {}
};

inline Value Value::fromString(std::string s) {
    return Value(Data(std::make_shared<const Text>(std::move(s))));
}

inline const std::string& Value::asString() const {
    static const std::string none;
    const auto* v = std::get_if<std::shared_ptr<const Text>>(&m_data);
    return v && *v ? (*v)->chars : none;
}

inline Value Value::fromVec(std::vector<Value> v) {
    return Value(Data(std::make_shared<const List>(std::move(v))));
}

inline const std::vector<Value>& Value::asVec() const {
    static const std::vector<Value> none;
    const auto* v = std::get_if<std::shared_ptr<const List>>(&m_data);
    return v && *v ? (*v)->items : none;
}

// What a function value consists of.
struct ClosureEnv {
    const FunctionLit* def = nullptr; // params + body
    // The scope the literal was written in, shared rather than copied: the
    // body sees the variables as they are when it's called, including those
    // assigned after the literal. CapturedScopes (Scope.h) breaks the
    // reference cycle this makes when the closure is stored in that scope.
    std::shared_ptr<Scope> scope;
    // The name it was directly assigned to (`name = function(...) ...;`), if
    // any, for error messages.
    std::string name;
};

} // namespace chisel::lang
