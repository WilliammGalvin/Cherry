#pragma once

#include <cstdint>
#include <string_view>

namespace common::lexing {

enum class lex_error_kind {
  unterminated_string,
  unterminated_block_comment,
  invalid_escape_sequence,
  unexpected_character,
  invalid_number,
};

constexpr std::string_view to_str(lex_error_kind kind) {
  switch (kind) {
  case lex_error_kind::unterminated_string:
    return "unterminated string";
  case lex_error_kind::unterminated_block_comment:
    return "unterminated block comment";
  case lex_error_kind::invalid_escape_sequence:
    return "invalid escape sequence";
  case lex_error_kind::unexpected_character:
    return "unexpected character";
  case lex_error_kind::invalid_number:
    return "invalid number";
  }
  return "unknown lex error";
}

struct lex_error {
  using position_type = std::uint32_t;

  lex_error_kind kind;
  position_type offset;
  position_type line;
  position_type column;
};

} // namespace common::lexing
