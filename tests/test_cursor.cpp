#include "../support/test.hpp"

#include <common/cursor/cursor.hpp>
#include <common/cursor/predicates.hpp>

#include <span>
#include <string_view>

namespace {

int test_predicates() {
  using namespace common::cursor;
  cherry_test::counter c;
  cherry_test::active = &c;

  CHERRY_CHECK(is_digit('0') && is_digit('9') && !is_digit('a'));
  CHERRY_CHECK(is_ident_start('_') && is_ident_start('a') &&
               !is_ident_start('0'));
  CHERRY_CHECK(is_ident_continue('0') && is_ident_continue('z') &&
               !is_ident_continue('-'));
  CHERRY_CHECK(is_oct_digit('0') && is_oct_digit('7'));
  CHERRY_CHECK(!is_oct_digit('8') && !is_oct_digit('9'));
  CHERRY_CHECK(is_whitespace(' ') && is_whitespace('\n') &&
               !is_whitespace('x'));
  CHERRY_CHECK(is_punct(';') && !is_punct('a'));

  cherry_test::active = nullptr;
  return cherry_test::report("cursor-predicates");
}

int test_cursor_basics() {
  using common::cursor::cursor;
  cherry_test::counter c;
  cherry_test::active = &c;

  const std::string_view text = "ab\ncd";
  const std::span<const char> span(text.data(), text.size());
  cursor<char> cur(span);
  CHERRY_CHECK(!cur.at_end());
  CHERRY_CHECK(cur.offset() == 0);
  CHERRY_CHECK(cur.peek() == 'a');
  CHERRY_CHECK(cur.line() == 1 && cur.column() == 1);
  cur.advance();
  CHERRY_CHECK(cur.offset() == 1 && cur.peek() == 'b');
  CHERRY_CHECK(cur.column() == 2);
  cur.advance_while([](char ch) { return ch == 'b'; });
  CHERRY_CHECK(cur.peek() == '\n');
  cur.advance();
  CHERRY_CHECK(cur.line() == 2 && cur.column() == 1);
  CHERRY_CHECK(cur.slice(0, 2) == "ab");
  CHERRY_CHECK(cur.slice(99, 100).empty());
  CHERRY_CHECK(cur.starts_with("cd"));
  CHERRY_CHECK(!cur.starts_with("zz"));
  CHERRY_CHECK(cur.try_peek() != nullptr);
  cur.advance(50);
  CHERRY_CHECK(cur.at_end());
  CHERRY_CHECK(cur.try_peek() == nullptr);
  cur.reset();
  CHERRY_CHECK(cur.offset() == 0 && cur.line() == 1);

  bool threw = false;
  try {
    (void)cur.peek(1000);
  } catch (const std::out_of_range &) {
    threw = true;
  }
  CHERRY_CHECK(threw);

  cherry_test::active = nullptr;
  return cherry_test::report("cursor-basics");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_predicates();
  failures += test_cursor_basics();
  return failures == 0 ? 0 : 1;
}
