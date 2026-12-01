#pragma once

#include <common/io/source_manager.hpp>
#include <common/lexing/token.hpp>
#include <pit/ast/tree.hpp>
#include <pit/driver/options.hpp>
#include <pit/driver/result.hpp>

#include <expected>
#include <filesystem>
#include <string>
#include <vector>

namespace llvm {
class Module;
}

namespace pit::driver {

struct lex_output {
  common::io::source_id source;
  std::vector<common::lexing::token> tokens;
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

[[nodiscard]] compile_result compile(const compile_options &options,
                                     common::io::source_manager &sm);

// emit.cpp helpers (defined for tests + compile).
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
