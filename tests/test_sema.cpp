#include "support/test.hpp"

#include <pit/sema/arena.hpp>
#include <pit/sema/context.hpp>
#include <pit/sema/declare.hpp>
#include <pit/sema/literal.hpp>
#include <pit/sema/intern_table.hpp>
#include <pit/sema/scope.hpp>
#include <pit/sema/type.hpp>

namespace {

int test_intern_table() {
  cherry_test::counter c;
  cherry_test::active = &c;

  pit::sema::arena arena(4096);
  pit::sema::intern_table table(arena);

  const auto a = table.intern("hello");
  const auto b = table.intern("hello");
  const auto d = table.intern("world");
  CHERRY_CHECK(a == b);
  CHERRY_CHECK(a != d);
  CHERRY_CHECK(table.intern("") == pit::sema::name_id::none);
  CHERRY_CHECK(table.text(a) == "hello");
  CHERRY_CHECK(table.text(d) == "world");

  return cherry_test::report("sema-intern");
}

int test_type_table() {
  cherry_test::counter c;
  cherry_test::active = &c;

  pit::sema::type_table types;
  const auto p1 = types.pointer_to(pit::sema::type_id::i32);
  const auto p2 = types.pointer_to(pit::sema::type_id::i32);
  CHERRY_CHECK(p1 == p2);
  CHERRY_CHECK(types.is_pointer(p1));
  CHERRY_CHECK(!types.is_pointer(pit::sema::type_id::i32));

  const auto arr = types.array_of(pit::sema::type_id::u8, 4);
  CHERRY_CHECK(types.is_array(arr));

  const auto opt = types.optional_of(pit::sema::type_id::bool_);
  CHERRY_CHECK(types.is_optional(opt));

  const std::vector<pit::sema::type_id> params{pit::sema::type_id::i32};
  const auto fn = types.fn_type(params, pit::sema::type_id::void_);
  CHERRY_CHECK(types.is_fn(fn));

  CHERRY_CHECK(types.coerces(pit::sema::type_id::i8, pit::sema::type_id::i16));
  CHERRY_CHECK(!types.coerces(pit::sema::type_id::i16, pit::sema::type_id::i8));
  CHERRY_CHECK(types.coerces(pit::sema::type_id::f32, pit::sema::type_id::f64));

  return cherry_test::report("sema-types");
}

int test_scope_and_context() {
  cherry_test::counter c;
  cherry_test::active = &c;

  pit::sema::scope_stack<int, int> scopes;
  scopes.push();
  CHERRY_CHECK(!scopes.declare(1, 10).has_value());
  CHERRY_CHECK(scopes.lookup(1).value_or(-1) == 10);
  CHERRY_CHECK(scopes.declare(1, 20).value_or(-1) == 10);
  scopes.push();
  CHERRY_CHECK(!scopes.declare(1, 30).has_value());
  CHERRY_CHECK(scopes.lookup(1).value_or(-1) == 30);
  CHERRY_CHECK(scopes.lookup_in_current(1).value_or(-1) == 30);
  scopes.pop();
  CHERRY_CHECK(scopes.lookup(1).value_or(-1) == 10);
  scopes.pop();

  pit::sema::sema_context cx(4096);
  CHERRY_CHECK(cx.builtin_type(cx.names.intern("i32")) ==
               pit::sema::type_id::i32);
  CHERRY_CHECK(cx.builtin_type(cx.names.intern("nope")) ==
               pit::sema::type_id::invalid);

  return cherry_test::report("sema-scope");
}

int test_literal_parser() {
  cherry_test::counter c;
  cherry_test::active = &c;

  using pit::sema::parse_unsigned_literal;
  CHERRY_CHECK(parse_unsigned_literal("42") == 42);
  CHERRY_CHECK(parse_unsigned_literal("0xFF") == 255);
  CHERRY_CHECK(parse_unsigned_literal("0X10") == 16);
  CHERRY_CHECK(parse_unsigned_literal("1_000") == 1000);
  CHERRY_CHECK(parse_unsigned_literal("0xFF_FF") == 65535);
  CHERRY_CHECK(parse_unsigned_literal("18446744073709551615") ==
               18446744073709551615ULL);
  CHERRY_CHECK(!parse_unsigned_literal("18446744073709551616").has_value());
  CHERRY_CHECK(!parse_unsigned_literal("").has_value());
  CHERRY_CHECK(!parse_unsigned_literal("0x").has_value());
  CHERRY_CHECK(!parse_unsigned_literal("12a").has_value());

  return cherry_test::report("sema-literal");
}


int test_decl_visibility_threading() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // collect_declarations threads origin file + visibility into the def
  // table so cross-file enforcement can compare them later.
  pit::sema::sema_context cx(4096);
  pit::sema::def module_def;
  module_def.kind = pit::sema::def_kind::module;
  module_def.file = pit::sema::file_id{1};
  const pit::sema::def_id module = cx.defs.add(module_def);

  pit::sema::module_scope scope;
  scope.push();

  pit::sema::decl_item pub;
  pub.kind = pit::sema::def_kind::fn;
  pub.is_public = true;
  pub.name = cx.names.intern("shown");
  pit::sema::decl_item priv;
  priv.kind = pit::sema::def_kind::fn;
  priv.is_public = false;
  priv.name = cx.names.intern("hidden");

  pit::sema::collect_declarations(cx, pit::sema::file_id{7}, module,
                                  std::span<const pit::sema::decl_item>(&pub, 1),
                                  scope);
  pit::sema::collect_declarations(cx, pit::sema::file_id{9}, module,
                                  std::span<const pit::sema::decl_item>(&priv, 1),
                                  scope);

  const auto shown = scope.lookup(pub.name);
  const auto hidden = scope.lookup(priv.name);
  CHERRY_CHECK(shown.has_value());
  CHERRY_CHECK(hidden.has_value());
  if (shown) {
    const pit::sema::def &d = cx.defs.get(*shown);
    CHERRY_CHECK(d.is_public);
    CHERRY_CHECK(d.file == pit::sema::file_id{7});
  }
  if (hidden) {
    const pit::sema::def &d = cx.defs.get(*hidden);
    CHERRY_CHECK(!d.is_public);
    CHERRY_CHECK(d.file == pit::sema::file_id{9});
  }
  scope.pop();

  return cherry_test::report("sema-decl-visibility");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_intern_table();
  failures += test_type_table();
  failures += test_scope_and_context();
  failures += test_literal_parser();
  failures += test_decl_visibility_threading();
  return failures == 0 ? 0 : 1;
}
