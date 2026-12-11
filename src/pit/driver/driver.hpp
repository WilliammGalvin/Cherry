#pragma once

#include <common/io/source_manager.hpp>
#include <common/lexing/token.hpp>
#include <pit/ast/tree.hpp>
#include <pit/driver/options.hpp>
#include <pit/lex/lexer.hpp>
#include <pit/driver/result.hpp>

#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace llvm {
class Module;
}

namespace pit::driver {

struct lex_output {
  common::io::source_id source;
  std::vector<common::lexing::token> tokens;
  std::vector<lex::doc_comment> docs;
};

struct parse_output {
  common::io::source_id source;
  std::vector<common::lexing::token> tokens;
  ast::tree tree;
};

[[nodiscard]] std::expected<lex_output, compile_result>
run_lexer(common::io::source_manager &sm, common::io::source_id source);

[[nodiscard]] std::expected<parse_output, compile_result>
run_parser(common::io::source_manager &sm, common::io::source_id source);

// Sema stage: declare + resolve + check a whole program (all units share
// one module scope so cross-file calls resolve), returning rendered
// "path:line:col: error: message" diagnostics on failure.
struct sema_unit {
  const pit::ast::tree *tree{nullptr};
  std::span<const common::lexing::token> tokens;
  std::string_view source_text;
  std::string_view source_path;
};

[[nodiscard]] std::expected<void, std::vector<std::string>>
analyze_all(std::span<const sema_unit> units);

[[nodiscard]] std::expected<void, std::vector<std::string>>
analyze(const ast::tree &tree,
        std::span<const common::lexing::token> tokens,
        std::string_view source_text, std::string_view source_path);

[[nodiscard]] compile_result compile(const compile_options &options,
                                     common::io::source_manager &sm);

// Artifact file name for a base path (e.g. `<dir>/<project>`): native
// exe is the base unchanged, `.wasm` for wasm exe, `.o`/`.ll` with a
// `-wasm` infix for wasm obj/ir. Single source of truth shared by the
// driver default naming and the orchard CLI.
[[nodiscard]] std::filesystem::path
artifact_path_for(const std::filesystem::path &base, build_target target,
                  emit_kind emit);

// Debug printers (--dump-tokens, --dump-ast). Print to stdout.
void dump_tokens(std::span<const common::lexing::token> tokens,
                 std::string_view text);
void dump_ast(const pit::ast::tree &tree,
              std::span<const common::lexing::token> tokens,
              std::string_view text);

// "path:line:col" for an AST token. Used to render located diagnostics.
std::string format_location(std::span<const common::lexing::token> tokens,
                            std::string_view text, pit::ast::token_id token,
                            std::string_view path);
bool write_ir_to_file(const llvm::Module &mod,
                      const std::filesystem::path &ll, std::string &error);

bool link_native(const std::filesystem::path &ll,
                 const std::filesystem::path &output, bool compile_only,
                 std::string &error);

// wasm32-unknown-unknown: undefined symbols become env imports, everything
// is exported for the host. Needs wasm-ld (usually shipped with clang).
bool link_wasm(const std::filesystem::path &ll,
               const std::filesystem::path &output, bool compile_only,
               std::string &error);

} // namespace pit::driver
