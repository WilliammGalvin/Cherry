// Debug printers for pit::driver (--dump-tokens, --dump-ast).
#include <pit/driver/driver.hpp>

#include <pit/lex/token_type.hpp>

#include <cstdio>
#include <string_view>

namespace pit::driver {

namespace {

std::string_view token_spelling(const common::lexing::token &tok,
                                std::string_view text) {
  if (tok.offset > text.size() || tok.length > text.size() - tok.offset)
    return {};
  return text.substr(tok.offset, tok.length);
}

std::string_view node_tag_name(pit::ast::node_tag tag) {
  using pit::ast::node_tag;
  switch (tag) {
  case node_tag::root:
    return "root";
  case node_tag::fn_decl:
    return "fn_decl";
  case node_tag::extern_fn:
    return "extern_fn";
  case node_tag::param:
    return "param";
  case node_tag::type_name:
    return "type_name";
  case node_tag::type_pointer:
    return "type_pointer";
  case node_tag::block:
    return "block";
  case node_tag::const_decl:
    return "const_decl";
  case node_tag::var_decl:
    return "var_decl";
  case node_tag::let_decl:
    return "let_decl";
  case node_tag::assign:
    return "assign";
  case node_tag::expr_stmt:
    return "expr_stmt";
  case node_tag::if_simple:
    return "if_simple";
  case node_tag::if_full:
    return "if_full";
  case node_tag::while_stmt:
    return "while_stmt";
  case node_tag::while_let:
    return "while_let";
  case node_tag::for_stmt:
    return "for_stmt";
  case node_tag::return_stmt:
    return "return_stmt";
  case node_tag::break_stmt:
    return "break_stmt";
  case node_tag::continue_stmt:
    return "continue_stmt";
  case node_tag::int_literal:
    return "int_literal";
  case node_tag::string_literal:
    return "string_literal";
  case node_tag::char_literal:
    return "char_literal";
  case node_tag::float_literal:
    return "float_literal";
  case node_tag::bool_literal:
    return "bool_literal";
  case node_tag::identifier:
    return "identifier";
  case node_tag::call:
    return "call";
  case node_tag::generic_call:
    return "generic_call";
  case node_tag::neg:
    return "neg";
  case node_tag::logical_not:
    return "logical_not";
  case node_tag::add:
    return "add";
  case node_tag::sub:
    return "sub";
  case node_tag::mul:
    return "mul";
  case node_tag::div:
    return "div";
  case node_tag::rem:
    return "rem";
  case node_tag::eq:
    return "eq";
  case node_tag::ne:
    return "ne";
  case node_tag::lt:
    return "lt";
  case node_tag::le:
    return "le";
  case node_tag::gt:
    return "gt";
  case node_tag::ge:
    return "ge";
  case node_tag::logical_and:
    return "logical_and";
  case node_tag::logical_or:
    return "logical_or";
  case node_tag::self_param:
    return "self_param";
  case node_tag::generic_param:
    return "generic_param";
  case node_tag::struct_decl:
    return "struct_decl";
  case node_tag::field_decl:
    return "field_decl";
  case node_tag::impl_decl:
    return "impl_decl";
  case node_tag::static_decl:
    return "static_decl";
  case node_tag::type_alias:
    return "type_alias";
  case node_tag::error_decl:
    return "error_decl";
  case node_tag::import:
    return "import";
  case node_tag::type_path:
    return "type_path";
  case node_tag::type_generic:
    return "type_generic";
  case node_tag::type_array:
    return "type_array";
  case node_tag::type_optional:
    return "type_optional";
  case node_tag::type_error_union:
    return "type_error_union";
  case node_tag::defer_stmt:
    return "defer_stmt";
  case node_tag::errdefer_stmt:
    return "errdefer_stmt";
  case node_tag::none_literal:
    return "none_literal";
  case node_tag::error_value:
    return "error_value";
  case node_tag::type_args:
    return "type_args";
  case node_tag::field_access:
    return "field_access";
  case node_tag::index:
    return "index";
  case node_tag::struct_literal:
    return "struct_literal";
  case node_tag::field_init:
    return "field_init";
  case node_tag::cast:
    return "cast";
  case node_tag::size_of:
    return "size_of";
  case node_tag::directive:
    return "directive";
  case node_tag::address_of:
    return "address_of";
  case node_tag::deref:
    return "deref";
  case node_tag::try_expr:
    return "try_expr";
  case node_tag::unwrap:
    return "unwrap";
  case node_tag::coalesce:
    return "coalesce";
  case node_tag::catch_expr:
    return "catch_expr";
  default:
    return "unknown";
  }
}

} // namespace

std::string format_location(std::span<const common::lexing::token> tokens,
                            std::string_view text, pit::ast::token_id token,
                            std::string_view path) {
  std::uint32_t offset = 0;
  const auto i = static_cast<std::uint32_t>(token);
  if (i < tokens.size())
    offset = tokens[i].offset;

  std::uint32_t line = 1;
  std::uint32_t col = 1;
  const std::uint32_t end =
      offset < text.size() ? offset : static_cast<std::uint32_t>(text.size());
  for (std::uint32_t at = 0; at < end; ++at) {
    if (text[at] == '\n') {
      ++line;
      col = 1;
    } else {
      ++col;
    }
  }

  std::string out(path);
  out += ':';
  out += std::to_string(line);
  out += ':';
  out += std::to_string(col);
  return out;
}

void dump_tokens(std::span<const common::lexing::token> tokens,
                 std::string_view text) {
  for (std::uint32_t i = 0; i < tokens.size(); ++i) {
    const auto type = static_cast<pit::lex::token_type>(tokens[i].type);
    std::printf("%u: %.*s '%.*s'\n", i,
                static_cast<int>(pit::lex::token_type_to_str(type).size()),
                pit::lex::token_type_to_str(type).data(),
                static_cast<int>(token_spelling(tokens[i], text).size()),
                token_spelling(tokens[i], text).data());
  }
}

void dump_ast(const pit::ast::tree &tree,
              std::span<const common::lexing::token> tokens,
              std::string_view text) {
  const auto count = tree.node_count();
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto id = static_cast<pit::ast::node_id>(i);
    const auto node = tree[id];
    const auto main = static_cast<std::uint32_t>(node.main_token);
    std::string_view spelling;
    if (main < tokens.size())
      spelling = token_spelling(tokens[main], text);
    std::printf("node %u: %.*s main=%u '%.*s'\n", i,
                static_cast<int>(node_tag_name(node.tag).size()),
                node_tag_name(node.tag).data(), main,
                static_cast<int>(spelling.size()), spelling.data());
  }
}

} // namespace pit::driver
