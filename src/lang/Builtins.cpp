#include "Builtins.h"

#include <algorithm>
#include <initializer_list>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace chisel::lang {

namespace {

using Params = std::unordered_map<std::string, ExprPtr>;

// ---------------------------------------------------------------------------
// Arguments
// ---------------------------------------------------------------------------

// Stores the call's arguments by name. positionalNames are the module's
// declared parameters, in order. Like in OpenSCAD, each positional argument
// fills the next one whatever named ones surround it, and an argument given
// twice takes the later value: `cube(2, true)` is size=2, center=true, and
// `cylinder(h=8, 5)` is h=5. Every value stays an expression, to be
// type-checked once it's evaluated. Returns whether there were more positional
// arguments than names; those are discarded.
bool bindArgs(ModuleCallNode& call, Params& params,
              std::initializer_list<const char*> positionalNames) {
    std::size_t posIdx = 0;
    for (auto& arg : call.args) {
        if (!arg.name.empty()) {
            params[arg.name] = std::move(arg.value);
        } else {
            if (posIdx < positionalNames.size())
                params[positionalNames.begin()[posIdx]] = std::move(arg.value);
            ++posIdx;
        }
    }
    return posIdx > positionalNames.size();
}

// The same, but with positional arguments stored as "_pos0", "_pos1", ...
void bindArgsByPosition(ModuleCallNode& call, Params& params) {
    int posIdx = 0;
    for (auto& arg : call.args)
        params[arg.name.empty() ? "_pos" + std::to_string(posIdx++) : arg.name] =
            std::move(arg.value);
}

// Warns about arguments that the builtin doesn't take: positional ones beyond
// the declared parameters, and named ones among params that aren't known.
void warnIgnoredArgs(const ModuleCallNode& call, bool surplus, const Params& params,
                     std::initializer_list<std::string_view> known, DiagList& diags) {
    auto warn = [&](std::string msg) {
        diags.push_back({DiagLevel::Warning, std::move(msg), call.loc, ""});
    };
    if (surplus)
        warn("Too many unnamed arguments supplied to " + call.name + "()");
    for (const auto& [name, value] : params)
        if (name[0] != '$' && std::find(known.begin(), known.end(), name) == known.end())
            warn("variable " + name + " not specified as parameter of " + call.name + "()");
}

// Moves over what every node type has.
template <typename Node>
Node nodeFor(ModuleCallNode& call) {
    Node node;
    node.loc = call.loc;
    node.modifiers = call.modifiers;
    if constexpr (requires { node.children; })
        node.children = std::move(call.children);
    return node;
}

// ---------------------------------------------------------------------------
// One function per node type
// ---------------------------------------------------------------------------

// A primitive's children, if any, are dropped. Every OpenSCAD module call
// accepts them, even if it has no use for them (upstream's test corpus has
// `module obj2D() polygon(...) square(...);`).
template <PrimitiveNode::Kind K>
AstNode makePrimitiveNode(ModuleCallNode& call, DiagList&) {
    using Kind = PrimitiveNode::Kind;
    auto node = nodeFor<PrimitiveNode>(call);
    node.kind = K;
    if constexpr (K == Kind::Cube || K == Kind::Square2D)
        bindArgs(call, node.params, {"size", "center"});
    else if constexpr (K == Kind::Sphere || K == Kind::Circle2D)
        bindArgs(call, node.params, {"r"});
    else if constexpr (K == Kind::Cylinder)
        bindArgs(call, node.params, {"h", "r1", "r2", "center"});
    else
        bindArgs(call, node.params, {"points", "paths"});
    return node;
}

// Any arguments are accepted: minkowski() for example has a `convexity`, which
// like render()'s is only a hint for OpenSCAD's preview.
template <BooleanNode::Op Op>
AstNode makeBooleanNode(ModuleCallNode& call, DiagList&) {
    auto node = nodeFor<BooleanNode>(call);
    node.op = Op;
    bindArgs(call, node.args, {});
    return node;
}

// Every argument is optional: an empty list (e.g. mirror(), valid in OpenSCAD)
// leaves node.vec unset, so CsgEvaluator::makeMatrix falls back to each
// transform's own default. For rotate(), 'a' is the angle (scalar degrees, or a
// 3-element [x,y,z] Euler-angle vector) and 'v' the axis, only meaningful when
// 'a' is a scalar.
template <TransformNode::Kind K>
AstNode makeTransformNode(ModuleCallNode& call, DiagList& diags) {
    using Kind = TransformNode::Kind;
    auto node = nodeFor<TransformNode>(call);
    node.kind = K;
    auto take = [&](const char* name) {
        auto arg = node.args.extract(name);
        return arg ? std::move(arg.mapped()) : ExprPtr{};
    };
    bool surplus = false;
    if constexpr (K == Kind::Rotate) {
        surplus = bindArgs(call, node.args, {"a", "v"});
        node.vec = take("a");
        node.axis = take("v");
    } else {
        const char* name = K == Kind::Matrix ? "m" : "v";
        surplus = bindArgs(call, node.args, {name});
        node.vec = take(name);
    }
    warnIgnoredArgs(call, surplus, node.args, {}, diags);
    return node;
}

// render() has no transform of its own. Its convexity is only a hint for
// OpenSCAD's preview, so any arguments are accepted.
AstNode makeRender(ModuleCallNode& call, DiagList&) {
    auto node = nodeFor<TransformNode>(call);
    node.kind = TransformNode::Kind::Identity;
    bindArgs(call, node.args, {});
    return node;
}

// color(c) / color(c, alpha) / color(c=..., alpha=...)
AstNode makeColor(ModuleCallNode& call, DiagList&) {
    auto node = nodeFor<ColorNode>(call);
    bool sawPositional = false;
    for (auto& arg : call.args) {
        if (arg.name.empty())
            (sawPositional ? node.alphaExpr : node.colorExpr) = std::move(arg.value);
        else if (arg.name[0] == '$')
            node.args[arg.name] = std::move(arg.value);
        else
            (arg.name == "alpha" ? node.alphaExpr : node.colorExpr) = std::move(arg.value);
        sawPositional = sawPositional || arg.name.empty();
    }
    return node;
}

template <ExtrusionNode::Kind K>
AstNode makeExtrusionNode(ModuleCallNode& call, DiagList&) {
    auto node = nodeFor<ExtrusionNode>(call);
    node.kind = K;
    bindArgsByPosition(call, node.params);
    return node;
}

AstNode makeOffsetNode(ModuleCallNode& call, DiagList& diags) {
    auto node = nodeFor<OffsetNode>(call);
    const bool surplus = bindArgs(call, node.params, {"r"});
    warnIgnoredArgs(call, surplus, node.params, {"r", "delta", "chamfer"}, diags);
    return node;
}

AstNode makeProjectionNode(ModuleCallNode& call, DiagList&) {
    auto node = nodeFor<ProjectionNode>(call);
    bindArgsByPosition(call, node.params);
    return node;
}

// intersection_for() and assign() take any number of variables, in order.
void warnUnnamed(const ModuleArg& arg, const ModuleCallNode& call, DiagList& diags) {
    if (arg.name.empty())
        diags.push_back({DiagLevel::Warning, kMissingVariableName, call.loc, ""});
}

// Shares for()'s node, and only differs in how CsgEvaluator combines the
// iterations' results. Without a name, it still runs once per value.
AstNode makeIntersectionFor(ModuleCallNode& call, DiagList& diags) {
    auto node = nodeFor<ForNode>(call);
    node.isIntersection = true;
    for (auto& arg : call.args) {
        warnUnnamed(arg, call, diags);
        node.clauses.push_back({std::move(arg.name), std::move(arg.value)});
    }
    return node;
}

// assign(x = ..., ...) { ... } is the deprecated statement form of let().
AstNode makeAssignNode(ModuleCallNode& call, DiagList& diags) {
    auto node = nodeFor<LetNode>(call);
    for (auto& arg : call.args) {
        warnUnnamed(arg, call, diags);
        if (!arg.name.empty())
            node.bindings.emplace_back(std::move(arg.name), std::move(arg.value));
    }
    return node;
}

// ---------------------------------------------------------------------------
// The builtin modules. nullptr marks those that CsgEvaluator handles as a
// ModuleCallNode.
// ---------------------------------------------------------------------------
using MakeNode = AstNode (*)(ModuleCallNode&, DiagList&);

const std::unordered_map<std::string_view, MakeNode> kBuiltins = {
    {"cube", makePrimitiveNode<PrimitiveNode::Kind::Cube>},
    {"sphere", makePrimitiveNode<PrimitiveNode::Kind::Sphere>},
    {"cylinder", makePrimitiveNode<PrimitiveNode::Kind::Cylinder>},
    {"square", makePrimitiveNode<PrimitiveNode::Kind::Square2D>},
    {"circle", makePrimitiveNode<PrimitiveNode::Kind::Circle2D>},
    {"polygon", makePrimitiveNode<PrimitiveNode::Kind::Polygon2D>},
    {"union", makeBooleanNode<BooleanNode::Op::Union>},
    {"difference", makeBooleanNode<BooleanNode::Op::Difference>},
    {"intersection", makeBooleanNode<BooleanNode::Op::Intersection>},
    {"hull", makeBooleanNode<BooleanNode::Op::Hull>},
    {"minkowski", makeBooleanNode<BooleanNode::Op::Minkowski>},
    {"translate", makeTransformNode<TransformNode::Kind::Translate>},
    {"rotate", makeTransformNode<TransformNode::Kind::Rotate>},
    {"scale", makeTransformNode<TransformNode::Kind::Scale>},
    {"mirror", makeTransformNode<TransformNode::Kind::Mirror>},
    {"multmatrix", makeTransformNode<TransformNode::Kind::Matrix>},
    {"render", makeRender},
    {"color", makeColor},
    {"linear_extrude", makeExtrusionNode<ExtrusionNode::Kind::Linear>},
    {"rotate_extrude", makeExtrusionNode<ExtrusionNode::Kind::Rotate>},
    {"offset", makeOffsetNode},
    {"projection", makeProjectionNode},
    {"intersection_for", makeIntersectionFor},
    {"assign", makeAssignNode},
    {"group", nullptr},
    {"children", nullptr},
    {"child", nullptr},
    {"import", nullptr},
    {"surface", nullptr},
    {"text", nullptr},
    {"polyhedron", nullptr},
    {"resize", nullptr},
    {"echo", nullptr},
    {"assert", nullptr},
};

// ---------------------------------------------------------------------------
// Resolver — walks the tree, keeping track of the visible definitions.
// ---------------------------------------------------------------------------
class Resolver {
  public:
    DiagList diags;

    void run(ParseResult& result) {
        for (const auto& def : result.moduleDefs)
            define(def.name, 1);
        for (const ParseResult* library : result.uses)
            for (const auto& def : library->moduleDefs)
                define(def.name, 1);
        block(result.roots);
        for (auto& def : result.moduleDefs)
            module(def);
    }

  private:
    // How many definitions of each builtin's name are visible.
    std::unordered_map<std::string_view, int> m_redefined;

    void define(const std::string& name, int count) {
        if (const auto it = kBuiltins.find(name); it != kBuiltins.end())
            m_redefined[it->first] += count;
    }

    void defineLocals(const ModuleDef& def, int count) {
        for (const auto& stmt : def.body)
            if (const auto* local = std::get_if<LocalModuleDefStmt>(stmt.get()))
                define(local->def.name, count);
    }

    void module(ModuleDef& def) {
        defineLocals(def, 1); // anywhere in the body, even after the call
        block(def.body);
        defineLocals(def, -1);
    }

    void block(std::vector<AstNodePtr>& stmts) {
        for (auto& stmt : stmts)
            node(*stmt);
    }

    void node(AstNode& n) {
        std::visit(
            [&](auto& s) {
                using T = std::decay_t<decltype(s)>;
                if constexpr (std::is_same_v<T, IfNode>) {
                    block(s.thenChildren);
                    block(s.elseChildren);
                } else if constexpr (std::is_same_v<T, LocalModuleDefStmt>) {
                    module(s.def);
                } else if constexpr (requires { s.children; }) {
                    block(s.children);
                }
            },
            n);
        // After the children, to keep this step's locals off the stack for them.
        if (std::holds_alternative<ModuleCallNode>(n))
            resolveCall(n);
    }

    void resolveCall(AstNode& n) {
        auto& call = std::get<ModuleCallNode>(n);
        const auto it = kBuiltins.find(call.name);
        if (it == kBuiltins.end())
            return;
        if (const auto r = m_redefined.find(it->first); r != m_redefined.end() && r->second > 0)
            return;
        if (it->second) {
            AstNode replacement = it->second(call, diags);
            n = std::move(replacement);
        } else {
            call.isBuiltin = true;
        }
    }
};

} // namespace

DiagList resolveBuiltins(ParseResult& result) {
    Resolver resolver;
    resolver.run(result);
    return std::move(resolver.diags);
}

bool isReservedModuleName(std::string_view name) {
    return name == "echo" || name == "assert";
}

} // namespace chisel::lang
