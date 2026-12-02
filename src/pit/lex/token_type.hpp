#pragma once

#include <common/lexing/token.hpp>

#include <array>
#include <optional>
#include <string_view>
#include <utility>

namespace pit::lex {

enum class token_type : common::lexing::base_token_type {
  // literals
  identifier,
  directive,
  directive_import,
  directive_sizeof,
  integer_literal,
  float_literal,
  string_literal,
  char_literal,
  boolean_literal_true,
  boolean_literal_false,
  none_literal,

  // keywords
  kw_public,
  kw_private,
  kw_const,
  kw_if,
  kw_else,
  kw_while,
  kw_for,
  kw_func,
  kw_extern,
  kw_return,
  kw_continue,
  kw_break,
  kw_struct,
  kw_impl,
  kw_let,
  kw_static,
  kw_try,
  kw_errdefer,
  kw_defer,
  kw_error,
  kw_as,
  kw_type,

  // punctuation
  semi_colon,
  colon,
  comma,
  left_paren,
  right_paren,
  left_brace,
  right_brace,
  left_bracket,
  right_bracket,
  dot,

  // comparison
  greater,
  less,
  greater_equal,
  less_equal,

  // arithmetic
  plus,
  minus,
  star,
  slash,
  percent,

  // assignment
  equal,
  plus_equal,
  minus_equal,
  star_equal,
  slash_equal,
  percent_equal,

  // logical / equality
  double_equal,
  bang_equal,
  logical_or,
  logical_and,
  bang,
  question,
  question_question,
  pipe,
  ampersand,

  // special
  invalid,
  eof,
};

using keyword_entry = std::pair<std::string_view, token_type>;

inline constexpr std::array keyword_table = {
    keyword_entry{"public", token_type::kw_public},
    keyword_entry{"private", token_type::kw_private},
    keyword_entry{"const", token_type::kw_const},
    keyword_entry{"if", token_type::kw_if},
    keyword_entry{"else", token_type::kw_else},
    keyword_entry{"while", token_type::kw_while},
    keyword_entry{"for", token_type::kw_for},
    keyword_entry{"fn", token_type::kw_func},
    keyword_entry{"extern", token_type::kw_extern},
    keyword_entry{"return", token_type::kw_return},
    keyword_entry{"continue", token_type::kw_continue},
    keyword_entry{"break", token_type::kw_break},
    keyword_entry{"struct", token_type::kw_struct},
    keyword_entry{"impl", token_type::kw_impl},
    keyword_entry{"let", token_type::kw_let},
    keyword_entry{"static", token_type::kw_static},
    keyword_entry{"try", token_type::kw_try},
    keyword_entry{"errdefer", token_type::kw_errdefer},
    keyword_entry{"defer", token_type::kw_defer},
    keyword_entry{"error", token_type::kw_error},
    keyword_entry{"as", token_type::kw_as},
    keyword_entry{"type", token_type::kw_type},
    keyword_entry{"none", token_type::none_literal},
    keyword_entry{"true", token_type::boolean_literal_true},
    keyword_entry{"false", token_type::boolean_literal_false}};

constexpr std::optional<token_type>
keyword_from_text(std::string_view text) noexcept {
  for (const auto &[keyword, type] : keyword_table) {
    if (text == keyword)
      return type;
  }
  return std::nullopt;
}

constexpr std::string_view token_type_to_str(token_type type) noexcept {
  switch (type) {
  case token_type::identifier:
    return "identifier";
  case token_type::directive:
    return "directive";
  case token_type::directive_import:
    return "directive_import";
  case token_type::directive_sizeof:
    return "directive_sizeof";
  case token_type::integer_literal:
    return "integer_literal";
  case token_type::float_literal:
    return "float_literal";
  case token_type::string_literal:
    return "string_literal";
  case token_type::char_literal:
    return "char_literal";
  case token_type::boolean_literal_true:
    return "boolean_literal_true";
  case token_type::boolean_literal_false:
    return "boolean_literal_false";
  case token_type::none_literal:
    return "none_literal";
  case token_type::kw_public:
    return "kw_public";
  case token_type::kw_private:
    return "kw_private";
  case token_type::kw_const:
    return "kw_const";
  case token_type::kw_if:
    return "kw_if";
  case token_type::kw_else:
    return "kw_else";
  case token_type::kw_while:
    return "kw_while";
  case token_type::kw_for:
    return "kw_for";
  case token_type::kw_func:
    return "kw_func";
  case token_type::kw_extern:
    return "kw_extern";
  case token_type::kw_return:
    return "kw_return";
  case token_type::kw_continue:
    return "kw_continue";
  case token_type::kw_break:
    return "kw_break";
  case token_type::kw_struct:
    return "kw_struct";
  case token_type::kw_impl:
    return "kw_impl";
  case token_type::kw_let:
    return "kw_let";
  case token_type::kw_static:
    return "kw_static";
  case token_type::kw_try:
    return "kw_try";
  case token_type::kw_errdefer:
    return "kw_errdefer";
  case token_type::kw_defer:
    return "kw_defer";
  case token_type::kw_error:
    return "kw_error";
  case token_type::kw_as:
    return "kw_as";
  case token_type::kw_type:
    return "kw_type";
  case token_type::semi_colon:
    return "semi_colon";
  case token_type::colon:
    return "colon";
  case token_type::comma:
    return "comma";
  case token_type::left_paren:
    return "left_paren";
  case token_type::right_paren:
    return "right_paren";
  case token_type::left_brace:
    return "left_brace";
  case token_type::right_brace:
    return "right_brace";
  case token_type::left_bracket:
    return "left_bracket";
  case token_type::right_bracket:
    return "right_bracket";
  case token_type::dot:
    return "dot";
  case token_type::greater:
    return "greater";
  case token_type::less:
    return "less";
  case token_type::greater_equal:
    return "greater_equal";
  case token_type::less_equal:
    return "less_equal";
  case token_type::plus:
    return "plus";
  case token_type::minus:
    return "minus";
  case token_type::star:
    return "star";
  case token_type::slash:
    return "slash";
  case token_type::percent:
    return "percent";
  case token_type::equal:
    return "equal";
  case token_type::plus_equal:
    return "plus_equal";
  case token_type::minus_equal:
    return "minus_equal";
  case token_type::star_equal:
    return "star_equal";
  case token_type::slash_equal:
    return "slash_equal";
  case token_type::percent_equal:
    return "percent_equal";
  case token_type::double_equal:
    return "double_equal";
  case token_type::bang_equal:
    return "bang_equal";
  case token_type::logical_or:
    return "logical_or";
  case token_type::logical_and:
    return "logical_and";
  case token_type::bang:
    return "bang";
  case token_type::question:
    return "question";
  case token_type::question_question:
    return "question_question";
  case token_type::pipe:
    return "pipe";
  case token_type::ampersand:
    return "ampersand";
  case token_type::invalid:
    return "invalid";
  case token_type::eof:
    return "eof";
  }
  return "unknown";
}

} // namespace pit::lex
