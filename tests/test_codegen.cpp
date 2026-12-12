#include "support/test.hpp"

#include <common/io/source_manager.hpp>
#include <common/lexing/token.hpp>
#include <pit/ast/tree.hpp>
#include <pit/codegen/codegen.hpp>
#include <pit/lex/lexer.hpp>
#include <pit/parse/parser.hpp>

#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/Support/raw_ostream.h>

#include <span>
#include <string>

namespace {

struct fixture {
  common::io::source_info info;
  std::vector<common::lexing::token> tokens;
  pit::ast::tree tree;
  bool parsed{false};
};

fixture lex_parse(std::string_view text) {
  fixture f;
  f.info = common::io::source_info{std::string_view{}, text};
  pit::lex::lexer lx(0, f.info);
  if (!lx.lex())
    return f;
  f.tokens = lx.tokens();
  pit::parse::parser p(
      std::span<const common::lexing::token>(f.tokens.data(),
                                             f.tokens.size()));
  auto res = p.parse();
  if (!res)
    return f;
  f.tree = std::move(*res);
  f.parsed = true;
  return f;
}

std::string print_module(const llvm::Module &mod) {
  std::string out;
  llvm::raw_string_ostream os(out);
  mod.print(os, nullptr);
  return out;
}

int test_main_i32() {
  cherry_test::counter c;
  cherry_test::active = &c;

  auto f = lex_parse("fn main(): i32 { return 0; }");
  CHERRY_CHECK(f.parsed);

  llvm::LLVMContext ctx;
  const pit::codegen::unit_input unit_vec[] = {{
      &f.tree,
      std::span<const common::lexing::token>(f.tokens.data(),
                                             f.tokens.size()),
      f.info.text,
  }};
  pit::codegen::codegen_input in{unit_vec, "test"};
  auto mod = pit::codegen::generate(ctx, in);
  CHERRY_CHECK(mod.has_value());
  if (mod) {
    const std::string ir = print_module(**mod);
    CHERRY_CHECK(ir.find("@main") != std::string::npos);
    CHERRY_CHECK(ir.find("ret i32 0") != std::string::npos);
  }

  return cherry_test::report("codegen-main-i32");
}

int test_main_void() {
  cherry_test::counter c;
  cherry_test::active = &c;

  auto f = lex_parse("fn main(): void { return; }");
  CHERRY_CHECK(f.parsed);

  llvm::LLVMContext ctx;
  const pit::codegen::unit_input unit_vec[] = {{
      &f.tree,
      std::span<const common::lexing::token>(f.tokens.data(),
                                             f.tokens.size()),
      f.info.text,
  }};
  pit::codegen::codegen_input in{unit_vec, "test"};
  auto mod = pit::codegen::generate(ctx, in);
  CHERRY_CHECK(mod.has_value());
  if (mod) {
    const std::string ir = print_module(**mod);
    CHERRY_CHECK(ir.find("@main") != std::string::npos);
    CHERRY_CHECK(ir.find("ret void") != std::string::npos);
  }

  return cherry_test::report("codegen-main-void");
}

int test_neg_and_multi_fn() {
  cherry_test::counter c;
  cherry_test::active = &c;

  auto f = lex_parse("fn neg(): i32 { return -7; } fn other(): void { return; }");
  CHERRY_CHECK(f.parsed);

  llvm::LLVMContext ctx;
  const pit::codegen::unit_input unit_vec[] = {{
      &f.tree,
      std::span<const common::lexing::token>(f.tokens.data(),
                                             f.tokens.size()),
      f.info.text,
  }};
  pit::codegen::codegen_input in{unit_vec, "test"};
  auto mod = pit::codegen::generate(ctx, in);
  CHERRY_CHECK(mod.has_value());
  if (mod) {
    const std::string ir = print_module(**mod);
    CHERRY_CHECK(ir.find("@neg") != std::string::npos);
    CHERRY_CHECK(ir.find("@other") != std::string::npos);
  }

  return cherry_test::report("codegen-neg-multi");
}

int test_extern_puts() {  cherry_test::counter c;
  cherry_test::active = &c;

  auto f = lex_parse("extern fn puts(*u8 s): i32;\n"
                     "fn main(): i32 { puts(\"hi\"); return 0; }");
  CHERRY_CHECK(f.parsed);

  llvm::LLVMContext ctx;
  const pit::codegen::unit_input unit_vec[] = {{
      &f.tree,
      std::span<const common::lexing::token>(f.tokens.data(),
                                             f.tokens.size()),
      f.info.text,
  }};
  pit::codegen::codegen_input in{unit_vec, "test"};
  auto mod = pit::codegen::generate(ctx, in);
  CHERRY_CHECK(mod.has_value());
  if (mod) {
    const std::string ir = print_module(**mod);
    CHERRY_CHECK(ir.find("declare i32 @puts(ptr") != std::string::npos);
    CHERRY_CHECK(ir.find("call i32 @puts") != std::string::npos);
    CHERRY_CHECK(ir.find("hi") != std::string::npos);
  }

  return cherry_test::report("codegen-extern");
}

int test_params_and_locals() {
  cherry_test::counter c;
  cherry_test::active = &c;

  auto f = lex_parse("fn add(i32 a, i32 b): i32 { return a + b; }\n"
                     "fn main(): i32 {\n"
                     "  const i32 x = 40;\n"
                     "  x = x + 2;\n"
                     "  return add(x, 0);\n"
                     "}");
  CHERRY_CHECK(f.parsed);

  llvm::LLVMContext ctx;
  const pit::codegen::unit_input unit_vec[] = {{
      &f.tree,
      std::span<const common::lexing::token>(f.tokens.data(),
                                             f.tokens.size()),
      f.info.text,
  }};
  pit::codegen::codegen_input in{unit_vec, "test"};
  auto mod = pit::codegen::generate(ctx, in);
  CHERRY_CHECK(mod.has_value());
  if (mod) {
    const std::string ir = print_module(**mod);
    CHERRY_CHECK(ir.find("define i32 @add(i32") != std::string::npos);
    CHERRY_CHECK(ir.find("ret i32") != std::string::npos);
  }

  return cherry_test::report("codegen-vars");
}

int test_branches_and_loops() {
  cherry_test::counter c;
  cherry_test::active = &c;

  auto f = lex_parse("fn max(i32 a, i32 b): i32 {\n"
                     "  if a > b {\n"
                     "    return a;\n"
                     "  } else {\n"
                     "    return b;\n"
                     "  }\n"
                     "}\n"
                     "fn main(): i32 {\n"
                     "  i32 total = 0;\n"
                     "  i32 i = 1;\n"
                     "  while i <= 10 {\n"
                     "    if i == 5 {\n"
                     "      i = i + 1;\n"
                     "      continue;\n"
                     "    }\n"
                     "    total = total + i;\n"
                     "    i = i + 1;\n"
                     "  }\n"
                     "  return max(total, 0);\n"
                     "}");
  CHERRY_CHECK(f.parsed);

  llvm::LLVMContext ctx;
  const pit::codegen::unit_input unit_vec[] = {{
      &f.tree,
      std::span<const common::lexing::token>(f.tokens.data(),
                                             f.tokens.size()),
      f.info.text,
  }};
  pit::codegen::codegen_input in{unit_vec, "test"};
  auto mod = pit::codegen::generate(ctx, in);
  CHERRY_CHECK(mod.has_value());
  if (mod) {
    const std::string ir = print_module(**mod);
    CHERRY_CHECK(ir.find("icmp sgt") != std::string::npos);
    CHERRY_CHECK(ir.find("icmp sle") != std::string::npos);
    CHERRY_CHECK(ir.find("icmp eq") != std::string::npos);
    CHERRY_CHECK(ir.find("br i1") != std::string::npos);
  }

  return cherry_test::report("codegen-flow");
}

int test_bool_logic() {
  cherry_test::counter c;
  cherry_test::active = &c;

  auto f = lex_parse("fn neg(bool b): bool {\n"
                     "  return !b;\n"
                     "}\n"
                     "fn main(): i32 {\n"
                     "  const bool t = true;\n"
                     "  const bool g = neg(t) && true || false;\n"
                     "  if g {\n"
                     "    return 1;\n"
                     "  }\n"
                     "  return 0;\n"
                     "}");
  CHERRY_CHECK(f.parsed);

  llvm::LLVMContext ctx;
  const pit::codegen::unit_input unit_vec[] = {{
      &f.tree,
      std::span<const common::lexing::token>(f.tokens.data(),
                                             f.tokens.size()),
      f.info.text,
  }};
  pit::codegen::codegen_input in{unit_vec, "test"};
  auto mod = pit::codegen::generate(ctx, in);
  CHERRY_CHECK(mod.has_value());
  if (mod) {
    const std::string ir = print_module(**mod);
    CHERRY_CHECK(ir.find("phi i1") != std::string::npos);
    CHERRY_CHECK(ir.find("xor i1") != std::string::npos);
  }

  return cherry_test::report("codegen-bool");
}

int test_wasm_triple() {  cherry_test::counter c;
  cherry_test::active = &c;

  auto f = lex_parse("extern fn puts(*u8 s): i32;\n"
                     "fn main(): i32 { puts(\"hi\"); return 0; }");
  CHERRY_CHECK(f.parsed);

  llvm::LLVMContext ctx;
  const pit::codegen::unit_input unit_vec[] = {{
      &f.tree,
      std::span<const common::lexing::token>(f.tokens.data(),
                                             f.tokens.size()),
      f.info.text,
  }};
  pit::codegen::codegen_input in{unit_vec, "test",
                                 pit::codegen::codegen_target::wasm32};
  auto mod = pit::codegen::generate(ctx, in);
  CHERRY_CHECK(mod.has_value());
  if (mod) {
    const std::string ir = print_module(**mod);
    CHERRY_CHECK(ir.find("wasm32-unknown-unknown") != std::string::npos);
    CHERRY_CHECK(ir.find("target datalayout") != std::string::npos);
    CHERRY_CHECK(ir.find("declare i32 @puts(ptr") != std::string::npos);
  }

  return cherry_test::report("codegen-wasm");
}

int test_codegen_errors() {
  cherry_test::counter c;
  cherry_test::active = &c;

  llvm::LLVMContext ctx;
  const auto expect_fail = [&](std::string_view text) {
    auto f = lex_parse(text);
    if (!f.parsed)
      return false; // parse failure is not a codegen failure
    const pit::codegen::unit_input unit_vec[] = {{
      &f.tree,
      std::span<const common::lexing::token>(f.tokens.data(),
                                             f.tokens.size()),
      f.info.text,
  }};
  pit::codegen::codegen_input in{unit_vec, "test"};
    return !pit::codegen::generate(ctx, in).has_value();
  };

  CHERRY_CHECK(expect_fail("fn f(): string { return; }")); // bad type
  CHERRY_CHECK(expect_fail("fn f(): i32 { return; }"));      // missing value
  CHERRY_CHECK(expect_fail("fn f(): void { return 0; }"));   // void + value
  CHERRY_CHECK(expect_fail("fn f(): i32 { if x { return 0; } return 1; }"));
  CHERRY_CHECK(expect_fail("fn f(): i32 { return y; }")); // unknown var
  CHERRY_CHECK(expect_fail("fn f(): i32 { x = 1; return 0; }")); // unknown var
  CHERRY_CHECK(expect_fail("fn f(): i32 { puts(\"x\"); return 0; }")); // unknown fn
  CHERRY_CHECK(expect_fail("fn f(): i32 { if 1 { return 0; } return 1; }"));
  CHERRY_CHECK(expect_fail("fn f(): i32 { while 1 { } return 0; }"));
  CHERRY_CHECK(expect_fail("fn f(): void { break; }"));
  CHERRY_CHECK(expect_fail("fn f(): i32 { return 1 && 0; }"));

  // Empty translation unit.
  {
    auto f = lex_parse("");
    CHERRY_CHECK(f.parsed);
    const pit::codegen::unit_input unit_vec[] = {{
        &f.tree,
        std::span<const common::lexing::token>(f.tokens.data(),
                                               f.tokens.size()),
        f.info.text,
    }};
    pit::codegen::codegen_input in{unit_vec, "test"};
    CHERRY_CHECK(!pit::codegen::generate(ctx, in).has_value());
  }

  // Located errors: unit index, node, and message.
  {
    auto f = lex_parse("fn main(): i32 { const i32 x = y; return x; }");
    CHERRY_CHECK(f.parsed);
    const pit::codegen::unit_input unit_vec[] = {{
        &f.tree,
        std::span<const common::lexing::token>(f.tokens.data(),
                                               f.tokens.size()),
        f.info.text,
    }};
    pit::codegen::codegen_input in{unit_vec, "test"};
    auto mod = pit::codegen::generate(ctx, in);
    CHERRY_CHECK(!mod.has_value());
    if (!mod) {
      CHERRY_CHECK(mod.error().unit == 0);
      CHERRY_CHECK(mod.error().node != pit::ast::node_id::none);
      CHERRY_CHECK(mod.error().message.find("unknown variable") !=
                   std::string::npos);
    }
  }

  return cherry_test::report("codegen-errors");
}

std::string ir_of(std::string_view text, bool &ok) {
  auto f = lex_parse(text);
  ok = f.parsed;
  if (!ok)
    return {};
  llvm::LLVMContext ctx;
  const pit::codegen::unit_input unit_vec[] = {{
      &f.tree,
      std::span<const common::lexing::token>(f.tokens.data(), f.tokens.size()),
      f.info.text,
  }};
  pit::codegen::codegen_input in{unit_vec, "test"};
  auto mod = pit::codegen::generate(ctx, in);
  ok = mod.has_value();
  if (!mod)
    return {};
  return print_module(**mod);
}

int test_unsigned_codegen() {
  cherry_test::counter c;
  cherry_test::active = &c;

  bool ok = false;
  // Unsigned comparison predicates.
  std::string ir = ir_of("fn f(a: u32, b: u32): bool { return a > b; }", ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("icmp ugt") != std::string::npos);
  ir = ir_of("fn f(a: u64, b: u64): bool { return a <= b; }", ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("icmp ule") != std::string::npos);
  // Unsigned division and remainder.
  ir = ir_of("fn f(a: u32, b: u32): u32 { return a / b; }", ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("udiv") != std::string::npos);
  ir = ir_of("fn f(a: u32, b: u32): u32 { return a % b; }", ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("urem") != std::string::npos);
  // Signed division stays signed for signed types.
  ir = ir_of("fn f(a: i32, b: i32): i32 { return a / b; }", ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("sdiv") != std::string::npos);
  // u64 -> f64 uses uitofp; f64 -> u32 uses fptoui.
  ir = ir_of("fn f(a: u64): f64 { return a as f64; }", ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("uitofp") != std::string::npos);
  ir = ir_of("fn f(a: f64): u32 { return a as u32; }", ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("fptoui") != std::string::npos);
  // i32 -> f64 keeps sitofp.
  ir = ir_of("fn f(a: i32): f64 { return a as f64; }", ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("sitofp") != std::string::npos);
  // Method-call result widening is unsigned (zext, not sext).
  ir = ir_of("struct C { n: u32; }\n"
             "impl C { fn get(self): u32 { return self.n; } }\n"
             "fn f(c: C): u64 { return c.get(); }",
             ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("zext") != std::string::npos);
  // Static-call result widening is unsigned.
  ir = ir_of("struct C { n: u32; }\n"
             "impl C { fn val(): u32 { return 7; } }\n"
             "fn f(): u64 { return C.val(); }",
             ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("zext") != std::string::npos);
  // try payload widening is unsigned.
  ir = ir_of("fn g(): !u32 { return 7; }\n"
             "fn f(): !u64 { u64 x = try g(); return x; }",
             ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("zext") != std::string::npos);
  // ?? payload from a method call widens unsigned.
  ir = ir_of("struct C { n: u32; }\n"
             "impl C { fn get(self): ?u32 { return self.n; } }\n"
             "fn f(c: C): u64 { return c.get() ?? 0; }",
             ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("zext") != std::string::npos);

  return cherry_test::report("codegen-unsigned");
}

// Generic instantiations keyed by mangled name must distinguish Pit
// type arguments that differ only in signedness or integer width
// (LLVM types erase signedness, and i16/u16/i128/u128 used to share
// the label "t"): half<i16> instantiated first must not make
// half<u16>(65535) reuse the i16 body (spurious out-of-range), and
// i32/u32 must not share an instantiation either.
int test_generic_mangle_signedness() {
  cherry_test::counter c;
  cherry_test::active = &c;

  bool ok = false;
  std::string ir = ir_of("fn half<T>(a: T): T { return a / 2; }\n"
                         "fn main(): i32 {\n"
                         "  i16 s = half<i16>((-4) as i16);\n"
                         "  u16 u = half<u16>(65535 as u16);\n"
                         "  return (s as i32) + (u as i32);\n"
                         "}",
                         ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("half$i16") != std::string::npos);
  CHERRY_CHECK(ir.find("half$u16") != std::string::npos);
  // No udiv check here: `a / 2` promotes a 16-bit operand to the
  // i32 literal's width, which keeps the division signed.
  CHERRY_CHECK(ir.find("sdiv") != std::string::npos);

  ir = ir_of("fn half<T>(a: T): T { return a / 2; }\n"
             "fn main(): i32 {\n"
             "  i32 s = half<i32>(-4);\n"
             "  u32 u = half<u32>(3000000000 as u32);\n"
             "  return (s as i32) + (u as i32);\n"
             "}",
             ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("half$i32") != std::string::npos);
  CHERRY_CHECK(ir.find("half$u32") != std::string::npos);
  CHERRY_CHECK(ir.find("sdiv") != std::string::npos);
  CHERRY_CHECK(ir.find("udiv") != std::string::npos);

  // Generic struct types go through the same labels and cache.
  ir = ir_of("struct Box<T> { v: T; }\n"
             "fn main(): i32 {\n"
             "  Box<i16> a = Box<i16> { v: -4 };\n"
             "  Box<u16> b = Box<u16> { v: 65535 };\n"
             "  return (a.v as i32) + (b.v as i32);\n"
             "}",
             ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("Box<i16>") != std::string::npos);
  CHERRY_CHECK(ir.find("Box<u16>") != std::string::npos);

  return cherry_test::report("codegen-generic-mangle");
}

// A static associated function returning its own generic struct type
// (`wrap<u16>.new(...)`, the stdlib `map<K, V>.new()` pattern) must
// produce the same LLVM struct type as the annotated local it is
// assigned to: the receiver's concrete instantiation carries the
// type arguments' signedness/labels, while the method signature is
// lowered through the impl's generic parameters, and both paths must
// canonicalize to one cache entry. Signed and unsigned instantiations
// must still stay distinct afterwards.
int test_generic_struct_static_new() {
  cherry_test::counter c;
  cherry_test::active = &c;

  bool ok = false;
  const std::string ir =
      ir_of("struct wrap<T> { v: T; }\n"
            "impl<T> wrap<T> {\n"
            "  fn new(v: T): wrap<T> { return wrap<T> { v: v }; }\n"
            "  fn get(self): T { return self.v; }\n"
            "}\n"
            "fn main(): i32 {\n"
            "  let a: wrap<i16> = wrap<i16>.new(-4);\n"
            "  let b: wrap<u16> = wrap<u16>.new(9);\n"
            "  return (a.get() as i32) + (b.get() as i32);\n"
            "}",
            ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("pit.wrap<i16>") != std::string::npos);
  CHERRY_CHECK(ir.find("pit.wrap<u16>") != std::string::npos);

  return cherry_test::report("codegen-generic-struct-static-new");
}

int test_float_promotion_codegen() {
  cherry_test::counter c;
  cherry_test::active = &c;

  bool ok = false;
  // f32 op f32 stays f32 in IR (no promotion to double).
  std::string ir =
      ir_of("fn g(a: f32, b: f32): f32 { return a + b; }", ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("fadd float") != std::string::npos);
  CHERRY_CHECK(ir.find("fadd double") == std::string::npos);
  // f32 op f64 promotes to double.
  ir = ir_of("fn g(a: f32, b: f64): f64 { return a + b; }", ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("fadd double") != std::string::npos);

  return cherry_test::report("codegen-float-promo");
}

int test_global_validation() {
  cherry_test::counter c;
  cherry_test::active = &c;

  llvm::LLVMContext ctx;
  const auto expect_fail_msg = [&](std::string_view text,
                                   std::string_view needle) {
    auto f = lex_parse(text);
    if (!f.parsed)
      return false;
    const pit::codegen::unit_input unit_vec[] = {{
        &f.tree,
        std::span<const common::lexing::token>(f.tokens.data(),
                                               f.tokens.size()),
        f.info.text,
    }};
    pit::codegen::codegen_input in{unit_vec, "test"};
    auto mod = pit::codegen::generate(ctx, in);
    if (mod.has_value())
      return false;
    return mod.error().message.find(needle) != std::string::npos;
  };

  // Non-integer/non-pointer globals: clean located user errors, not
  // invalid-IR dumps or aborts.
  CHERRY_CHECK(expect_fail_msg(
      "struct Point { x: i32; y: i32; }\n"
      "static p: Point = 0;\n"
      "fn main(): i32 { return p.x; }",
      "unsupported initializer"));
  CHERRY_CHECK(expect_fail_msg(
      "static d: f64 = 1;\nfn main(): i32 { return 11; }",
      "unsupported initializer"));
  // Nonzero pointer initializer is rejected (only null is supported).
  CHERRY_CHECK(expect_fail_msg(
      "static p: *u8 = 5;\nfn main(): i32 { return 11; }",
      "pointer global initializer must be 0"));
  // Out-of-range integer initializer for the declared type.
  CHERRY_CHECK(expect_fail_msg(
      "static b: u8 = 300;\nfn main(): i32 { return b as i32; }",
      "out of range"));
  CHERRY_CHECK(expect_fail_msg(
      "static x: i32 = 3000000000;\nfn main(): i32 { return x; }",
      "out of range"));

  // Globals carry type alignment in IR (i64 -> align 8, not 1).
  bool ok = false;
  std::string ir =
      ir_of("static b: i64 = 5;\nfn main(): i32 { return 11; }", ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("align 8") != std::string::npos);

  return cherry_test::report("codegen-global-valid");
}

int test_slice_layout_validation() {
  cherry_test::counter c;
  cherry_test::active = &c;

  llvm::LLVMContext ctx;
  const auto expect_fail_msg = [&](std::string_view text,
                                   std::string_view needle) {
    auto f = lex_parse(text);
    if (!f.parsed)
      return false;
    const pit::codegen::unit_input unit_vec[] = {{
        &f.tree,
        std::span<const common::lexing::token>(f.tokens.data(),
                                               f.tokens.size()),
        f.info.text,
    }};
    pit::codegen::codegen_input in{unit_vec, "test"};
    auto mod = pit::codegen::generate(ctx, in);
    if (mod.has_value())
      return false;
    return mod.error().message.find(needle) != std::string::npos;
  };

  // One-field slice named `slice`: clean user error, never abort.
  CHERRY_CHECK(expect_fail_msg(
      "struct slice<T> { data: *T; }\n"
      "fn main(): i32 { slice<u8> s = \"hi\"; return 11; }",
      "invalid slice layout"));
  // Non-integer length field.
  CHERRY_CHECK(expect_fail_msg(
      "struct slice<T> { data: *T; len: f64; }\n"
      "fn main(): i32 { slice<u8> s = \"hi\"; return 11; }",
      "invalid slice layout"));
  // Non-pointer data field.
  CHERRY_CHECK(expect_fail_msg(
      "struct slice<T> { data: T; len: usize; }\n"
      "fn main(): i32 { slice<u8> s = \"hi\"; return 11; }",
      "invalid slice layout"));

  return cherry_test::report("codegen-slice-valid");
}

int test_alloca_hoisting() {
  cherry_test::counter c;
  cherry_test::active = &c;

  bool ok = false;
  // A local declared inside a branch has its alloca in the entry
  // block (before the first conditional branch).
  std::string ir = ir_of(
      "fn f(c: bool): i32 {\n"
      "  i32 r = 0;\n"
      "  if c { i32 inner = 3; r = inner; }\n"
      "  return r;\n"
      "}",
      ok);
  CHERRY_CHECK(ok);
  const std::size_t alloca_pos = ir.find("inner = alloca");
  const std::size_t br_pos = ir.find("br i1");
  CHERRY_CHECK(alloca_pos != std::string::npos);
  CHERRY_CHECK(br_pos != std::string::npos);
  CHERRY_CHECK(alloca_pos < br_pos);
  // if-let captures also hoist.
  ir = ir_of(
      "fn get(b: bool): ?i32 { if b { return 41; } return none; }\n"
      "fn f(): i32 { if get(true) |v| { return v; } return 0; }",
      ok);
  CHERRY_CHECK(ok);
  CHERRY_CHECK(ir.find("capture = alloca") != std::string::npos);

  return cherry_test::report("codegen-alloca-hoist");
}

int test_native_datalayout_sizeof() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Native modules must carry a real target datalayout: with an empty
  // layout @size_of(P{u8, i64}) computes 12 instead of the padded 16.
  auto f = lex_parse("struct P { a: u8; b: i64; }\n"
                     "fn sz(): usize { return @size_of(P); }");
  CHERRY_CHECK(f.parsed);

  llvm::LLVMContext ctx;
  const pit::codegen::unit_input unit_vec[] = {{
      &f.tree,
      std::span<const common::lexing::token>(f.tokens.data(),
                                             f.tokens.size()),
      f.info.text,
  }};
  pit::codegen::codegen_input in{unit_vec, "test"};
  auto mod = pit::codegen::generate(ctx, in);
  CHERRY_CHECK(mod.has_value());
  if (mod) {
    const std::string ir = print_module(**mod);
    CHERRY_CHECK(ir.find("target datalayout") != std::string::npos);
    CHERRY_CHECK(ir.find("ret i64 16") != std::string::npos);
  }

  return cherry_test::report("codegen-native-dl");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_main_i32();
  failures += test_main_void();
  failures += test_neg_and_multi_fn();
  failures += test_extern_puts();
  failures += test_params_and_locals();
  failures += test_branches_and_loops();
  failures += test_bool_logic();
  failures += test_wasm_triple();
  failures += test_codegen_errors();
  failures += test_native_datalayout_sizeof();
  failures += test_unsigned_codegen();
  failures += test_generic_mangle_signedness();
  failures += test_generic_struct_static_new();
  failures += test_float_promotion_codegen();
  failures += test_global_validation();
  failures += test_slice_layout_validation();
  failures += test_alloca_hoisting();
  return failures == 0 ? 0 : 1;
}
