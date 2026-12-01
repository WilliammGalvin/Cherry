#include "support/test.hpp"

#include <pit/ast/extra.hpp>
#include <pit/ast/node_tag.hpp>
#include <pit/ast/tree.hpp>

namespace {

using pit::ast::node_id;
using pit::ast::node_tag;

int test_tree_basics() {
  cherry_test::counter c;
  cherry_test::active = &c;

  pit::ast::tree tree;
  CHERRY_CHECK(tree.node_count() == 1);
  CHERRY_CHECK(tree.items().empty());

  const auto fn = tree.add(node_tag::fn_decl, pit::ast::token_id{0});
  CHERRY_CHECK(tree.tag(fn) == node_tag::fn_decl);
  tree.add_root(fn);
  CHERRY_CHECK(tree.items().size() == 1);
  CHERRY_CHECK(tree.items()[0] == fn);

  const std::vector<node_id> ids{fn};
  const auto range =
      tree.add_range(std::span<node_id>(const_cast<node_id *>(ids.data()),
                                        ids.size()));
  CHERRY_CHECK(tree.range<node_id>(range).size() == 1);

  const auto extra = tree.add_extra(pit::ast::call_extra{range});
  const auto back = tree.extra<pit::ast::call_extra>(extra);
  CHERRY_CHECK(static_cast<std::uint32_t>(back.args.start) ==
               static_cast<std::uint32_t>(range.start));

  cherry_test::active = nullptr;
  return cherry_test::report("ast-tree");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_tree_basics();
  return failures == 0 ? 0 : 1;
}
