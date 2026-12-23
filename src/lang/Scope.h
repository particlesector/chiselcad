#pragma once
#include "AST.h"
#include "Expr.h"
#include "Value.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace chisel::lang {

struct Scope;
using ScopePtr = std::shared_ptr<Scope>;

// ---------------------------------------------------------------------------
// Scope — the variables and definitions of one block, call or file, linked to
// the scope it's written in.
//
// A name is looked up along the parent links, so code sees the scopes it's
// written inside, whoever calls it. $-variables follow the callers instead,
// and aren't stored here: see Interpreter::m_specials.
//
// Definitions only occur at file scope and directly in a module's body, so
// most scopes have none and `defs` stays null.
// ---------------------------------------------------------------------------
struct Scope {
    template <typename Def>
    using DefMap = std::unordered_map<std::string, const Def*>;
    struct Defs {
        DefMap<FunctionDef> functions;
        DefMap<ModuleDef> modules;
        // At file scope, the files it uses: see ParseResult::uses.
        const std::vector<const ParseResult*>* uses = nullptr;
    };

    explicit Scope(ScopePtr p) : parent(std::move(p)) {}
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

    ScopePtr parent; // null for a file scope
    std::unordered_map<std::string, Value> vars;
    std::shared_ptr<Defs> defs; // shared by all scopes made for the same used file
    // Set once a function literal has been evaluated in this scope or inside
    // it.
    bool captured = false;
    // Set for a scope that stands in for its parent until the call they
    // belong to is over (a `let` in tail position), so that both end at once.
    bool endsWithParent = false;
};

// ---------------------------------------------------------------------------
// CapturedScopes — frees the scopes that function literals were written in.
//
// A function literal shares its scope, so that it sees variables assigned
// after it. Usually it's also stored in that scope (`f = function(x) ...;`),
// and the two then keep each other alive: a shared_ptr cycle. This breaks
// such cycles, for simple cases as soon as the scope is left (see reclaim())
// and for all others on destruction, i.e. when the Interpreter goes away. A
// closure that outlives it can still be printed, but not called.
// ---------------------------------------------------------------------------
class CapturedScopes {
  public:
    CapturedScopes() = default;
    ~CapturedScopes();
    CapturedScopes(const CapturedScopes&) = delete;
    CapturedScopes& operator=(const CapturedScopes&) = delete;

    // Records that a function literal has been evaluated in scope.
    void add(const ScopePtr& scope);

    // Call with a scope that has just ended. Empties it if nothing but its
    // own variables refers to it, and likewise any parents ending with it.
    static void reclaim(ScopePtr scope);

  private:
    std::vector<std::weak_ptr<Scope>> m_scopes;
    std::size_t m_pruneAt = 1024; // size at which to drop expired entries
};

} // namespace chisel::lang
