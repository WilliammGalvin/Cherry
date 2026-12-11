#pragma once

#include "pit/ast/node.hpp"
#include "pit/ast/tree.hpp"
#include <pit/sema/context.hpp>
#include <pit/sema/declare.hpp>

#include <functional>
#include <span>
#include <string_view>

namespace pit::sema {

using token_text_fn = std::function<std::string_view(ast::token_id)>;

void resolve_signatures(sema_context &cx, const ast::tree &tree, file_id file,
                        def_id module_id, module_scope &scope,
                        const token_text_fn &token_text);

// Multi-file resolution for whole programs: every file's tree/text is
// available so cross-file struct references resolve with the correct tree.
void resolve_all_signatures(
    sema_context &cx, std::span<const ast::tree *const> trees,
    std::span<const file_id> files, def_id module_id, module_scope &scope,
    std::span<const token_text_fn> texts);

} // namespace pit::sema
