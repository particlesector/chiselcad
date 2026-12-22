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
    std::vector<const ClosureEnv*> own;
    for (const auto& [name, value] : scope->vars) {
        const auto& closure = value.closure;
        if (!closure || closure->scope != scope ||
            std::find(own.begin(), own.end(), closure.get()) != own.end())
            continue;
        // Several variables may hold the same closure (`g = f;`).
        const auto holders =
            std::count_if(scope->vars.begin(), scope->vars.end(),
                          [&](const auto& var) { return var.second.closure == closure; });
        if (closure.use_count() != holders)
            return false;
        own.push_back(closure.get());
    }
    return scope.use_count() == static_cast<long>(own.size()) + 1;
}

void CapturedScopes::reclaim(ScopePtr scope) {
    while (scope) {
        if (scope->captured && onlyReferencedByItself(scope))
            const auto vars = std::exchange(scope->vars, {});
        if (scope.use_count() > 1)
            return; // still in use, and so are the scopes around it
        ScopePtr parent = scope->parent;
        scope = std::move(parent);
    }
}

} // namespace chisel::lang
