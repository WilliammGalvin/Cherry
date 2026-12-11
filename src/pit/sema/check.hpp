#pragma once

#include <pit/ast/tree.hpp>
#include <pit/sema/context.hpp>
#include <pit/sema/declare.hpp>
#include <pit/sema/resolve.hpp>

#include <string>
#include <vector>

namespace pit::sema {

// Hover target recorded while checking a body: the token that resolves
// plus a ready-to-display line, e.g. "local x: i32". `def`/`def_file`/
// `def_token` identify where the resolved name is declared (the def-table
// entry when there is one; locals and captures, which have no entry,
// still record their declaration token and file with `def == none`).
struct resolved_use {
  ast::token_id token{ast::token_id::none};
  def_id def{def_id::none};
  file_id def_file{file_id::none};
  ast::token_id def_token{ast::token_id::none};
  std::string detail;
};

void check_bodies(sema_context &cx, const ast::tree &tree, file_id file,
                  def_id module_id, module_scope &scope,
                  const token_text_fn &token_text,
                  std::vector<resolved_use> *uses = nullptr);

} // namespace pit::sema
