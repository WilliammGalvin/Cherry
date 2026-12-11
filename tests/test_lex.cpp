#include "support/test.hpp"

#include <common/io/source_manager.hpp>
#include <pit/lex/lexer.hpp>
#include <pit/lex/token_type.hpp>

#include <span>
#include <string_view>

namespace {

using pit::lex::token_type;

pit::lex::lexer make_lexer(std::string_view text,
                           common::io::source_info &info_storage) {
  info_storage = common::io::source_info{std::string_view{}, text};
  return pit::lex::lexer{0, info_storage};
}

std::vector<token_type> lex_types(std::string_view text) {
  common::io::source_info info;
  auto lx = make_lexer(text, info);
  if (!lx.lex())
    return {};
  std::vector<token_type> out;
  for (const auto &tok : lx.tokens())
    out.push_back(static_cast<token_type>(tok.type));
  return out;
}

struct doc_lex {
  bool ok{false};
  std::vector<pit::lex::doc_comment> docs;
  std::vector<token_type> types;
  std::vector<common::lexing::token> tokens;
};

doc_lex lex_with_docs(std::string_view text) {
  common::io::source_info info;
  auto lx = make_lexer(text, info);
  doc_lex out;
  out.ok = static_cast<bool>(lx.lex());
  if (!out.ok)
    return out;
  out.docs.assign(lx.doc_comments().begin(), lx.doc_comments().end());
  out.tokens = lx.tokens();
  for (const auto &tok : lx.tokens())
    out.types.push_back(static_cast<token_type>(tok.type));
  return out;
}

int test_keywords_identifiers() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto types = lex_types("fn foo const bar if else while for return");
  CHERRY_CHECK(types.size() == 10);
  if (types.size() == 10) {
    CHERRY_CHECK(types[0] == token_type::kw_func);
    CHERRY_CHECK(types[1] == token_type::identifier);
    CHERRY_CHECK(types[2] == token_type::kw_const);
    CHERRY_CHECK(types[3] == token_type::identifier);
    CHERRY_CHECK(types[4] == token_type::kw_if);
    CHERRY_CHECK(types[5] == token_type::kw_else);
    CHERRY_CHECK(types[6] == token_type::kw_while);
    CHERRY_CHECK(types[7] == token_type::kw_for);
    CHERRY_CHECK(types[8] == token_type::kw_return);
    CHERRY_CHECK(types[9] == token_type::eof);
  }
  {
    const auto ext = lex_types("extern fn");
    CHERRY_CHECK(ext.size() == 3);
    if (ext.size() == 3)
      CHERRY_CHECK(ext[0] == token_type::kw_extern);
  }
  {
    const auto qq = lex_types("a ?? b | c");
    CHERRY_CHECK(qq.size() == 6);
    if (qq.size() == 6) {
      CHERRY_CHECK(qq[0] == token_type::identifier);
      CHERRY_CHECK(qq[1] == token_type::question_question);
      CHERRY_CHECK(qq[2] == token_type::identifier);
      CHERRY_CHECK(qq[3] == token_type::pipe);
      CHERRY_CHECK(qq[4] == token_type::identifier);
      CHERRY_CHECK(qq[5] == token_type::eof);
    }
  }
  {
    const auto kw =
        lex_types("struct impl let static try errdefer defer error none ?");
    CHERRY_CHECK(kw.size() == 11);
    if (kw.size() == 11) {
      CHERRY_CHECK(kw[0] == token_type::kw_struct);
      CHERRY_CHECK(kw[1] == token_type::kw_impl);
      CHERRY_CHECK(kw[2] == token_type::kw_let);
      CHERRY_CHECK(kw[3] == token_type::kw_static);
      CHERRY_CHECK(kw[4] == token_type::kw_try);
      CHERRY_CHECK(kw[5] == token_type::kw_errdefer);
      CHERRY_CHECK(kw[6] == token_type::kw_defer);
      CHERRY_CHECK(kw[7] == token_type::kw_error);
      CHERRY_CHECK(kw[8] == token_type::none_literal);
      CHERRY_CHECK(kw[9] == token_type::question);
      CHERRY_CHECK(kw[10] == token_type::eof);
    }
  }
  CHERRY_CHECK(pit::lex::keyword_from_text("fn").value_or(
                   token_type::identifier) == token_type::kw_func);
  CHERRY_CHECK(!pit::lex::keyword_from_text("nope").has_value());

  return cherry_test::report("lex-keywords");
}

int test_literals() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto ints = lex_types("42 3.5 1f");
  CHERRY_CHECK(ints.size() == 4);
  if (ints.size() == 4) {
    CHERRY_CHECK(ints[0] == token_type::integer_literal);
    CHERRY_CHECK(ints[1] == token_type::float_literal);
    CHERRY_CHECK(ints[2] == token_type::float_literal);
  }
  const auto strs = lex_types("\"hi \\n\"");
  CHERRY_CHECK(!strs.empty() && strs[0] == token_type::string_literal);
  {
    // String token covers exactly the inner text (no quotes).
    const std::string_view text = "\"hi\"";
    common::io::source_info info;
    auto lx = make_lexer(text, info);
    CHERRY_CHECK(static_cast<bool>(lx.lex()));
    CHERRY_CHECK(lx.tokens().size() == 2);
    if (lx.tokens().size() == 2) {
      const auto tok = lx.tokens()[0];
      CHERRY_CHECK(text.substr(tok.offset, tok.length) == "hi");
    }
  }
  const auto bools = lex_types("true false");
  CHERRY_CHECK(bools.size() == 3);
  if (bools.size() == 3) {
    CHERRY_CHECK(bools[0] == token_type::boolean_literal_true);
    CHERRY_CHECK(bools[1] == token_type::boolean_literal_false);
  }

  // Unterminated string is an error.
  {
    common::io::source_info info;
    auto lx = make_lexer("\"nope", info);
    CHERRY_CHECK(!lx.lex());
  }
  // Bad escape is an error.
  {
    common::io::source_info info;
    auto lx = make_lexer("\"\\q\"", info);
    CHERRY_CHECK(!lx.lex());
  }

  return cherry_test::report("lex-literals");
}

int test_number_literals() {
  cherry_test::counter c;
  cherry_test::active = &c;

  auto single = [](std::string_view text, token_type want) {
    common::io::source_info info;
    auto lx = make_lexer(text, info);
    if (!lx.lex() || lx.tokens().size() != 2)
      return false;
    const auto tok = lx.tokens()[0];
    return static_cast<token_type>(tok.type) == want && tok.offset == 0 &&
           tok.length == text.size();
  };

  CHERRY_CHECK(single("0xFF", token_type::integer_literal));
  CHERRY_CHECK(single("0X10", token_type::integer_literal));
  CHERRY_CHECK(single("0xFF_FF", token_type::integer_literal));
  CHERRY_CHECK(single("1e10", token_type::float_literal));
  CHERRY_CHECK(single("1E-3", token_type::float_literal));
  CHERRY_CHECK(single("1_000", token_type::integer_literal));
  CHERRY_CHECK(single("1_0.5_0e1_0", token_type::float_literal));
  CHERRY_CHECK(single(".5", token_type::float_literal));
  CHERRY_CHECK(single(".5e2", token_type::float_literal));
  CHERRY_CHECK(single("1.5e-3f", token_type::float_literal));
  CHERRY_CHECK(single("42", token_type::integer_literal));
  CHERRY_CHECK(single("3.5", token_type::float_literal));
  CHERRY_CHECK(single("1f", token_type::float_literal));
  // u64 max exactly is in range.
  CHERRY_CHECK(single("18446744073709551615", token_type::integer_literal));

  auto lex_fails = [](std::string_view text) {
    common::io::source_info info;
    auto lx = make_lexer(text, info);
    return !lx.lex();
  };
  // Integer overflow is a located lex error, not a silent truncation.
  CHERRY_CHECK(lex_fails("18446744073709551616"));
  CHERRY_CHECK(lex_fails("99999999999999999999999"));
  CHERRY_CHECK(lex_fails("0x10000000000000000"));
  // Float magnitude overflow is an error too.
  CHERRY_CHECK(lex_fails("1e999"));
  // Malformed digit runs.
  CHERRY_CHECK(lex_fails("0x"));
  CHERRY_CHECK(lex_fails("0x_FF"));
  CHERRY_CHECK(lex_fails("1_"));
  CHERRY_CHECK(lex_fails("1__000"));

  return cherry_test::report("lex-numbers");
}

int test_char_literals() {
  cherry_test::counter c;
  cherry_test::active = &c;

  {
    const auto types = lex_types("'a' 'Z' '\\n' '\\\\'");
    CHERRY_CHECK(types.size() == 5);
    for (std::size_t i = 0; i + 1 < types.size(); ++i)
      CHERRY_CHECK(types[i] == token_type::char_literal);
    if (!types.empty())
      CHERRY_CHECK(types.back() == token_type::eof);
  }
  {
    common::io::source_info info;
    auto lx = make_lexer("'ab'", info);
    CHERRY_CHECK(!lx.lex());
  }
  {
    common::io::source_info info;
    auto lx = make_lexer("'a", info);
    CHERRY_CHECK(!lx.lex());
  }
  {
    common::io::source_info info;
    auto lx = make_lexer("'\\q'", info);
    CHERRY_CHECK(!lx.lex());
  }

  return cherry_test::report("lex-char");
}

int test_symbols_comments_directives() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto types = lex_types("== != <= >= && || += @import // c\n/* x */ ;");
  CHERRY_CHECK(!types.empty() && types.back() == token_type::eof);
  bool saw_directive = false;
  for (auto t : types)
    saw_directive = saw_directive || (t == token_type::directive) ||
                    (t == token_type::directive_import);
  CHERRY_CHECK(saw_directive);
  {
    const auto imp = lex_types("@import x");
    CHERRY_CHECK(imp.size() == 3);
    if (imp.size() == 3) {
      CHERRY_CHECK(imp[0] == token_type::directive_import);
      CHERRY_CHECK(imp[1] == token_type::identifier);
    }
  }
  {
    const auto sz = lex_types("@size_of(T)");
    CHERRY_CHECK(sz.size() == 5);
    if (sz.size() == 5)
      CHERRY_CHECK(sz[0] == token_type::directive_sizeof);
  }

  // Symbol tokens carry their real start offset and length: the spelling
  // recovered from (offset, length) must match the source text.
  {
    const std::string_view text = "; == ( ) { } . +=";
    common::io::source_info info;
    auto lx = make_lexer(text, info);
    CHERRY_CHECK(static_cast<bool>(lx.lex()));
    CHERRY_CHECK(lx.tokens().size() == 9);
    if (lx.tokens().size() == 9) {
      const std::string_view spellings[] = {";", "==", "(", ")", "{", "}",
                                            ".", "+="};
      const std::uint32_t offsets[] = {0, 2, 5, 7, 9, 11, 13, 15};
      for (std::size_t i = 0; i < 8; ++i) {
        const auto tok = lx.tokens()[i];
        CHERRY_CHECK(tok.offset == offsets[i]);
        CHERRY_CHECK(tok.length == spellings[i].size());
        CHERRY_CHECK(text.substr(tok.offset, tok.length) == spellings[i]);
      }
      CHERRY_CHECK(static_cast<token_type>(lx.tokens()[8].type) ==
                   token_type::eof);
      CHERRY_CHECK(lx.tokens()[8].offset == text.size());
      CHERRY_CHECK(lx.tokens()[8].length == 0);
    }
  }
  {
    // Two-character operators & | ? keep both characters.
    const std::string_view text = "&& || ??";
    common::io::source_info info;
    auto lx = make_lexer(text, info);
    CHERRY_CHECK(static_cast<bool>(lx.lex()));
    CHERRY_CHECK(lx.tokens().size() == 4);
    if (lx.tokens().size() == 4) {
      CHERRY_CHECK(lx.tokens()[0].offset == 0 &&
                   lx.tokens()[0].length == 2 &&
                   text.substr(lx.tokens()[0].offset,
                               lx.tokens()[0].length) == "&&");
      CHERRY_CHECK(lx.tokens()[1].offset == 3 &&
                   lx.tokens()[1].length == 2 &&
                   text.substr(lx.tokens()[1].offset,
                               lx.tokens()[1].length) == "||");
      CHERRY_CHECK(lx.tokens()[2].offset == 6 &&
                   lx.tokens()[2].length == 2 &&
                   text.substr(lx.tokens()[2].offset,
                               lx.tokens()[2].length) == "??");
    }
  }

  // Unterminated block comment is an error.
  {
    common::io::source_info info;
    auto lx = make_lexer("/* nope", info);
    CHERRY_CHECK(!lx.lex());
  }
  // Lone & is address-of; && is logical and.
  {
    const auto amp = lex_types("&");
    CHERRY_CHECK(amp.size() == 2);
    if (amp.size() == 2)
      CHERRY_CHECK(amp[0] == token_type::ampersand);
  }
  {
    CHERRY_CHECK(lex_types("&&").size() == 2);
  }
  {
    const auto as = lex_types("as");
    CHERRY_CHECK(as.size() == 2);
    if (as.size() == 2)
      CHERRY_CHECK(as[0] == token_type::kw_as);
  }

  return cherry_test::report("lex-symbols");
}

int test_doc_comments() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // `///` line docs are emitted in source order with offset at the first
  // '/', length covering the `///` prefix up to (but excluding) '\n'.
  {
    const std::string_view text = "/// one\n///two\nfn x\n";
    const auto r = lex_with_docs(text);
    CHERRY_CHECK(r.ok);
    CHERRY_CHECK(r.docs.size() == 2);
    if (r.docs.size() == 2) {
      CHERRY_CHECK(r.docs[0].offset == 0);
      CHERRY_CHECK(r.docs[0].length == 7);
      CHERRY_CHECK(!r.docs[0].block);
      CHERRY_CHECK(text.substr(r.docs[0].offset, r.docs[0].length) ==
                   "/// one");
      CHERRY_CHECK(r.docs[1].offset == 8);
      CHERRY_CHECK(r.docs[1].length == 6);
      CHERRY_CHECK(!r.docs[1].block);
      CHERRY_CHECK(text.substr(r.docs[1].offset, r.docs[1].length) ==
                   "///two");
      CHERRY_CHECK(r.docs[0].offset < r.docs[1].offset);
    }
    CHERRY_CHECK(r.types.size() == 3);
    if (r.types.size() == 3) {
      CHERRY_CHECK(r.types[0] == token_type::kw_func);
      CHERRY_CHECK(r.types[1] == token_type::identifier);
      CHERRY_CHECK(r.types[2] == token_type::eof);
    }
  }
  // Bare `///` before a newline and at EOF are line docs of length 3+.
  {
    const std::string_view text = "///\nfn x\n";
    const auto r = lex_with_docs(text);
    CHERRY_CHECK(r.ok);
    CHERRY_CHECK(r.docs.size() == 1);
    if (r.docs.size() == 1) {
      CHERRY_CHECK(r.docs[0].offset == 0);
      CHERRY_CHECK(r.docs[0].length == 3);
      CHERRY_CHECK(!r.docs[0].block);
      CHERRY_CHECK(text.substr(r.docs[0].offset, r.docs[0].length) == "///");
    }
  }
  {
    const std::string_view text = "fn x\n/// tail";
    const auto r = lex_with_docs(text);
    CHERRY_CHECK(r.ok);
    CHERRY_CHECK(r.docs.size() == 1);
    if (r.docs.size() == 1) {
      CHERRY_CHECK(r.docs[0].offset == 5);
      CHERRY_CHECK(!r.docs[0].block);
      CHERRY_CHECK(text.substr(r.docs[0].offset, r.docs[0].length) ==
                   "/// tail");
    }
  }
  // `////` (four or more slashes) is a plain comment, not a doc comment.
  {
    const auto r = lex_with_docs("//// not doc\nfn x\n");
    CHERRY_CHECK(r.ok);
    CHERRY_CHECK(r.docs.empty());
    CHERRY_CHECK(r.types.size() == 3);
    if (r.types.size() == 3) {
      CHERRY_CHECK(r.types[0] == token_type::kw_func);
      CHERRY_CHECK(r.types[2] == token_type::eof);
    }
    const auto r5 = lex_with_docs("///// also not\n");
    CHERRY_CHECK(r5.ok);
    CHERRY_CHECK(r5.docs.empty());
  }
  // Single block doc spanning the whole `/** ... */` including delimiters.
  {
    const std::string_view text = "/** block doc */ fn x\n";
    const auto r = lex_with_docs(text);
    CHERRY_CHECK(r.ok);
    CHERRY_CHECK(r.docs.size() == 1);
    if (r.docs.size() == 1) {
      CHERRY_CHECK(r.docs[0].offset == 0);
      CHERRY_CHECK(r.docs[0].block);
      CHERRY_CHECK(text.substr(r.docs[0].offset, r.docs[0].length) ==
                   "/** block doc */");
    }
  }
  // A nested `/* */` inside a block doc does not end it: one entry spans
  // the whole outer comment.
  {
    const std::string_view text = "/** outer /* inner */ outer */ fn x\n";
    const auto r = lex_with_docs(text);
    CHERRY_CHECK(r.ok);
    CHERRY_CHECK(r.docs.size() == 1);
    if (r.docs.size() == 1) {
      CHERRY_CHECK(r.docs[0].offset == 0);
      CHERRY_CHECK(r.docs[0].block);
      CHERRY_CHECK(text.substr(r.docs[0].offset, r.docs[0].length) ==
                   "/** outer /* inner */ outer */");
    }
    CHERRY_CHECK(r.types.size() == 3);
  }
  // `/**/` (the empty block comment) and `/*** ... */` are plain comments.
  {
    const auto r = lex_with_docs("/**/ fn x\n");
    CHERRY_CHECK(r.ok);
    CHERRY_CHECK(r.docs.empty());
    CHERRY_CHECK(r.types.size() == 3);
    const auto r2 = lex_with_docs("/*** not doc */ fn x\n");
    CHERRY_CHECK(r2.ok);
    CHERRY_CHECK(r2.docs.empty());
    const auto r3 = lex_with_docs("/**** not doc */ fn x\n");
    CHERRY_CHECK(r3.ok);
    CHERRY_CHECK(r3.docs.empty());
    const auto r4 = lex_with_docs("/***/ fn x\n");
    CHERRY_CHECK(r4.ok);
    CHERRY_CHECK(r4.docs.empty());
  }
  // `/**` followed by '/' is a doc when it is not the empty `/**/`: the
  // fourth character being '/' alone does not disqualify it.
  {
    const std::string_view text = "/** / */ fn x\n";
    const auto r = lex_with_docs(text);
    CHERRY_CHECK(r.ok);
    CHERRY_CHECK(r.docs.size() == 1);
    if (r.docs.size() == 1) {
      CHERRY_CHECK(r.docs[0].block);
      CHERRY_CHECK(text.substr(r.docs[0].offset, r.docs[0].length) ==
                   "/** / */");
    }
  }
  // Plain `//` and `/* */` comments produce no entries.
  {
    const auto r =
        lex_with_docs("// plain\n/* plain */ fn x /* nested /* in */ */\n");
    CHERRY_CHECK(r.ok);
    CHERRY_CHECK(r.docs.empty());
    CHERRY_CHECK(r.types.size() == 3);
  }
  // Unterminated block docs are the usual unterminated-block-comment error.
  {
    const auto r = lex_with_docs("/** nope");
    CHERRY_CHECK(!r.ok);
    const auto r2 = lex_with_docs("/** outer /* inner */");
    CHERRY_CHECK(!r2.ok);
  }
  // Doc comments interleaved with code stay in source order and the token
  // stream (types and offsets) is unchanged by their presence.
  {
    const std::string_view text = "fn a\n/// doc a\n/** doc b */\nfn b\n";
    const auto r = lex_with_docs(text);
    CHERRY_CHECK(r.ok);
    CHERRY_CHECK(r.docs.size() == 2);
    if (r.docs.size() == 2) {
      CHERRY_CHECK(r.docs[0].offset == 5);
      CHERRY_CHECK(r.docs[0].length == 9);
      CHERRY_CHECK(!r.docs[0].block);
      CHERRY_CHECK(text.substr(r.docs[0].offset, r.docs[0].length) ==
                   "/// doc a");
      CHERRY_CHECK(r.docs[1].offset == 15);
      CHERRY_CHECK(r.docs[1].length == 12);
      CHERRY_CHECK(r.docs[1].block);
      CHERRY_CHECK(text.substr(r.docs[1].offset, r.docs[1].length) ==
                   "/** doc b */");
      CHERRY_CHECK(r.docs[0].offset < r.docs[1].offset);
    }
    CHERRY_CHECK(r.types.size() == 5);
    if (r.types.size() == 5) {
      CHERRY_CHECK(r.types[0] == token_type::kw_func);
      CHERRY_CHECK(r.types[1] == token_type::identifier);
      CHERRY_CHECK(r.types[2] == token_type::kw_func);
      CHERRY_CHECK(r.types[3] == token_type::identifier);
      CHERRY_CHECK(r.types[4] == token_type::eof);
    }
    CHERRY_CHECK(r.tokens.size() == 5);
    if (r.tokens.size() == 5) {
      CHERRY_CHECK(r.tokens[0].offset == 0 && r.tokens[0].length == 2);
      CHERRY_CHECK(r.tokens[2].offset == 28 && r.tokens[2].length == 2);
      CHERRY_CHECK(text.substr(r.tokens[2].offset, r.tokens[2].length) ==
                   "fn");
    }
  }
  // Doc-like text inside a string literal is not a comment at all.
  {
    const auto r = lex_with_docs("\"/// not a comment\" fn x\n");
    CHERRY_CHECK(r.ok);
    CHERRY_CHECK(r.docs.empty());
    CHERRY_CHECK(!r.types.empty() &&
                 r.types[0] == token_type::string_literal);
  }
  // Re-lexing the same lexer resets the sidecar instead of appending.
  {
    common::io::source_info info;
    auto lx = make_lexer("/// once\nfn x\n", info);
    CHERRY_CHECK(static_cast<bool>(lx.lex()));
    CHERRY_CHECK(lx.doc_comments().size() == 1);
    CHERRY_CHECK(static_cast<bool>(lx.lex()));
    CHERRY_CHECK(lx.doc_comments().size() == 1);
    CHERRY_CHECK(lx.tokens().size() == 3);
  }

  return cherry_test::report("lex-doc-comments");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_keywords_identifiers();
  failures += test_literals();
  failures += test_number_literals();
  failures += test_char_literals();
  failures += test_symbols_comments_directives();
  failures += test_doc_comments();
  return failures == 0 ? 0 : 1;
}
