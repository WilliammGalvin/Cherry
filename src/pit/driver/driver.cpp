#include <common/io/source_manager.hpp>
#include <pit/codegen/codegen.hpp>
#include <pit/driver/driver.hpp>
#include <pit/lex/lexer.hpp>
#include <pit/parse/parser.hpp>

#include <cstdio>

#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/Passes/PassBuilder.h>

namespace pit::driver {

namespace {

compile_result io_failure() {
  return compile_result{compile_status::io_failure, 1};
}

compile_result user_errors(std::uint32_t n) {
  return compile_result{compile_status::user_errors, n};
}

std::filesystem::path default_output(const compile_options &options,
                                     emit_kind emit) {
  if (options.output_path.has_value()) {
    // Wasm executables always carry the .wasm extension so they never
    // collide with native binaries of the same project name.
    if (options.target == build_target::wasm32 && emit == emit_kind::exe &&
        options.output_path->extension() != ".wasm")
      return options.output_path->string() + ".wasm";
    return *options.output_path;
  }
  if (!options.input_paths.empty()) {
    auto base = options.input_paths.front();
    base.replace_extension("");
    if (emit == emit_kind::ir)
      base.replace_extension("ll");
    else if (emit == emit_kind::obj)
      base.replace_extension("o");
    else if (options.target == build_target::wasm32)
      base.replace_extension("wasm");
    return base;
  }
  if (emit == emit_kind::ir)
    return "a.ll";
  if (options.target == build_target::wasm32)
    return "a.wasm";
  return "a.out";
}

} // namespace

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

  return lex_output{source, lx.tokens()};
}

std::expected<parse_output, compile_result>
run_parser(common::io::source_manager &sm, common::io::source_id source) {
  const auto info = sm.get_source(source);
  auto lexed = run_lexer(sm, source);
  if (!lexed)
    return std::unexpected(lexed.error());

  parse::parser parser(
      std::span<const common::lexing::token>(lexed->tokens));
  auto parsed = parser.parse();
  if (!parsed) {
    const auto &err = parsed.error();
    const auto text = sm.get_source(source).text;
    std::uint32_t line = 1;
    std::uint32_t col = 1;
    const std::uint32_t stop =
        err.offset < text.size() ? err.offset
                                 : static_cast<std::uint32_t>(text.size());
    for (std::uint32_t i = 0; i < stop; ++i) {
      if (text[i] == '\n') {
        ++line;
        col = 1;
      } else {
        ++col;
      }
    }
    std::fprintf(stderr, "%.*s:%u:%u: error: %s\n",
                 static_cast<int>(info.path.size()), info.path.data(), line,
                 col, err.message.c_str());
    return std::unexpected(user_errors(1));
  }

  return parse_output{source, std::move(lexed->tokens), std::move(*parsed)};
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

  for (const auto &input : options.input_paths) {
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
    return compile_result{};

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
    return compile_result{};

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

  if (options.emit == emit_kind::exe &&
      (*combined)->getFunction("main") == nullptr)
    return user_errors(1);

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
    if (options.emit != emit_kind::ir && options.dump_ir) {
      ll_path.replace_extension("ll");
      if (ll_path == out_path)
        ll_path += ".ll";
    }
    std::string error;
    if (!write_ir_to_file(**combined, ll_path, error))
      return io_failure();
    if (options.emit == emit_kind::ir)
      return compile_result{};
  }

  if (options.emit == emit_kind::ir)
    return compile_result{};

  if (options.stop_after.has_value() &&
      *options.stop_after == stage::codegen)
    return compile_result{};

  // Object / executable: write temp IR, shell out to clang.
  const auto tmp_ll = std::filesystem::temp_directory_path() /
                      (module_name + "-cherry.ll");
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
  return compile_result{};
}

} // namespace pit::driver
