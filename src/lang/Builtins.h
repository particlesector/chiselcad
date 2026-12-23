#pragma once
#include "AST.h"
#include "Diagnostic.h"

#include <string_view>

namespace chisel::lang {

// ---------------------------------------------------------------------------
// Builtin modules
//
// The Parser turns every `name(...) ...` statement into a ModuleCallNode,
// because it can't tell yet whether that's a builtin: a module that the script
// defines replaces the builtin of the same name, and its definition may come
// later in the file or from another one.
//
// Once a file is complete, resolveBuiltins() settles it. This doesn't have to
// wait until evaluation, since modules are lexically scoped: a call refers to
// a definition in one of the module bodies around it or at file scope, or else
// to the builtin.
// ---------------------------------------------------------------------------

// Replaces every call to a builtin module with its own node type
// (PrimitiveNode, TransformNode, ...), or sets ModuleCallNode::isBuiltin for
// those that don't have one. Calls to user-defined modules stay as they are.
//
// `result` must include the content of any files it includes and the
// definitions of those it uses. Definitions with a useDepth of 1 or more must
// have been resolved already, as part of the file they come from: they don't
// see this file's modules.
//
// Returns errors and warnings about the arguments of builtins, without a
// Diagnostic::filePath.
DiagList resolveBuiltins(ParseResult& result);

// echo and assert are the only modules with an ordinary name that can't be
// redefined: they're keywords in OpenSCAD.
bool isReservedModuleName(std::string_view name);

// The warning for a value in for(), let(), etc. that has no variable name.
inline constexpr const char* kMissingVariableName = "expected 'name = value'; the value is unused";

} // namespace chisel::lang
