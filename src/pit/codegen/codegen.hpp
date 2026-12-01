#pragma once

#include <common/lexing/token.hpp>
#include <pit/ast/tree.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace llvm {
class LLVMContext;
class Module;
} // namespace llvm

namespace pit::codegen {

enum class codegen_target : std::uint8_t { native, wasm32 };

// One translation unit: a parsed tree plus the tokens and source text its
// token spellings resolve against.
struct unit_input {
  const ast::tree *tree{nullptr};
  std::span<const common::lexing::token> tokens;
  std::string_view source_text;
};

// Failure location: which unit and which AST node carried the error.
struct codegen_error {
  std::string message;
  std::uint32_t unit{0};
  ast::node_id node{ast::node_id::none};
};

struct codegen_input {
  std::span<const unit_input> units;
  std::string module_name{"cherry"};
  codegen_target target{codegen_target::native};
};

[[nodiscard]] std::expected<std::unique_ptr<llvm::Module>, codegen_error>
generate(llvm::LLVMContext &ctx, const codegen_input &in);

} // namespace pit::codegen
