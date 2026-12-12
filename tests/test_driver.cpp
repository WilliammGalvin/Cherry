#include "support/test.hpp"

#include <common/io/source_manager.hpp>
#include <pit/ast/tree.hpp>
#include <pit/driver/driver.hpp>
#include <pit/lex/lexer.hpp>
#include <pit/parse/parser.hpp>
#include <pit/sema/check.hpp>
#include <pit/sema/context.hpp>
#include <pit/sema/decl_gather.hpp>
#include <pit/sema/declare.hpp>
#include <pit/sema/resolve.hpp>

#include <span>

#include <filesystem>
#include <fstream>

#include <cstdio>
#include <cstdlib>
#include <sys/wait.h>

#ifndef CHERRY_STDLIB_SRC
#error "CHERRY_STDLIB_SRC must be defined"
#endif

namespace {

std::filesystem::path write_temp(const char *name, std::string_view text) {
  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);
  const auto path = dir / name;
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
  return path;
}

// Shared build-and-run helpers for the coherence probes below.
bool build_run_exit(std::string_view label, std::string_view text,
                      int expect_exit) {
  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);
  const std::string file_name = std::string(label) + ".pit";
  const std::string exe_name = std::string(label);
  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(file_name.c_str(), text));
  opts.output_path = dir / exe_name;
  if (!pit::driver::compile(opts, sm).ok()) {
    std::fprintf(stderr, "build_run_exit %s: compile failed\n",
                 file_name.c_str());
    return false;
  }
  const std::string cmd = "'" + (dir / exe_name).string() + "' 2>&1";
  FILE *pipe = ::popen(cmd.c_str(), "r");
  if (pipe == nullptr)
    return false;
  char buf[1024];
  std::string captured;
  std::size_t n = 0;
  while ((n = std::fread(buf, 1, sizeof(buf), pipe)) > 0)
    captured.append(buf, n);
  const int status = ::pclose(pipe);
  (void)captured;
  return WIFEXITED(status) && WEXITSTATUS(status) == expect_exit;
}

bool build_run_output(std::string_view label, std::string_view text,
                        const std::string &expect_stdout, int expect_exit) {
  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);
  const std::string file_name = std::string(label) + ".pit";
  const std::string exe_name = std::string(label);
  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(file_name.c_str(), text));
  opts.output_path = dir / exe_name;
  if (!pit::driver::compile(opts, sm).ok()) {
    std::fprintf(stderr, "build_run_output %s: compile failed\n",
                 file_name.c_str());
    return false;
  }
  const std::string cmd = "'" + (dir / exe_name).string() + "' 2>&1";
  FILE *pipe = ::popen(cmd.c_str(), "r");
  if (pipe == nullptr)
    return false;
  char buf[1024];
  std::string captured;
  std::size_t n = 0;
  while ((n = std::fread(buf, 1, sizeof(buf), pipe)) > 0)
    captured.append(buf, n);
  const int status = ::pclose(pipe);
  return captured == expect_stdout && WIFEXITED(status) &&
         WEXITSTATUS(status) == expect_exit;
}

bool build_fails(std::string_view label, std::string_view text) {
  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);
  const std::string file_name = std::string(label) + ".pit";
  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(file_name.c_str(), text));
  opts.output_path = dir / std::string(label);
  return !pit::driver::compile(opts, sm).ok();
}

int test_lex_parse_ok() {
  cherry_test::counter c;
  cherry_test::active = &c;

  common::io::source_manager sm;
  const auto path = write_temp("ok.pit", "fn main(): void { return; }");
  const auto id = sm.add_source(path);
  CHERRY_CHECK(id.has_value());
  if (id) {
    auto lexed = pit::driver::run_lexer(sm, *id);
    CHERRY_CHECK(lexed.has_value());
    auto parsed = pit::driver::run_parser(sm, *id);
    CHERRY_CHECK(parsed.has_value());
    if (parsed)
      CHERRY_CHECK(parsed->tree.items().size() == 1);
  }

  return cherry_test::report("driver-ok");
}

int test_lex_parse_fail() {
  cherry_test::counter c;
  cherry_test::active = &c;

  common::io::source_manager sm;
  const auto bad_lex = write_temp("bad_lex.pit", "\"unterminated");
  if (const auto id = sm.add_source(bad_lex); id) {
    CHERRY_CHECK(!pit::driver::run_lexer(sm, *id).has_value());
    CHERRY_CHECK(!pit::driver::run_parser(sm, *id).has_value());
  } else {
    CHERRY_CHECK(false);
  }

  const auto bad_parse = write_temp("bad_parse.pit", "fn broken( {}");
  if (const auto id = sm.add_source(bad_parse); id) {
    CHERRY_CHECK(!pit::driver::run_parser(sm, *id).has_value());
  } else {
    CHERRY_CHECK(false);
  }

  return cherry_test::report("driver-fail");
}

int test_compile_stop_after_lex() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::ir;
  opts.input_paths.push_back(write_temp("a.pit", "fn a(): void {}"));
  opts.input_paths.push_back(write_temp("b.pit", "fn b(): void {}"));
  opts.output_path = dir / "multi.ll";
  const auto ok = pit::driver::compile(opts, sm);
  CHERRY_CHECK(ok.ok());
  CHERRY_CHECK(std::filesystem::exists(dir / "multi.ll"));

  pit::driver::compile_options lex_only;
  lex_only.input_paths.push_back(write_temp("c.pit", "fn c(): void {}"));
  lex_only.stop_after = pit::driver::stage::lex;
  CHERRY_CHECK(pit::driver::compile(lex_only, sm).ok());

  pit::driver::compile_options missing;
  missing.input_paths.push_back("/definitely/not/here.pit");
  CHERRY_CHECK(!pit::driver::compile(missing, sm).ok());

  // Executables require a main function.
  pit::driver::compile_options no_main;
  no_main.emit = pit::driver::emit_kind::exe;
  no_main.input_paths.push_back(write_temp("nomain.pit", "fn f(): void {}"));
  no_main.output_path = dir / "nomain";
  CHERRY_CHECK(!pit::driver::compile(no_main, sm).ok());

  return cherry_test::report("driver-compile");
}

int test_build_and_run_exe() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp("run_me.pit", "fn main(): i32 { return 42; }"));
  opts.output_path = dir / "run_me";
  const auto res = pit::driver::compile(opts, sm);
  CHERRY_CHECK(res.ok());

  const std::string cmd =
      "'" + (dir / "run_me").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);

  return cherry_test::report("driver-exe");
}

int test_wasm_magic_bytes() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.target = pit::driver::build_target::wasm32;
  opts.input_paths.push_back(write_temp(
      "wasm_me.pit", "extern fn puts(*u8 s): i32;\n"
                     "fn main(): i32 { puts(\"hi\"); return 0; }"));
  opts.output_path = dir / "wasm_me";
  const auto res = pit::driver::compile(opts, sm);
  CHERRY_CHECK(res.ok());

  // Explicit output gets the .wasm extension appended by the driver.
  const auto wasm = dir / "wasm_me.wasm";
  CHERRY_CHECK(std::filesystem::exists(wasm));
  if (std::filesystem::exists(wasm)) {
    std::ifstream in(wasm, std::ios::binary);
    unsigned char magic[4] = {};
    in.read(reinterpret_cast<char *>(magic), sizeof(magic));
    CHERRY_CHECK(in.gcount() == 4);
    CHERRY_CHECK(magic[0] == 0 && magic[1] == 97 && magic[2] == 115 &&
                 magic[3] == 109);
  }

  return cherry_test::report("driver-wasm");
}

int test_for_float_char_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(
      "modern.pit", "extern fn putchar(i32 c): i32;\n"
                    "fn main(): i32 {\n"
                    "  i32 total = 0;\n"
                    "  for i32 i = 1; i <= 5; i = i + 1 {\n"
                    "    total = total + i;\n"
                    "  }\n"
                    "  const f64 x = 0.5 + 0.5;\n"
                    "  if x == 1.0 {\n"
                    "    putchar('A');\n"
                    "    putchar(10);\n"
                    "    return total;\n"
                    "  }\n"
                    "  return 0;\n"
                    "}"));
  opts.output_path = dir / "modern";
  CHERRY_CHECK(pit::driver::compile(opts, sm).ok());

  const std::string cmd = "'" + (dir / "modern").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 15);

  return cherry_test::report("driver-modern");
}

int test_control_flow_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(
      "flow.pit", "fn max(i32 a, i32 b): i32 {\n"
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
                  "    total = total + i;\n"
                  "    i = i + 1;\n"
                  "    if total > 100 {\n"
                  "      break;\n"
                  "    }\n"
                  "  }\n"
                  "  return max(total, 0);\n"
                  "}"));
  opts.output_path = dir / "flow";
  CHERRY_CHECK(pit::driver::compile(opts, sm).ok());

  const std::string cmd = "'" + (dir / "flow").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 55);

  return cherry_test::report("driver-flow");
}

int test_sema_failures() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Unknown types and duplicate definitions fail with located diagnostics.
  {
    common::io::source_info info{std::string_view{},
                                 "fn f(): nosuch { return; }"};
    pit::lex::lexer lx(0, info);
    CHERRY_CHECK(static_cast<bool>(lx.lex()));
    pit::parse::parser p(std::span<const common::lexing::token>(
        lx.tokens().data(), lx.tokens().size()));
    auto parsed = p.parse();
    CHERRY_CHECK(parsed.has_value());
    if (parsed) {
      auto res = pit::driver::analyze(
          *parsed,
          std::span<const common::lexing::token>(lx.tokens().data(),
                                                 lx.tokens().size()),
          info.text, "bad.pit");
      CHERRY_CHECK(!res.has_value());
      if (!res) {
        CHERRY_CHECK(!res.error().empty());
        CHERRY_CHECK(res.error()[0].find("bad.pit:1:") != std::string::npos);
        CHERRY_CHECK(res.error()[0].find("unknown type") != std::string::npos);
      }
    }
  }
  {
    common::io::source_manager sm;
    pit::driver::compile_options opts;
    opts.input_paths.push_back(write_temp(
        "dup.pit", "fn f(): void {}\nfn f(): void {}\n"));
    CHERRY_CHECK(!pit::driver::compile(opts, sm).ok());
  }

  // Body checking: use-before-declare, return mismatch, bad calls.
  auto expect_sema_fail = [&](const char *name, std::string_view text,
                              std::string_view needle) {
    // Lex/parse inline, then inspect analyze() diagnostics.
    common::io::source_info info{std::string_view{}, text};
    pit::lex::lexer lx(0, info);
    if (!static_cast<bool>(lx.lex()))
      return false;
    pit::parse::parser p(std::span<const common::lexing::token>(
        lx.tokens().data(), lx.tokens().size()));
    auto parsed = p.parse();
    if (!parsed)
      return false;
    auto res = pit::driver::analyze(
        *parsed,
        std::span<const common::lexing::token>(lx.tokens().data(),
                                               lx.tokens().size()),
        text, name);
    if (res.has_value())
      return false;
    for (const auto &msg : res.error()) {
      if (msg.find(needle) != std::string::npos)
        return true;
    }
    return false;
  };

  CHERRY_CHECK(expect_sema_fail(
      "use.pit", "fn f(): void {\n  x = 1;\n}\n", "unknown variable"));
  CHERRY_CHECK(expect_sema_fail(
      "ret.pit", "fn f(): i32 {\n  return \"s\";\n}\n", "cannot return"));
  CHERRY_CHECK(expect_sema_fail(
      "arity.pit",
      "extern fn puts(*u8 s): i32;\nfn f(): void {\n  puts();\n}\n",
      "wrong number of arguments"));
  CHERRY_CHECK(expect_sema_fail(
      "cond.pit", "fn f(): void {\n  if 1 {\n  }\n}\n",
      "condition must be a boolean"));

  return cherry_test::report("driver-sema");
}

int test_struct_sema() {
  cherry_test::counter c;
  cherry_test::active = &c;

  auto expect_sema_ok = [&](const char *name, std::string_view text) {
    common::io::source_info info{std::string_view{}, text};
    pit::lex::lexer lx(0, info);
    if (!static_cast<bool>(lx.lex())) {
      CHERRY_CHECK(false);
      return;
    }
    pit::parse::parser p(std::span<const common::lexing::token>(
        lx.tokens().data(), lx.tokens().size()));
    auto parsed = p.parse();
    if (!parsed) {
      CHERRY_CHECK(false);
      return;
    }
    auto res = pit::driver::analyze(
        *parsed,
        std::span<const common::lexing::token>(lx.tokens().data(),
                                               lx.tokens().size()),
        text, name);
    CHERRY_CHECK_MSG(res.has_value(), name);
  };

  auto expect_sema_fail = [&](const char *name, std::string_view text,
                              std::string_view needle) {
    common::io::source_info info{std::string_view{}, text};
    pit::lex::lexer lx(0, info);
    if (!static_cast<bool>(lx.lex()))
      return;
    pit::parse::parser p(std::span<const common::lexing::token>(
        lx.tokens().data(), lx.tokens().size()));
    auto parsed = p.parse();
    if (!parsed)
      return;
    auto res = pit::driver::analyze(
        *parsed,
        std::span<const common::lexing::token>(lx.tokens().data(),
                                               lx.tokens().size()),
        text, name);
    if (res.has_value()) {
      CHERRY_CHECK(false);
      return;
    }
    bool found = false;
    for (const auto &msg : res.error()) {
      if (msg.find(needle) != std::string::npos)
        found = true;
    }
    CHERRY_CHECK_MSG(found, needle);
  };

  expect_sema_ok("s_ok.pit", "struct S { x: i32; }\nfn f(S s): void {\n}\n");
  expect_sema_ok("s_ptr.pit", "struct N { next: N*; }\n");
  expect_sema_ok("s_gen.pit",
                 "struct V<T> { p: T*; n: usize; }\n"
                 "fn f(V<i32> v): void {\n}\n");

  expect_sema_fail("s_dup.pit", "struct S { x: i32;\nx: i32; }\n",
                   "duplicate field");
  expect_sema_fail("s_dupdef.pit", "struct S { x: i32; }\nstruct S { y: i32; }\n",
                   "duplicate definition");
  expect_sema_fail("s_badtype.pit", "struct S { x: nosuch; }\n",
                   "unknown type");
  expect_sema_fail("s_self.pit", "struct S { s: S; }\n",
                   "contains itself by value");
  expect_sema_fail("s_arity.pit",
                   "struct V<T> { p: T*; }\nfn f(V v): void {\n}\n",
                   "expects 1 generic argument");
  expect_sema_fail("s_fieldtype.pit",
                   "struct S { x: i32; }\nfn f(S s): void { s.x = \"s\"; }\n",
                   "to field of type");
  expect_sema_fail("s_nofield.pit",
                   "struct S { x: i32; }\nfn f(S s): i32 { return s.z; }\n",
                   "unknown field");
  expect_sema_fail("s_missing.pit",
                   "struct Point { x: i32; y: i32; }\n"
                   "fn f(): i32 { Point p = Point { x: 1 }; return p.x; }\n",
                   "missing field");
  expect_sema_fail("s_extrafield.pit",
                   "struct Point { x: i32; y: i32; }\n"
                   "fn f(): i32 { Point p = Point { x: 1, z: 2 }; return p.x; }\n",
                   "unknown field");
  expect_sema_fail("s_litbadtype.pit",
                   "struct Point { x: i32; y: i32; }\n"
                   "fn f(): i32 { Point p = Point { x: \"s\", y: 2 }; return p.y; }\n",
                   "cannot initialize field");
  expect_sema_fail("s_notstruct.pit", "fn f(): void { i32 x = 0;\nx.y = 1; }\n",
                   "field access on non-struct value");

  return cherry_test::report("driver-struct-sema");
}

// `check_bodies` records where each hovered name is declared, not just
// display text: fn/param/global/field/method uses carry the def-table
// entry (def + its file + name token); locals and captures have no
// entry but still record their declaration token and file. This drives
// the same single-file pipeline the LSP uses (collect -> resolve ->
// check with a uses collector); test_sema links only pit::sema (no
// lex/parse), so the harness lives here where the pipeline is already
// linked via pit::driver.
int test_resolved_use_def_identity() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const std::string text =
      "struct Point { x: i32; y: i32; }\n"
      "impl Point {\n"
      "  fn sum(self): i32 { return self.x; }\n"
      "  fn make(init: i32): Point { return Point { x: init, y: 0 }; }\n"
      "  fn pick<T>(self: Point*, value: T): T { return value; }\n"
      "}\n"
      "const K: i32 = 3;\n"
      "fn add(a: i32, b: i32): i32 { return a + b; }\n"
      "fn min<T>(lo: T, hi: T): T { if (hi < lo) { return hi; } return lo; }\n"
      "fn f(p: Point, opt: ?i32): i32 {\n"
      "  i32 total = add(K, p.x);\n"
      "  if (opt) |v| { return v + total + p.sum() + p.pick<i32>(total); }\n"
      "  while (opt) |w| { total = total + w; break; }\n"
      "  return min<i32>(total, 0);\n"
      "}\n"
      "fn main(): i32 {\n"
      "  Point q = Point.make(1);\n"
      "  return f(q, none);\n"
      "}\n";

  common::io::source_info info{std::string_view{}, text};
  pit::lex::lexer lx(0, info);
  CHERRY_CHECK(static_cast<bool>(lx.lex()));
  const auto &tokens = lx.tokens();
  pit::parse::parser parser(
      std::span<const common::lexing::token>(tokens.data(), tokens.size()),
      text);
  auto parsed = parser.parse();
  CHERRY_CHECK(parsed.has_value());
  if (!parsed)
    return cherry_test::report("driver-def-identity");
  auto tree = std::move(*parsed);

  pit::sema::sema_context cx(64 * 1024);
  constexpr pit::sema::file_id file{1};
  const auto token_text_of = [&](pit::ast::token_id tok) -> std::string_view {
    const auto i = static_cast<std::uint32_t>(tok);
    if (i >= tokens.size())
      return {};
    const auto &t = tokens[i];
    if (t.offset > text.size() || t.length > text.size() - t.offset)
      return {};
    return std::string_view(text).substr(t.offset, t.length);
  };

  auto items = pit::sema::gather_decl_items(tree, cx, token_text_of);
  pit::sema::def module_def;
  module_def.kind = pit::sema::def_kind::module;
  module_def.file = file;
  const pit::sema::def_id module_id = cx.defs.add(module_def);
  pit::sema::module_scope scope;
  scope.push();
  pit::sema::collect_declarations(cx, file, module_id, items, scope);
  pit::sema::resolve_signatures(cx, tree, file, module_id, scope,
                                token_text_of);
  std::vector<pit::sema::resolved_use> uses;
  if (!cx.diags.has_errors())
    pit::sema::check_bodies(cx, tree, file, module_id, scope, token_text_of,
                            &uses);
  scope.pop();
  if (cx.diags.has_errors()) {
    for (const auto &diag : cx.diags.all())
      std::fprintf(stderr, "  def-identity diag: %.*s\n",
                   static_cast<int>(diag.message.size()), diag.message.data());
  }
  CHERRY_CHECK(!cx.diags.has_errors());
  CHERRY_CHECK(!uses.empty());

  const auto uses_with =
      [&](std::string_view tok_text,
          std::string_view prefix) -> std::vector<const pit::sema::resolved_use *> {
    std::vector<const pit::sema::resolved_use *> out;
    for (const auto &u : uses) {
      if (token_text_of(u.token) == tok_text &&
          u.detail.starts_with(prefix))
        out.push_back(&u);
    }
    return out;
  };
  // True when `u` points at a def-table entry named `name` in this file.
  const auto def_is = [&](const pit::sema::resolved_use &u,
                          std::string_view name) {
    return u.def != pit::sema::def_id::none && u.def_file == file &&
           token_text_of(u.def_token) == name &&
           cx.names.text(cx.defs.get(u.def).name) == name;
  };
  const auto def_kind_is = [&](const pit::sema::resolved_use &u,
                               pit::sema::def_kind kind) {
    return u.def != pit::sema::def_id::none &&
           cx.defs.get(u.def).kind == kind;
  };

  // Function definition and call: the call points back at the `add` decl.
  const auto add_uses = uses_with("add", "fn add(");
  CHERRY_CHECK(add_uses.size() >= 2);
  for (const auto *u : add_uses) {
    CHERRY_CHECK(def_is(*u, "add"));
    CHERRY_CHECK(def_kind_is(*u, pit::sema::def_kind::fn));
  }
  bool saw_add_call = false;
  for (const auto *u : add_uses)
    saw_add_call = saw_add_call || u->token != u->def_token;
  CHERRY_CHECK(saw_add_call);

  // Parameter declaration and use share the param def entry.
  const auto param_decls = uses_with("a", "param a:");
  CHERRY_CHECK(param_decls.size() == 1);
  if (!param_decls.empty()) {
    CHERRY_CHECK(param_decls[0]->token == param_decls[0]->def_token);
    CHERRY_CHECK(def_is(*param_decls[0], "a"));
    CHERRY_CHECK(def_kind_is(*param_decls[0], pit::sema::def_kind::param));
  }
  const auto param_uses = uses_with("a", "local a:");
  CHERRY_CHECK(!param_uses.empty());
  for (const auto *u : param_uses) {
    CHERRY_CHECK(def_is(*u, "a"));
    if (!param_decls.empty())
      CHERRY_CHECK(u->def == param_decls[0]->def);
  }

  // Local uses have no def entry, but record the declaration token.
  const auto local_uses = uses_with("total", "local total:");
  CHERRY_CHECK(local_uses.size() >= 2);
  for (const auto *u : local_uses) {
    CHERRY_CHECK(u->def == pit::sema::def_id::none);
    CHERRY_CHECK(u->def_file == file);
    CHERRY_CHECK(token_text_of(u->def_token) == "total");
    CHERRY_CHECK(u->def_token != u->token);
  }

  // Top-level const.
  const auto global_uses = uses_with("K", "global K:");
  CHERRY_CHECK(global_uses.size() == 1);
  for (const auto *u : global_uses) {
    CHERRY_CHECK(def_is(*u, "K"));
    CHERRY_CHECK(def_kind_is(*u, pit::sema::def_kind::const_));
  }

  // Every field use (access and struct literal) points at the field decl.
  const auto field_uses = uses_with("x", "field x:");
  CHERRY_CHECK(field_uses.size() >= 3);
  for (const auto *u : field_uses) {
    CHERRY_CHECK(def_is(*u, "x"));
    CHERRY_CHECK(def_kind_is(*u, pit::sema::def_kind::field));
  }

  // Instance method, static method, generic method, generic function.
  const auto method_uses = uses_with("sum", "method sum of Point");
  CHERRY_CHECK(method_uses.size() == 1);
  for (const auto *u : method_uses) {
    CHERRY_CHECK(def_is(*u, "sum"));
    CHERRY_CHECK(def_kind_is(*u, pit::sema::def_kind::fn));
  }
  const auto static_uses = uses_with("make", "method make of Point");
  CHERRY_CHECK(static_uses.size() == 1);
  for (const auto *u : static_uses) {
    CHERRY_CHECK(def_is(*u, "make"));
    CHERRY_CHECK(def_kind_is(*u, pit::sema::def_kind::fn));
  }
  const auto generic_method_uses = uses_with("pick", "method");
  CHERRY_CHECK(generic_method_uses.size() == 1);
  for (const auto *u : generic_method_uses) {
    CHERRY_CHECK(def_is(*u, "pick"));
    CHERRY_CHECK(def_kind_is(*u, pit::sema::def_kind::fn));
  }
  const auto generic_fn_uses = uses_with("min", "fn min(");
  CHERRY_CHECK(generic_fn_uses.size() >= 2);
  for (const auto *u : generic_fn_uses) {
    CHERRY_CHECK(def_is(*u, "min"));
    CHERRY_CHECK(def_kind_is(*u, pit::sema::def_kind::fn));
  }

  // Captures (if-let and while-let): declaration token recorded, no def.
  for (const auto *cap_name : {"v", "w"}) {
    const std::string prefix = std::string("capture ") + cap_name + ":";
    const auto cap_decls = uses_with(cap_name, prefix);
    CHERRY_CHECK(cap_decls.size() == 1);
    if (!cap_decls.empty()) {
      CHERRY_CHECK(cap_decls[0]->token == cap_decls[0]->def_token);
      CHERRY_CHECK(cap_decls[0]->def == pit::sema::def_id::none);
      CHERRY_CHECK(cap_decls[0]->def_file == file);
    }
    const std::string use_prefix = std::string("local ") + cap_name + ":";
    const auto cap_uses = uses_with(cap_name, use_prefix);
    CHERRY_CHECK(!cap_uses.empty());
    for (const auto *u : cap_uses) {
      CHERRY_CHECK(u->def == pit::sema::def_id::none);
      CHERRY_CHECK(u->def_file == file);
      CHERRY_CHECK(token_text_of(u->def_token) == cap_name);
      if (!cap_decls.empty())
        CHERRY_CHECK(u->def_token == cap_decls[0]->def_token);
    }
  }

  return cherry_test::report("driver-def-identity");
}

int test_method_sema() {
  cherry_test::counter c;
  cherry_test::active = &c;

  auto expect_sema_ok = [&](const char *name, std::string_view text) {
    common::io::source_info info{std::string_view{}, text};
    pit::lex::lexer lx(0, info);
    if (!static_cast<bool>(lx.lex())) {
      CHERRY_CHECK(false);
      return;
    }
    pit::parse::parser p(std::span<const common::lexing::token>(
        lx.tokens().data(), lx.tokens().size()));
    auto parsed = p.parse();
    if (!parsed) {
      CHERRY_CHECK(false);
      return;
    }
    auto res = pit::driver::analyze(
        *parsed,
        std::span<const common::lexing::token>(lx.tokens().data(),
                                               lx.tokens().size()),
        text, name);
    CHERRY_CHECK_MSG(res.has_value(), name);
  };

  auto expect_sema_fail = [&](const char *name, std::string_view text,
                              std::string_view needle) {
    common::io::source_info info{std::string_view{}, text};
    pit::lex::lexer lx(0, info);
    if (!static_cast<bool>(lx.lex()))
      return;
    pit::parse::parser p(std::span<const common::lexing::token>(
        lx.tokens().data(), lx.tokens().size()));
    auto parsed = p.parse();
    if (!parsed)
      return;
    auto res = pit::driver::analyze(
        *parsed,
        std::span<const common::lexing::token>(lx.tokens().data(),
                                               lx.tokens().size()),
        text, name);
    if (res.has_value()) {
      CHERRY_CHECK(false);
      return;
    }
    bool found = false;
    for (const auto &msg : res.error()) {
      if (msg.find(needle) != std::string::npos)
        found = true;
    }
    CHERRY_CHECK_MSG(found, needle);
  };

  expect_sema_ok("m_ok.pit",
                 "struct C { n: i32; }\n"
                 "impl C {\n"
                 "  fn get(self): i32 { return self.n; }\n"
                 "  fn bump(self: C*): void { self.n = self.n + 1; }\n"
                 "}\n");
  expect_sema_ok("m_gen.pit",
                 "struct B<T> { v: T; }\n"
                 "impl<T> B<T> {\n"
                 "  fn get(self): T { return self.v; }\n"
                 "}\n"
                 "fn f(B<i32> b): i32 { return b.get(); }\n");

  // Methods without `self` are associated functions.
  expect_sema_ok("m_noself.pit",
                 "struct C { n: i32; }\n"
                 "impl C { fn f(): void { } }\n");
  expect_sema_fail("m_selfpos.pit",
                   "struct C { n: i32; }\n"
                   "impl C { fn f(i: i32, self): void { } }\n",
                   "'self' must be the first parameter");
  expect_sema_fail("m_barename.pit",
                   "struct C { n: i32; }\n"
                   "impl C { fn f(foo): void { } }\n",
                   "must be named 'self'");
  expect_sema_fail("m_unknown.pit",
                   "struct C { n: i32; }\n"
                   "fn f(C c): void { c.nope(); }\n",
                   "unknown method");
  expect_sema_fail("m_nonstruct.pit",
                   "fn f(i: i32): void { i.foo(); }\n",
                   "non-struct value");
  expect_sema_fail("m_arity.pit",
                   "struct C { n: i32; }\n"
                   "impl C { fn get(self): i32 { return self.n; } }\n"
                   "fn f(C c): i32 { return c.get(1); }\n",
                   "wrong number of arguments in method call");
  expect_sema_ok("m_genmethod.pit",
                   "struct C { n: i32; }\n"
                   "impl C { fn f<T>(self: C*, v: T): void { self.n = 0; } }\n");
  expect_sema_fail("m_badtarget.pit", "impl i32 { }\n",
                   "impl target must be a struct");

  return cherry_test::report("driver-method-sema");
}

int test_optional_sema() {
  cherry_test::counter c;
  cherry_test::active = &c;

  auto expect_sema_ok = [&](const char *name, std::string_view text) {
    common::io::source_info info{std::string_view{}, text};
    pit::lex::lexer lx(0, info);
    if (!static_cast<bool>(lx.lex())) {
      CHERRY_CHECK(false);
      return;
    }
    pit::parse::parser p(std::span<const common::lexing::token>(
        lx.tokens().data(), lx.tokens().size()));
    auto parsed = p.parse();
    if (!parsed) {
      CHERRY_CHECK(false);
      return;
    }
    auto res = pit::driver::analyze(
        *parsed,
        std::span<const common::lexing::token>(lx.tokens().data(),
                                               lx.tokens().size()),
        text, name);
    CHERRY_CHECK_MSG(res.has_value(), name);
  };

  auto expect_sema_fail = [&](const char *name, std::string_view text,
                              std::string_view needle) {
    common::io::source_info info{std::string_view{}, text};
    pit::lex::lexer lx(0, info);
    if (!static_cast<bool>(lx.lex()))
      return;
    pit::parse::parser p(std::span<const common::lexing::token>(
        lx.tokens().data(), lx.tokens().size()));
    auto parsed = p.parse();
    if (!parsed)
      return;
    auto res = pit::driver::analyze(
        *parsed,
        std::span<const common::lexing::token>(lx.tokens().data(),
                                               lx.tokens().size()),
        text, name);
    if (res.has_value()) {
      CHERRY_CHECK(false);
      return;
    }
    bool found = false;
    for (const auto &msg : res.error()) {
      if (msg.find(needle) != std::string::npos)
        found = true;
    }
    CHERRY_CHECK_MSG(found, needle);
  };

  expect_sema_ok("o_let.pit",
                 "fn f(): void {\n"
                 "  let x: ?i32 = none;\n"
                 "  let y = 1;\n"
                 "  let z: ?i32 = y;\n"
                 "}\n");
  expect_sema_ok("o_coal.pit",
                 "fn f(?i32 a): i32 { return a ?? 0; }\n");
  expect_sema_ok("o_iflet.pit",
                 "fn f(?i32 a): i32 {\n"
                 "  if (a) |v| { return v; }\n"
                 "  return 0;\n"
                 "}\n");
  expect_sema_ok("o_none_arg.pit",
                 "extern fn g(?i32 x): void;\n"
                 "fn f(): void { g(none); }\n");

  expect_sema_fail("o_badnone.pit", "fn f(): void { i32 x = none; }\n",
                   "cannot initialize");
  expect_sema_fail("o_barelet.pit", "fn f(): void { let x = none; }\n",
                   "annotate the binding");
  expect_sema_fail("o_coal_plain.pit", "fn f(i32 a): i32 { return a ?? 0; }\n",
                   "left of ?? must be an optional");
  expect_sema_fail("o_coal_bad.pit",
                   "fn f(?i32 a): i32 { return a ?? \"s\"; }\n",
                   "incompatible fallback");
  expect_sema_fail("o_iflet_plain.pit",
                   "fn f(i32 a): i32 { if (a) |v| { return v; } return 0; }\n",
                   "capture on non-optional");
  expect_sema_fail("o_iflet_nocap.pit",
                   "fn f(?i32 a): i32 { if (a) { return 1; } return 0; }\n",
                   "needs a capture");
  return cherry_test::report("driver-optional-sema");
}

int test_error_sema() {
  cherry_test::counter c;
  cherry_test::active = &c;

  auto expect_sema_ok = [&](const char *name, std::string_view text) {
    common::io::source_info info{std::string_view{}, text};
    pit::lex::lexer lx(0, info);
    if (!static_cast<bool>(lx.lex())) {
      CHERRY_CHECK(false);
      return;
    }
    pit::parse::parser p(std::span<const common::lexing::token>(
        lx.tokens().data(), lx.tokens().size()));
    auto parsed = p.parse();
    if (!parsed) {
      CHERRY_CHECK(false);
      return;
    }
    auto res = pit::driver::analyze(
        *parsed,
        std::span<const common::lexing::token>(lx.tokens().data(),
                                               lx.tokens().size()),
        text, name);
    CHERRY_CHECK_MSG(res.has_value(), name);
  };

  auto expect_sema_fail = [&](const char *name, std::string_view text,
                              std::string_view needle) {
    common::io::source_info info{std::string_view{}, text};
    pit::lex::lexer lx(0, info);
    if (!static_cast<bool>(lx.lex()))
      return;
    pit::parse::parser p(std::span<const common::lexing::token>(
        lx.tokens().data(), lx.tokens().size()));
    auto parsed = p.parse();
    if (!parsed)
      return;
    auto res = pit::driver::analyze(
        *parsed,
        std::span<const common::lexing::token>(lx.tokens().data(),
                                               lx.tokens().size()),
        text, name);
    if (res.has_value()) {
      CHERRY_CHECK(false);
      return;
    }
    bool found = false;
    for (const auto &msg : res.error()) {
      if (msg.find(needle) != std::string::npos)
        found = true;
    }
    CHERRY_CHECK_MSG(found, needle);
  };

  expect_sema_ok("e_ok.pit",
                 "error { out_of_memory, closed, }\n"
                 "fn f(): !i32 { return error.out_of_memory; }\n"
                 "fn g(): !i32 { return try f(); }\n"
                 "fn h(): void { errdefer g(); defer g(); }\n");
  expect_sema_ok("e_dup_use.pit",
                 "error { e1, e2, }\n"
                 "fn f(): !void { return error.e1; }\n");

  expect_sema_fail("e_dup.pit", "error { a, a, }\n",
                   "duplicate definition");
  expect_sema_fail("e_unknown.pit",
                   "error { a, }\n"
                   "fn f(): !i32 { return error.bogus; }\n",
                   "unknown error");
  expect_sema_fail("e_retplain.pit",
                   "error { a, }\n"
                   "fn f(): i32 { return error.a; }\n",
                   "cannot return an error");
  expect_sema_fail("e_trynon.pit",
                   "fn f(i32 x): i32 { return try x; }\n",
                   "try needs an error union");
  expect_sema_fail("e_trynoret.pit",
                   "error { a, }\n"
                   "fn f(): !i32 { return 1; }\n"
                   "fn g(): i32 { return try f(); }\n",
                   "cannot propagate an error");
  expect_sema_fail("e_arg.pit",
                   "error { a, }\n"
                   "fn f(i32 x): void {}\n"
                   "fn g(): void { f(error.a); }\n",
                   "not a valid argument");

  return cherry_test::report("driver-error-sema");
}

int test_cast_sema() {
  cherry_test::counter c;
  cherry_test::active = &c;

  auto expect_sema_ok = [&](const char *name, std::string_view text) {
    common::io::source_info info{std::string_view{}, text};
    pit::lex::lexer lx(0, info);
    if (!static_cast<bool>(lx.lex())) {
      CHERRY_CHECK(false);
      return;
    }
    pit::parse::parser p(std::span<const common::lexing::token>(
        lx.tokens().data(), lx.tokens().size()));
    auto parsed = p.parse();
    if (!parsed) {
      CHERRY_CHECK(false);
      return;
    }
    auto res = pit::driver::analyze(
        *parsed,
        std::span<const common::lexing::token>(lx.tokens().data(),
                                               lx.tokens().size()),
        text, name);
    CHERRY_CHECK_MSG(res.has_value(), name);
  };

  auto expect_sema_fail = [&](const char *name, std::string_view text,
                              std::string_view needle) {
    common::io::source_info info{std::string_view{}, text};
    pit::lex::lexer lx(0, info);
    if (!static_cast<bool>(lx.lex()))
      return;
    pit::parse::parser p(std::span<const common::lexing::token>(
        lx.tokens().data(), lx.tokens().size()));
    auto parsed = p.parse();
    if (!parsed)
      return;
    auto res = pit::driver::analyze(
        *parsed,
        std::span<const common::lexing::token>(lx.tokens().data(),
                                               lx.tokens().size()),
        text, name);
    if (res.has_value()) {
      CHERRY_CHECK(false);
      return;
    }
    bool found = false;
    for (const auto &msg : res.error()) {
      if (msg.find(needle) != std::string::npos)
        found = true;
    }
    CHERRY_CHECK_MSG(found, needle);
  };

  expect_sema_ok("c_ok.pit",
                 "extern fn malloc(usize n): u8*;\n"
                 "fn f(): void {\n"
                 "  let p: *u8 = malloc(4);\n"
                 "  *(p + 0) = 65;\n"
                 "  let q: *u8 = p + 1;\n"
                 "  *q = 66;\n"
                 "  let v: i32 = *(p + 0) as i32;\n"
                 "}\n");
  expect_sema_ok("c_newstyle.pit",
                 "fn f(a: i32, b: i32): i32 { return a + b; }\n"
                 "struct C { n: i32; }\n"
                 "impl C {\n"
                 "  fn new(v: i32): C { return C { n: v }; }\n"
                 "}\n"
                 "fn g(): i32 { C c = C.new(1); return c.n; }\n");
  expect_sema_ok("c_mainargs.pit",
                 "fn main(i32 argc, u8** argv): i32 { return argc; }\n");

  expect_sema_fail("c_badcast.pit",
                   "struct C { n: i32; }\n"
                   "fn f(i32 x): i32 { return x as C; }\n",
                   "cannot cast");
  expect_sema_fail("c_ptrarith.pit",
                   "extern fn malloc(usize n): u8*;\n"
                   "fn f(): void { let p: *u8 = malloc(1);\n p = p + p; }\n",
                   "pointer arithmetic needs");

  return cherry_test::report("driver-cast-sema");
}


int test_struct_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(
      "struct_me.pit", "struct Point { x: i32; y: i32; }\n"
                       "fn sum(Point p): i32 { return p.x + p.y; }\n"
                       "fn main(): i32 {\n"
                       "  Point pt = Point { x: 20, y: 22 };\n"
                       "  pt.x = pt.x + 1;\n"
                       "  return sum(pt) - 1;\n"
                       "}"));
  opts.output_path = dir / "struct_me";
  CHERRY_CHECK(pit::driver::compile(opts, sm).ok());

  const std::string cmd = "'" + (dir / "struct_me").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);

  return cherry_test::report("driver-struct-run");
}

int test_method_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(
      "method_me.pit", "struct Counter { n: i32; }\n"
                       "impl Counter {\n"
                       "  fn get(self): i32 { return self.n; }\n"
                       "  fn bump(self: Counter*): void {\n"
                       "    self.n = self.n + 1;\n"
                       "  }\n"
                       "}\n"
                       "fn main(): i32 {\n"
                       "  Counter c = Counter { n: 41 };\n"
                       "  c.bump();\n"
                       "  return c.get();\n"
                       "}"));
  opts.output_path = dir / "method_me";
  CHERRY_CHECK(pit::driver::compile(opts, sm).ok());

  const std::string cmd = "'" + (dir / "method_me").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);

  return cherry_test::report("driver-method-run");
}

int test_error_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(
      "err_me.pit", "error { out_of_memory, closed, }\n"
                    "extern fn putchar(i32 c): i32;\n"
                    "fn fail(i32 which): !i32 {\n"
                    "  if (which == 0) { return error.closed; }\n"
                    "  return 41;\n"
                    "}\n"
                    "fn run(i32 which): !i32 {\n"
                    "  errdefer putchar(69);\n"
                    "  i32 v = try fail(which);\n"
                    "  return v;\n"
                    "}\n"
                    "fn main(): i32 {\n"
                    "  defer putchar(68);\n"
                    "  !i32 a = run(1);\n"
                    "  !i32 b = run(0);\n"
                    "  return 42;\n"
                    "}"));
  opts.output_path = dir / "err_me";
  const auto res = pit::driver::compile(opts, sm);
  CHERRY_CHECK(res.ok());
  if (!res.ok())
    return cherry_test::report("driver-error-run");

  std::string captured;
  {
    const std::string cmd =
        "'" + (dir / "err_me").string() + "' 2>&1";
    FILE *pipe = ::popen(cmd.c_str(), "r");
    CHERRY_CHECK(pipe != nullptr);
    if (pipe != nullptr) {
      char buf[256];
      std::size_t n = 0;
      while ((n = std::fread(buf, 1, sizeof(buf), pipe)) > 0)
        captured.append(buf, n);
      const int status = ::pclose(pipe);
      CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);
    }
  }
  // 'E' from run(0)'s errdefer, 'D' from main's defer.
  CHERRY_CHECK(captured.find("E") != std::string::npos);
  CHERRY_CHECK(captured.find("D") != std::string::npos);

  return cherry_test::report("driver-error-run");
}

int test_error_propagates() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  // try propagates the error out of wrap(); wrap's errdefer prints 'E'
  // on the error path only, and main's defer prints 'D' at its return.
  // The success path (wrap(1)) must not fire the errdefer.
  opts.input_paths.push_back(write_temp(
      "err_prop.pit", "error { out_of_memory, closed, }\n"
                      "extern fn putchar(i32 c): i32;\n"
                      "fn fail(): !i32 { return error.closed; }\n"
                      "fn wrap(i32 which): !i32 {\n"
                      "  errdefer putchar(69);\n"
                      "  defer putchar(83);\n"
                      "  if (which == 0) { return try fail(); }\n"
                      "  return 1;\n"
                      "}\n"
                      "fn main(): i32 {\n"
                      "  !i32 a = wrap(1);\n"
                      "  !i32 b = wrap(0);\n"
                      "  return 42;\n"
                      "}"));
  opts.output_path = dir / "err_prop";
  const auto res = pit::driver::compile(opts, sm);
  CHERRY_CHECK(res.ok());
  if (!res.ok())
    return cherry_test::report("driver-error-propagate");

  std::string captured;
  {
    const std::string cmd =
        "'" + (dir / "err_prop").string() + "' 2>&1";
    FILE *pipe = ::popen(cmd.c_str(), "r");
    CHERRY_CHECK(pipe != nullptr);
    if (pipe != nullptr) {
      char buf[256];
      std::size_t n = 0;
      while ((n = std::fread(buf, 1, sizeof(buf), pipe)) > 0)
        captured.append(buf, n);
      const int status = ::pclose(pipe);
      CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);
    }
  }
  // wrap(1): defer fires 'S'. wrap(0): LIFO runs the later defer
  // first ('S'), then the errdefer ('E'). No 'D' here (main has no defer).
  CHERRY_CHECK(captured == "SSE");

  return cherry_test::report("driver-error-propagate");
}

int test_ptr_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(
      "ptr_me.pit", "extern fn malloc(usize n): u8*;\n"
                    "extern fn putchar(i32 c): i32;\n"
                    "extern fn free(u8* p): void;\n"
                    "fn main(): i32 {\n"
                    "  let p: *u8 = malloc(4);\n"
                    "  *(p + 0) = 65;\n"
                    "  let q: *u8 = p + 1;\n"
                    "  *q = 66;\n"
                    "  putchar(*(p + 0) as i32);\n"
                    "  putchar(*q as i32);\n"
                    "  putchar(10);\n"
                    "  free(p);\n"
                    "  return 42;\n"
                    "}"));
  opts.output_path = dir / "ptr_me";
  const auto res = pit::driver::compile(opts, sm);
  CHERRY_CHECK(res.ok());
  if (!res.ok())
    return cherry_test::report("driver-ptr-run");

  std::string captured;
  {
    const std::string cmd = "'" + (dir / "ptr_me").string() + "'";
    FILE *pipe = ::popen(cmd.c_str(), "r");
    CHERRY_CHECK(pipe != nullptr);
    if (pipe != nullptr) {
      char buf[256];
      std::size_t n = 0;
      while ((n = std::fread(buf, 1, sizeof(buf), pipe)) > 0)
        captured.append(buf, n);
      const int status = ::pclose(pipe);
      CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);
    }
  }
  CHERRY_CHECK(captured.find("AB") != std::string::npos);

  return cherry_test::report("driver-ptr-run");
}


int test_static_call_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(
      "static_me.pit", "struct Counter { n: i32; }\n"
                       "impl Counter {\n"
                       "  fn new(v: i32): Counter { return Counter { n: v }; }\n"
                       "  fn bump(self: Counter*): void {\n"
                       "    self.n = self.n + 1;\n"
                       "  }\n"
                       "  fn get(self): i32 { return self.n; }\n"
                       "}\n"
                       "fn main(): i32 {\n"
                       "  Counter c = Counter.new(41);\n"
                       "  c.bump();\n"
                       "  return c.get();\n"
                       "}"));
  opts.output_path = dir / "static_me";
  const auto res = pit::driver::compile(opts, sm);
  CHERRY_CHECK(res.ok());
  if (!res.ok())
    return cherry_test::report("driver-static-call");

  const std::string cmd = "'" + (dir / "static_me").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);

  return cherry_test::report("driver-static-call");
}

int test_coalesce_control_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  // ?? with `return` fallback, plus break/continue in a loop.
  opts.input_paths.push_back(write_temp(
      "coalesce_ctrl.pit", "fn get(put: bool): ?i32 {\n"
                           "  if (put) { return 20; }\n"
                           "  return none;\n"
                           "}\n"
                           "fn main(): i32 {\n"
                           "  i32 total = get(true) ?? return 1;\n"
                           "  i32 i = 0;\n"
                           "  while (i < 5) {\n"
                           "    i = i + 1;\n"
                           "    let v: ?i32 = get(false);\n"
                           "    i = i + (v ?? continue);\n"
                           "  }\n"
                           "  return total + i;\n"
                           "}\n"));
  opts.output_path = dir / "coalesce_ctrl";
  const auto res = pit::driver::compile(opts, sm);
  CHERRY_CHECK(res.ok());
  if (!res.ok())
    return cherry_test::report("driver-coalesce-control");

  const std::string cmd = "'" + (dir / "coalesce_ctrl").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 25);

  return cherry_test::report("driver-coalesce-control");
}

int test_optional_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(
      "opt_me.pit", "fn get(bool flush): ?i32 {\n"
                    "  if (flush) { return none; }\n"
                    "  return 41;\n"
                    "}\n"
                    "fn main(): i32 {\n"
                    "  let a = get(false) ?? 0;\n"
                    "  let b: ?i32 = none;\n"
                    "  if (b) |v| { return v; }\n"
                    "  return a + 1;\n"
                    "}"));
  opts.output_path = dir / "opt_me";
  CHERRY_CHECK(pit::driver::compile(opts, sm).ok());

  const std::string cmd = "'" + (dir / "opt_me").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);

  return cherry_test::report("driver-optional-run");
}

int test_method_generic_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(
      "method_gen.pit", "struct Box<T> { v: T; }\n"
                        "impl<T> Box<T> {\n"
                        "  fn get(self): T { return self.v; }\n"
                        "  fn set(self: Box<T>*, v: T): void {\n"
                        "    self.v = v;\n"
                        "  }\n"
                        "}\n"
                        "fn main(): i32 {\n"
                        "  Box<i32> b = Box<i32> { v: 1 };\n"
                        "  b.set(41);\n"
                        "  return b.get();\n"
                        "}"));
  opts.output_path = dir / "method_gen";
  CHERRY_CHECK(pit::driver::compile(opts, sm).ok());

  const std::string cmd = "'" + (dir / "method_gen").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 41);

  return cherry_test::report("driver-method-generic-run");
}

int test_struct_generic_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(
      "struct_gen.pit", "struct Inner { v: i32; }\n"
                        "struct Outer { inner: Inner; n: i32; }\n"
                        "struct Box<T> { v: T; }\n"
                        "fn main(): i32 {\n"
                        "  Outer o = Outer { inner: Inner { v: 5 }, n: 7 };\n"
                        "  Box<i32> b = Box<i32> { v: 10 };\n"
                        "  return o.inner.v + o.n + b.v;\n"
                        "}"));
  opts.output_path = dir / "struct_gen";
  CHERRY_CHECK(pit::driver::compile(opts, sm).ok());

  const std::string cmd = "'" + (dir / "struct_gen").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 22);

  return cherry_test::report("driver-struct-generic-run");
}

int test_stop_after_stages() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);
  const auto src = write_temp("stages.pit", "fn main(): i32 { return 1; }");

  // stop_after sema: ok, nothing written.
  {
    common::io::source_manager sm;
    pit::driver::compile_options opts;
    opts.input_paths.push_back(src);
    opts.output_path = dir / "stages-sema";
    opts.stop_after = pit::driver::stage::sema;
    CHERRY_CHECK(pit::driver::compile(opts, sm).ok());
    CHERRY_CHECK(!std::filesystem::exists(dir / "stages-sema"));
  }

  // stop_after codegen with ir emit: writes IR, no linking.
  {
    common::io::source_manager sm;
    pit::driver::compile_options opts;
    opts.input_paths.push_back(src);
    opts.output_path = dir / "stages.ll";
    opts.emit = pit::driver::emit_kind::ir;
    opts.stop_after = pit::driver::stage::codegen;
    CHERRY_CHECK(pit::driver::compile(opts, sm).ok());
    CHERRY_CHECK(std::filesystem::exists(dir / "stages.ll"));
  }

  return cherry_test::report("driver-stages");
}

int test_extern_print_stdout() {  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(
      "print_me.pit", "extern fn puts(*u8 s): i32;\n"
                      "fn main(): i32 {\n"
                      "  const i32 code = puts(\"hello pit\");\n"
                      "  return code + 1;\n"
                      "}"));
  opts.output_path = dir / "print_me";
  const auto res = pit::driver::compile(opts, sm);
  CHERRY_CHECK(res.ok());

  std::string captured;
  {
    const std::string cmd =
        "'" + (dir / "print_me").string() + "' 2>&1";
    FILE *pipe = ::popen(cmd.c_str(), "r");
    CHERRY_CHECK(pipe != nullptr);
    if (pipe != nullptr) {
      char buf[256];
      std::size_t n = 0;
      while ((n = std::fread(buf, 1, sizeof(buf), pipe)) > 0)
        captured.append(buf, n);
      const int status = ::pclose(pipe);
      // puts returns non-negative; code+1 must be non-zero exit.
      CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) != 0);
    }
  }
  CHERRY_CHECK(captured.find("hello pit") != std::string::npos);

  return cherry_test::report("driver-print");
}

struct held_source {
  std::string text;
  std::vector<common::lexing::token> tokens;
  pit::parse::parse_result parsed;
};

held_source make_held(std::string text) {
  held_source h;
  h.text = std::move(text);
  common::io::source_info info{std::string_view{}, h.text};
  pit::lex::lexer lx(0, info);
  if (!lx.lex()) {
    h.parsed = std::unexpected(pit::parse::parse_error{"lex failed", 0, 1, 1});
    return h;
  }
  h.tokens = lx.tokens();
  pit::parse::parser parser(
      std::span<const common::lexing::token>(h.tokens.data(), h.tokens.size()),
      h.text);
  h.parsed = parser.parse();
  return h;
}

int test_visibility_const_return() {
  cherry_test::counter c;
  cherry_test::active = &c;

  auto analyze_texts =
      [](std::vector<std::string> texts)
      -> std::expected<void, std::vector<std::string>> {
    std::vector<held_source> held;
    held.reserve(texts.size());
    for (auto &t : texts)
      held.push_back(make_held(std::move(t)));
    std::vector<pit::driver::sema_unit> units;
    units.reserve(held.size());
    for (std::size_t i = 0; i < held.size(); ++i) {
      if (!held[i].parsed.has_value())
        return std::unexpected(std::vector<std::string>{"parse failed"});
      units.push_back(pit::driver::sema_unit{&*held[i].parsed, held[i].tokens,
                                             held[i].text, "unit.pit"});
    }
    return pit::driver::analyze_all(units);
  };

  auto expect_ok = [&](std::vector<std::string> texts, const char *name) {
    auto res = analyze_texts(std::move(texts));
    CHERRY_CHECK_MSG(res.has_value(), name);
    if (!res.has_value()) {
      for (const auto &msg : res.error())
        std::fprintf(stderr, "  %s\n", msg.c_str());
    }
  };
  auto expect_fail = [&](std::vector<std::string> texts,
                         std::string_view needle) {
    auto res = analyze_texts(std::move(texts));
    if (res.has_value()) {
      CHERRY_CHECK_MSG(false, needle);
      return;
    }
    bool found = false;
    for (const auto &msg : res.error()) {
      if (msg.find(needle) != std::string::npos)
        found = true;
    }
    CHERRY_CHECK_MSG(found, needle);
  };

  // --- file visibility across units (helper first, caller second) ---
  const char *kCallHidden = "fn main(): i32 { return hidden(); }\n";
  expect_fail({"private { fn hidden(): i32 { return 7; } }\n", kCallHidden},
              "is private to another file");
  expect_fail({"fn hidden(): i32 { return 7; }\n", kCallHidden},
              "is private to another file");
  expect_ok({"public { fn hidden(): i32 { return 7; } }\n", kCallHidden},
            "public-block fn");
  expect_ok({"public fn hidden(): i32 { return 7; }\n", kCallHidden},
            "lone-public fn");

  expect_fail({"private { struct S { x: i32; } }\n",
               "fn f(S s): i32 { return s.x; }\n"},
              "is private to another file");
  expect_ok({"public { struct S { x: i32; } }\n",
             "fn f(S s): i32 { return s.x; }\n"},
            "public struct");

  expect_fail({"private { const K: i32 = 3; }\n",
               "fn f(): i32 { return K; }\n"},
              "is private to another file");

  // Impl member visibility at external call sites.
  expect_fail({"public { struct S { x: i32; } "
               "impl S { fn secret(self): i32 { return self.x; } } }\n",
               "fn f(S s): i32 { return s.secret(); }\n"},
              "method 'secret' is private");
  expect_ok({"public { struct S { x: i32; } "
             "impl S { public { fn secret(self): i32 { return self.x; } } } }\n",
             "fn f(S s): i32 { return s.secret(); }\n"},
            "public impl method");
  // Same-file private members stay callable.
  expect_ok({"struct S { x: i32; } "
             "impl S { fn secret(self): i32 { return self.x; } }\n"
             "fn f(S s): i32 { return s.secret(); }\n"},
            "same-file private method");
  expect_ok({"private { fn h(): i32 { return 1; } }\n"
             "fn f(): i32 { return h(); }\n"},
            "same-file private fn");

  // --- const locals ---
  expect_fail({"fn f(): i32 { const i32 x = 2; x = 3; return x; }\n"},
              "cannot assign to constant");
  expect_fail({"fn f(): i32 { const i32 x = 2; x += 1; return x; }\n"},
              "cannot assign to constant");
  expect_fail({"fn f(): i32 { const i32 x = 2; *i32 p = &x; return *p; }\n"},
              "cannot take the address of const");
  expect_ok({"fn f(): i32 { let x = 2; x = 3; return x; }\n"}, "let assign");
  expect_ok({"fn f(): i32 { i32 x = 2; x = 3; return x; }\n"}, "var assign");
  expect_ok({"fn f(): i32 { i32 x = 2; *i32 p = &x; return *p; }\n"},
            "address of mutable");

  // Const enforcement reaches through field/index targets: a non-pointer
  // const binding cannot be mutated via a member, and a member's address
  // cannot escape.
  expect_fail({"struct P { x: i32; }\n"
               "fn f(): i32 { const P p = P { x: 1 }; p.x = 41; "
               "return p.x; }\n"},
              "cannot assign to constant 'p'");
  expect_fail({"struct P { x: i32; }\n"
               "fn f(): i32 { const P p = P { x: 1 }; p.x += 1; "
               "return p.x; }\n"},
              "cannot assign to constant 'p'");
  expect_fail({"struct P { x: i32; }\n"
               "fn f(): i32 { const P p = P { x: 1 }; *i32 q = &p.x; "
               "return *q; }\n"},
              "cannot take the address of const 'p'");
  expect_fail({"fn f(): i32 { let a: i32[3]; const i32[3] b = a; "
               "b[0] = 1; return b[0]; }\n"},
              "cannot assign to constant 'b'");
  // A const pointer binding still aliases mutable storage: mutating (and
  // addressing) the pointee stays legal, at sema and build-and-run level.
  expect_ok({"struct P { x: i32; }\n"
             "fn f(): i32 { P real = P { x: 1 }; const P* p = &real; "
             "p.x = 41; *i32 q = &p.x; return *q; }\n"},
            "const pointer pointee mutation");
  expect_ok({"fn f(): i32 { i32 real = 1; const *i32 p = &real; "
             "*p = 41; return *p; }\n"},
            "const pointer deref mutation");
  CHERRY_CHECK(build_run_exit(
      "const_ptr_pointee",
      "struct P { x: i32; }\n"
      "fn main(): i32 {\n"
      "  P real = P { x: 1 };\n"
      "  const P* p = &real;\n"
      "  p.x = 41;\n"
      "  return p.x + 1;\n"
      "}",
      42));

  // --- pointer equality requires matching pointees ---
  expect_fail({"fn f(a: *i32, b: *u8): i32 { if a == b { return 1; } "
               "return 0; }\n"},
              "cannot compare");
  expect_fail({"fn f(a: *i32, b: *u8): i32 { if a != b { return 1; } "
               "return 0; }\n"},
              "cannot compare");
  expect_ok({"fn f(a: *i32, b: *i32): i32 { if a == b { return 1; } "
             "return 0; }\n"},
            "matched pointee equality");
  expect_ok({"fn f<T>(a: T, b: T): bool { return a == b; }\n"},
            "generic placeholder equality");

  // --- missing return ---
  expect_fail({"fn f(): i32 { }\n"}, "missing a return value");
  expect_fail({"fn f(): !i32 { }\n"}, "missing a return value");
  expect_fail({"fn f(): ?i32 { }\n"}, "missing a return value");
  expect_ok({"fn f(): void { }\n"}, "void fallthrough");
  expect_ok({"fn f(): !void { }\n"}, "!void fallthrough");
  expect_ok({"fn f(): i32 { if (true) { return 1; } else { return 2; } }\n"},
            "if/else both return");
  expect_ok({"fn f(): i32 { if (true) { return 1; } return 2; }\n"},
            "if plus trailing return");
  expect_fail({"fn f(): i32 { if (true) { return 1; } }\n"},
              "missing a return value");
  expect_ok({"fn f(): i32 { while (true) { return 5; } }\n"},
            "while(true) returns");
  expect_ok({"fn f(b: bool): i32 { while (true) { if (b) { return 1; } "
             "return 2; } }\n"},
            "while(true) branch returns");
  expect_fail({"fn f(b: bool): i32 { while (b) { return 1; } }\n"},
              "missing a return value");
  expect_ok({"fn f(): i32 { { return 1; } }\n"}, "nested block returns");

  return cherry_test::report("driver-visibility-const-return");
}

int test_import_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  // Two files: helper defines `answer`, main imports it via @import.
  // Uses the module-qualifier fallback (`helper.answer()`). `answer`
  // is lone-`public`: cross-file calls require public visibility.
  const auto helper_path = dir / "imp_helper.pit";
  {
    std::ofstream out(helper_path, std::ios::binary | std::ios::trunc);
    out << "public fn answer(): i32 { return 42; }\n";
  }
  const auto main_path = dir / "imp_main.pit";
  {
    std::ofstream out(main_path, std::ios::binary | std::ios::trunc);
    out << "fn main(): i32 { return helper.answer(); }\n";
  }

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(helper_path);
  opts.input_paths.push_back(main_path);
  opts.output_path = dir / "imp_me";
  CHERRY_CHECK(pit::driver::compile(opts, sm).ok());

  const std::string cmd = "'" + (dir / "imp_me").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);

  return cherry_test::report("driver-import");
}

int test_std_import_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  // Real --std resolution (mirrors examples/hello_std): the program
  // lives outside the stdlib tree, so `core.math` can only be found
  // through opts.std_root. min<i32>(40, 42) must exit 40.
  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.std_root = std::filesystem::path(CHERRY_STDLIB_SRC);
  opts.input_paths.push_back(write_temp(
      "std_main.pit", "@import core.math.{ min };\n"
                      "fn main(): i32 { return min<i32>(40, 42); }\n"));
  opts.output_path = dir / "std_me";
  const auto res = pit::driver::compile(opts, sm);
  CHERRY_CHECK(res.ok());
  if (!res.ok())
    return cherry_test::report("driver-std-import");

  const std::string cmd = "'" + (dir / "std_me").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 40);

  return cherry_test::report("driver-std-import");
}

int test_generic_fn_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(
      "gen_fn.pit", "fn min<T>(a: T, b: T): T {\n"
                    "  if (b < a) { return b; }\n"
                    "  return a;\n"
                    "}\n"
                    "fn main(): i32 {\n"
                    "  return min<i32>(40, 42) + min<i32>(7, 3);\n"
                    "}"));
  opts.output_path = dir / "gen_fn";
  CHERRY_CHECK(pit::driver::compile(opts, sm).ok());

  const std::string cmd = "'" + (dir / "gen_fn").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 43);

  return cherry_test::report("driver-generic-fn");
}

int test_generic_method_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  // Non-generic impl with generic method (the arena.alloc<T> shape).
  opts.input_paths.push_back(write_temp(
      "gen_method.pit", "struct A { n: i32; }\n"
                        "impl A {\n"
                        "  fn get<T>(self: A*, v: T): T { return v; }\n"
                        "}\n"
                        "fn main(): i32 {\n"
                        "  A a = A { n: 0 };\n"
                        "  return a.get<i32>(40) + a.get<i32>(2);\n"
                        "}"));
  opts.output_path = dir / "gen_method";
  CHERRY_CHECK(pit::driver::compile(opts, sm).ok());

  const std::string cmd = "'" + (dir / "gen_method").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);

  return cherry_test::report("driver-generic-method");
}

int test_while_let_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(
      "while_let.pit", "fn pop_next(i: i32*): ?i32 {\n"
                       "  if (*i <= 0) { return none; }\n"
                       "  *i = *i - 1;\n"
                       "  return *i + 1;\n"
                       "}\n"
                       "fn main(): i32 {\n"
                       "  i32 n = 5;\n"
                       "  i32 total = 0;\n"
                       "  while (pop_next(&n)) |v| {\n"
                       "    total = total + v;\n"
                       "  }\n"
                       "  return total;\n"
                       "}"));
  opts.output_path = dir / "while_let";
  CHERRY_CHECK(pit::driver::compile(opts, sm).ok());

  const std::string cmd = "'" + (dir / "while_let").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 15);

  return cherry_test::report("driver-while-let");
}

int test_global_alias_sizeof_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  common::io::source_manager sm;
  pit::driver::compile_options opts;
  opts.emit = pit::driver::emit_kind::exe;
  opts.input_paths.push_back(write_temp(
      "global_me.pit", "const MAX: i32 = 100;\n"
                       "type myint = i32;\n"
                       "static count: i32 = 0;\n"
                       "fn bump(): void { count = count + 1; }\n"
                       "fn main(): i32 {\n"
                       "  bump();\n"
                       "  bump();\n"
                       "  let x: myint = 40;\n"
                       "  let s: usize = @size_of(i32);\n"
                       "  if (s != 4) { return 1; }\n"
                       "  return count + x + MAX - 100;\n"
                       "}"));
  opts.output_path = dir / "global_me";
  CHERRY_CHECK(pit::driver::compile(opts, sm).ok());

  const std::string cmd = "'" + (dir / "global_me").string() + "'";
  const int status = std::system(cmd.c_str());
  CHERRY_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 42);

  return cherry_test::report("driver-global");
}

int test_unsigned_runs() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);

  // Build-and-run oracle: the process exit code is the expected value.
  auto build_run = [&](const char *name, std::string_view text,
                       int expect_exit) {
    common::io::source_manager sm;
    pit::driver::compile_options opts;
    opts.emit = pit::driver::emit_kind::exe;
    opts.input_paths.push_back(write_temp(name, text));
    auto out = dir / name;
    out.replace_extension("");
    opts.output_path = out;
    if (!pit::driver::compile(opts, sm).ok())
      return false;
    const std::string cmd = "'" + out.string() + "'";
    const int status = std::system(cmd.c_str());
    return WIFEXITED(status) && WEXITSTATUS(status) == expect_exit;
  };
  auto build_fail = [&](const char *name, std::string_view text) {
    common::io::source_manager sm;
    pit::driver::compile_options opts;
    opts.emit = pit::driver::emit_kind::exe;
    opts.input_paths.push_back(write_temp(name, text));
    auto out = dir / name;
    out.replace_extension("");
    opts.output_path = out;
    return !pit::driver::compile(opts, sm).ok();
  };

  // u32 above the signed maximum compares greater than a small literal.
  CHERRY_CHECK(build_run(
      "u32_gt.pit",
      "fn main(): i32 {\n"
      "  u32 a = 3000000000;\n"
      "  if a > 5 { return 11; }\n"
      "  return 12;\n"
      "}",
      11));
  // Unsigned division above the signed maximum.
  CHERRY_CHECK(build_run(
      "u32_div.pit",
      "fn main(): i32 {\n"
      "  u32 a = 3000000000;\n"
      "  u32 b = 1000000000;\n"
      "  u32 q = a / b;\n"
      "  if q == 3 { return 11; }\n"
      "  return 12;\n"
      "}",
      11));
  // Unsigned remainder: 3000000001 = 7 * 428571428 + 5.
  CHERRY_CHECK(build_run(
      "u32_rem.pit",
      "fn main(): i32 {\n"
      "  u32 a = 3000000001;\n"
      "  u32 r = a % 7;\n"
      "  if r == 5 { return 11; }\n"
      "  return 12;\n"
      "}",
      11));
  // u64 max literal is accepted and compares above small values.
  CHERRY_CHECK(build_run(
      "u64_max.pit",
      "fn main(): i32 {\n"
      "  u64 m = 18446744073709551615;\n"
      "  if m > 5 { return 11; }\n"
      "  return 12;\n"
      "}",
      11));
  // u64 division of u64 max by 3.
  CHERRY_CHECK(build_run(
      "u64_div.pit",
      "fn main(): i32 {\n"
      "  u64 a = 18446744073709551615;\n"
      "  u64 q = a / 3;\n"
      "  if q == 6148914691236517205 { return 11; }\n"
      "  return 12;\n"
      "}",
      11));
  // u64 -> f64 conversion is unsigned (UIToFP), not signed-wrapped.
  CHERRY_CHECK(build_run(
      "u64_f64.pit",
      "fn main(): i32 {\n"
      "  u64 big = 18446744073709551615;\n"
      "  f64 d = big as f64;\n"
      "  if d > 1.0e19 { return 11; }\n"
      "  return 12;\n"
      "}",
      11));
  // f64 -> u32 conversion is unsigned (FPToUI) above the signed maximum.
  CHERRY_CHECK(build_run(
      "f64_u32.pit",
      "fn main(): i32 {\n"
      "  f64 d = 3000000000.0;\n"
      "  u32 u = d as u32;\n"
      "  if u == 3000000000 as u32 { return 11; }\n"
      "  return 12;\n"
      "}",
      11));
  // u8 accepts 200 (above its signed interpretation).
  CHERRY_CHECK(build_run(
      "u8_200.pit",
      "fn main(): i32 {\n"
      "  u8 x = 200;\n"
      "  return x as i32;\n"
      "}",
      200));
  // i64 minimum literal parses and compares signed.
  CHERRY_CHECK(build_run(
      "i64_min.pit",
      "fn main(): i32 {\n"
      "  i64 lo = -9223372036854775808;\n"
      "  if lo < -1 { return 11; }\n"
      "  return 12;\n"
      "}",
      11));

  // Method-call result widening is unsigned (zext, not sext): a u32
  // method result above the signed maximum widened to u64 must compare
  // equal to its zero-extended value, not to 2^64-1.
  CHERRY_CHECK(build_run(
      "u32_method_widen.pit",
      "struct C { n: u32; }\n"
      "impl C { fn get(self): u32 { return self.n; } }\n"
      "fn main(): i32 {\n"
      "  C c = C { n: 4294967295 };\n"
      "  u64 x = c.get();\n"
      "  if x == 4294967295 { return 42; }\n"
      "  return 1;\n"
      "}",
      42));
  // A u64 method result compares unsigned directly.
  CHERRY_CHECK(build_run(
      "u64_method_gt.pit",
      "struct C { n: u64; }\n"
      "impl C { fn get(self): u64 { return self.n; } }\n"
      "fn main(): i32 {\n"
      "  C c = C { n: 18446744073709551615 };\n"
      "  if c.get() > 5 { return 11; }\n"
      "  return 12;\n"
      "}",
      11));
  // Static-call result widening is unsigned.
  CHERRY_CHECK(build_run(
      "u32_static_widen.pit",
      "struct C { n: u32; }\n"
      "impl C { fn maxu(): u32 { return 4294967295; } }\n"
      "fn main(): i32 {\n"
      "  u64 x = C.maxu();\n"
      "  if x == 4294967295 { return 42; }\n"
      "  return 1;\n"
      "}",
      42));
  // ?? payload from a method call widens unsigned.
  CHERRY_CHECK(build_run(
      "u32_method_coalesce.pit",
      "struct C { n: u32; }\n"
      "impl C { fn get(self): ?u32 { return self.n; } }\n"
      "fn main(): i32 {\n"
      "  C c = C { n: 4294967295 };\n"
      "  u64 x = c.get() ?? 0;\n"
      "  if x == 4294967295 { return 42; }\n"
      "  return 1;\n"
      "}",
      42));

  // Out-of-range literals are still clean compile errors.
  CHERRY_CHECK(build_fail(
      "oor_i32.pit",
      "fn main(): i32 {\n"
      "  i32 x = 3000000000;\n"
      "  return x;\n"
      "}"));
  CHERRY_CHECK(build_fail(
      "oor_u8.pit",
      "fn main(): i32 {\n"
      "  u8 x = 300;\n"
      "  return x as i32;\n"
      "}"));

  return cherry_test::report("driver-unsigned");
}

int test_call_arg_conversions() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Plain calls convert arguments like method calls do (cast_value):
  // int -> float.
  CHERRY_CHECK(build_run_exit(
      "call_int_float",
      "fn take_f(x: f64): i32 { if x > 1.5 { return 11; } return 12; }\n"
      "fn main(): i32 { return take_f(2); }",
      11));
  // f32 -> f64 widening.
  CHERRY_CHECK(build_run_exit(
      "call_f32_f64",
      "fn tf(x: f64): i32 { if x > 2.5 { return 11; } return 12; }\n"
      "fn main(): i32 { f32 f = 3.0; return tf(f); }",
      11));
  // Plain value -> optional parameter wraps as `some`.
  CHERRY_CHECK(build_run_exit(
      "call_plain_opt",
      "fn takes_opt(x: ?i32): i32 { if x |v| { return v; } return 3; }\n"
      "fn main(): i32 { return takes_opt(41); }",
      41));
  // Plain value -> error-union parameter wraps as success.
  CHERRY_CHECK(build_run_exit(
      "call_plain_errunion",
      "fn with_err(x: !i32): i32 { return 41; }\n"
      "fn main(): i32 { return with_err(42); }",
      41));

  return cherry_test::report("driver-call-conv");
}

int test_binop_promotion() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // i16 + i32 promotes to i32 instead of truncating the RHS to i16:
  // 30000 + 10000 = 40000 (would wrap to -25536 in i16).
  CHERRY_CHECK(build_run_exit(
      "binop_widest",
      "fn main(): i32 {\n"
      "  i16 s = 30000;\n"
      "  i32 t = 10000;\n"
      "  i32 r = s + t;\n"
      "  if r == 40000 { return 11; }\n"
      "  return 12;\n"
      "}",
      11));
  // f32 op f32 stays f32 (sema infers f32; assignable to f32 local).
  CHERRY_CHECK(build_run_exit(
      "binop_f32",
      "fn main(): i32 {\n"
      "  f32 a = 1.5;\n"
      "  f32 b = 2.25;\n"
      "  f32 c = a + b;\n"
      "  if c > 3.7 { return 11; }\n"
      "  return 12;\n"
      "}",
      11));
  // f32 op f64 promotes to f64.
  CHERRY_CHECK(build_run_exit(
      "binop_f32_f64",
      "fn main(): i32 {\n"
      "  f32 a = 1.5;\n"
      "  f64 b = 2.25;\n"
      "  f64 c = a + b;\n"
      "  if c > 3.7 { return 11; }\n"
      "  return 12;\n"
      "}",
      11));

  return cherry_test::report("driver-binop-promo");
}

int test_float_suffix() {
  cherry_test::counter c;
  cherry_test::active = &c;

  CHERRY_CHECK(build_run_exit(
      "float_suffix_f",
      "fn main(): i32 {\n"
      "  f32 x = 1.5f;\n"
      "  if x > 1.0 { return 11; }\n"
      "  return 12;\n"
      "}",
      11));
  CHERRY_CHECK(build_run_exit(
      "float_suffix_F",
      "fn main(): i32 {\n"
      "  f64 x = 2.5F;\n"
      "  if x > 2.0 { return 11; }\n"
      "  return 12;\n"
      "}",
      11));

  return cherry_test::report("driver-float-suffix");
}

int test_bare_block() {
  cherry_test::counter c;
  cherry_test::active = &c;

  CHERRY_CHECK(build_run_exit(
      "bare_block",
      "fn main(): i32 {\n"
      "  i32 r = 0;\n"
      "  {\n"
      "    i32 inner = 41;\n"
      "    r = inner;\n"
      "  }\n"
      "  return r + 1;\n"
      "}",
      42));

  return cherry_test::report("driver-bare-block");
}

int test_try_error_value() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // `try error.boom` used as a value: the error path returns from f;
  // code after the try in f must not corrupt the IR.
  CHERRY_CHECK(build_run_output(
      "try_error_value",
      "error { boom, }\n"
      "extern fn putchar(i32 c): i32;\n"
      "fn f(): !i32 {\n"
      "  errdefer putchar(69);\n"
      "  i32 v = try error.boom;\n"
      "  return v + 1;\n"
      "}\n"
      "fn main(): i32 {\n"
      "  !i32 r = f();\n"
      "  return 11;\n"
      "}",
      "E", 11));

  return cherry_test::report("driver-try-error-value");
}

int test_global_validation() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // u8 global accepts 200 and reads it back.
  CHERRY_CHECK(build_run_exit(
      "global_u8_200",
      "static b: u8 = 200;\nfn main(): i32 { return b as i32; }", 200));
  // Signed global rejects a literal above its range (clean failure).
  CHERRY_CHECK(build_fails(
      "global_i32_oor",
      "static x: i32 = 3000000000;\nfn main(): i32 { return x; }"));
  // Unsigned const accepts a value above the signed maximum...
  CHERRY_CHECK(build_run_exit(
      "const_u32_big",
      "const BIG: u32 = 3000000000;\n"
      "fn main(): i32 { if BIG > 5 { return 11; } return 12; }",
      11));
  // ...but a u8 const rejects 300.
  CHERRY_CHECK(build_fails(
      "const_u8_oor",
      "const B: u8 = 300;\nfn main(): i32 { return B as i32; }"));

  return cherry_test::report("driver-global-valid");
}

int test_slice_layout() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Valid slice layout still lowers string literals.
  CHERRY_CHECK(build_run_exit(
      "slice_ok",
      "struct slice<T> { data: *T; len: usize; }\n"
      "fn main(): i32 { slice<u8> s = \"hello\"; return s.len as i32; }",
      5));
  // Invalid layouts are clean compile failures (never aborts).
  CHERRY_CHECK(build_fails(
      "slice_bad1",
      "struct slice<T> { data: *T; }\n"
      "fn main(): i32 { slice<u8> s = \"hi\"; return 11; }"));
  CHERRY_CHECK(build_fails(
      "slice_bad2",
      "struct slice<T> { data: *T; len: f64; }\n"
      "fn main(): i32 { slice<u8> s = \"hi\"; return 11; }"));

  return cherry_test::report("driver-slice-valid");
}

int test_inferred_pointee() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Untyped `let p = malloc(4)`: pointee (u8) recorded at declaration,
  // so rvalue-style arithmetic derefs work.
  CHERRY_CHECK(build_run_exit(
      "inferred_malloc",
      "extern fn malloc(usize n): u8*;\n"
      "fn main(): i32 {\n"
      "  let p = malloc(4);\n"
      "  *(p + 0) = 65;\n"
      "  return *(p + 0) as i32;\n"
      "}",
      65));
  // Deref of a call result (rvalue pointer).
  CHERRY_CHECK(build_run_exit(
      "rvalue_deref",
      "extern fn malloc(usize n): u8*;\n"
      "fn getp(b: u8*): u8* { return b; }\n"
      "fn main(): i32 {\n"
      "  let p = malloc(4);\n"
      "  *(p + 0) = 66;\n"
      "  return *getp(p) as i32;\n"
      "}",
      66));
  // Pointer-field chain through an inferred pointer: q.next.v.
  CHERRY_CHECK(build_run_exit(
      "ptr_field_chain",
      "struct Node { next: Node*; v: i32; }\n"
      "fn main(): i32 {\n"
      "  Node a = Node { next: 0 as Node*, v: 41 };\n"
      "  Node b = Node { next: &a, v: 1 };\n"
      "  let q = &b;\n"
      "  return q.next.v + 1;\n"
      "}",
      42));

  return cherry_test::report("driver-inferred-pointee");
}

int test_assignment_sequencing() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Compound assignment evaluates the lvalue address exactly once.
  // Pinned sequencing: RHS value first ('R'), then the address ('I').
  CHERRY_CHECK(build_run_output(
      "compound_once",
      "extern fn putchar(i32 c): i32;\n"
      "extern fn malloc(usize n): u8*;\n"
      "fn idx(): i32 { putchar(73); return 0; }\n"
      "fn rhs(): i32 { putchar(82); return 5; }\n"
      "fn main(): i32 {\n"
      "  let p: *u8 = malloc(16);\n"
      "  *(p + idx()) += rhs();\n"
      "  return *(p + 0) as i32;\n"
      "}",
      "RI", 5));
  // Plain assignment to a deref evaluates the value first ('V'),
  // then the address ('I').
  CHERRY_CHECK(build_run_output(
      "plain_value_first",
      "extern fn putchar(i32 c): i32;\n"
      "extern fn malloc(usize n): u8*;\n"
      "fn idxp(): i32 { putchar(73); return 0; }\n"
      "fn valp(): i32 { putchar(86); return 65; }\n"
      "fn main(): i32 {\n"
      "  let p: *u8 = malloc(16);\n"
      "  *(p + idxp()) = valp() as u8;\n"
      "  return *(p + 0) as i32;\n"
      "}",
      "VI", 65));

  return cherry_test::report("driver-assign-seq");
}

int test_main_validation() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Executables require `fn main(): i32`.
  CHERRY_CHECK(build_fails("main_void_exe",
                           "fn main(): void { return; }"));
  CHERRY_CHECK(build_fails("main_i64_exe",
                           "fn main(): i64 { return 0; }"));
  CHERRY_CHECK(build_fails("main_missing_exe", "fn f(): i32 { return 0; }"));
  // Object emit is exempt: a void main still produces an object.
  {
    const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
    std::filesystem::create_directories(dir);
    common::io::source_manager sm;
    pit::driver::compile_options opts;
    opts.emit = pit::driver::emit_kind::obj;
    opts.input_paths.push_back(write_temp(
        "main_void_obj.pit", "fn main(): void { return; }"));
    opts.output_path = dir / "main_void_obj.o";
    CHERRY_CHECK(pit::driver::compile(opts, sm).ok());
    CHERRY_CHECK(std::filesystem::exists(dir / "main_void_obj.o"));
  }

  return cherry_test::report("driver-main-valid");
}

int test_block_scoped_defer() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Loop-body defer fires once per iteration (DDD, not D).
  CHERRY_CHECK(build_run_output(
      "defer_loop",
      "extern fn putchar(i32 c): i32;\n"
      "fn main(): i32 {\n"
      "  i32 i = 0;\n"
      "  while i < 3 {\n"
      "    defer putchar(68);\n"
      "    i = i + 1;\n"
      "  }\n"
      "  return 0;\n"
      "}",
      "DDD", 0));
  // Break drains the loop body's defers before jumping out.
  CHERRY_CHECK(build_run_output(
      "defer_break",
      "extern fn putchar(i32 c): i32;\n"
      "fn main(): i32 {\n"
      "  i32 i = 0;\n"
      "  while i < 10 {\n"
      "    defer putchar(66);\n"
      "    i = i + 1;\n"
      "    break;\n"
      "  }\n"
      "  putchar(69);\n"
      "  return 0;\n"
      "}",
      "BE", 0));
  // Continue drains per iteration.
  CHERRY_CHECK(build_run_output(
      "defer_continue",
      "extern fn putchar(i32 c): i32;\n"
      "fn main(): i32 {\n"
      "  i32 i = 0;\n"
      "  while i < 3 {\n"
      "    defer putchar(67);\n"
      "    i = i + 1;\n"
      "    continue;\n"
      "  }\n"
      "  return 0;\n"
      "}",
      "CCC", 0));
  // Nested block: inner defer fires at inner block exit, outer at
  // function return. Order: M (inner stmt), I (inner exit), N, O.
  CHERRY_CHECK(build_run_output(
      "defer_nested",
      "extern fn putchar(i32 c): i32;\n"
      "fn main(): i32 {\n"
      "  defer putchar(79);\n"
      "  {\n"
      "    defer putchar(73);\n"
      "    putchar(77);\n"
      "  }\n"
      "  putchar(78);\n"
      "  return 0;\n"
      "}",
      "MINO", 0));
  // Deferred expressions read locals at drain time, not registration.
  CHERRY_CHECK(build_run_output(
      "defer_drain_time",
      "extern fn putchar(i32 c): i32;\n"
      "fn main(): i32 {\n"
      "  i32 x = 65;\n"
      "  {\n"
      "    defer putchar(x);\n"
      "    x = 66;\n"
      "  }\n"
      "  return 0;\n"
      "}",
      "B", 0));
  // errdefer fires only on the error path: normal block exit runs
  // the plain defer but not the errdefer; try-error runs errdefer.
  CHERRY_CHECK(build_run_output(
      "defer_errdefer_block",
      "error { boom, }\n"
      "extern fn putchar(i32 c): i32;\n"
      "fn ok(): !i32 {\n"
      "  { errdefer putchar(69); defer putchar(83); }\n"
      "  return 41;\n"
      "}\n"
      "fn bad(): !i32 {\n"
      "  errdefer putchar(69);\n"
      "  i32 v = try error.boom;\n"
      "  return v;\n"
      "}\n"
      "fn main(): i32 {\n"
      "  !i32 a = ok();\n"
      "  !i32 b = bad();\n"
      "  return 42;\n"
      "}",
      "SE", 42));

  return cherry_test::report("driver-defer-scope");
}

bool has_filename(const std::vector<std::filesystem::path> &paths,
                  const char *name) {
  for (const auto &p : paths) {
    if (p.filename() == name)
      return true;
  }
  return false;
}

std::string read_prefix(const std::filesystem::path &path, std::size_t n) {
  std::ifstream in(path, std::ios::binary);
  std::string data(n, '\0');
  in.read(data.data(), static_cast<std::streamsize>(n));
  data.resize(static_cast<std::size_t>(in.gcount()));
  return data;
}

int test_compiled_inputs_and_naming() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = std::filesystem::temp_directory_path() / "cherry-driver";
  std::filesystem::create_directories(dir);
  std::error_code ec;

  // Driver surfaces every compiled input, including @import-expanded
  // files that were not in compile_options::input_paths.
  const auto helper = write_temp("expmod.pit",
                                 "public fn answer(): i32 { return 42; }\n");
  const auto main_src = write_temp(
      "exp_main.pit",
      "@import expmod;\nfn main(): i32 { return expmod.answer(); }\n");
  {
    common::io::source_manager sm;
    pit::driver::compile_options opts;
    opts.emit = pit::driver::emit_kind::exe;
    opts.input_paths.push_back(main_src);
    opts.output_path = dir / "exp_main";
    const auto res = pit::driver::compile(opts, sm);
    CHERRY_CHECK(res.ok());
    CHERRY_CHECK(has_filename(res.compiled_inputs, "exp_main.pit"));
    CHERRY_CHECK(has_filename(res.compiled_inputs, "expmod.pit"));
    (void)helper;
  }

  // Default output naming: wasm obj gets the -wasm infix, native obj
  // does not; the two artifacts are distinct files with distinct magic.
  const auto obj_src =
      write_temp("objname.pit", "fn f(): i32 { return 0; }\n");
  {
    common::io::source_manager sm;
    pit::driver::compile_options opts;
    opts.emit = pit::driver::emit_kind::obj;
    opts.target = pit::driver::build_target::wasm32;
    opts.input_paths.push_back(obj_src);
    CHERRY_CHECK(pit::driver::compile(opts, sm).ok());
    const auto wasm_obj = dir / "objname-wasm.o";
    CHERRY_CHECK(std::filesystem::exists(wasm_obj));
    if (std::filesystem::exists(wasm_obj)) {
      const std::string magic = read_prefix(wasm_obj, 4);
      CHERRY_CHECK(magic.size() == 4 && magic[0] == '\0' && magic[1] == 'a' &&
                   magic[2] == 's' && magic[3] == 'm');
    }
  }
  {
    common::io::source_manager sm;
    pit::driver::compile_options opts;
    opts.emit = pit::driver::emit_kind::obj;
    opts.input_paths.push_back(obj_src);
    CHERRY_CHECK(pit::driver::compile(opts, sm).ok());
    const auto native_obj = dir / "objname.o";
    CHERRY_CHECK(std::filesystem::exists(native_obj));
    if (std::filesystem::exists(native_obj)) {
      const std::string magic = read_prefix(native_obj, 4);
      CHERRY_CHECK(magic.size() == 4 &&
                   static_cast<unsigned char>(magic[0]) == 0x7f &&
                   magic[1] == 'E');
    }
  }

  // Explicit wasm obj path gets the -wasm infix inserted before .o.
  {
    std::filesystem::remove(dir / "explicit.o", ec);
    std::filesystem::remove(dir / "explicit-wasm.o", ec);
    common::io::source_manager sm;
    pit::driver::compile_options opts;
    opts.emit = pit::driver::emit_kind::obj;
    opts.target = pit::driver::build_target::wasm32;
    opts.input_paths.push_back(obj_src);
    opts.output_path = dir / "explicit.o";
    CHERRY_CHECK(pit::driver::compile(opts, sm).ok());
    CHERRY_CHECK(std::filesystem::exists(dir / "explicit-wasm.o"));
  }

  // --dump-ir sidecar appends .ll to the full output name.
  {
    std::filesystem::remove(dir / "side.ll", ec);
    std::filesystem::remove(dir / "side.b.ll", ec);
    common::io::source_manager sm;
    pit::driver::compile_options opts;
    opts.emit = pit::driver::emit_kind::exe;
    opts.dump_ir = true;
    opts.input_paths.push_back(write_temp(
        "side_main.pit", "fn main(): i32 { return 0; }\n"));
    opts.output_path = dir / "side.b";
    CHERRY_CHECK(pit::driver::compile(opts, sm).ok());
    CHERRY_CHECK(std::filesystem::exists(dir / "side.b"));
    CHERRY_CHECK(std::filesystem::exists(dir / "side.b.ll"));
    CHERRY_CHECK(!std::filesystem::exists(dir / "side.ll"));
  }

  return cherry_test::report("driver-inputs-naming");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_lex_parse_ok();
  failures += test_lex_parse_fail();
  failures += test_compile_stop_after_lex();
  failures += test_build_and_run_exe();
  failures += test_wasm_magic_bytes();
  failures += test_control_flow_runs();
  failures += test_for_float_char_runs();
  failures += test_sema_failures();
  failures += test_struct_sema();
  failures += test_resolved_use_def_identity();
  failures += test_method_sema();
  failures += test_struct_runs();
  failures += test_struct_generic_runs();
  failures += test_cast_sema();
  failures += test_optional_sema();
  failures += test_error_sema();
  failures += test_error_runs();
  failures += test_error_propagates();
  failures += test_method_runs();
  failures += test_method_generic_runs();
  failures += test_optional_runs();
  failures += test_ptr_runs();
  failures += test_coalesce_control_runs();
  failures += test_static_call_runs();
  failures += test_stop_after_stages();
  failures += test_extern_print_stdout();
  failures += test_import_runs();
  failures += test_std_import_runs();
  failures += test_visibility_const_return();
  failures += test_generic_fn_runs();
  failures += test_generic_method_runs();
  failures += test_while_let_runs();
  failures += test_global_alias_sizeof_runs();
  failures += test_unsigned_runs();
  failures += test_call_arg_conversions();
  failures += test_binop_promotion();
  failures += test_float_suffix();
  failures += test_bare_block();
  failures += test_try_error_value();
  failures += test_global_validation();
  failures += test_slice_layout();
  failures += test_inferred_pointee();
  failures += test_assignment_sequencing();
  failures += test_main_validation();
  failures += test_block_scoped_defer();
  failures += test_compiled_inputs_and_naming();
  return failures == 0 ? 0 : 1;
}
