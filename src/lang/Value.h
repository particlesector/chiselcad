#pragma once
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace chisel::lang {

struct FunctionLit; // Expr.h — only referenced by pointer here
struct ClosureEnv;  // defined below, after Value
struct Scope;       // Scope.h

// ---------------------------------------------------------------------------
// Value — the runtime type produced by evaluating an expression.
//
// OpenSCAD types: number (double), bool, string, vector (list), range,
// function (closure), undef. Strings are included for completeness but not
// yet used in geometry.
// ---------------------------------------------------------------------------
struct Value {
    enum class Tag { Number, Bool, Vector, String, Range, Function, Undef };

    Tag tag = Tag::Undef;

    double             number  = 0.0;
    bool               boolean = false;
    std::vector<Value> vec;
    std::string        str;
    // Range only — kept lazy (not expanded into `vec`) so a range's identity
    // (echo() prints "[a:b:c]", not an expanded list) and cost stay distinct
    // from an actual list; consumers that need the iterated values call
    // Interpreter::expandRange(rangeStart, rangeStep, rangeEnd).
    double rangeStart = 0.0;
    double rangeStep  = 1.0;
    double rangeEnd   = 0.0;
    // Function only — the closure: which FunctionLit AST node to invoke, and
    // the scope `function(...) ...` was written in. A shared_ptr so copying a
    // Value (e.g. storing it in a list, passing it as an argument) is cheap.
    std::shared_ptr<ClosureEnv> closure;

    // ---- Factories --------------------------------------------------------
    static Value fromNumber(double v)  { Value r; r.tag = Tag::Number; r.number  = v;             return r; }
    static Value fromBool  (bool   v)  { Value r; r.tag = Tag::Bool;   r.boolean = v;             return r; }
    static Value fromVec   (std::vector<Value> v) { Value r; r.tag = Tag::Vector; r.vec = std::move(v); return r; }
    static Value fromString(std::string s)        { Value r; r.tag = Tag::String; r.str = std::move(s); return r; }
    static Value fromRange(double start, double step, double end) {
        Value r; r.tag = Tag::Range;
        r.rangeStart = start; r.rangeStep = step; r.rangeEnd = end;
        return r;
    }
    static Value fromClosure(std::shared_ptr<ClosureEnv> env) {
        Value r; r.tag = Tag::Function; r.closure = std::move(env); return r;
    }
    static Value undef()               { return {}; }

    // ---- Type queries -----------------------------------------------------
    bool isNumber()   const { return tag == Tag::Number;   }
    bool isBool()     const { return tag == Tag::Bool;     }
    bool isVector()   const { return tag == Tag::Vector;   }
    bool isString()   const { return tag == Tag::String;   }
    bool isRange()    const { return tag == Tag::Range;    }
    bool isFunction() const { return tag == Tag::Function; }
    bool isUndef()    const { return tag == Tag::Undef;    }

    // ---- Accessors --------------------------------------------------------
    double             asNumber() const { return number;  }
    bool               asBool()   const { return boolean; }
    const std::vector<Value>& asVec() const { return vec; }
    const std::string& asString() const { return str;     }

    // The boolean `true` itself, not just something truthy. OpenSCAD reads the
    // flags of its builtins this way: center=1 does not center.
    bool isTrue() const { return isBool() && boolean; }

    // ---- Truthiness (OpenSCAD semantics) ----------------------------------
    // 0, empty vector, and undef are falsy; everything else truthy.
    explicit operator bool() const {
        switch (tag) {
        case Tag::Number:   return number != 0.0;
        case Tag::Bool:     return boolean;
        case Tag::Vector:   return !vec.empty();
        case Tag::String:   return !str.empty();
        case Tag::Range:    return true;
        case Tag::Function: return true;
        default:            return false;
        }
    }
};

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
