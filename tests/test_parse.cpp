#include "support/test.hpp"

#include <common/io/source_manager.hpp>
#include <common/lexing/token.hpp>
#include <pit/ast/node_tag.hpp>
#include <pit/lex/lexer.hpp>
#include <pit/parse/parser.hpp>

#include <span>
#include <string_view>
#include <vector>

namespace {

pit::parse::parse_result parse_text(std::string_view text,
                                    std::vector<common::lexing::token> &held,
                                    common::io::source_info &info) {
  info = common::io::source_info{std::string_view{}, text};
  pit::lex::lexer lx(0, info);
  if (!lx.lex())
    return std::unexpected(pit::parse::parse_error{"lex failed", 0, 1, 1});
  held = lx.tokens();
  const std::span<const common::lexing::token> view(held.data(), held.size());
  pit::parse::parser p{view};
  return p.parse();
}

int test_fn_decl() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::vector<common::lexing::token> held;
  common::io::source_info info;
  auto res = parse_text("fn main(): void { return; }", held, info);
  CHERRY_CHECK(res.has_value());
  if (res) {
    CHERRY_CHECK(res->items().size() == 1);
    const auto root = res->items()[0];
    CHERRY_CHECK(res->tag(root) == pit::ast::node_tag::fn_decl);
  }

  cherry_test::active = nullptr;
  return cherry_test::report("parse-fn");
}

int test_statements_exprs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::vector<common::lexing::token> held;
  common::io::source_info info;

  auto if_res =
      parse_text("fn f(): void { if a { return; } else { return; } }", held,
                 info);
  CHERRY_CHECK(if_res.has_value());

  auto while_res =
      parse_text("fn f(): void { while a { break; } }", held, info);
  CHERRY_CHECK(while_res.has_value());

  auto expr_res = parse_text(
      "fn f(): void { const i32 x = 1 + 2 * 3; x = 4; f(x); }", held, info);
  CHERRY_CHECK(expr_res.has_value());

  auto local_res =
      parse_text("fn f(i32 x): i32 { return x; }", held, info);
  CHERRY_CHECK(local_res.has_value());

  cherry_test::active = nullptr;
  return cherry_test::report("parse-stmts");
}

int test_errors() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::vector<common::lexing::token> held;
  common::io::source_info info;

  CHERRY_CHECK(!parse_text("not a decl", held, info).has_value());
  CHERRY_CHECK(!parse_text("fn main(: void {}", held, info).has_value());
  CHERRY_CHECK(!parse_text("fn main(): void { if }", held, info).has_value());
  const auto empty = parse_text("", held, info);
  CHERRY_CHECK(empty.has_value());
  if (empty)
    CHERRY_CHECK(empty->items().empty());

  cherry_test::active = nullptr;
  return cherry_test::report("parse-errors");
}

int test_extern_decl() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::vector<common::lexing::token> held;
  common::io::source_info info;

  const auto res =
      parse_text("extern fn puts(*u8 s): i32; fn main(): i32 { return 0; }",
                 held, info);
  CHERRY_CHECK(res.has_value());
  if (res) {
    CHERRY_CHECK(res->items().size() == 2);
    if (res->items().size() == 2) {
      CHERRY_CHECK(res->tag(res->items()[0]) == pit::ast::node_tag::extern_fn);
      CHERRY_CHECK(res->tag(res->items()[1]) == pit::ast::node_tag::fn_decl);
    }
  }

  // Missing trailing semicolon is an error.
  CHERRY_CHECK(!parse_text("extern fn puts(*u8 s): i32", held, info).has_value());
  // Pointer-to-pointer parses.
  CHERRY_CHECK(parse_text("extern fn f(**u8 p): void;", held, info).has_value());

  cherry_test::active = nullptr;
  return cherry_test::report("parse-extern");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_fn_decl();
  failures += test_statements_exprs();
  failures += test_errors();
  failures += test_extern_decl();
  return failures == 0 ? 0 : 1;
}
