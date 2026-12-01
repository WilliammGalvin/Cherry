#pragma once

#include <pit/ast/tree.hpp>
#include <pit/sema/context.hpp>
#include <pit/sema/declare.hpp>
#include <pit/sema/resolve.hpp>

namespace pit::sema {

// Type-checks every function body: declared-before-use, call arity and
// argument compatibility, assignment and return compatibility, boolean
// conditions, and loop discipline. Reports into cx.diags; callers should
// skip this when signature resolution already errored.
void check_bodies(sema_context &cx, const ast::tree &tree, file_id file,
                  def_id module, module_scope &scope,
                  const token_text_fn &token_text);

} // namespace pit::sema
