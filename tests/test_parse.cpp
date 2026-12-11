#include "support/test.hpp"

#include <common/io/source_manager.hpp>
#include <common/lexing/token.hpp>
#include <pit/ast/extra.hpp>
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
  pit::parse::parser p{view, text, lx.doc_comments()};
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

  return cherry_test::report("parse-extern");
}

int test_for_and_literals() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::vector<common::lexing::token> held;
  common::io::source_info info;

  auto res = parse_text("fn f(): i32 {\n"
                        "  i32 total = 0;\n"
                        "  for i32 i = 1; i <= 10; i = i + 1 {\n"
                        "    total = total + i;\n"
                        "  }\n"
                        "  return total;\n"
                        "}",
                        held, info);
  CHERRY_CHECK(res.has_value());
  if (res) {
    bool saw_for = false;
    for (std::uint32_t i = 0; i < res->node_count(); ++i) {
      if (res->tag(static_cast<pit::ast::node_id>(i)) ==
                   pit::ast::node_tag::for_stmt)
        saw_for = true;
    }
    CHERRY_CHECK(saw_for);
  }

  CHERRY_CHECK(parse_text("fn f(): f64 { return 1.5; }", held, info).has_value());
  CHERRY_CHECK(parse_text("extern fn putchar(i32 c): i32;", held, info).has_value());
  CHERRY_CHECK(parse_text("fn f(): void { putchar('A'); }", held, info).has_value());

  // Missing step and missing semicolons are errors.
  CHERRY_CHECK(
      !parse_text("fn f(): void { for i32 i = 0; i < 1 { } }", held, info).has_value());
  CHERRY_CHECK(
      !parse_text("fn f(): void { for i32 i = 0 i < 1; i = i + 1 { } }", held, info).has_value());

  return cherry_test::report("parse-for");
}

int test_struct_decl() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::vector<common::lexing::token> held;
  common::io::source_info info;

  auto res = parse_text("struct Point { x: i32; y: i32; }", held, info);
  CHERRY_CHECK(res.has_value());
  if (res) {
    CHERRY_CHECK(res->items().size() == 1);
    const auto root = res->items()[0];
    CHERRY_CHECK(res->tag(root) == pit::ast::node_tag::struct_decl);
    const auto se =
        res->extra<pit::ast::struct_extra>(res->lhs_extra(root));
    CHERRY_CHECK(se.generic_params.start == se.generic_params.end);
    const auto fields = res->range<pit::ast::node_id>(se.fields);
    CHERRY_CHECK(fields.size() == 2);
    for (const auto f : fields)
      CHERRY_CHECK(res->tag(f) == pit::ast::node_tag::field_decl);
  }

  auto gen =
      parse_text("struct vector<T> { data: T*; length: usize; }", held, info);
  CHERRY_CHECK(gen.has_value());
  if (gen) {
    const auto root = gen->items()[0];
    CHERRY_CHECK(gen->tag(root) == pit::ast::node_tag::struct_decl);
    const auto se =
        gen->extra<pit::ast::struct_extra>(gen->lhs_extra(root));
    const auto params = gen->range<pit::ast::node_id>(se.generic_params);
    CHERRY_CHECK(params.size() == 1);
    if (params.size() == 1)
      CHERRY_CHECK(gen->tag(params[0]) == pit::ast::node_tag::generic_param);
    const auto fields = gen->range<pit::ast::node_id>(se.fields);
    CHERRY_CHECK(fields.size() == 2);
    if (fields.size() == 2) {
      // `data: T*` is a pointer type; `length: usize` is a plain name.
      CHERRY_CHECK(gen->tag(gen->lhs(fields[0])) ==
                   pit::ast::node_tag::type_pointer);
      CHERRY_CHECK(gen->tag(gen->lhs(fields[1])) ==
                   pit::ast::node_tag::type_name);
    }
  }

  // Empty structs are allowed.
  CHERRY_CHECK(parse_text("struct Unit { }", held, info).has_value());

  // Fields require ':' and a trailing ';'.
  CHERRY_CHECK(!parse_text("struct S { x: i32 }", held, info).has_value());
  CHERRY_CHECK(!parse_text("struct S { x i32; }", held, info).has_value());
  CHERRY_CHECK(!parse_text("struct S { x: i32; ", held, info).has_value());

  return cherry_test::report("parse-struct");
}

int test_extended_types() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::vector<common::lexing::token> held;
  common::io::source_info info;

  // Optional, error-union, array, and generic-applied types.
  CHERRY_CHECK(
      parse_text("extern fn f(?u8 x): !void;", held, info).has_value());
  CHERRY_CHECK(
      parse_text("extern fn g(u8[20] x): void;", held, info).has_value());
  CHERRY_CHECK(parse_text(
                   "struct V<T> { p: T*; } fn f(V<i32> v): void { }", held,
                   info)
                   .has_value());

  // Generic functions parse (codegen still rejects them cleanly).
  auto fn =
      parse_text("fn min<T>(T a, T b): T { return a; }", held, info);
  CHERRY_CHECK(fn.has_value());
  if (fn) {
    const auto root = fn->items()[0];
    CHERRY_CHECK(fn->tag(root) == pit::ast::node_tag::fn_decl);
    const auto fe = fn->extra<pit::ast::fn_extra>(fn->lhs_extra(root));
    CHERRY_CHECK(fn->range<pit::ast::node_id>(fe.generic_params).size() == 1);
  }

  // Unterminated generics are errors.
  CHERRY_CHECK(!parse_text("struct S<T { x: T; }", held, info).has_value());
  CHERRY_CHECK(!parse_text("fn f(V<i32 v): void { }", held, info).has_value());

  return cherry_test::report("parse-types");
}

int test_struct_expr() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::vector<common::lexing::token> held;
  common::io::source_info info;

  auto has_tag = [](const pit::parse::parse_result &res,
                    pit::ast::node_tag tag) {
    for (std::uint32_t i = 0; i < res->node_count(); ++i) {
      if (res->tag(static_cast<pit::ast::node_id>(i)) == tag)
        return true;
    }
    return false;
  };

  auto acc = parse_text("fn f(Point p): i32 { return p.x; }", held, info);
  CHERRY_CHECK(acc.has_value());
  if (acc)
    CHERRY_CHECK(has_tag(acc, pit::ast::node_tag::field_access));

  auto nest =
      parse_text("fn f(A a): i32 { return a.b.c; }", held, info);
  CHERRY_CHECK(nest.has_value());

  auto lit = parse_text(
      "fn f(): i32 { Point p = Point { x: 1, y: 2 }; return p.x; }", held,
      info);
  CHERRY_CHECK(lit.has_value());
  if (lit)
    CHERRY_CHECK(has_tag(lit, pit::ast::node_tag::struct_literal));

  CHERRY_CHECK(parse_text("fn f(Point p): void { p.x = 1; }", held, info)
                   .has_value());
  CHERRY_CHECK(parse_text("fn f(Point p): void { p.x += 1; }", held, info)
                   .has_value());
  // Trailing commas are allowed.
  CHERRY_CHECK(parse_text("fn f(): void { Point p = Point { x: 1, }; }", held,
                          info)
                   .has_value());
  // Generic base with arguments.
  CHERRY_CHECK(parse_text("struct B<T> { v: T; }\n"
                          "fn f(): void { B<i32> b = B<i32> { v: 1 }; }",
                          held, info)
                   .has_value());

  // A bare condition is not a struct literal.
  auto cond = parse_text("fn f(): void { if a { return; } }", held, info);
  CHERRY_CHECK(cond.has_value());
  if (cond)
    CHERRY_CHECK(!has_tag(cond, pit::ast::node_tag::struct_literal));

  return cherry_test::report("parse-struct-expr");
}

int test_impl() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::vector<common::lexing::token> held;
  common::io::source_info info;

  auto ok = parse_text("struct C { n: i32; }\n"
                       "impl C {\n"
                       "  fn get(self): i32 { return self.n; }\n"
                       "  fn bump(self: C*): void { self.n = self.n + 1; }\n"
                       "}",
                       held, info);
  CHERRY_CHECK(ok.has_value());
  if (ok) {
    CHERRY_CHECK(ok->items().size() == 2);
    const auto impl = ok->items()[1];
    CHERRY_CHECK(ok->tag(impl) == pit::ast::node_tag::impl_decl);
    const auto methods = ok->range<pit::ast::node_id>(
        ok->extra<pit::ast::impl_extra>(ok->lhs_extra(impl)).methods);
    CHERRY_CHECK(methods.size() == 2);
    if (methods.size() == 2) {
      const auto get = methods[0];
      const auto fe = ok->extra<pit::ast::fn_extra>(ok->lhs_extra(get));
      const auto params = ok->range<pit::ast::node_id>(fe.params);
      CHERRY_CHECK(params.size() == 1);
      if (params.size() == 1)
        CHERRY_CHECK(ok->tag(params[0]) == pit::ast::node_tag::self_param);
      const auto bump = methods[1];
      const auto be = ok->extra<pit::ast::fn_extra>(ok->lhs_extra(bump));
      const auto bparams = ok->range<pit::ast::node_id>(be.params);
      CHERRY_CHECK(bparams.size() == 1);
      if (bparams.size() == 1) {
        CHERRY_CHECK(ok->tag(bparams[0]) == pit::ast::node_tag::param);
        CHERRY_CHECK(ok->tag(ok->lhs(bparams[0])) ==
                     pit::ast::node_tag::type_pointer);
      }
    }
  }

  CHERRY_CHECK(parse_text("struct B<T> { v: T; }\n"
                          "impl<T> B<T> {\n"
                          "  fn get(self): T { return self.v; }\n"
                          "}",
                          held, info)
                   .has_value());

  CHERRY_CHECK(parse_text("struct C { n: i32; }\n"
                          "impl C {\n"
                          "  public {\n"
                          "    fn get(self): i32 { return self.n; }\n"
                          "  }\n"
                          "}",
                          held, info)
                   .has_value());

  auto call = parse_text("fn f(C c): i32 { return c.get(); }", held, info);
  CHERRY_CHECK(call.has_value());
  if (call) {
    bool saw_method_call = false;
    for (std::uint32_t i = 0; i < call->node_count(); ++i) {
      const auto id = static_cast<pit::ast::node_id>(i);
      if (call->tag(id) == pit::ast::node_tag::call &&
          call->tag(call->lhs(id)) == pit::ast::node_tag::field_access)
        saw_method_call = true;
    }
    CHERRY_CHECK(saw_method_call);
  }

  // Impl blocks need a target type.
  CHERRY_CHECK(!parse_text("impl { fn f(self): void { } }", held, info)
                   .has_value());

  return cherry_test::report("parse-impl");
}

int test_optional_expr() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::vector<common::lexing::token> held;
  common::io::source_info info;

  auto has_tag = [](const pit::parse::parse_result &res,
                    pit::ast::node_tag tag) {
    for (std::uint32_t i = 0; i < res->node_count(); ++i) {
      if (res->tag(static_cast<pit::ast::node_id>(i)) == tag)
        return true;
    }
    return false;
  };

  // let bindings, typed and inferred.
  auto let_typed =
      parse_text("fn f(): void { let x: i32 = 1; }", held, info);
  CHERRY_CHECK(let_typed.has_value());
  if (let_typed) {
    const auto root = let_typed->items()[0];
    bool saw_let = false;
    for (std::uint32_t i = 0; i < let_typed->node_count(); ++i) {
      const auto id = static_cast<pit::ast::node_id>(i);
      if (let_typed->tag(id) == pit::ast::node_tag::let_decl &&
          let_typed->lhs(id) != pit::ast::node_id::none)
        saw_let = true;
    }
    CHERRY_CHECK(saw_let);
    (void)root;
  }

  auto let_inferred =
      parse_text("fn f(): void { let x = 1; }", held, info);
  CHERRY_CHECK(let_inferred.has_value());
  if (let_inferred) {
    bool saw_untyped = false;
    for (std::uint32_t i = 0; i < let_inferred->node_count(); ++i) {
      const auto id = static_cast<pit::ast::node_id>(i);
      if (let_inferred->tag(id) == pit::ast::node_tag::let_decl &&
          let_inferred->lhs(id) == pit::ast::node_id::none)
        saw_untyped = true;
    }
    CHERRY_CHECK(saw_untyped);
  }
  // `let x: T;` reserves uninitialized storage (e.g. stack buffers).
  CHERRY_CHECK(
      parse_text("fn f(): void { let x: i32; }", held, info).has_value());

  // none and ?? (right-associative).
  CHERRY_CHECK(parse_text("fn f(): void { f2(none); }", held, info)
                   .has_value());
  auto coal = parse_text("fn f(): i32 { return a ?? b ?? c; }", held, info);
  CHERRY_CHECK(coal.has_value());
  if (coal)
    CHERRY_CHECK(has_tag(coal, pit::ast::node_tag::coalesce));

  // if-let with and without else.
  auto iflet = parse_text("fn f(): void { if (x) |v| { g(v); } }", held, info);
  CHERRY_CHECK(iflet.has_value());
  if (iflet) {
    const auto root = iflet->items()[0];
    bool saw_full = false;
    for (std::uint32_t i = 0; i < iflet->node_count(); ++i) {
      const auto id = static_cast<pit::ast::node_id>(i);
      if (iflet->tag(id) == pit::ast::node_tag::if_full)
        saw_full = true;
    }
    CHERRY_CHECK(saw_full);
    (void)root;
  }
  CHERRY_CHECK(parse_text("fn f(): void { if (x) |v| { g(v); } else { h(); } }",
                          held, info)
                   .has_value());
  // Two captures are rejected.
  CHERRY_CHECK(
      !parse_text("fn f(): void { if (x) |a, b| { } }", held, info)
           .has_value());

  return cherry_test::report("parse-optional");
}

int test_error_union() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::vector<common::lexing::token> held;
  common::io::source_info info;

  auto decl = parse_text("error { out_of_memory, closed, }", held, info);
  CHERRY_CHECK(decl.has_value());
  if (decl) {
    CHERRY_CHECK(decl->items().size() == 1);
    CHERRY_CHECK(decl->tag(decl->items()[0]) ==
                 pit::ast::node_tag::error_decl);
  }

  auto ret = parse_text("fn f(): !i32 { return error.out_of_memory; }", held,
                        info);
  CHERRY_CHECK(ret.has_value());

  auto attempt = parse_text("fn f(): !i32 { return try g(); }", held, info);
  CHERRY_CHECK(attempt.has_value());
  if (attempt) {
    bool saw_try = false;
    for (std::uint32_t i = 0; i < attempt->node_count(); ++i) {
      if (attempt->tag(static_cast<pit::ast::node_id>(i)) ==
          pit::ast::node_tag::try_expr)
        saw_try = true;
    }
    CHERRY_CHECK(saw_try);
  }

  CHERRY_CHECK(parse_text("fn f(): void { defer g(); }", held, info)
                   .has_value());
  CHERRY_CHECK(parse_text("fn f(): void { errdefer g(); }", held, info)
                   .has_value());

  return cherry_test::report("parse-error-union");
}

int test_cast_and_ptr_expr() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::vector<common::lexing::token> held;
  common::io::source_info info;

  auto has_tag = [](const pit::parse::parse_result &res,
                    pit::ast::node_tag tag) {
    for (std::uint32_t i = 0; i < res->node_count(); ++i) {
      if (res->tag(static_cast<pit::ast::node_id>(i)) == tag)
        return true;
    }
    return false;
  };

  CHERRY_CHECK(parse_text("fn f(): i32 { return x as i32; }", held, info)
                   .has_value());
  CHERRY_CHECK(parse_text("fn f(): void { v[i] = 1; }", held, info)
                   .has_value());
  CHERRY_CHECK(parse_text("fn f(): i32 { return *p; }", held, info)
                   .has_value());
  CHERRY_CHECK(parse_text("fn f(): void { g(&x); }", held, info).has_value());
  // `*p as T` parses the dereference first, then the cast.
  auto cast = parse_text("fn f(): i32 { return *p as i32; }", held, info);
  CHERRY_CHECK(cast.has_value());
  if (cast.has_value())
    CHERRY_CHECK(has_tag(cast, pit::ast::node_tag::cast));

  // Static calls: plain and generic bases.
  auto stat = parse_text("fn f(): void { C.new(1); }", held, info);
  CHERRY_CHECK(stat.has_value());
  if (stat.has_value())
    CHERRY_CHECK(has_tag(stat, pit::ast::node_tag::call));
  auto gstat = parse_text("fn f(): void { V<i32>.new(); }", held, info);
  CHERRY_CHECK(gstat.has_value());

  // Generic calls with explicit type arguments.
  auto gcall =
      parse_text("fn f(): void { g<u8>(1, 2); }", held, info);
  CHERRY_CHECK(gcall.has_value());
  if (gcall.has_value())
    CHERRY_CHECK(has_tag(gcall, pit::ast::node_tag::generic_call));

  // While-let drains optionals.
  auto wlet = parse_text(
      "fn f(): void { while (pop()) |v| { use(v); } }", held, info);
  CHERRY_CHECK(wlet.has_value());
  if (wlet.has_value())
    CHERRY_CHECK(has_tag(wlet, pit::ast::node_tag::while_let));

  // Explicit visibility blocks flatten to top-level declarations.
  auto priv = parse_text(
      "private { fn f(): i32 { return 1; } }", held, info);
  CHERRY_CHECK(priv.has_value());
  if (priv.has_value())
    CHERRY_CHECK(has_tag(priv, pit::ast::node_tag::fn_decl));

  // Each file gets at most one public {} and one private {} scope.
  auto two_pub = parse_text(
      "public { fn f(): void {} } public { fn g(): void {} }", held, info);
  CHERRY_CHECK(!two_pub.has_value());
  auto two_priv = parse_text(
      "private { fn f(): void {} } private { fn g(): void {} }", held, info);
  CHERRY_CHECK(!two_priv.has_value());
  auto one_each = parse_text(
      "public { fn f(): void {} } private { fn g(): void {} }", held, info);
  CHERRY_CHECK(one_each.has_value());

  // Visibility is recorded: public{}/lone public stamp flag::is_public,
  // private{}/lone private/bare declarations do not.
  auto first_fn_public = [&](std::string_view text) -> std::optional<bool> {
    auto r = parse_text(text, held, info);
    if (!r)
      return std::nullopt;
    for (pit::ast::node_id n : r->items()) {
      if (r->tag(n) == pit::ast::node_tag::fn_decl)
        return (r->flags(n) & pit::ast::flag::is_public) != 0;
    }
    return std::nullopt;
  };
  CHERRY_CHECK(first_fn_public("public { fn f(): void {} }").value_or(false));
  CHERRY_CHECK(first_fn_public("public fn f(): void {}").value_or(false));
  CHERRY_CHECK(!first_fn_public("private { fn f(): void {} }").value_or(true));
  CHERRY_CHECK(!first_fn_public("private fn f(): void {}").value_or(true));
  CHERRY_CHECK(!first_fn_public("fn f(): void {}").value_or(true));

  // Impl sub-blocks stamp their methods the same way (bare = private).
  auto impl_res = parse_text(
      "struct S { x: i32; } "
      "impl S { fn bare(self): i32 { return 0; } "
      "public { fn open(self): i32 { return 1; } } "
      "private { fn shut(self): i32 { return 2; } } }",
      held, info);
  CHERRY_CHECK(impl_res.has_value());
  if (impl_res) {
    for (pit::ast::node_id n : impl_res->items()) {
      if (impl_res->tag(n) != pit::ast::node_tag::impl_decl)
        continue;
      const auto ie =
          impl_res->extra<pit::ast::impl_extra>(impl_res->lhs_extra(n));
      const auto methods = impl_res->range<pit::ast::node_id>(ie.methods);
      CHERRY_CHECK(methods.size() == 3);
      if (methods.size() == 3) {
        const auto pub = [&](pit::ast::node_id m) {
          return (impl_res->flags(m) & pit::ast::flag::is_public) != 0;
        };
        CHERRY_CHECK(!pub(methods[0])); // bare
        CHERRY_CHECK(pub(methods[1]));  // public { }
        CHERRY_CHECK(!pub(methods[2])); // private { }
      }
    }
  }

  // Nested visibility scopes and duplicate prefixes are parse errors.
  CHERRY_CHECK(!parse_text("private { public { fn f(): void {} } }", held,
                           info)
                    .has_value());
  CHERRY_CHECK(!parse_text("public { private { fn f(): void {} } }", held,
                           info)
                    .has_value());
  CHERRY_CHECK(!parse_text("public { public fn f(): void {} }", held, info)
                    .has_value());
  CHERRY_CHECK(
      !parse_text("public public fn f(): void {}", held, info).has_value());
  CHERRY_CHECK(
      !parse_text("public private fn f(): void {}", held, info).has_value());
  CHERRY_CHECK(
      !parse_text("private private fn f(): void {}", held, info).has_value());
  CHERRY_CHECK(!parse_text("struct S { x: i32; } impl S { public { private { "
                           "fn m(self): i32 { return 0; } } } }",
                           held, info)
                    .has_value());

  // Lowercase type names scan as generics in static-base position
  // (`vector<string_view>.new()`), while `a < b > (c)` stays a comparison.
  CHERRY_CHECK(parse_text("fn f(): void { let v = vector<string_view>.new(); }",
                          held, info)
                   .has_value());
  CHERRY_CHECK(parse_text("fn f(a: i32, b: i32, c: i32): bool { "
                          "return a < b > (c); }",
                          held, info)
                   .has_value());

  // New-style `name: Type` parameters alongside legacy `Type name`.
  auto np = parse_text("fn f(a: i32, b: T): void { }", held, info);
  CHERRY_CHECK(np.has_value());
  auto op = parse_text("fn f(i32 a): void { }", held, info);
  CHERRY_CHECK(op.has_value());

  return cherry_test::report("parse-cast-ptr");
}

int test_depth_and_locations() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::vector<common::lexing::token> held;
  common::io::source_info info;

  // A located parse error reports its real line/column, not 1:1. The
  // offending token is on line 3 ("  return ;;;" is fine; the bad token
  // below is the second ';' target missing expression... use a missing
  // operand on line 3).
  const auto located = parse_text("fn f(): void {\n"
                                  "  i32 x = 1;\n"
                                  "  x = ;\n"
                                  "}\n",
                                  held, info);
  CHERRY_CHECK(!located.has_value());
  if (!located) {
    CHERRY_CHECK(located.error().line == 3);
    CHERRY_CHECK(located.error().to_str().rfind("3:", 0) == 0);
  }

  // Pathologically deep nesting is a located parse error, not a crash.
  {
    std::string deep = "fn f(): i32 { return ";
    deep.append(200000, '(');
    deep += "1";
    deep.append(200000, ')');
    deep += "; }";
    const auto res = parse_text(deep, held, info);
    CHERRY_CHECK(!res.has_value());
    if (!res)
      CHERRY_CHECK(res.error().message.find("depth") != std::string::npos ||
                   res.error().message.find("nesting") != std::string::npos);
  }
  {
    // Long unary chains are bounded too.
    std::string deep = "fn f(): i32 { return ";
    deep.append(200000, '!');
    deep += "x; }";
    CHERRY_CHECK(!parse_text(deep, held, info).has_value());
  }
  {
    // Long else-if chains are bounded too.
    std::string deep = "fn f(): void { if a { return; }";
    for (int i = 0; i < 100000; ++i)
      deep += " else if a { return; }";
    deep += " }";
    CHERRY_CHECK(!parse_text(deep, held, info).has_value());
  }
  // Loop-built left-deep chains carry no parser recursion, so only the
  // built-tree depth bounds them: each must be a located depth error,
  // never a tree deep enough to overflow sema/codegen walkers.
  const auto expect_depth_error = [&](std::string src) {
    const auto res = parse_text(src, held, info);
    CHERRY_CHECK(!res.has_value());
    if (!res) {
      CHERRY_CHECK(res.error().message.find("depth") != std::string::npos ||
                   res.error().message.find("nesting") !=
                       std::string::npos);
      CHERRY_CHECK(res.error().line >= 1);
      CHERRY_CHECK(res.error().column >= 1);
    }
  };
  {
    // 100k-term left-deep addition.
    std::string deep = "fn f(): i32 { return 1";
    for (int i = 0; i < 100000; ++i)
      deep += "+1";
    deep += "; }";
    expect_depth_error(std::move(deep));
  }
  {
    // Braceless while chain recurses through parse_body_or_stmt.
    std::string deep = "fn f(a: bool): void { ";
    for (int i = 0; i < 100000; ++i)
      deep += "while a ";
    deep += "return; }";
    expect_depth_error(std::move(deep));
  }
  {
    // Deep postfix pointer type.
    std::string deep = "fn f(): void { i32";
    deep.append(100000, '*');
    deep += " p; }";
    expect_depth_error(std::move(deep));
  }
  {
    // Deep postfix field chain.
    std::string deep = "fn f(): i32 { return a";
    for (int i = 0; i < 100000; ++i)
      deep += ".f";
    deep += "; }";
    expect_depth_error(std::move(deep));
  }
  {
    // Deep cast chain.
    std::string deep = "fn f(): i32 { return 1";
    for (int i = 0; i < 100000; ++i)
      deep += " as i32";
    deep += "; }";
    expect_depth_error(std::move(deep));
  }
  {
    // Segments that are individually modest still sum along one spine:
    // 200 parenthesized levels (parser recursion stays under the guard)
    // each adding 400 field accesses builds an ~80k-deep tree.
    std::string expr = "a";
    for (int i = 0; i < 200; ++i) {
      expr = "(" + expr;
      for (int j = 0; j < 400; ++j)
        expr += ".f";
      expr += ")";
    }
    expect_depth_error("fn f(): i32 { return " + expr + "; }");
  }
  // Modest nesting still parses.
  {
    std::string ok = "fn f(): i32 { return ";
    ok.append(100, '(');
    ok += "1";
    ok.append(100, ')');
    ok += "; }";
    CHERRY_CHECK(parse_text(ok, held, info).has_value());
  }

  return cherry_test::report("parse-depth-loc");
}

int test_task11_probes() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::vector<common::lexing::token> held;
  common::io::source_info info;

  auto has_tag = [](const pit::parse::parse_result &res,
                     pit::ast::node_tag tag) {
    for (std::uint32_t i = 0; i < res->node_count(); ++i) {
      if (res->tag(static_cast<pit::ast::node_id>(i)) == tag)
        return true;
    }
    return false;
  };

  // Postfix-`*` declarations are recognized at statement start.
  CHERRY_CHECK(
      parse_text("fn f(): void { i32* p = 0 as i32*; }", held, info)
          .has_value());
  {
    auto ptrdecl =
        parse_text("fn f(): void { i32** p; u8[4]* q; }", held, info);
    CHERRY_CHECK(ptrdecl.has_value());
    if (ptrdecl)
      CHERRY_CHECK(has_tag(ptrdecl, pit::ast::node_tag::var_decl));
  }

  // `a < b > (c)` is a comparison chain, not a generic call.
  auto cmp = parse_text("fn f(): i32 { return a < b > (c); }", held, info);
  CHERRY_CHECK(cmp.has_value());
  if (cmp) {
    CHERRY_CHECK(has_tag(cmp, pit::ast::node_tag::lt));
    CHERRY_CHECK(has_tag(cmp, pit::ast::node_tag::gt));
    CHERRY_CHECK(!has_tag(cmp, pit::ast::node_tag::generic_call));
  }
  // Real generic calls still parse as generic calls.
  auto gc = parse_text("fn f(): void { g<u8>(1); }", held, info);
  CHERRY_CHECK(gc.has_value());
  if (gc)
    CHERRY_CHECK(has_tag(gc, pit::ast::node_tag::generic_call));
  auto gc2 = parse_text("fn f(): void { g<Point>(p); }", held, info);
  CHERRY_CHECK(gc2.has_value());
  if (gc2)
    CHERRY_CHECK(has_tag(gc2, pit::ast::node_tag::generic_call));

  // Empty struct literals parse; an empty if-body is not a literal.
  auto empty_lit = parse_text(
      "struct E { } fn f(): void { E e = E { }; }", held, info);
  CHERRY_CHECK(empty_lit.has_value());
  if (empty_lit)
    CHERRY_CHECK(has_tag(empty_lit, pit::ast::node_tag::struct_literal));
  auto empty_if = parse_text("fn f(): void { if a { } }", held, info);
  CHERRY_CHECK(empty_if.has_value());
  if (empty_if)
    CHERRY_CHECK(!has_tag(empty_if, pit::ast::node_tag::struct_literal));

  // New number spellings parse as literals.
  CHERRY_CHECK(parse_text("fn f(): i32 { return 0xFF; }", held, info)
                   .has_value());
  CHERRY_CHECK(parse_text("fn f(): f64 { return 1e10; }", held, info)
                   .has_value());
  CHERRY_CHECK(parse_text("fn f(): i32 { return 1_000; }", held, info)
                   .has_value());
  CHERRY_CHECK(parse_text("fn f(): f64 { return .5; }", held, info)
                   .has_value());

  return cherry_test::report("parse-task11");
}

int test_doc_comments() {
  cherry_test::counter c;
  cherry_test::active = &c;

  struct doc_range {
    std::uint32_t begin{0};
    std::uint32_t end{0};
  };
  std::vector<common::lexing::token> held;
  common::io::source_info info;
  const auto doc_of = [&](std::string_view text,
                          std::size_t item) -> doc_range {
    auto res = parse_text(text, held, info);
    if (!res || item >= res->items().size())
      return {};
    const auto root = res->items()[item];
    if (res->tag(root) == pit::ast::node_tag::struct_decl) {
      const auto e =
          res->extra<pit::ast::struct_extra>(res->lhs_extra(root));
      return {e.doc_begin, e.doc_end};
    }
    const auto e = res->extra<pit::ast::fn_extra>(res->lhs_extra(root));
    return {e.doc_begin, e.doc_end};
  };

  // Doc block before a fn attaches as one first..last range.
  {
    const std::string_view text =
        "/// Adds one.\n/// More.\nfn add(a: i32): i32 { return a; }\n";
    const auto d = doc_of(text, 0);
    CHERRY_CHECK(d.begin == 0);
    CHERRY_CHECK(d.end == 23);
    CHERRY_CHECK(text.substr(d.begin, d.end - d.begin) ==
                 "/// Adds one.\n/// More.");
  }
  // Block doc before a struct attaches.
  {
    const std::string_view text = "/** A point. */\nstruct P { x: i32; }\n";
    const auto d = doc_of(text, 0);
    CHERRY_CHECK(d.begin == 0);
    CHERRY_CHECK(d.end == 15);
  }
  // Doc before an impl method attaches to the method, not the impl.
  {
    const std::string_view text =
        "struct C { n: i32; }\n"
        "impl C {\n"
        "  /// Gets n.\n"
        "  fn get(self): i32 { return self.n; }\n"
        "}\n";
    auto res = parse_text(text, held, info);
    CHERRY_CHECK(res.has_value());
    if (res && res->items().size() == 2) {
      const auto impl = res->items()[1];
      const auto ie =
          res->extra<pit::ast::impl_extra>(res->lhs_extra(impl));
      const auto methods = res->range<pit::ast::node_id>(ie.methods);
      CHERRY_CHECK(methods.size() == 1);
      if (methods.size() == 1) {
        const auto fe =
            res->extra<pit::ast::fn_extra>(res->lhs_extra(methods[0]));
        const auto at = static_cast<std::uint32_t>(text.find("/// Gets n."));
        CHERRY_CHECK(fe.doc_begin == at);
        CHERRY_CHECK(fe.doc_end == at + 11);
      }
    }
  }
  // A plain comment between doc and decl does not break attachment.
  {
    const auto d = doc_of("/// Doc.\n// plain\nfn f(): void { return; }\n", 0);
    CHERRY_CHECK(d.begin == 0);
    CHERRY_CHECK(d.end == 8);
  }
  // Doc before an extern fn attaches.
  {
    const auto d = doc_of("/// Extern doc.\nextern fn puts(s: *u8): i32;\n", 0);
    CHERRY_CHECK(d.begin == 0);
    CHERRY_CHECK(d.end == 15);
  }
  // Doc inside a body attaches to nothing.
  {
    const auto d = doc_of("fn f(): void {\n/// inner\nreturn;\n}\n", 0);
    CHERRY_CHECK(d.begin == 0 && d.end == 0);
  }
  // Extern-block fns take their own doc, not a stale pending capture
  // left over from an earlier const declaration.
  {
    const std::string_view text =
        "/// Const doc.\n"
        "const X: i32 = 1;\n"
        "extern {\n"
        "  /// Write doc.\n"
        "  fn write(fd: i32): i32;\n"
        "}\n";
    const auto d = doc_of(text, 1);
    const auto at = static_cast<std::uint32_t>(text.find("/// Write doc."));
    CHERRY_CHECK(d.begin == at);
    CHERRY_CHECK(d.end == at + 14);
  }
  // Trailing doc at EOF attaches to nothing; no doc stays 0/0.
  {
    const auto d = doc_of("fn f(): void { return; }\n/// trailing\n", 0);
    CHERRY_CHECK(d.begin == 0 && d.end == 0);
    const auto plain = doc_of("fn f(): void { return; }\n", 0);
    CHERRY_CHECK(plain.begin == 0 && plain.end == 0);
  }

  return cherry_test::report("parse-doc-comments");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_fn_decl();
  failures += test_statements_exprs();
  failures += test_errors();
  failures += test_extern_decl();
  failures += test_for_and_literals();
  failures += test_struct_decl();
  failures += test_extended_types();
  failures += test_struct_expr();
  failures += test_impl();
  failures += test_optional_expr();
  failures += test_error_union();
  failures += test_cast_and_ptr_expr();
  failures += test_depth_and_locations();
  failures += test_task11_probes();
  failures += test_doc_comments();
  return failures == 0 ? 0 : 1;
}
