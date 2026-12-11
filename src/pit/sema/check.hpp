#pragma once

#include <pit/ast/tree.hpp>
#include <pit/sema/context.hpp>
#include <pit/sema/declare.hpp>
#include <pit/sema/resolve.hpp>

#include <string>
#include <vector>

namespace pit::sema {

// Hover target recorded while checking a body: the token that resolves
// plus a ready-to-display line, e.g. "local x: i32".
struct resolved_use {
  ast::token_id token{ast::token_id::none};
  std::string detail;
};

void check_bodies(sema_context &cx, const ast::tree &tree, file_id file,
                  def_id module_id, module_scope &scope,
                  const token_text_fn &token_text,
                  std::vector<resolved_use> *uses = nullptr);

} // namespace pit::sema
