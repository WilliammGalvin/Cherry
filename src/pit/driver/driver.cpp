#include <common/io/source_manager.hpp>
#include <pit/ast/extra.hpp>
#include <pit/codegen/codegen.hpp>
#include <pit/driver/driver.hpp>
#include <pit/lex/lexer.hpp>
#include <pit/parse/parser.hpp>

#include <cstdio>
#include <cerrno>
#include <set>
#include <atomic>

#include <fcntl.h>
#include <unistd.h>

#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/Passes/PassBuilder.h>

namespace pit::driver {

namespace {

compile_result io_failure() {
  return compile_result{compile_status::io_failure, 1, {}};
}

compile_result user_errors(std::uint32_t n) {
  return compile_result{compile_status::user_errors, n, {}};
}

std::string artifact_suffix(build_target target, emit_kind emit) {
  const bool wasm = target == build_target::wasm32;
  switch (emit) {
  case emit_kind::exe:
    return wasm ? ".wasm" : "";
  case emit_kind::obj:
    return wasm ? "-wasm.o" : ".o";
  case emit_kind::ir:
    return wasm ? "-wasm.ll" : ".ll";
  }
  return "";
}

// Apply the artifact suffix to an explicitly given output path,
// idempotently: wasm exe appends `.wasm`, wasm obj/ir insert `-wasm`
// before an existing `.o`/`.ll` (or append the full suffix).
std::filesystem::path adjust_explicit_output(const std::filesystem::path &path,
                                             build_target target,
                                             emit_kind emit) {
  const std::string suffix = artifact_suffix(target, emit);
  std::string name = path.string();
  if (suffix.empty() || name.ends_with(suffix))
    return path;
  if (target == build_target::wasm32 && emit == emit_kind::obj &&
      name.ends_with(".o"))
    return name.substr(0, name.size() - 2) + "-wasm.o";
  if (target == build_target::wasm32 && emit == emit_kind::ir &&
      name.ends_with(".ll"))
    return name.substr(0, name.size() - 3) + "-wasm.ll";
  return name + suffix;
}

std::filesystem::path default_output(const compile_options &options,
                                     emit_kind emit) {
  if (options.output_path.has_value())
    return adjust_explicit_output(*options.output_path, options.target, emit);
  if (!options.input_paths.empty()) {
    auto base = options.input_paths.front();
    base.replace_extension("");
    return base.string() + artifact_suffix(options.target, emit);
  }
  if (emit == emit_kind::exe && options.target == build_target::native)
    return "a.out";
  return std::string("a") + artifact_suffix(options.target, emit);
}

std::filesystem::path unique_temp_ir(const std::string &module_name) {
  static std::atomic<unsigned long> counter{0};
  const auto dir = std::filesystem::temp_directory_path();
  for (int attempt = 0; attempt < 1000; ++attempt) {
    const auto n = counter.fetch_add(1);
    auto candidate =
        dir / (module_name + "-cherry-" +
               std::to_string(static_cast<long long>(::getpid())) + "-" +
               std::to_string(n) + ".ll");
    const int fd =
        ::open(candidate.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd >= 0) {
      ::close(fd);
      return candidate;
    }
    if (errno != EEXIST)
      break;
  }
  return dir / (module_name + "-cherry-" +
                std::to_string(static_cast<long long>(::getpid())) + ".ll");
}

} // namespace

std::filesystem::path artifact_path_for(const std::filesystem::path &base,
                                        build_target target, emit_kind emit) {
  return base.string() + artifact_suffix(target, emit);
}

std::expected<lex_output, compile_result>
run_lexer(common::io::source_manager &sm, common::io::source_id source) {
  const common::io::source_info info = sm.get_source(source);
  if (info.text.empty() && info.path.empty())
    return std::unexpected(io_failure());

  lex::lexer lx(source, info);
  if (const auto res = lx.lex(); !res) {
    const auto &err = res.error();
    std::fprintf(stderr, "%.*s:%u:%u: error: %.*s\n",
                 static_cast<int>(info.path.size()), info.path.data(),
                 err.line, err.column,
                 static_cast<int>(common::lexing::to_str(err.kind).size()),
                 common::lexing::to_str(err.kind).data());
    return std::unexpected(user_errors(1));
  }

  lex_output out;
  out.source = source;
  out.tokens = lx.tokens();
  out.docs = std::vector<lex::doc_comment>(lx.doc_comments().begin(),
                                           lx.doc_comments().end());
  return out;
}

std::expected<parse_output, compile_result>
run_parser(common::io::source_manager &sm, common::io::source_id source) {
  const auto info = sm.get_source(source);
  auto lexed = run_lexer(sm, source);
  if (!lexed)
    return std::unexpected(lexed.error());

  parse::parser parser(std::span<const common::lexing::token>(lexed->tokens),
                       info.text, std::span<const lex::doc_comment>(lexed->docs));
  auto parsed = parser.parse();
  if (!parsed) {
    const auto &err = parsed.error();
    std::fprintf(stderr, "%.*s:%u:%u: error: %s\n",
                 static_cast<int>(info.path.size()), info.path.data(),
                 err.line, err.column, err.message.c_str());
    return std::unexpected(user_errors(1));
  }

  return parse_output{source, std::move(lexed->tokens), std::move(*parsed)};
}

// Dotted module paths from `@import` directives in a parsed tree.
std::vector<std::vector<std::string>>
collect_imports(const ast::tree &tree,
                std::span<const common::lexing::token> tokens,
                std::string_view text) {
  std::vector<std::vector<std::string>> out;
  for (ast::node_id n : tree.items()) {
    if (tree.tag(n) != ast::node_tag::import)
      continue;
    const auto extra =
        tree.extra<ast::import_extra>(tree.lhs_extra(n));
    std::vector<std::string> parts;
    for (ast::node_id seg : tree.range<ast::node_id>(extra.path)) {
      const auto tok = tree.main_token(seg);
      const auto i = static_cast<std::uint32_t>(tok);
      if (i < tokens.size()) {
        const auto &t = tokens[i];
        if (t.offset <= text.size() && t.length <= text.size() - t.offset)
          parts.emplace_back(text.substr(t.offset, t.length));
      }
    }
    if (!parts.empty())
      out.push_back(std::move(parts));
  }
  return out;
}

// Resolve `a.b.c` to a file: `<dir>/a/b/c.pit`, else `<dir>/a/b/c/last.pit`.
// Searches the importing file's directory, then each ancestor (so
// `src/alloc/alloc.pit` finds `src/alloc/heap.pit` via `src/`), then the
// explicit std root.
std::optional<std::filesystem::path>
resolve_import(const std::filesystem::path &from_file,
               const std::vector<std::string> &parts,
               const std::optional<std::filesystem::path> &std_root) {
  std::vector<std::filesystem::path> bases;
  auto dir = from_file.parent_path();
  for (int i = 0; i < 8 && !dir.empty(); ++i) {
    bases.push_back(dir);
    if (dir == dir.parent_path())
      break;
    dir = dir.parent_path();
  }
  if (std_root.has_value())
    bases.push_back(*std_root);
  for (const auto &base : bases) {
    if (base.empty())
      continue;
    auto direct = base;
    for (const auto &part : parts)
      direct /= part;
    direct.replace_extension(".pit");
    std::error_code ec;
    if (std::filesystem::is_regular_file(direct, ec))
      return direct;
    auto nested = direct;
    nested.replace_extension("");
    nested /= parts.back();
    nested.replace_extension(".pit");
    if (std::filesystem::is_regular_file(nested, ec))
      return nested;
  }
  return std::nullopt;
}

compile_result compile(const compile_options &options,
                       common::io::source_manager &sm) {
  if (options.input_paths.empty())
    return io_failure();

  struct unit {
    common::io::source_id id;
    std::vector<common::lexing::token> tokens;
    ast::tree tree;
    std::string_view text;
  };
  std::vector<unit> units;

  // Worklist so `@import` can pull in more files. Paths are absolutized
  // once so relative imports resolve stably; canonical paths dedupe.
  std::vector<std::filesystem::path> pending;
  pending.reserve(options.input_paths.size());
  for (const auto &input : options.input_paths)
    pending.push_back(std::filesystem::absolute(input));
  std::set<std::filesystem::path> seen;
  std::vector<std::filesystem::path> expanded;
  const auto ok_result = [&]() {
    compile_result result{};
    result.compiled_inputs = expanded;
    return result;
  };
  const bool expand_imports =
      !options.stop_after.has_value() || *options.stop_after != stage::lex;

  for (std::size_t ui = 0; ui < pending.size(); ++ui) {
    // Copy: resolving imports appends to `pending`, which can reallocate
    // and would dangle a reference.
    const auto input = pending[ui];
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical(input, ec);
    if (ec)
      return io_failure();
    if (!seen.insert(canon).second)
      continue;
    expanded.push_back(canon);

    const auto id = sm.add_source(input);
    if (!id)
      return io_failure();

    if (options.stop_after.has_value() && *options.stop_after == stage::lex) {
      auto lexed = run_lexer(sm, *id);
      if (!lexed)
        return user_errors(1);
      if (options.dump_tokens) {
        const auto dump_info = sm.get_source(*id);
        dump_tokens(lexed->tokens, dump_info.text);
      }
      continue;
    }

    auto parsed = run_parser(sm, *id);
    if (!parsed)
      return user_errors(1);

    if (expand_imports) {
      const auto info = sm.get_source(*id);
      for (const auto &parts : collect_imports(parsed->tree, parsed->tokens,
                                               info.text)) {
        auto found = resolve_import(input, parts, options.std_root);
        if (!found) {
          std::string dotted;
          for (std::size_t k = 0; k < parts.size(); ++k) {
            if (k != 0)
              dotted += ".";
            dotted += parts[k];
          }
          std::fprintf(stderr, "%.*s:1:1: error: cannot find module '%s'\n",
                       static_cast<int>(info.path.size()), info.path.data(),
                       dotted.c_str());
          return user_errors(1);
        }
        pending.push_back(std::move(*found));
      }
    }

    if (options.stop_after.has_value() &&
        *options.stop_after == stage::parse)
      continue;

    const auto info = sm.get_source(*id);
    if (options.dump_tokens)
      dump_tokens(parsed->tokens, info.text);
    if (options.dump_ast)
      dump_ast(parsed->tree, parsed->tokens, info.text);
    units.push_back(
        unit{*id, std::move(parsed->tokens), std::move(parsed->tree),
             info.text});
  }

  if (options.stop_after.has_value() &&
      (*options.stop_after == stage::lex ||
       *options.stop_after == stage::parse))
    return ok_result();

  // Sema: one shared scope for the whole program so cross-file
  // calls resolve, then codegen.
  {
    std::vector<sema_unit> sema_units;
    sema_units.reserve(units.size());
    for (auto &u : units) {
      const auto sema_info = sm.get_source(u.id);
      sema_units.push_back(
          sema_unit{&u.tree, std::span<const common::lexing::token>(u.tokens),
                    sema_info.text, sema_info.path});
    }
    auto sema_res = analyze_all(sema_units);
    if (!sema_res) {
      std::uint32_t errors = 0;
      for (const auto &msg : sema_res.error()) {
        std::fprintf(stderr, "%s\n", msg.c_str());
        if (msg.find(": error: ") != std::string::npos)
          ++errors;
      }
      return user_errors(errors == 0 ? 1 : errors);
    }
  }

  if (options.stop_after.has_value() &&
      *options.stop_after == stage::sema)
    return ok_result();

  // Codegen: emit every translation unit into one LLVM module so a
  // multi-file project links a single executable.
  llvm::LLVMContext ctx;
  const auto out_path = default_output(options, options.emit);
  const std::string module_name =
      out_path.filename().string().empty() ? "cherry"
                                            : out_path.filename().string();

  std::vector<codegen::unit_input> cg_units;
  cg_units.reserve(units.size());
  for (auto &u : units) {
    cg_units.push_back(codegen::unit_input{
        &u.tree, std::span<const common::lexing::token>(u.tokens), u.text});
  }
  const auto cg_target = options.target == build_target::wasm32
                             ? codegen::codegen_target::wasm32
                             : codegen::codegen_target::native;
  codegen::codegen_input in{cg_units, module_name, cg_target};
  auto combined = codegen::generate(ctx, in);
  if (!combined) {
    const auto &err = combined.error();
    std::string where = out_path.string() + ":1:1";
    if (err.unit < units.size()) {
      const auto &eu = units[err.unit];
      const auto eu_info = sm.get_source(eu.id);
      where = format_location(
          std::span<const common::lexing::token>(eu.tokens), eu_info.text,
          eu.tree.main_token(err.node), eu_info.path);
    }
    std::fprintf(stderr, "%s: error: %s\n", where.c_str(),
                 err.message.c_str());
    return user_errors(1);
  }

  // Executables require `fn main(): i32` (obj/ir emits are exempt: a
  // library-shaped module may have any main or none at all).
  if (options.emit == emit_kind::exe) {
    llvm::Function *main_fn = (*combined)->getFunction("main");
    const bool bad_main =
        main_fn == nullptr || !main_fn->getReturnType()->isIntegerTy(32);
    if (bad_main) {
      std::string where = out_path.string() + ":1:1";
      for (const auto &u : units) {
        bool located = false;
        for (ast::node_id root : u.tree.items()) {
          if (u.tree.tag(root) != ast::node_tag::fn_decl)
            continue;
          const auto tok = u.tree.main_token(root);
          const auto i = static_cast<std::uint32_t>(tok);
          if (i < u.tokens.size()) {
            const auto &t = u.tokens[i];
            if (t.offset <= u.text.size() &&
                t.length <= u.text.size() - t.offset &&
                u.text.substr(t.offset, t.length) == "main") {
              const auto ui = sm.get_source(u.id);
              where = format_location(
                  std::span<const common::lexing::token>(u.tokens),
                  ui.text, tok, ui.path);
              located = true;
            }
          }
          if (located)
            break;
        }
        if (located)
          break;
      }
      std::fprintf(stderr,
                   "%s: error: executable requires 'fn main(): i32'%s\n",
                   where.c_str(),
                   main_fn == nullptr ? " (no main function found)"
                                      : " (main has the wrong return type)");
      return user_errors(1);
    }
  }

  if (options.opt_level != optimization_level::o0) {
    llvm::PassBuilder pb;
    llvm::LoopAnalysisManager lam;
    llvm::FunctionAnalysisManager fam;
    llvm::CGSCCAnalysisManager cgam;
    llvm::ModuleAnalysisManager mam;
    pb.registerModuleAnalyses(mam);
    pb.registerCGSCCAnalyses(cgam);
    pb.registerFunctionAnalyses(fam);
    pb.registerLoopAnalyses(lam);
    pb.crossRegisterProxies(lam, fam, cgam, mam);
    llvm::OptimizationLevel ol = llvm::OptimizationLevel::O2;
    switch (options.opt_level) {
    case optimization_level::o1:
      ol = llvm::OptimizationLevel::O1;
      break;
    case optimization_level::o3:
      ol = llvm::OptimizationLevel::O3;
      break;
    default:
      break;
    }
    llvm::ModulePassManager mpm = pb.buildPerModuleDefaultPipeline(ol);
    mpm.run(**combined, mam);
  }

  const bool want_ir =
      options.emit == emit_kind::ir || options.dump_ir;
  if (want_ir) {
    auto ll_path = out_path;
    if (options.emit != emit_kind::ir && options.dump_ir)
      ll_path = std::filesystem::path(out_path.string() + ".ll");
    std::string error;
    if (!write_ir_to_file(**combined, ll_path, error))
      return io_failure();
    if (options.emit == emit_kind::ir)
      return ok_result();
  }

  if (options.emit == emit_kind::ir)
    return ok_result();

  if (options.stop_after.has_value() &&
      *options.stop_after == stage::codegen)
    return ok_result();

  // Object / executable: write temp IR, shell out to clang.
  const auto tmp_ll = unique_temp_ir(module_name);
  {
    std::string error;
    if (!write_ir_to_file(**combined, tmp_ll, error))
      return io_failure();
  }
  std::string error;
  const bool is_wasm = options.target == build_target::wasm32;
  const bool ok = is_wasm ? link_wasm(tmp_ll, out_path,
                                      options.emit == emit_kind::obj, error)
                          : link_native(tmp_ll, out_path,
                                        options.emit == emit_kind::obj, error);
  std::error_code ec;
  std::filesystem::remove(tmp_ll, ec);
  if (!ok)
    return io_failure();
  return ok_result();
}

} // namespace pit::driver
