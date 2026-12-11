#include <pit/ast/extra.hpp>
#include <pit/ast/node_tag.hpp>
#include <pit/lex/token_type.hpp>
#include <pit/parse/parser.hpp>

#include <algorithm>
#include <optional>
#include <sstream>
#include <string_view>
#include <utility>

namespace pit::parse {

using lex::token_type;

namespace {

struct binary_op {
  ast::node_tag kind;
  int precedence;
};

constexpr std::optional<binary_op> binary_op_for(token_type type) noexcept {
  switch (type) {
  case token_type::question_question:
    return binary_op{ast::node_tag::coalesce, 0};
  case token_type::logical_or:
    return binary_op{ast::node_tag::logical_or, 1};
  case token_type::logical_and:
    return binary_op{ast::node_tag::logical_and, 2};
  case token_type::double_equal:
    return binary_op{ast::node_tag::eq, 3};
  case token_type::bang_equal:
    return binary_op{ast::node_tag::ne, 3};
  case token_type::less:
    return binary_op{ast::node_tag::lt, 4};
  case token_type::less_equal:
    return binary_op{ast::node_tag::le, 4};
  case token_type::greater:
    return binary_op{ast::node_tag::gt, 4};
  case token_type::greater_equal:
    return binary_op{ast::node_tag::ge, 4};
  case token_type::plus:
    return binary_op{ast::node_tag::add, 5};
  case token_type::minus:
    return binary_op{ast::node_tag::sub, 5};
  case token_type::star:
    return binary_op{ast::node_tag::mul, 6};
  case token_type::slash:
    return binary_op{ast::node_tag::div, 6};
  case token_type::percent:
    return binary_op{ast::node_tag::rem, 6};
  default:
    return std::nullopt;
  }
}

constexpr std::optional<ast::node_tag>
compound_assign_op(token_type type) noexcept {
  switch (type) {
  case token_type::plus_equal:
    return ast::node_tag::add;
  case token_type::minus_equal:
    return ast::node_tag::sub;
  case token_type::star_equal:
    return ast::node_tag::mul;
  case token_type::slash_equal:
    return ast::node_tag::div;
  case token_type::percent_equal:
    return ast::node_tag::rem;
  default:
    return std::nullopt;
  }
}

constexpr bool is_assignment(token_type type) noexcept {
  return type == token_type::equal || compound_assign_op(type).has_value();
}

} // namespace

std::string parse_error::to_str() const {
  std::ostringstream out;
  out << line << ':' << column << ": error: " << message;
  return out.str();
}

// --- token access -----------------------------------------------------------

const common::lexing::token &
parser::peek(std::uint32_t ahead) const noexcept {
  const std::uint32_t at = index_ + ahead;
  return tokens_[at < tokens_.size() ? at : tokens_.size() - 1];
}

parser::token_type parser::peek_type(std::uint32_t ahead) const noexcept {
  return static_cast<token_type>(peek(ahead).type);
}

ast::token_id parser::here() const noexcept {
  return static_cast<ast::token_id>(index_);
}

bool parser::at_end() const noexcept { return peek_type() == token_type::eof; }

bool parser::check(token_type type) const noexcept {
  return peek_type() == type;
}

ast::token_id parser::advance() noexcept {
  const auto id = here();
  if (!at_end())
    ++index_;

  return id;
}

bool parser::match(token_type type) noexcept {
  if (!check(type))
    return false;

  advance();
  return true;
}

ast::token_id parser::expect(token_type type, std::string_view what) {
  if (!check(type)) {
    std::ostringstream out;
    out << "expected " << what << ", found "
        << lex::token_type_to_str(peek_type());
    fail(out.str());
  }

  return advance();
}

void parser::fail(std::string message) const {
  const common::lexing::token &tok = peek();
  std::uint32_t line = 1;
  std::uint32_t column = 1;
  const std::uint32_t stop =
      tok.offset < source_text_.size()
          ? tok.offset
          : static_cast<std::uint32_t>(source_text_.size());
  for (std::uint32_t i = 0; i < stop; ++i) {
    if (source_text_[i] == '\n') {
      ++line;
      column = 1;
    } else {
      ++column;
    }
  }
  throw error_signal{
      parse_error{std::move(message), tok.offset, line, column}};
}

// --- built-tree heights -----------------------------------------------------

std::uint32_t parser::height_of(ast::node_id id) {
  const auto idx = static_cast<std::uint32_t>(id);
  if (idx == 0)
    return 0; // root / none
  if (heights_.size() < tree_.node_count())
    heights_.resize(tree_.node_count(), 0);
  return idx < heights_.size() ? heights_[idx] : 0;
}

std::uint32_t parser::max_height(std::span<const ast::node_id> ids) {
  std::uint32_t best = 0;
  for (const auto id : ids)
    best = std::max(best, height_of(id));
  return best;
}

void parser::set_height(ast::node_id id, std::uint32_t height) {
  if (height > kMaxDepth)
    fail("maximum nesting depth exceeded");
  const auto idx = static_cast<std::uint32_t>(id);
  if (idx == 0)
    return;
  if (heights_.size() < tree_.node_count())
    heights_.resize(tree_.node_count(), 0);
  heights_[idx] = height;
}

// --- entry point ------------------------------------------------------------

parse_result parser::parse() {
  saw_public_block_ = false;
  saw_private_block_ = false;
  try {
    while (!at_end()) {
      const auto node = parse_top_level();
      if (node != ast::node_id::none)
        tree_.add_root(node);
    }
    return std::move(tree_);
  } catch (const error_signal &signal) {
    return std::unexpected{signal.error};
  }
}

ast::node_id parser::parse_top_level(visibility ctx, bool prefixed) {
  const depth_guard guard{*this};
  (void)guard;
  // `public { ... }` groups declarations without introducing a scope;
  // declarations inside (or after a lone `public`) are stamped with
  // flag::is_public. `private { ... }` / lone `private` is the explicit
  // spelling of the default: file-private, no flag. Visibility blocks
  // flatten to top-level declarations but may not nest, and a lone
  // prefix may not be repeated or combined with a block.
  const bool vis_token =
      check(token_type::kw_public) || check(token_type::kw_private);
  if (vis_token && prefixed)
    fail("duplicate visibility prefix");
  if (vis_token && ctx != visibility::none)
    fail("visibility scopes cannot be nested");
  if (vis_token && peek_type(1) == token_type::left_brace) {
    const bool is_public = check(token_type::kw_public);
    if (is_public && saw_public_block_)
      fail("multiple 'public' scopes in one file (only one allowed)");
    if (!is_public && saw_private_block_)
      fail("multiple 'private' scopes in one file (only one allowed)");
    if (is_public)
      saw_public_block_ = true;
    else
      saw_private_block_ = true;
    advance();
    advance(); // '{'
    const visibility inner_ctx =
        is_public ? visibility::public_ : visibility::private_;
    while (!check(token_type::right_brace) && !at_end()) {
      const auto inner = parse_top_level(inner_ctx);
      if (inner != ast::node_id::none) {
        if (is_public)
          tree_.add_flags(inner, ast::flag::is_public);
        tree_.add_root(inner);
      }
    }
    expect(token_type::right_brace,
           is_public ? "'}' to close public block"
                     : "'}' to close private block");
    return ast::node_id::none;
  }
  if (check(token_type::kw_public)) {
    advance(); // lone `public`
    const auto node = parse_top_level(visibility::public_, true);
    if (node != ast::node_id::none)
      tree_.add_flags(node, ast::flag::is_public);
    return node;
  }
  if (check(token_type::kw_private)) {
    advance(); // lone `private`: the explicit file-private default
    return parse_top_level(visibility::private_, true);
  }
  if (check(token_type::kw_extern) &&
      peek_type(1) == token_type::left_brace) {
    advance(); // 'extern'
    advance(); // '{'
    while (!check(token_type::right_brace) && !at_end()) {
      pending_doc_set_ = false; // block entries never inherit a capture
      const auto inner = parse_extern_fn();
      if (ctx == visibility::public_)
        tree_.add_flags(inner, ast::flag::is_public);
      tree_.add_root(inner);
    }
    expect(token_type::right_brace, "'}' to close extern block");
    return ast::node_id::none;
  }
  if (check(token_type::directive_import))
    return parse_import();
  return parse_decl();
}

std::pair<std::uint32_t, std::uint32_t> parser::take_preceding_doc() {
  std::uint32_t decl_off = UINT32_MAX;
  if (index_ < tokens_.size())
    decl_off = tokens_[index_].offset;
  std::uint32_t prev_end = 0;
  if (index_ > 0) {
    const auto &prev = tokens_[index_ - 1];
    prev_end = prev.offset + prev.length;
  }
  std::uint32_t begin = 0;
  std::uint32_t end = 0;
  bool have_doc = false;
  while (doc_index_ < docs_.size()) {
    const lex::doc_comment &d = docs_[doc_index_];
    if (d.offset < prev_end) {
      ++doc_index_;
      continue;
    }
    if (d.offset + d.length > decl_off)
      break;
    if (!have_doc) {
      begin = d.offset;
      have_doc = true;
    }
    end = d.offset + d.length;
    ++doc_index_;
  }
  return {begin, end};
}

std::pair<std::uint32_t, std::uint32_t> parser::take_pending_doc() {
  if (!pending_doc_set_)
    return take_preceding_doc();
  pending_doc_set_ = false;
  return {pending_doc_begin_, pending_doc_end_};
}

// --- declarations -----------------------------------------------------------

ast::node_id parser::parse_decl() {
  const auto pending = take_preceding_doc();
  pending_doc_begin_ = pending.first;
  pending_doc_end_ = pending.second;
  pending_doc_set_ = true;
  if (check(token_type::kw_func))
    return parse_fn_decl();
  if (check(token_type::kw_extern))
    return parse_extern_decl();
  if (check(token_type::kw_struct))
    return parse_struct_decl();
  if (check(token_type::kw_impl))
    return parse_impl_decl();
  if (check(token_type::kw_error))
    return parse_error_decl();
  if (check(token_type::kw_type))
    return parse_type_alias();
  if (check(token_type::kw_const) || check(token_type::kw_static))
    return parse_const_or_static();
  if (check(token_type::directive_import))
    return parse_import();

  fail("expected a top-level declaration");
}

ast::node_id parser::parse_type_alias() {
  expect(token_type::kw_type, "'type'");
  const auto name = expect(token_type::identifier, "type alias name");
  expect(token_type::equal, "'=' after type alias name");
  const auto target = parse_type();
  expect(token_type::semi_colon, "';' after type alias");
  return tree_.add(ast::node_tag::type_alias, name, target);
}

ast::node_id parser::parse_const_or_static() {
  const bool is_const = check(token_type::kw_const);
  advance();
  const auto name = expect(token_type::identifier, "name");
  ast::node_id type = ast::node_id::none;
  if (match(token_type::colon))
    type = parse_type();
  ast::node_id init = ast::node_id::none;
  if (match(token_type::equal))
    init = parse_expr();
  expect(token_type::semi_colon, "';' after declaration");
  return tree_.add(is_const ? ast::node_tag::const_decl
                            : ast::node_tag::static_decl,
                   name, type, init);
}

ast::node_id parser::parse_error_decl() {
  const auto tok = expect(token_type::kw_error, "'error'");
  expect(token_type::left_brace, "'{' after 'error'");

  const auto mark = scratch_.size();
  while (!check(token_type::right_brace) && !at_end()) {
    const auto name = expect(token_type::identifier, "error name");
    scratch_.push_back(tree_.add(ast::node_tag::error_value, name));
    if (match(token_type::comma)) {
      if (check(token_type::right_brace))
        break;
      continue;
    }
    break;
  }
  expect(token_type::right_brace, "'}' to close error declaration");

  const auto members = tree_.add_range(std::span{scratch_}.subspan(mark));
  scratch_.resize(mark);
  const auto extra = tree_.add_extra(ast::call_extra{members});
  return tree_.add(ast::node_tag::error_decl, tok,
                   static_cast<ast::node_id>(extra));
}

ast::node_id parser::parse_error_value() {
  expect(token_type::kw_error, "'error'");
  expect(token_type::dot, "'.' after 'error'");
  const auto name = expect(token_type::identifier, "error name after '.'");
  return tree_.add(ast::node_tag::error_value, name);
}

ast::node_id parser::parse_import() {
  const auto tok = expect(token_type::directive_import, "'@import'");
  // `error` is a keyword (for `error.X`), but modules may be named `error`.
  auto path_segment = [this]() {
    if (check(token_type::kw_error))
      return tree_.add(ast::node_tag::identifier, advance());
    return tree_.add(ast::node_tag::identifier,
                     expect(token_type::identifier, "module name"));
  };
  const auto mark = scratch_.size();
  scratch_.push_back(path_segment());
  while (check(token_type::dot) && peek_type(1) != token_type::left_brace) {
    advance(); // '.'
    scratch_.push_back(path_segment());
  }
  const auto path = tree_.add_range(std::span{scratch_}.subspan(mark));

  auto selected = tree_.add_range(
      std::span{scratch_}.subspan(scratch_.size()));
  if (match(token_type::dot)) {
    expect(token_type::left_brace, "'{' after '.' for an import list");
    const auto smark = scratch_.size();
    while (!check(token_type::right_brace) && !at_end()) {
      const auto item = expect(token_type::identifier, "imported name");
      scratch_.push_back(tree_.add(ast::node_tag::identifier, item));
      if (match(token_type::comma)) {
        if (check(token_type::right_brace))
          break;
        continue;
      }
      break;
    }
    expect(token_type::right_brace, "'}' to close import list");
    selected = tree_.add_range(std::span{scratch_}.subspan(smark));
    scratch_.resize(smark);
  }
  scratch_.resize(mark);

  const auto extra = tree_.add_extra(ast::import_extra{path, selected});
  // Semicolons are idiomatic but several std modules omit them; accept both.
  match(token_type::semi_colon);
  return tree_.add(ast::node_tag::import, tok,
                   static_cast<ast::node_id>(extra), ast::node_id::none);
}

ast::node_id parser::parse_sizeof() {
  const auto tok = expect(token_type::directive_sizeof, "'@size_of'");
  expect(token_type::left_paren, "'(' after '@size_of'");
  const auto type = parse_type();
  expect(token_type::right_paren, "')' after '@size_of' argument");
  const auto node = tree_.add(ast::node_tag::size_of, tok, type);
  set_height(node, 1 + height_of(type));
  return node;
}

ast::sub_range parser::parse_param_list() {
  expect(token_type::left_paren, "'(' after function name");

  const auto mark = scratch_.size();
  while (!check(token_type::right_paren) && !at_end()) {
    scratch_.push_back(parse_param());
    if (!check(token_type::right_paren))
      expect(token_type::comma, "',' or ')' after parameter");
  }

  expect(token_type::right_paren, "')' after parameters");

  const auto range =
      tree_.add_range(std::span{scratch_}.subspan(mark));
  scratch_.resize(mark);
  return range;
}

ast::node_id parser::parse_fn_decl() {
  const auto [doc_begin, doc_end] = take_pending_doc();
  expect(token_type::kw_func, "'fn'");
  const auto name = expect(token_type::identifier, "function name");
  const auto generics = parse_generic_params();
  const auto params = parse_param_list();

  expect(token_type::colon, "':' before return type");
  const auto return_type = parse_type();
  const auto body = parse_block();

  const auto extra = tree_.add_extra(ast::fn_extra{
      generics, params, return_type, {params.end, params.end}, doc_begin,
      doc_end});
  return tree_.add(ast::node_tag::fn_decl, name,
                   static_cast<ast::node_id>(extra), body);
}

ast::node_id parser::parse_extern_fn() {
  const auto [doc_begin, doc_end] = take_pending_doc();
  expect(token_type::kw_func, "'fn'");
  const auto name = expect(token_type::identifier, "function name");
  const auto params = parse_param_list();

  expect(token_type::colon, "':' before return type");
  const auto return_type = parse_type();
  expect(token_type::semi_colon, "';' after extern declaration");

  const auto extra = tree_.add_extra(ast::fn_extra{
      {params.start, params.start}, params, return_type,
      {params.end, params.end}, doc_begin, doc_end});
  return tree_.add(ast::node_tag::extern_fn, name,
                   static_cast<ast::node_id>(extra), ast::node_id::none);
}

ast::node_id parser::parse_extern_decl() {
  expect(token_type::kw_extern, "'extern'");
  return parse_extern_fn();
}

ast::node_id parser::parse_struct_decl() {
  const auto [doc_begin, doc_end] = take_pending_doc();
  expect(token_type::kw_struct, "'struct'");
  const auto name = expect(token_type::identifier, "struct name");
  const auto generics = parse_generic_params();
  expect(token_type::left_brace, "'{' after struct name");

  const auto mark = scratch_.size();
  while (!check(token_type::right_brace) && !at_end())
    scratch_.push_back(parse_field());
  expect(token_type::right_brace, "'}' to close struct");

  const auto fields = tree_.add_range(std::span{scratch_}.subspan(mark));
  scratch_.resize(mark);

  const auto empty =
      tree_.add_range(std::span{scratch_}.subspan(scratch_.size()));
  const auto extra = tree_.add_extra(
      ast::struct_extra{generics, fields, empty, doc_begin, doc_end});
  return tree_.add(ast::node_tag::struct_decl, name,
                   static_cast<ast::node_id>(extra));
}

ast::sub_range parser::parse_generic_params() {
  const auto mark = scratch_.size();
  if (!check(token_type::less))
    return tree_.add_range(std::span{scratch_}.subspan(mark));

  advance(); // '<'
  while (true) {
    const auto name = expect(token_type::identifier, "generic parameter name");
    scratch_.push_back(tree_.add(ast::node_tag::generic_param, name));
    if (match(token_type::comma))
      continue;
    break;
  }
  expect(token_type::greater, "'>' after generic parameters");

  const auto range = tree_.add_range(std::span{scratch_}.subspan(mark));
  scratch_.resize(mark);
  return range;
}

ast::node_id parser::parse_field() {
  const auto name = expect(token_type::identifier, "field name");
  expect(token_type::colon, "':' after field name");
  const auto type = parse_type();
  expect(token_type::semi_colon, "';' after field");
  return tree_.add(ast::node_tag::field_decl, name, type);
}

ast::node_id parser::parse_impl_decl() {
  (void)take_pending_doc(); // impls carry no doc fields in v1
  const auto impl_tok = expect(token_type::kw_impl, "'impl'");
  const auto generics = parse_generic_params();
  const auto target = parse_type();
  expect(token_type::left_brace, "'{' after impl target");

  const auto mark = scratch_.size();
  while (!check(token_type::right_brace) && !at_end()) {
    // Methods group under `public { ... }` (or `private { ... }`); the
    // sub-block stamps flag::is_public on its methods (bare methods and
    // `private {}` methods stay file-private). Nesting a visibility
    // block inside a sub-block fails in parse_method_decl ("expected
    // 'fn'"), matching the top-level nesting rule.
    if ((check(token_type::kw_public) || check(token_type::kw_private)) &&
        peek_type(1) == token_type::left_brace) {
      const bool is_public = check(token_type::kw_public);
      advance(); // 'public' / 'private'
      advance(); // '{'
      while (!check(token_type::right_brace) && !at_end()) {
        const auto method = parse_method_decl();
        if (is_public)
          tree_.add_flags(method, ast::flag::is_public);
        scratch_.push_back(method);
      }
      expect(token_type::right_brace, is_public ? "'}' to close public block"
                                                : "'}' to close private block");
      continue;
    }
    scratch_.push_back(parse_method_decl());
  }
  expect(token_type::right_brace, "'}' to close impl");

  const auto methods = tree_.add_range(std::span{scratch_}.subspan(mark));
  scratch_.resize(mark);

  const auto extra =
      tree_.add_extra(ast::impl_extra{generics, target, methods});
  return tree_.add(ast::node_tag::impl_decl, impl_tok,
                   static_cast<ast::node_id>(extra), ast::node_id::none);
}

ast::node_id parser::parse_method_decl() {
  const auto [doc_begin, doc_end] = take_pending_doc();
  expect(token_type::kw_func, "'fn'");
  const auto name = expect(token_type::identifier, "method name");
  const auto generics = parse_generic_params();

  expect(token_type::left_paren, "'(' after method name");
  const auto mark = scratch_.size();
  while (!check(token_type::right_paren) && !at_end()) {
    scratch_.push_back(parse_method_param());
    if (!check(token_type::right_paren))
      expect(token_type::comma, "',' or ')' after parameter");
  }
  expect(token_type::right_paren, "')' after parameters");
  const auto params = tree_.add_range(std::span{scratch_}.subspan(mark));
  scratch_.resize(mark);

  expect(token_type::colon, "':' before return type");
  const auto return_type = parse_type();
  const auto body = parse_block();

  const auto extra = tree_.add_extra(ast::fn_extra{
      generics, params, return_type, {params.end, params.end}, doc_begin,
      doc_end});
  return tree_.add(ast::node_tag::fn_decl, name,
                   static_cast<ast::node_id>(extra), body);
}

ast::node_id parser::parse_method_param() {
  // Std style is `name: Type`; a bare identifier declares the receiver
  // (`self`) and is validated during sema.
  if (check(token_type::identifier) &&
      peek_type(1) == token_type::colon) {
    const auto name = advance();
    advance(); // ':'
    const auto type = parse_type();
    return tree_.add(ast::node_tag::param, name, type);
  }
  if (check(token_type::identifier)) {
    const auto name = advance();
    return tree_.add(ast::node_tag::self_param, name);
  }
  fail("expected a parameter");
}

ast::node_id parser::parse_param() {
  // New style `name: Type` reads unambiguously (the colon decides);
  // otherwise fall back to legacy `Type name`.
  if (check(token_type::identifier) && peek_type(1) == token_type::colon) {
    const auto name = advance();
    advance(); // ':'
    const auto type = parse_type();
    return tree_.add(ast::node_tag::param, name, type);
  }
  const auto type = parse_type();
  const auto name = expect(token_type::identifier, "parameter name");
  return tree_.add(ast::node_tag::param, name, type);
}

ast::node_id parser::parse_type() {
  const depth_guard guard{*this};
  (void)guard;
  if (check(token_type::question)) {
    const auto tok = advance();
    const auto inner = parse_type();
    const auto node = tree_.add(ast::node_tag::type_optional, tok, inner);
    set_height(node, 1 + height_of(inner));
    return node;
  }

  if (check(token_type::bang)) {
    const auto tok = advance();
    const auto inner = parse_type();
    const auto node = tree_.add(ast::node_tag::type_error_union, tok, inner);
    set_height(node, 1 + height_of(inner));
    return node;
  }

  if (check(token_type::star)) {
    const auto star = advance();
    const auto inner = parse_type();
    const auto node = tree_.add(ast::node_tag::type_pointer, star, inner);
    set_height(node, 1 + height_of(inner));
    return node;
  }

  const auto name = check(token_type::kw_error)
                          ? advance()
                          : expect(token_type::identifier, "a type name");
  ast::node_id base = tree_.add(ast::node_tag::type_name, name);

  if (check(token_type::less)) {
    const auto angle = advance();
    const auto mark = scratch_.size();
    while (true) {
      scratch_.push_back(parse_type());
      if (match(token_type::comma))
        continue;
      break;
    }
    expect(token_type::greater, "'>' after generic arguments");

    const auto args = tree_.add_range(std::span{scratch_}.subspan(mark));
    const auto arg_height =
        max_height(std::span{scratch_}.subspan(mark));
    scratch_.resize(mark);
    const auto holder =
        tree_.add(ast::node_tag::type_args, angle, args.start, args.end);
    set_height(holder, 1 + arg_height);
    const auto generic =
        tree_.add(ast::node_tag::type_generic, angle, base, holder);
    set_height(generic,
               1 + std::max(height_of(base), height_of(holder)));
    base = generic;
  }

  // Postfix declarators. `T*` is canonical (matches the std library);
  // a prefix `*T` is also accepted for older code.
  while (true) {
    if (check(token_type::star)) {
      const auto star = advance();
      const auto node = tree_.add(ast::node_tag::type_pointer, star, base);
      set_height(node, 1 + height_of(base));
      base = node;
    } else if (check(token_type::left_bracket)) {
      const auto bracket = advance();
      const auto len = expect(token_type::integer_literal, "array length");
      const auto len_node = tree_.add(ast::node_tag::int_literal, len);
      expect(token_type::right_bracket, "']' after array length");
      const auto node =
          tree_.add(ast::node_tag::type_array, bracket, base, len_node);
      set_height(node, 1 + height_of(base));
      base = node;
    } else {
      break;
    }
  }

  return base;
}

// --- statements -------------------------------------------------------------

ast::node_id parser::parse_block() {
  const depth_guard guard{*this};
  (void)guard;
  const auto brace = expect(token_type::left_brace, "'{'");

  const auto mark = scratch_.size();
  while (!check(token_type::right_brace) && !at_end())
    scratch_.push_back(parse_stmt());
  expect(token_type::right_brace, "'}' to close block");

  const auto [start, end] = tree_.add_range(std::span{scratch_}.subspan(mark));
  scratch_.resize(mark);

  return tree_.add(ast::node_tag::block, brace, start, end);
}

ast::node_id parser::parse_body_or_stmt(ast::token_id tok) {
  if (check(token_type::left_brace))
    return parse_block();
  // Braceless single-statement body, wrapped in a synthetic block.
  const auto stmt = parse_stmt();
  const auto range = tree_.add_range(std::span{&stmt, 1});
  return tree_.add(ast::node_tag::block, tok, range.start, range.end);
}

bool parser::starts_declaration() const noexcept {
  if (check(token_type::kw_const) || check(token_type::kw_let))
    return true;

  std::uint32_t i = 0;
  // Leading `!`, `?` and `*` are type prefixes here (`!x;` still parses
  // as an expression: after the prefixes we require type + name).
  while (peek_type(i) == token_type::bang ||
         peek_type(i) == token_type::question ||
         peek_type(i) == token_type::star)
    ++i;

  if (peek_type(i) != token_type::identifier)
    return false;
  ++i;

  // A generic-applied type (`V<i32> v`) reads as comparisons without
  // skipping the balanced `<...>` first.
  if (peek_type(i) == token_type::less) {
    int depth = 0;
    while (true) {
      const token_type t = peek_type(i);
      if (t == token_type::eof)
        return false;
      if (t == token_type::less) {
        ++depth;
      } else if (t == token_type::greater) {
        --depth;
        if (depth == 0) {
          ++i;
          break;
        }
      }
      ++i;
    }
  }

  // Postfix `*` and `[N]` belong to the type here (`i32* p`, `u8[4]* q`).
  // A `[N]` can only be an array type (index expressions do not exist,
  // so `buf[0]` can never start an expression statement either way).
  // Skipping `*` reads a statement-start `a * b;` as a declaration of
  // `b`; a bare multiplication statement has no effect to preserve.
  while (true) {
    if (peek_type(i) == token_type::star) {
      ++i;
      continue;
    }
    if (peek_type(i) == token_type::left_bracket) {
      ++i;
      if (peek_type(i) != token_type::integer_literal)
        return false;
      ++i;
      if (peek_type(i) != token_type::right_bracket)
        return false;
      ++i;
      continue;
    }
    break;
  }
  return peek_type(i) == token_type::identifier;
}

ast::node_id parser::parse_stmt() {
  if (starts_declaration()) {
    const auto decl = parse_local_decl();
    expect(token_type::semi_colon, "';' after declaration");
    return decl;
  }

  switch (peek_type()) {
  case token_type::kw_if:
    return parse_if();
  case token_type::kw_while:
    return parse_while();
  case token_type::kw_for:
    return parse_for();
  case token_type::left_brace:
    return parse_block();
  case token_type::kw_return: {
    const auto ret = parse_return();
    expect(token_type::semi_colon, "';' after return");
    return ret;
  }
  case token_type::kw_break: {
    const auto tok = advance();
    expect(token_type::semi_colon, "';' after break");
    return tree_.add(ast::node_tag::break_stmt, tok);
  }
  case token_type::kw_continue: {
    const auto tok = advance();
    expect(token_type::semi_colon, "';' after continue");
    return tree_.add(ast::node_tag::continue_stmt, tok);
  }
  case token_type::kw_defer: {
    const auto tok = advance();
    const auto expr = parse_expr();
    expect(token_type::semi_colon, "';' after defer");
    return tree_.add(ast::node_tag::defer_stmt, tok, expr);
  }
  case token_type::kw_errdefer: {
    const auto tok = advance();
    const auto expr = parse_expr();
    expect(token_type::semi_colon, "';' after errdefer");
    return tree_.add(ast::node_tag::errdefer_stmt, tok, expr);
  }
  default:
    break;
  }

  const auto stmt = parse_assign_or_expr_stmt();
  expect(token_type::semi_colon, "';' after statement");
  return stmt;
}

bool parser::is_type_start_token(std::uint32_t i) const noexcept {
  switch (peek_type(i)) {
  case token_type::star:
  case token_type::question:
  case token_type::bang:
  case token_type::kw_error:
    return true;
  case token_type::identifier: {
    if (source_text_.empty())
      return true; // no spelling available: preserve legacy acceptance
    const auto &tok = peek(i);
    if (tok.offset >= source_text_.size() ||
        tok.length > source_text_.size() - tok.offset)
      return true;
    const std::string_view word =
        source_text_.substr(tok.offset, tok.length);
    if (word.empty())
      return true;
    const char first = word.front();
    if (first >= 'A' && first <= 'Z')
      return true;
    // Builtin type names are the lowercase type spellings.
    return word == "void" || word == "bool" || word == "i8" ||
           word == "i16" || word == "i32" || word == "i64" ||
           word == "i128" || word == "isize" || word == "u8" ||
           word == "u16" || word == "u32" || word == "u64" ||
           word == "u128" || word == "usize" || word == "f32" ||
           word == "f64";
  }
  default:
    return false;
  }
}

std::optional<std::uint32_t> parser::scan_generic_end(
    std::uint32_t i, bool require_type_start) const noexcept {
  if (peek_type(i) != token_type::less)
    return std::nullopt;
  // The first type argument must start like a type: a capitalized or
  // builtin identifier, or a `*`/`?`/`!` prefix. Anything else makes
  // the `<...>` a comparison (`a < b > (c)`, not a generic call).
  // Callers that require `.` or `{` after the closing `>` cannot be
  // looking at a comparison, so they skip this check (lowercase type
  // names like `string_view` are common in the stdlib).
  if (require_type_start && !is_type_start_token(i + 1))
    return std::nullopt;
  int depth = 0;
  while (true) {
    const token_type t = peek_type(i);
    switch (t) {
    case token_type::less:
      ++depth;
      break;
    case token_type::greater:
      --depth;
      if (depth == 0)
        return i + 1;
      break;
    case token_type::identifier:
    case token_type::kw_error:
    case token_type::comma:
    case token_type::star:
    case token_type::question:
    case token_type::bang:
    case token_type::left_bracket:
    case token_type::right_bracket:
    case token_type::integer_literal:
      break;
    default:
      return std::nullopt;
    }
    ++i;
  }
}

bool parser::starts_struct_literal() const noexcept {
  if (!check(token_type::identifier))
    return false;

  const auto after = scan_generic_end(1, false);
  const std::uint32_t i = after.value_or(1);
  if (peek_type(i) != token_type::left_brace)
    return false;
  // An empty literal `E { }` counts everywhere except a bare condition,
  // where `{ }` is the body (`if ready { }`).
  if (peek_type(i + 1) == token_type::right_brace)
    return !in_condition_;
  // A non-empty literal body always starts with `field:`; this keeps
  // conditions like `if ready { ... }` from parsing as struct literals.
  return peek_type(i + 1) == token_type::identifier &&
         peek_type(i + 2) == token_type::colon;
}

ast::node_id parser::parse_struct_literal() {
  const auto name = check(token_type::kw_error)
                          ? advance()
                          : expect(token_type::identifier, "a type name");
  ast::node_id base = tree_.add(ast::node_tag::type_name, name);

  if (check(token_type::less)) {
    const auto angle = advance();
    const auto mark = scratch_.size();
    while (true) {
      scratch_.push_back(parse_type());
      if (match(token_type::comma))
        continue;
      break;
    }
    expect(token_type::greater, "'>' after generic arguments");

    const auto args = tree_.add_range(std::span{scratch_}.subspan(mark));
    const auto arg_height =
        max_height(std::span{scratch_}.subspan(mark));
    scratch_.resize(mark);
    const auto holder =
        tree_.add(ast::node_tag::type_args, angle, args.start, args.end);
    set_height(holder, 1 + arg_height);
    const auto generic =
        tree_.add(ast::node_tag::type_generic, angle, base, holder);
    set_height(generic,
               1 + std::max(height_of(base), height_of(holder)));
    base = generic;
  }

  const auto brace = expect(token_type::left_brace, "'{' for struct literal");

  const auto mark = scratch_.size();
  while (!check(token_type::right_brace) && !at_end()) {
    const auto field = expect(token_type::identifier, "field name");
    expect(token_type::colon, "':' after field name");
    const auto value = parse_expr();
    const auto init = tree_.add(ast::node_tag::field_init, field, value);
    set_height(init, 1 + height_of(value));
    scratch_.push_back(init);
    if (match(token_type::comma)) {
      if (check(token_type::right_brace))
        break;
      continue;
    }
    break;
  }
  expect(token_type::right_brace, "'}' to close struct literal");

  const auto inits = tree_.add_range(std::span{scratch_}.subspan(mark));
  const auto init_height =
      max_height(std::span{scratch_}.subspan(mark));
  scratch_.resize(mark);
  const auto extra = tree_.add_extra(ast::call_extra{inits});
  const auto node = tree_.add(ast::node_tag::struct_literal, brace, base,
                              static_cast<ast::node_id>(extra));
  set_height(node, 1 + std::max(height_of(base), init_height));
  return node;
}

ast::node_id parser::parse_local_decl() {
  if (match(token_type::kw_let)) {
    const auto name = expect(token_type::identifier, "variable name");
    ast::node_id type = ast::node_id::none;
    if (match(token_type::colon))
      type = parse_type();
    ast::node_id init = ast::node_id::none;
    if (match(token_type::equal))
      init = parse_expr();
    return tree_.add(ast::node_tag::let_decl, name, type, init);
  }

  const bool is_const = match(token_type::kw_const);
  const auto type = parse_type();
  const auto name = expect(token_type::identifier, "variable name");

  ast::node_id init = ast::node_id::none;
  if (match(token_type::equal))
    init = parse_expr();

  return tree_.add(is_const ? ast::node_tag::const_decl
                            : ast::node_tag::var_decl,
                   name, type, init);
}

ast::node_id parser::parse_assign_or_expr_stmt() {
  const auto target = parse_expr();

  if (!is_assignment(peek_type()))
    return tree_.add(ast::node_tag::expr_stmt, here(), target);

  const auto tag = tree_[target].tag;
  if (tag != ast::node_tag::identifier &&
      tag != ast::node_tag::field_access && tag != ast::node_tag::index &&
      tag != ast::node_tag::deref)
    fail("left-hand side of assignment is not assignable");

  const auto compound = compound_assign_op(peek_type());
  const auto op = advance();
  const auto value = parse_expr();

  if (!compound)
    return tree_.add(ast::node_tag::assign, op, target, value);

  if (tag == ast::node_tag::field_access ||
      tag == ast::node_tag::index || tag == ast::node_tag::deref) {
    // Reuse the target for the read: the tree is only ever read
    // by later stages, never mutated, so sharing the node is safe.
    const auto combined = tree_.add(*compound, op, target, value);
    return tree_.add(ast::node_tag::assign, op, target, combined);
  }

  const auto target_token = tree_[target].main_token;
  const auto reread = tree_.add(ast::node_tag::identifier, target_token);
  const auto combined = tree_.add(*compound, op, reread, value);
  return tree_.add(ast::node_tag::assign, op, target, combined);
}

ast::node_id parser::parse_condition() {
  // A leading '(' opens a delimited condition: `if (a && b) ...`.
  // Without this, `if (a) *p = 1;` parses `(a) * p` as multiplication
  // and leaves `= 1` dangling. Conditions that start with '(' must
  // parenthesize the whole condition (use `if ((a) * b)` for `(a)*b`).
  if (check(token_type::left_paren)) {
    advance(); // '('
    // Parenthesized, the condition is delimited by ')', so `{ }` inside
    // cannot be a body: empty struct literals are unambiguous there.
    const bool saved = in_condition_;
    in_condition_ = false;
    const auto inner = parse_expr();
    in_condition_ = saved;
    expect(token_type::right_paren, "')' after condition");
    return inner;
  }
  const bool saved = in_condition_;
  in_condition_ = true;
  const auto inner = parse_expr();
  in_condition_ = saved;
  return inner;
}

ast::node_id parser::parse_if() {
  const depth_guard guard{*this};
  (void)guard;
  const auto tok = expect(token_type::kw_if, "'if'");
  const auto condition = parse_condition();

  ast::token_id capture = ast::token_id::none;
  if (check(token_type::pipe)) {
    advance(); // '|'
    capture = expect(token_type::identifier, "capture name after '|'");
    if (match(token_type::comma))
      fail("multiple captures are not supported yet");
    expect(token_type::pipe, "'|' to close capture");
  }

  const auto then_block = parse_body_or_stmt(tok);

  if (!match(token_type::kw_else)) {
    if (capture == ast::token_id::none)
      return tree_.add(ast::node_tag::if_simple, tok, condition, then_block);
    const auto extra_no_else = tree_.add_extra(
        ast::if_extra{capture, then_block, ast::node_id::none});
    return tree_.add(ast::node_tag::if_full, tok, condition,
                     static_cast<ast::node_id>(extra_no_else));
  }

  const auto else_branch =
      check(token_type::kw_if) ? parse_if() : parse_body_or_stmt(tok);

  const auto extra =
      tree_.add_extra(ast::if_extra{capture, then_block, else_branch});
  return tree_.add(ast::node_tag::if_full, tok, condition,
                   static_cast<ast::node_id>(extra));
}

ast::node_id parser::parse_while() {
  const depth_guard guard{*this};
  (void)guard;
  const auto tok = expect(token_type::kw_while, "'while'");
  const auto condition = parse_condition();
  // `while (opt) |v| { ... }` drains optionals; mirrors `if-let`.
  if (check(token_type::pipe)) {
    advance(); // '|'
    const auto capture = expect(token_type::identifier, "capture name after '|'");
    expect(token_type::pipe, "'|' to close capture");
    const auto body = parse_body_or_stmt(tok);
    const auto extra = tree_.add_extra(ast::while_extra{capture, body});
    return tree_.add(ast::node_tag::while_let, tok, condition,
                     static_cast<ast::node_id>(extra));
  }
  const auto body = parse_body_or_stmt(tok);
  return tree_.add(ast::node_tag::while_stmt, tok, condition, body);
}

ast::node_id parser::parse_for() {
  const depth_guard guard{*this};
  (void)guard;
  const auto tok = expect(token_type::kw_for, "'for'");

  ast::node_id init = ast::node_id::none;
  if (starts_declaration()) {
    init = parse_local_decl();
    expect(token_type::semi_colon, "';' after for-loop initializer");
  } else {
    init = parse_assign_or_expr_stmt();
    expect(token_type::semi_colon, "';' after for-loop initializer");
  }

  const auto condition = parse_expr();
  expect(token_type::semi_colon, "';' after for-loop condition");

  const auto step = parse_assign_or_expr_stmt();
  const auto body = parse_body_or_stmt(tok);

  const auto extra =
      tree_.add_extra(ast::for_extra{condition, step, body});
  return tree_.add(ast::node_tag::for_stmt, tok, init,
                   static_cast<ast::node_id>(extra));
}

ast::node_id parser::parse_return() {
  const auto tok = expect(token_type::kw_return, "'return'");

  ast::node_id value = ast::node_id::none;
  if (!check(token_type::semi_colon))
    value = parse_expr();

  const auto node = tree_.add(ast::node_tag::return_stmt, tok, value);
  set_height(node, 1 + height_of(value));
  return node;
}

// --- expressions ------------------------------------------------------------

ast::node_id parser::parse_expr() { return parse_binary(0); }

ast::node_id parser::parse_cast() {
  ast::node_id expr = parse_unary();
  while (check(token_type::kw_as)) {
    const auto as = advance();
    const auto type = parse_type();
    const auto node = tree_.add(ast::node_tag::cast, as, expr, type);
    set_height(node,
               1 + std::max(height_of(expr), height_of(type)));
    expr = node;
  }
  return expr;
}

ast::node_id parser::parse_binary(int min_precedence) {
  const depth_guard guard{*this};
  (void)guard;
  ast::node_id lhs = parse_cast();

  while (true) {
    const auto op = binary_op_for(peek_type());
    if (!op || op->precedence < min_precedence)
      return lhs;

    const auto op_token = advance();
    // `??` chains right: `a ?? b ?? c` reads as `a ?? (b ?? c)`.
    const int next_min = op->kind == ast::node_tag::coalesce
                             ? op->precedence
                             : op->precedence + 1;
    ast::node_id rhs = ast::node_id::none;
    if (op->kind == ast::node_tag::coalesce &&
        (check(token_type::kw_return) || check(token_type::kw_break) ||
         check(token_type::kw_continue)))
      rhs = parse_jump_operand();
    else
      rhs = parse_binary(next_min);
    const auto node = tree_.add(op->kind, op_token, lhs, rhs);
    set_height(node, 1 + std::max(height_of(lhs), height_of(rhs)));
    lhs = node;
  }
}

ast::node_id parser::parse_jump_operand() {
  if (check(token_type::kw_return)) {
    const auto tok = advance();
    ast::node_id value = ast::node_id::none;
    if (!check(token_type::semi_colon) && !check(token_type::right_paren) &&
        !check(token_type::right_brace) && !check(token_type::comma) &&
        !at_end())
      value = parse_expr();
    const auto node = tree_.add(ast::node_tag::return_stmt, tok, value);
    set_height(node, 1 + height_of(value));
    return node;
  }
  if (check(token_type::kw_break)) {
    const auto tok = advance();
    return tree_.add(ast::node_tag::break_stmt, tok);
  }
  const auto tok = expect(token_type::kw_continue, "'continue'");
  return tree_.add(ast::node_tag::continue_stmt, tok);
}

ast::node_id parser::parse_unary() {
  const depth_guard guard{*this};
  (void)guard;
  if (check(token_type::kw_try)) {
    const auto tok = advance();
    const auto inner = parse_unary();
    const auto node = tree_.add(ast::node_tag::try_expr, tok, inner);
    set_height(node, 1 + height_of(inner));
    return node;
  }

  if (check(token_type::bang)) {
    const auto tok = advance();
    const auto inner = parse_unary();
    const auto node = tree_.add(ast::node_tag::logical_not, tok, inner);
    set_height(node, 1 + height_of(inner));
    return node;
  }

  if (check(token_type::minus)) {
    const auto tok = advance();
    const auto inner = parse_unary();
    const auto node = tree_.add(ast::node_tag::neg, tok, inner);
    set_height(node, 1 + height_of(inner));
    return node;
  }

  if (check(token_type::star)) {
    const auto tok = advance();
    const auto inner = parse_unary();
    const auto node = tree_.add(ast::node_tag::deref, tok, inner);
    set_height(node, 1 + height_of(inner));
    return node;
  }

  if (check(token_type::ampersand)) {
    const auto tok = advance();
    const auto inner = parse_unary();
    const auto node = tree_.add(ast::node_tag::address_of, tok, inner);
    set_height(node, 1 + height_of(inner));
    return node;
  }

  return parse_postfix();
}

ast::node_id parser::parse_postfix() {
  ast::node_id expr = parse_primary();
  bool fresh_ident = tree_.tag(expr) == ast::node_tag::identifier;
  while (true) {
    if (check(token_type::left_paren)) {
      expr = parse_call(expr);
      fresh_ident = false;
      continue;
    }
    // Generic call: `f<T>(...)` or `mod.f<T>(...)`. The `<...>` must be
    // valid type arguments followed by '(' so `a < b > (c)` as a comparison
    // does not misparse when the angle holds non-type tokens.
    if ((fresh_ident || tree_.tag(expr) == ast::node_tag::field_access) &&
        check(token_type::less)) {
      if (const auto after = scan_generic_end(0);
          after.has_value() && peek_type(*after) == token_type::left_paren) {
        advance(); // '<'
        const auto tmark = scratch_.size();
        while (true) {
          scratch_.push_back(parse_type());
          if (match(token_type::comma))
            continue;
          break;
        }
        expect(token_type::greater, "'>' after generic arguments");
        const auto targs =
            tree_.add_range(std::span{scratch_}.subspan(tmark));
        const auto targ_height =
            max_height(std::span{scratch_}.subspan(tmark));
        scratch_.resize(tmark);
        const auto paren = expect(token_type::left_paren, "'('");
        const auto amark = scratch_.size();
        while (!check(token_type::right_paren) && !at_end()) {
          scratch_.push_back(parse_expr());
          if (!check(token_type::right_paren))
            expect(token_type::comma, "',' or ')' in argument list");
        }
        expect(token_type::right_paren, "')' after arguments");
        const auto args = tree_.add_range(std::span{scratch_}.subspan(amark));
        const auto arg_height =
            max_height(std::span{scratch_}.subspan(amark));
        scratch_.resize(amark);
        const auto extra = tree_.add_extra(
            ast::generic_call_extra{targs, args});
        const auto node = tree_.add(ast::node_tag::generic_call, paren, expr,
                                   static_cast<ast::node_id>(extra));
        set_height(node,
                   1 + std::max({height_of(expr), targ_height, arg_height}));
        expr = node;
        fresh_ident = false;
        continue;
      }
    }
    // A `Name<...>.` prefix is a static (type) base, not a comparison:
    // `V<T>.new()` must not parse as `V < T`.
    if (fresh_ident && check(token_type::less)) {
      if (const auto after = scan_generic_end(0, false);
          after.has_value() && peek_type(*after) == token_type::dot) {
        const auto name_tok = tree_.main_token(expr);
        ast::node_id base = tree_.add(ast::node_tag::type_name, name_tok);
        advance(); // '<'
        const auto mark = scratch_.size();
        while (true) {
          scratch_.push_back(parse_type());
          if (match(token_type::comma))
            continue;
          break;
        }
        expect(token_type::greater, "'>' after generic arguments");
        const auto args = tree_.add_range(std::span{scratch_}.subspan(mark));
        const auto arg_height =
            max_height(std::span{scratch_}.subspan(mark));
        scratch_.resize(mark);
        const auto holder = tree_.add(ast::node_tag::type_args, name_tok,
                                      args.start, args.end);
        set_height(holder, 1 + arg_height);
        const auto generic =
            tree_.add(ast::node_tag::type_generic, name_tok, base, holder);
        set_height(generic,
                   1 + std::max(height_of(base), height_of(holder)));
        expr = generic;
        fresh_ident = false;
        continue;
      }
    }
    fresh_ident = false;
    if (check(token_type::dot)) {
      advance(); // '.'
      const auto field =
          expect(token_type::identifier, "field name after '.'");
      const auto node = tree_.add(ast::node_tag::field_access, field, expr);
      set_height(node, 1 + height_of(expr));
      expr = node;
      continue;
    }
    if (check(token_type::left_bracket)) {
      const auto bracket = advance();
      const auto index = parse_expr();
      expect(token_type::right_bracket, "']' after index");
      const auto node = tree_.add(ast::node_tag::index, bracket, expr, index);
      set_height(node,
                 1 + std::max(height_of(expr), height_of(index)));
      expr = node;
      continue;
    }
    break;
  }

  return expr;
}

ast::node_id parser::parse_call(ast::node_id callee) {
  const auto paren = expect(token_type::left_paren, "'('");

  const auto mark = scratch_.size();
  while (!check(token_type::right_paren) && !at_end()) {
    scratch_.push_back(parse_expr());
    if (!check(token_type::right_paren))
      expect(token_type::comma, "',' or ')' in argument list");
  }
  expect(token_type::right_paren, "')' after arguments");

  const auto [start, end] = tree_.add_range(std::span{scratch_}.subspan(mark));
  const auto arg_height =
      max_height(std::span{scratch_}.subspan(mark));
  scratch_.resize(mark);

  const auto extra = tree_.add_extra(ast::call_extra{start, end});
  const auto node = tree_.add(ast::node_tag::call, paren, callee,
                              static_cast<ast::node_id>(extra));
  set_height(node, 1 + std::max(height_of(callee), arg_height));
  return node;
}

ast::node_id parser::parse_primary() {
  switch (peek_type()) {
  case token_type::integer_literal:
    return tree_.add(ast::node_tag::int_literal, advance());
  case token_type::float_literal:
    return tree_.add(ast::node_tag::float_literal, advance());
  case token_type::string_literal:
    return tree_.add(ast::node_tag::string_literal, advance());
  case token_type::char_literal:
    return tree_.add(ast::node_tag::char_literal, advance());
  case token_type::boolean_literal_true:
  case token_type::boolean_literal_false:
    return tree_.add(ast::node_tag::bool_literal, advance());
  case token_type::none_literal:
    return tree_.add(ast::node_tag::none_literal, advance());
  case token_type::identifier:
    if (starts_struct_literal())
      return parse_struct_literal();
    return tree_.add(ast::node_tag::identifier, advance());
  case token_type::kw_error:
    return parse_error_value();
  case token_type::directive_sizeof:
    return parse_sizeof();
  case token_type::left_paren: {
    advance();
    const auto inner = parse_expr();
    expect(token_type::right_paren, "')' after expression");
    return inner;
  }

  default:
    fail("expected an expression");
  }
}

} // namespace pit::parse
