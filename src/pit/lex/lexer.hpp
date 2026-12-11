#pragma once

#include <common/cursor/cursor.hpp>
#include <common/io/source_manager.hpp>
#include <common/lexing/lex_error.hpp>
#include <common/lexing/token.hpp>
#include <pit/lex/token_type.hpp>

#include <cstdint>
#include <expected>
#include <span>
#include <vector>

namespace pit::lex {

// A doc comment found while skipping trivia, in source order. `offset` is
// the byte offset of the first '/' and `length` covers the whole comment:
// for a line doc (`/// ...`) it runs from the first '/' to just before
// '\n'; for a block doc it includes the opening `/**` and closing `*/`.
// `block` is true for `/** ... */` docs, false for `///` line docs.
struct doc_comment {
  std::uint32_t offset;
  std::uint32_t length;
  bool block;
};

class lexer {
public:
  using token_list = std::vector<common::lexing::token>;

  explicit lexer(common::io::source_id source_id,
                 common::io::source_info source) noexcept
      : _source_id(source_id), _source(source),
        _text(source.text.data(), source.text.size()), _cursor(_text) {}

  lexer(const lexer &) = delete;
  lexer &operator=(const lexer &) = delete;

  lexer(lexer &&) = delete;
  lexer &operator=(lexer &&) = delete;

  std::expected<void, common::lexing::lex_error> lex();

  const token_list &tokens() const noexcept { return _tokens; }

  std::span<const doc_comment> doc_comments() const noexcept {
    return _doc_comments;
  }

private:
  using lex_result = std::expected<void, common::lexing::lex_error>;

  common::io::source_id _source_id;
  common::io::source_info _source;
  std::span<const char> _text;
  common::cursor::cursor<char> _cursor;
  token_list _tokens{};
  std::vector<doc_comment> _doc_comments{};

  lex_result _lex_identifier_or_keyword();

  lex_result _lex_number();

  lex_result _lex_directive();

  lex_result _lex_string_literal();

  lex_result _lex_char_literal();

  lex_result _lex_symbol();

  void _push_token(token_type type, std::uint32_t start) {
    _push_token(type, start, static_cast<std::uint32_t>(_cursor.offset()));
  }

  void _push_token(token_type type, std::uint32_t start, std::uint32_t end) {
    _tokens.push_back(
        common::lexing::token{_source_id,
                              static_cast<common::lexing::base_token_type>(type),
                              start, end - start});
  }

  void _push_token(token_type type) {
    _push_token(type, static_cast<std::uint32_t>(_cursor.offset()));
  }

  void _reset() noexcept {
    _cursor.reset();
    _tokens.clear();
    _doc_comments.clear();
  }

  lex_result _skip_comments_and_whitespace();

  common::lexing::lex_error
  _error_here(common::lexing::lex_error_kind kind) const noexcept {
    return common::lexing::lex_error{
        kind, static_cast<std::uint32_t>(_cursor.offset()),
        static_cast<std::uint32_t>(_cursor.line()),
        static_cast<std::uint32_t>(_cursor.column())};
  }
};

} // namespace pit::lex
