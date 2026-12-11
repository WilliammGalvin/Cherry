#pragma once

#include <common/lexing/token.hpp>
#include <pit/ast/tree.hpp>
#include <pit/lex/lexer.hpp>
#include <pit/lex/token_type.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pit::parse {

struct parse_error {
  std::string message;
  std::uint32_t offset{0};
  std::uint32_t line{1};
  std::uint32_t column{1};

  std::string to_str() const;
};

using parse_result = std::expected<ast::tree, parse_error>;

class parser {
public:
  using token_type = lex::token_type;

  explicit parser(std::span<const common::lexing::token> tokens,
                  std::string_view source_text = {},
                  std::span<const lex::doc_comment> docs = {}) noexcept
      : tokens_(tokens), source_text_(source_text), docs_(docs) {}

  parse_result parse();

private:
  struct error_signal {
    parse_error error;
  };

  // Recursion budget shared by the expression/type/block parsers: a
  // single counter keeps deeply nested input a located parse error
  // instead of a stack overflow.
  static constexpr std::uint32_t kMaxDepth = 512;

  struct depth_guard {
    explicit depth_guard(parser &self) : self_(self) {
      if (++self_.depth_ > kMaxDepth)
        self_.fail("maximum nesting depth exceeded");
    }
    ~depth_guard() { --self_.depth_; }
    depth_guard(const depth_guard &) = delete;
    depth_guard &operator=(const depth_guard &) = delete;
    parser &self_;
  };

  std::span<const common::lexing::token> tokens_;
  std::string_view source_text_{};
  // Lexer doc-comment sidecar (source order); consumed via doc_index_.
  std::span<const lex::doc_comment> docs_{};
  std::size_t doc_index_{0};
  // Doc range captured by parse_decl dispatch for the decl being parsed.
  std::uint32_t pending_doc_begin_{0};
  std::uint32_t pending_doc_end_{0};
  bool pending_doc_set_{false};
  ast::tree tree_;
  std::uint32_t index_{0};
  std::uint32_t depth_{0};

  // Height (longest downward path, in nodes) of the expression/type
  // subtree rooted at each node id; 0 for leaves and for nodes outside
  // those subtrees. Loop-built chains (binary left-hand sides, postfix
  // accesses/calls, casts, type postfix declarators) add tree depth
  // without parser recursion, so the recursion budget above cannot see
  // them; recording heights at node creation bounds every such spine
  // to kMaxDepth, with segments summing along a spine (e.g. nested
  // parenthesized postfix chains).
  std::vector<std::uint32_t> heights_;

  std::uint32_t height_of(ast::node_id id);
  std::uint32_t max_height(std::span<const ast::node_id> ids);
  // Records `height` for `id`, failing with the shared depth message
  // when it exceeds the budget.
  void set_height(ast::node_id id, std::uint32_t height);

  // Consumes the contiguous doc-comment group immediately preceding the
  // current token (no emitted token between group and decl), returning
  // its [begin, end) byte range, or {0, 0} when there is none.
  std::pair<std::uint32_t, std::uint32_t> take_preceding_doc();
  // Pending doc captured by parse_decl dispatch, consumed by the decl
  // parsers that record docs (fn/extern/struct/method).
  std::pair<std::uint32_t, std::uint32_t> take_pending_doc();

  std::vector<ast::node_id> scratch_;

  // File-scope visibility blocks. Each file gets at most one `public {}`
  // and one `private {}`; duplicates are a parse error.
  bool saw_public_block_{false};
  bool saw_private_block_{false};

  // True while parsing a bare (unparenthesized) condition: an empty
  // `E { }` there is a body block, not a struct literal.
  bool in_condition_{false};

  // --- token access -------------------------------------------------------
  const common::lexing::token &peek(std::uint32_t ahead = 0) const noexcept;
  token_type peek_type(std::uint32_t ahead = 0) const noexcept;
  ast::token_id here() const noexcept;
  bool at_end() const noexcept;

  bool check(token_type type) const noexcept;
  ast::token_id advance() noexcept;
  bool match(token_type type) noexcept;
  ast::token_id expect(token_type type, std::string_view what);

  [[noreturn]] void fail(std::string message) const;

  // --- declarations -------------------------------------------------------
  ast::node_id parse_decl();
  // Visibility context threaded through top-level parsing: `none` at file
  // scope, otherwise the enclosing `public {}`/`private {}` block (or a
  // lone prefix, which behaves like a one-declaration block). A second
  // visibility marker in a non-`none` context is a parse error.
  enum class visibility { none, public_, private_ };
  ast::node_id parse_top_level(visibility ctx = visibility::none,
                               bool prefixed = false);
  ast::node_id parse_fn_decl();
  ast::node_id parse_extern_decl();
  ast::node_id parse_extern_fn();
  ast::node_id parse_struct_decl();
  ast::node_id parse_error_decl();
  ast::node_id parse_import();
  ast::node_id parse_type_alias();
  ast::node_id parse_const_or_static();
  ast::node_id parse_sizeof();
  ast::sub_range parse_generic_params();
  ast::node_id parse_field();
  ast::node_id parse_impl_decl();
  ast::node_id parse_method_decl();
  ast::node_id parse_method_param();
  ast::sub_range parse_param_list();
  ast::node_id parse_param();
  ast::node_id parse_type();

  // --- struct literals ----------------------------------------------------
  bool starts_struct_literal() const noexcept;
  ast::node_id parse_struct_literal();

  // --- statements ---------------------------------------------------------
  ast::node_id parse_block();
  ast::node_id parse_body_or_stmt(ast::token_id tok);
  ast::node_id parse_stmt();
  ast::node_id parse_local_decl();
  ast::node_id parse_assign_or_expr_stmt();
  ast::node_id parse_cast();
  ast::node_id parse_jump_operand();
  ast::node_id parse_if();
  ast::node_id parse_condition();
  ast::node_id parse_while();
  ast::node_id parse_for();
  ast::node_id parse_return();

  // --- expressions --------------------------------------------------------
  ast::node_id parse_expr();
  ast::node_id parse_binary(int min_precedence);
  ast::node_id parse_unary();
  ast::node_id parse_postfix();
  ast::node_id parse_primary();
  ast::node_id parse_call(ast::node_id callee);
  ast::node_id parse_error_value();

  bool starts_declaration() const noexcept;
  bool is_type_start_token(std::uint32_t i) const noexcept;
  // Scans a balanced `<...>` starting at token `i`. With
  // `require_type_start` the first argument must look like a type
  // (capitalized/builtin identifier or `*`/`?`/`!` prefix) — needed for
  // generic calls, where `a < b > (c)` is a comparison. Callers whose
  // following token disambiguates (`.` for static bases, `{` for struct
  // literals) pass false so lowercase type names (`vector<string_view>`)
  // scan as generics too.
  std::optional<std::uint32_t> scan_generic_end(
      std::uint32_t i, bool require_type_start = true) const noexcept;
};

} // namespace pit::parse
