#include "Scope.h"

#include <algorithm>
#include <utility>

namespace chisel::lang {

// Closures can form a chain of any length, each held by a variable in the
// scope of the next (`function f(n, k) = n == 0 ? k : f(n - 1, function() k);`).
// Freeing them recursively would overflow the stack, so captured scopes hand
// over their contents to the outermost call, which frees them one by one.
Scope::~Scope() {
    if (!captured)
        return;
    struct Contents {
        std::unordered_map<std::string, Value> vars;
        ScopePtr parent;
    };
    thread_local std::vector<Contents> pending;
    thread_local bool draining = false;

    pending.push_back({std::move(vars), std::move(parent)});
    if (draining)
        return;
    draining = true;
    while (!pending.empty()) {
        const Contents next = std::move(pending.back());
        pending.pop_back();
    }
    draining = false;
}

CapturedScopes::~CapturedScopes() {
    for (const auto& weak : m_scopes)
        if (const ScopePtr scope = weak.lock()) {
            // Moved out first, so that the scope is already empty while its
            // variables, and perhaps other scopes with them, are destroyed.
            const auto vars = std::exchange(scope->vars, {});
        }
}

void CapturedScopes::add(const ScopePtr& scope) {
    // The scopes around it too: a closure keeps those alive as well, and may
    // end up being stored in one of them (`f = let(a = 1) function() a;`).
    for (const ScopePtr* s = &scope; *s && !(*s)->captured; s = &(*s)->parent) {
        (*s)->captured = true;
        if (m_scopes.size() >= m_pruneAt) {
            std::erase_if(m_scopes, [](const auto& weak) { return weak.expired(); });
            m_pruneAt = std::max<std::size_t>(1024, 2 * m_scopes.size());
        }
        m_scopes.push_back(*s);
    }
}

// Whether nothing refers to scope but the caller's one pointer and closures
// that in turn only the scope's own variables refer to.
static bool onlyReferencedByItself(const ScopePtr& scope) {
    // How many of the variables hold each closure (`g = f;`).
    std::unordered_map<const ClosureEnv*, long> holders;
    for (const auto& [name, value] : scope->vars)
        if (value.asClosure() && value.asClosure()->scope == scope)
            ++holders[value.asClosure().get()];
    if (scope.use_count() != static_cast<long>(holders.size()) + 1)
        return false;
    for (const auto& [name, value] : scope->vars)
        if (value.asClosure() && value.asClosure()->scope == scope &&
            value.asClosure().use_count() != holders[value.asClosure().get()])
            return false;
    return true;
}

void CapturedScopes::reclaim(ScopePtr scope) {
    while (scope) {
        if (scope->captured && onlyReferencedByItself(scope))
            const auto vars = std::exchange(scope->vars, {});
        // Never looks at a scope that's still active: it couldn't be freed,
        // and checking it after each call would take time proportional to
        // the number of variables around the callee.
        if (!scope->endsWithParent || scope.use_count() > 1)
            return;
        ScopePtr parent = scope->parent;
        scope = std::move(parent);
    }
}

} // namespace chisel::lang
