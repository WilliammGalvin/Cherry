#include <pit/lsp/json.hpp>
#include <pit/lsp/lsp.hpp>

#include <common/io/import_paths.hpp>
#include <common/lexing/token.hpp>
#include <pit/ast/tree.hpp>
#include <pit/lex/lexer.hpp>
#include <pit/parse/parser.hpp>
#include <pit/sema/check.hpp>
#include <pit/sema/context.hpp>
#include <pit/sema/decl_gather.hpp>
#include <pit/sema/declare.hpp>
#include <pit/sema/diagnostic.hpp>
#include <pit/sema/resolve.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pit::lsp {

namespace {

using json::array;
using json::object;
using json::value;

constexpr std::string_view k_jsonrpc = "2.0";

// JSON-RPC error codes.
constexpr int kParseError = -32700;
constexpr int kMethodNotFound = -32601;

// LSP diagnostic severities.
constexpr int kSevError = 1;
constexpr int kSevWarning = 2;
constexpr int kSevInformation = 3;

struct position {
  std::uint32_t line{0};
  std::uint32_t character{0};
};

struct range {
  position start;
  position end;
};

struct diagnostic {
  range bounds;
  int severity{kSevError};
  std::string message;
};

// One hover/navigation target recorded during body checking. `def`/
// `def_file`/`def_token` identify the declaration (copied from
// pit::sema::resolved_use): locals and captures have `def == none` but
// still record their declaration token so definition/references work.
struct resolution {
  ast::token_id token{ast::token_id::none};
  pit::sema::def_id def{pit::sema::def_id::none};
  pit::sema::file_id def_file{pit::sema::file_id::none};
  ast::token_id def_token{ast::token_id::none};
  std::string detail;
};

// An open editor buffer. Analysis state lives in the program snapshot
// below, rebuilt wholesale on every open/change.
struct document {
  std::string text;
};

// One translation unit in a program snapshot: an open buffer (`open`,
// text wins over disk) or a file pulled in by `@import` expansion
// (text read from disk into this snapshot-owned storage).
struct unit {
  std::string uri;
  std::filesystem::path path;
  bool has_path{false};
  bool open{false};
  std::string text;
  std::vector<common::lexing::token> tokens;
  pit::ast::tree tree;
  bool parsed{false};
  std::vector<resolution> resolutions;
  std::vector<diagnostic> diagnostics;
};

// Whole-program snapshot: one shared sema context over every unit, so
// cross-file references resolve exactly as in the driver. Rebuilt from
// scratch on each change; the context is retained (like the old
// per-document one) until the next rebuild.
struct program_analysis {
  std::unique_ptr<pit::sema::sema_context> cx;
  std::vector<unit> units;
  // URIs diagnostics were last published for (clearing stale ones).
  std::vector<std::string> published_order;
};

std::vector<std::uint32_t> line_starts(std::string_view text) {
  std::vector<std::uint32_t> starts{0};
  for (std::uint32_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\n')
      starts.push_back(i + 1);
  }
  return starts;
}

// One UTF-8 code point at `i`: how many UTF-16 code units it needs and
// how many bytes it spans. Four-byte sequences are surrogate pairs in
// UTF-16 (2 units). Truncated/invalid sequences count 1 unit per byte so
// offsets stay monotonic.
struct utf8_step {
  std::uint32_t units;
  std::uint32_t bytes;
};

utf8_step utf8_step_at(std::string_view text, std::uint32_t i) {
  const auto c = static_cast<unsigned char>(text[i]);
  if (c < 0x80)
    return {1, 1};
  const auto cont = [&](std::uint32_t k) {
    return i + k < text.size() &&
           (static_cast<unsigned char>(text[i + k]) & 0xC0) == 0x80;
  };
  if ((c & 0xE0) == 0xC0 && cont(1))
    return {1, 2};
  if ((c & 0xF0) == 0xE0 && cont(1) && cont(2))
    return {1, 3};
  if ((c & 0xF8) == 0xF0 && cont(1) && cont(2) && cont(3))
    return {2, 4};
  return {1, 1};
}

// UTF-16 code units between byte offsets `from` and `to`.
std::uint32_t utf16_units_between(std::string_view text, std::uint32_t from,
                                  std::uint32_t to) {
  std::uint32_t units = 0;
  std::uint32_t i = from;
  while (i < to && i < text.size()) {
    const utf8_step step = utf8_step_at(text, i);
    units += step.units;
    i += step.bytes;
  }
  return units;
}

// Byte offset -> LSP position. `character` counts UTF-16 code units
// from the line start, per the LSP specification.
position offset_to_position(std::uint32_t offset, std::string_view text,
                            const std::vector<std::uint32_t> &starts) {
  if (offset > text.size())
    offset = static_cast<std::uint32_t>(text.size());
  position pos{0, 0};
  for (std::size_t i = 0; i < starts.size(); ++i) {
    if (starts[i] <= offset)
      pos.line = static_cast<std::uint32_t>(i);
    else
      break;
  }
  const std::uint32_t line_start = starts.empty() ? 0 : starts[pos.line];
  pos.character = utf16_units_between(text, line_start, offset);
  return pos;
}

// LSP position -> byte offset. A `character` that lands inside a
// surrogate pair clamps to the start of that code point.
std::uint32_t position_to_offset(position p, std::string_view text,
                                 const std::vector<std::uint32_t> &starts) {
  if (p.line >= starts.size())
    return static_cast<std::uint32_t>(text.size());
  const std::uint32_t line_off = starts[p.line];
  std::uint32_t line_end = static_cast<std::uint32_t>(text.size());
  if (p.line + 1 < starts.size())
    line_end = starts[p.line + 1];
  std::uint32_t off = line_off;
  std::uint32_t units = 0;
  while (off < line_end && units < p.character) {
    const utf8_step step = utf8_step_at(text, off);
    if (units + step.units > p.character)
      break;
    units += step.units;
    off += step.bytes;
  }
  return off > line_end ? line_end : off;
}

range token_range(const common::lexing::token &tok, std::string_view text,
                  const std::vector<std::uint32_t> &starts) {
  // Lexer tokens carry their real byte length (since the lexer offset
  // fix), so a zero length is a genuine zero-width range (e.g. EOF).
  const std::uint32_t length = tok.length;
  if (tok.offset > text.size())
    return {offset_to_position(static_cast<std::uint32_t>(text.size()), text,
                               starts),
            offset_to_position(static_cast<std::uint32_t>(text.size()), text,
                               starts)};
  std::uint32_t end = tok.offset + length;
  if (end > text.size())
    end = static_cast<std::uint32_t>(text.size());
  return {offset_to_position(tok.offset, text, starts),
          offset_to_position(end, text, starts)};
}

std::string_view token_text(const common::lexing::token &tok,
                            std::string_view text) {
  if (tok.offset > text.size() || tok.length > text.size() - tok.offset)
    return {};
  return text.substr(tok.offset, tok.length);
}

int hex_value(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

// Minimal percent-decoding: `%XX` with two hex digits decodes, any
// other `%` stays literal.
std::string percent_decode(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size()) {
      const int hi = hex_value(s[i + 1]);
      const int lo = hex_value(s[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out += static_cast<char>(hi * 16 + lo);
        i += 2;
        continue;
      }
    }
    out += s[i];
  }
  return out;
}

// `file://` URI -> filesystem path. Non-file schemes (and non-local
// hosts) return nullopt: such documents stay single-file and their
// imports are never followed.
std::optional<std::filesystem::path> uri_to_path(std::string_view uri) {
  std::string_view rest;
  if (uri.starts_with("file://")) {
    rest = uri.substr(7);
    if (!rest.starts_with("/")) {
      const std::size_t slash = rest.find('/');
      if (slash == std::string_view::npos)
        return std::nullopt;
      if (rest.substr(0, slash) != "localhost")
        return std::nullopt;
      rest = rest.substr(slash);
    }
  } else if (uri.starts_with("file:")) {
    rest = uri.substr(5);
    if (!rest.starts_with("/"))
      return std::nullopt;
  } else {
    return std::nullopt;
  }
  if (const std::size_t cut = rest.find_first_of("?#");
      cut != std::string_view::npos)
    rest = rest.substr(0, cut);
  return std::filesystem::path(percent_decode(rest));
}

// Filesystem path -> `file://` URI for publishing diagnostics about
// files the client never opened. Minimal escaping: `%`, space, `#`,
// `?` (the characters that cannot appear raw in a URI path).
std::string path_to_uri(const std::filesystem::path &path) {
  std::error_code ec;
  auto absolute = std::filesystem::absolute(path, ec);
  if (ec)
    absolute = path;
  const std::string raw = absolute.string();
  std::string escaped;
  escaped.reserve(raw.size());
  for (const char ch : raw) {
    switch (ch) {
    case '%':
      escaped += "%25";
      break;
    case ' ':
      escaped += "%20";
      break;
    case '#':
      escaped += "%23";
      break;
    case '?':
      escaped += "%3F";
      break;
    default:
      escaped += ch;
      break;
    }
  }
  return "file://" + escaped;
}

// Absolute, weakly-canonical form used as the dedup key so the same
// file reached as an open buffer, an import, or via `..` segments is
// recognized once (cycle-safe expansion).
std::filesystem::path canonical_key(const std::filesystem::path &path) {
  std::error_code ec;
  auto absolute = std::filesystem::absolute(path, ec);
  if (ec)
    absolute = path;
  auto canon = std::filesystem::weakly_canonical(absolute, ec);
  return ec ? absolute : canon;
}

bool read_file_text(const std::filesystem::path &path, std::string &out) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return false;
  out.assign(std::istreambuf_iterator<char>(in),
             std::istreambuf_iterator<char>());
  return !in.bad();
}

// Walk `start_dir` and its ancestors looking for the canonical
// `stdlib/pit/std/src` directory.
std::optional<std::filesystem::path>
find_std_root_from(const std::filesystem::path &start_dir) {
  if (start_dir.empty())
    return std::nullopt;
  auto cur = start_dir;
  while (true) {
    auto candidate = cur / "stdlib" / "pit" / "std" / "src";
    std::error_code ec;
    if (std::filesystem::is_directory(candidate, ec))
      return candidate;
    auto parent = cur.parent_path();
    if (parent.empty() || parent == cur)
      break;
    cur = parent;
  }
  return std::nullopt;
}

value position_to_json(position p) {
  return value(object{{"line", value(static_cast<long long>(p.line))},
                      {"character",
                       value(static_cast<long long>(p.character))}});
}

value range_to_json(const range &r) {
  return value(object{{"start", position_to_json(r.start)},
                      {"end", position_to_json(r.end)}});
}

value diagnostic_to_json(const diagnostic &d) {
  return value(object{{"range", range_to_json(d.bounds)},
                      {"severity", value(static_cast<long long>(d.severity))},
                      {"source", value("pit")},
                      {"message", value(d.message)}});
}

// Lex + parse one unit in place. A lex failure publishes only the lex
// error and a parse failure pre-empts sema for that unit (matching the
// old single-document behavior), while other units still analyze.
void lex_parse_unit(unit &u) {
  const auto starts = line_starts(u.text);

  pit::lex::lexer lx(0, {std::string_view{}, u.text});
  if (const auto lexed = lx.lex(); !lexed) {
    const auto &err = lexed.error();
    std::string message(common::lexing::to_str(err.kind));
    // err.offset is a byte offset; convert through offset_to_position so
    // the column counts UTF-16 units, not bytes.
    std::uint32_t off = err.offset;
    if (off > u.text.size())
      off = static_cast<std::uint32_t>(u.text.size());
    const position p = offset_to_position(off, u.text, starts);
    u.diagnostics.push_back(diagnostic{{p, p}, kSevError, std::move(message)});
    return;
  }
  u.tokens = lx.tokens();

  pit::parse::parser parser(
      std::span<const common::lexing::token>(u.tokens.data(), u.tokens.size()),
      u.text, lx.doc_comments());
  auto parsed = parser.parse();
  if (!parsed) {
    const auto &err = parsed.error();
    std::uint32_t off = err.offset;
    if (off > u.text.size())
      off = static_cast<std::uint32_t>(u.text.size());
    const position p = offset_to_position(off, u.text, starts);
    const position end = offset_to_position(
        off + 1 <= u.text.size() ? off + 1 : off, u.text, starts);
    u.diagnostics.push_back(diagnostic{{p, end}, kSevError, err.message});
    return;
  }
  u.tree = std::move(*parsed);
  u.parsed = true;
}

struct import_ref {
  std::vector<std::string> segments;
  ast::token_id first_token{ast::token_id::none};
};

// Dotted `@import` paths in a parsed unit: the `import_extra.path`
// token range sliced through the unit's own tokens/text.
std::vector<import_ref> collect_unit_imports(const unit &u) {
  std::vector<import_ref> out;
  for (ast::node_id n : u.tree.items()) {
    if (u.tree.tag(n) != ast::node_tag::import)
      continue;
    const auto extra = u.tree.extra<ast::import_extra>(u.tree.lhs_extra(n));
    import_ref ref;
    ref.first_token = u.tree.main_token(n);
    for (ast::node_id seg : u.tree.range<ast::node_id>(extra.path)) {
      const auto tok = u.tree.main_token(seg);
      const auto i = static_cast<std::uint32_t>(tok);
      if (i < u.tokens.size())
        ref.segments.emplace_back(token_text(u.tokens[i], u.text));
    }
    if (!ref.segments.empty())
      out.push_back(std::move(ref));
  }
  return out;
}

std::string join_dotted(const std::vector<std::string> &segments) {
  std::string dotted;
  for (std::size_t i = 0; i < segments.size(); ++i) {
    if (i != 0)
      dotted += ".";
    dotted += segments[i];
  }
  return dotted;
}

const resolution *resolve_at(const unit &u, position p) {
  if (!u.parsed)
    return nullptr;
  const auto starts = line_starts(u.text);
  const std::uint32_t off = position_to_offset(p, u.text, starts);
  const resolution *best = nullptr;
  for (const auto &res : u.resolutions) {
    const auto i = static_cast<std::uint32_t>(res.token);
    if (i >= u.tokens.size())
      continue;
    const auto &tok = u.tokens[i];
    if (tok.length == 0)
      continue;
    if (tok.offset <= off && off < tok.offset + tok.length)
      best = &res;
  }
  return best;
}

// Index of the (non-empty) token covering `p`, if any. Mirrors the
// coverage test in resolve_at.
std::optional<std::uint32_t> token_at_position(const unit &u, position p) {
  if (!u.parsed)
    return std::nullopt;
  const auto starts = line_starts(u.text);
  const std::uint32_t off = position_to_offset(p, u.text, starts);
  std::optional<std::uint32_t> found;
  for (std::uint32_t i = 0; i < u.tokens.size(); ++i) {
    const auto &tok = u.tokens[i];
    if (tok.length == 0)
      continue;
    if (tok.offset <= off && off < tok.offset + tok.length)
      found = i;
  }
  return found;
}

// True when two resolutions name the same declaration: by def-table id
// when both have one, otherwise by declaration (file, token) — the
// only identity locals and captures carry.
bool same_target(const resolution &target, const resolution &candidate) {
  if (target.def != pit::sema::def_id::none &&
      candidate.def != pit::sema::def_id::none)
    return target.def == candidate.def;
  return target.def_token != ast::token_id::none &&
         candidate.def_token == target.def_token &&
         candidate.def_file == target.def_file;
}

// The resolution a definition/references request operates on: the use
// at `p`, or — when `p` sits on a declaration token that sema did not
// record as a use (locals, fields) — a recorded use of that same
// declaration, whose def fields identify the target. `unit_index` is
// the unit's 0-based snapshot index (file_id is index + 1).
std::optional<resolution> target_at(const unit &u, std::size_t unit_index,
                                    position p) {
  if (const resolution *res = resolve_at(u, p))
    return *res;
  const auto tok = token_at_position(u, p);
  if (!tok)
    return std::nullopt;
  const auto file =
      static_cast<pit::sema::file_id>(static_cast<std::uint32_t>(unit_index) +
                                      1);
  for (const auto &res : u.resolutions) {
    if (res.def_file == file &&
        res.def_token == static_cast<ast::token_id>(*tok))
      return res;
  }
  return std::nullopt;
}

value location_to_json(const std::string &uri, const range &r) {
  return value(object{{"uri", value(uri)}, {"range", range_to_json(r)}});
}

// Base type name of an impl target (`Vec<T>`, `Foo*`, ...), walked down
// wrapper type nodes to the underlying type_name token.
std::string type_base_name(const unit &u, ast::node_id n) {
  const auto &tree = u.tree;
  for (int guard = 0; guard < 64 && n != ast::node_id::none; ++guard) {
    switch (tree.tag(n)) {
    case ast::node_tag::type_name: {
      const auto i = static_cast<std::uint32_t>(tree.main_token(n));
      if (i < u.tokens.size())
        return std::string(token_text(u.tokens[i], u.text));
      return {};
    }
    case ast::node_tag::type_generic:
    case ast::node_tag::type_pointer:
    case ast::node_tag::type_optional:
    case ast::node_tag::type_error_union:
    case ast::node_tag::type_array:
      n = tree.lhs(n);
      break;
    default:
      return {};
    }
  }
  return {};
}

std::string node_name_text(const unit &u, ast::node_id n) {
  const auto i = static_cast<std::uint32_t>(u.tree.main_token(n));
  if (i >= u.tokens.size())
    return {};
  return std::string(token_text(u.tokens[i], u.text));
}

// LSP SymbolKind values used for the outline.
constexpr long long kSymbolFunction = 12;
constexpr long long kSymbolMethod = 6;
constexpr long long kSymbolStruct = 23;
// SymbolKind.Constant (21 would be CompletionItemKind.Constant).
constexpr long long kSymbolConstant = 14;

value symbol_to_json(const std::string &name, long long kind, const range &r,
                     array children) {
  object sym{{"name", value(name)},
             {"kind", value(kind)},
             {"range", range_to_json(r)},
             {"selectionRange", range_to_json(r)}};
  if (!children.empty())
    sym["children"] = value(std::move(children));
  return value(std::move(sym));
}

// Hierarchical outline for one unit from its top-level tree items:
// functions and constants at top level, impl methods nested under the
// struct they target (matched by base type name), and methods of impls
// with no matching struct in this file at top level. v1: `range` and
// `selectionRange` are both the name-token range (widening `range` to
// the declaration keyword is a later refinement); struct fields are
// not listed.
value document_symbols_json(const unit &u) {
  array out;
  if (!u.parsed)
    return value(std::move(out));
  const auto &tree = u.tree;
  const auto starts = line_starts(u.text);

  const auto name_range = [&](ast::node_id n) {
    const auto i = static_cast<std::uint32_t>(tree.main_token(n));
    if (i >= u.tokens.size())
      return range{{0, 0}, {0, 0}};
    return token_range(u.tokens[i], u.text, starts);
  };

  std::unordered_map<std::string, std::vector<ast::node_id>> methods_by_base;
  std::vector<std::string> struct_names;
  for (ast::node_id n : tree.items()) {
    if (tree.tag(n) == ast::node_tag::struct_decl)
      struct_names.push_back(node_name_text(u, n));
  }
  for (ast::node_id n : tree.items()) {
    if (tree.tag(n) != ast::node_tag::impl_decl)
      continue;
    const auto extra =
        tree.extra<ast::impl_extra>(tree.lhs_extra(n));
    auto &methods = methods_by_base[type_base_name(u, extra.target_type)];
    for (ast::node_id m : tree.range<ast::node_id>(extra.methods))
      methods.push_back(m);
  }
  const auto has_struct = [&](const std::string &name) {
    return std::find(struct_names.begin(), struct_names.end(), name) !=
           struct_names.end();
  };

  for (ast::node_id n : tree.items()) {
    switch (tree.tag(n)) {
    case ast::node_tag::fn_decl:
      out.push_back(symbol_to_json(node_name_text(u, n), kSymbolFunction,
                                   name_range(n), {}));
      break;
    case ast::node_tag::extern_fn:
      out.push_back(symbol_to_json(node_name_text(u, n), kSymbolFunction,
                                   name_range(n), {}));
      break;
    case ast::node_tag::const_decl:
    case ast::node_tag::static_decl:
      out.push_back(symbol_to_json(node_name_text(u, n), kSymbolConstant,
                                   name_range(n), {}));
      break;
    case ast::node_tag::struct_decl: {
      array children;
      const auto found = methods_by_base.find(node_name_text(u, n));
      if (found != methods_by_base.end()) {
        for (ast::node_id m : found->second)
          children.push_back(symbol_to_json(node_name_text(u, m),
                                            kSymbolMethod, name_range(m),
                                            {}));
        // A second struct with the same name (duplicate definition)
        // does not repeat the methods.
        methods_by_base.erase(found);
      }
      out.push_back(symbol_to_json(node_name_text(u, n), kSymbolStruct,
                                   name_range(n), std::move(children)));
      break;
    }
    case ast::node_tag::impl_decl: {
      const auto extra =
          tree.extra<ast::impl_extra>(tree.lhs_extra(n));
      if (has_struct(type_base_name(u, extra.target_type)))
        break; // nested under its struct above
      for (ast::node_id m : tree.range<ast::node_id>(extra.methods))
        out.push_back(symbol_to_json(node_name_text(u, m), kSymbolMethod,
                                     name_range(m), {}));
      break;
    }
    default:
      break;
    }
  }
  return value(std::move(out));
}

// --- doc rendering (hover docs + completion documentation) ---
//
// Doc ranges come from fn_extra/struct_extra (parser-attached preceding
// doc-comment byte ranges into the unit text). Rendering strips the
// comment markers: line docs lose their leading `///` plus one
// following space per line; block docs lose `/**`/`*/` and a leading
// `*` plus one optional space per interior line. Blank lines at both
// ends are dropped (the trailing trim is the specified behavior; the
// leading one just removes the empty first line of `/**\n * ...` docs).

bool is_space_tab(char c) { return c == ' ' || c == '\t'; }

bool is_word_char(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_';
}

std::string_view trim_left(std::string_view s) {
  while (!s.empty() && is_space_tab(s.front()))
    s.remove_prefix(1);
  return s;
}

std::string_view trim_right(std::string_view s) {
  while (!s.empty() && (is_space_tab(s.back()) || s.back() == '\r'))
    s.remove_suffix(1);
  return s;
}

std::vector<std::string_view> split_lines(std::string_view s) {
  std::vector<std::string_view> out;
  std::size_t start = 0;
  while (start <= s.size()) {
    const std::size_t nl = s.find('\n', start);
    if (nl == std::string_view::npos) {
      out.push_back(s.substr(start));
      break;
    }
    out.push_back(s.substr(start, nl - start));
    start = nl + 1;
  }
  return out;
}

std::string render_doc_range(std::string_view text, std::uint32_t begin,
                             std::uint32_t end) {
  if (begin == 0 && end == 0)
    return {};
  if (begin >= end || end > text.size())
    return {};
  const std::string_view raw = text.substr(begin, end - begin);
  std::vector<std::string> lines;
  if (raw.starts_with("/**")) {
    std::string_view content = raw.substr(3);
    if (content.ends_with("*/"))
      content.remove_suffix(2);
    const auto raw_lines = split_lines(content);
    for (std::size_t i = 0; i < raw_lines.size(); ++i) {
      std::string_view line = raw_lines[i];
      if (i == 0) {
        if (line.starts_with(" "))
          line.remove_prefix(1);
      } else {
        line = trim_left(line);
        if (line.starts_with("*")) {
          line.remove_prefix(1);
          if (line.starts_with(" "))
            line.remove_prefix(1);
        }
      }
      lines.emplace_back(trim_right(line));
    }
  } else {
    for (const std::string_view raw_line : split_lines(raw)) {
      std::string_view line = trim_left(raw_line);
      if (line.starts_with("///")) {
        line.remove_prefix(3);
        if (line.starts_with(" "))
          line.remove_prefix(1);
        lines.emplace_back(trim_right(line));
      } else if (trim_right(line).empty()) {
        lines.emplace_back();
      }
      // Non-doc lines inside the range are gap trivia between separate
      // doc comments (blank lines and plain comments); skip them.
    }
  }
  std::size_t first = 0;
  std::size_t last = lines.size();
  while (first < last && lines[first].empty())
    ++first;
  while (last > first && lines[last - 1].empty())
    --last;
  std::string out;
  for (std::size_t i = first; i < last; ++i) {
    if (i > first)
      out += '\n';
    out += lines[i];
  }
  return out;
}

// Rendered doc for the fn/struct declaration node whose name token is
// `def_token` in this unit (impl methods are fn_decl nodes too, so a
// flat node scan finds them). Locals/params/fields have no fn/struct
// extra and render empty.
std::string rendered_doc_for_token(const unit &u,
                                   ast::token_id def_token) {
  if (def_token == ast::token_id::none || !u.parsed)
    return {};
  const ast::tree &tree = u.tree;
  for (std::uint32_t i = 0; i < tree.node_count(); ++i) {
    const ast::node_id id = static_cast<ast::node_id>(i);
    if (tree.main_token(id) != def_token)
      continue;
    const ast::node_tag tag = tree.tag(id);
    if (tag == ast::node_tag::fn_decl || tag == ast::node_tag::extern_fn) {
      const ast::fn_extra fe =
          tree.extra<ast::fn_extra>(tree.lhs_extra(id));
      return render_doc_range(u.text, fe.doc_begin, fe.doc_end);
    }
    if (tag == ast::node_tag::struct_decl) {
      const ast::struct_extra se =
          tree.extra<ast::struct_extra>(tree.lhs_extra(id));
      return render_doc_range(u.text, se.doc_begin, se.doc_end);
    }
  }
  return {};
}

const unit *unit_at_file(const program_analysis &prog,
                         pit::sema::file_id file) {
  const auto idx = static_cast<std::uint32_t>(file);
  if (idx == 0 || idx > prog.units.size())
    return nullptr;
  return &prog.units[idx - 1];
}

std::string doc_for_def(const program_analysis &prog,
                        pit::sema::def_id def) {
  if (prog.cx == nullptr || !prog.cx->defs.valid(def))
    return {};
  const pit::sema::def &d = prog.cx->defs.get(def);
  const unit *u = unit_at_file(prog, d.file);
  if (u == nullptr)
    return {};
  return rendered_doc_for_token(*u, d.name_token);
}

std::string doc_for_resolution(const program_analysis &prog,
                               const resolution &res) {
  pit::sema::file_id file = res.def_file;
  ast::token_id token = res.def_token;
  if (prog.cx != nullptr && prog.cx->defs.valid(res.def)) {
    const pit::sema::def &d = prog.cx->defs.get(res.def);
    if (file == pit::sema::file_id::none)
      file = d.file;
    if (token == ast::token_id::none)
      token = d.name_token;
  }
  const unit *u = unit_at_file(prog, file);
  if (u == nullptr)
    return {};
  return rendered_doc_for_token(*u, token);
}

// --- completion (v1) ---
//
// Member completion (`receiver.`): the receiver is an identifier or
// field chain ending just before the dot, parsed textually. The root
// segment resolves through the snapshot: a recorded resolution's def
// (params/globals/fields carry a structured def.type), a struct def
// directly for bare type names, or — for locals with def == none —
// the decl node at def_token whose type node names the struct.
// Field chains then walk field defs. Call-result receivers
// (`make().`, `c.get().`, `make().field.`) resolve through the
// callee's recorded return type; generic-call and indexing
// receivers yield an empty array (documented limit), as does any
// receiver that resolves to a non-struct.
// Instance receivers offer fields + receiver-taking methods; bare
// type receivers offer associated fns (methods without a receiver).
//
// Bare completion offers keywords, visible top-level defs, and the
// enclosing function's params/locals. Params/locals come from a
// tree scan of the fn_decl whose body span contains the cursor
// (matching-brace token scan): params from fn_extra.params, locals
// from let/var/const decl name tokens before the cursor inside that
// body. This heuristic ignores block scoping/shadowing and captures
// (if-let/while-let bindings are not offered), which is the v1 limit.
// Items are returned unfiltered (no prefix matching); clients filter.

bool def_visible_from(const pit::sema::def &d, pit::sema::file_id current) {
  return d.is_public || d.file == current ||
         d.file == pit::sema::file_id::none;
}

std::string type_detail(const pit::sema::sema_context &cx,
                        pit::sema::type_id t) {
  if (t == pit::sema::type_id::invalid || t == pit::sema::type_id::error)
    return {};
  return cx.type_name(t);
}

value make_completion_item(std::string label, long long kind,
                           std::string detail, std::string doc) {
  object item{{"label", value(label)}, {"kind", value(kind)}};
  if (!detail.empty())
    item["detail"] = value(std::move(detail));
  if (!doc.empty())
    item["documentation"] = value(std::move(doc));
  return value(std::move(item));
}

pit::sema::type_id unwrap_receiver_type(const pit::sema::sema_context &cx,
                                        pit::sema::type_id t) {
  while (cx.types.is_compound(t)) {
    const pit::sema::type_kind kind = cx.types.info(t).kind;
    if (kind != pit::sema::type_kind::pointer &&
        kind != pit::sema::type_kind::optional &&
        kind != pit::sema::type_kind::error_union)
      break;
    t = cx.types.info(t).elem;
  }
  return t;
}

bool receiver_struct_def(const pit::sema::sema_context &cx,
                         pit::sema::type_id t, pit::sema::def_id &out) {
  const pit::sema::type_id inner = unwrap_receiver_type(cx, t);
  if (!cx.types.is_compound(inner) || !cx.types.is_struct(inner))
    return false;
  out = cx.types.info(inner).def;
  return out != pit::sema::def_id::none;
}

pit::sema::def_id find_struct_def_by_name(const pit::sema::sema_context &cx,
                                          std::string_view name) {
  for (std::uint32_t i = 1;
       i < static_cast<std::uint32_t>(cx.defs.end_id()); ++i) {
    const pit::sema::def_id id = static_cast<pit::sema::def_id>(i);
    const pit::sema::def &d = cx.defs.get(id);
    if (d.kind == pit::sema::def_kind::struct_ &&
        cx.names.text(d.name) == name)
      return id;
  }
  return pit::sema::def_id::none;
}

// Struct def named by a type node, by simple name lookup (the
// sema-internal resolve_body_type is not available here): unwraps
// pointers/optionals/error unions and generic bases, then matches a
// `type_name` against struct defs by name. Anything else (inferred
// let types, aliases, arrays) does not resolve in v1.
pit::sema::def_id struct_def_from_type_node(
    const unit &u, const pit::sema::sema_context &cx, ast::node_id node) {
  if (node == ast::node_id::none)
    return pit::sema::def_id::none;
  const ast::node_tag tag = u.tree.tag(node);
  if (tag == ast::node_tag::type_name) {
    const auto i = static_cast<std::uint32_t>(u.tree.main_token(node));
    if (i >= u.tokens.size())
      return pit::sema::def_id::none;
    return find_struct_def_by_name(cx, token_text(u.tokens[i], u.text));
  }
  if (tag == ast::node_tag::type_pointer ||
      tag == ast::node_tag::type_optional ||
      tag == ast::node_tag::type_error_union ||
      tag == ast::node_tag::type_generic)
    return struct_def_from_type_node(u, cx, u.tree.lhs(node));
  return pit::sema::def_id::none;
}

// Param/local declaration node whose name token is `token` (the
// def_token recorded for locals with def == none).
ast::node_id find_local_decl_node(const unit &u, ast::token_id token) {
  if (token == ast::token_id::none || !u.parsed)
    return ast::node_id::none;
  for (std::uint32_t i = 0; i < u.tree.node_count(); ++i) {
    const ast::node_id id = static_cast<ast::node_id>(i);
    if (u.tree.main_token(id) != token)
      continue;
    switch (u.tree.tag(id)) {
    case ast::node_tag::param:
    case ast::node_tag::self_param:
    case ast::node_tag::let_decl:
    case ast::node_tag::var_decl:
    case ast::node_tag::const_decl:
      return id;
    default:
      break;
    }
  }
  return ast::node_id::none;
}

std::string_view unit_token_text(const unit &u, ast::token_id token) {
  const auto i = static_cast<std::uint32_t>(token);
  if (i >= u.tokens.size())
    return {};
  return token_text(u.tokens[i], u.text);
}

struct receiver_segment {
  std::uint32_t begin{0};
  std::uint32_t end{0};
};

// Parse `ident (. ident)*` ending at the dot at `dot` (exclusive end
// for the last segment). Nullopt for anything else (call results,
// indexing, numbers, `a..b`). Whitespace around dots is tolerated.
std::optional<std::vector<receiver_segment>>
parse_receiver_chain(std::string_view text, std::uint32_t dot) {
  std::vector<receiver_segment> segments;
  std::uint32_t pos = dot;
  while (true) {
    while (pos > 0 && is_space_tab(text[pos - 1]))
      --pos;
    const std::uint32_t end = pos;
    while (pos > 0 && is_word_char(text[pos - 1]))
      --pos;
    if (pos == end)
      return std::nullopt;
    const char first = text[pos];
    if ((first >= '0' && first <= '9'))
      return std::nullopt;
    segments.push_back(receiver_segment{pos, end});
    std::uint32_t before = pos;
    while (before > 0 && is_space_tab(text[before - 1]))
      --before;
    if (before > 0 && text[before - 1] == '.') {
      pos = before - 1;
      continue;
    }
    break;
  }
  std::reverse(segments.begin(), segments.end());
  return segments;
}

struct receiver_expr {
  // Pre-call chain (root .. callee name) when has_call, else the full
  // identifier chain. `trailing` holds field segments after a call's
  // closing paren (`make().field.` -> trailing [field]).
  std::vector<receiver_segment> chain;
  bool has_call{false};
  std::vector<receiver_segment> trailing;
};

// Parse the receiver ending at the dot at `dot`: identifier/field
// chains as in parse_receiver_chain, plus a trailing call
// (`<chain>(args).` and `<chain>(args).field.`) resolved by the
// callee's recorded return type. Paren matching scans raw text
// (naive about strings/comments — documented v1 heuristic); generic
// calls (`make<T>().`) and indexing receivers do not parse.
std::optional<receiver_expr> parse_receiver_expr(std::string_view text,
                                                 std::uint32_t dot) {
  const auto skip_ws_back = [&](std::uint32_t pos) {
    while (pos > 0 && is_space_tab(text[pos - 1]))
      --pos;
    return pos;
  };
  const auto matching_lparen = [&](std::uint32_t rparen_end)
      -> std::optional<std::uint32_t> {
    int depth = 0;
    for (std::uint32_t i = rparen_end; i-- > 0;) {
      const char c = text[i];
      if (c == ')')
        ++depth;
      else if (c == '(' && --depth == 0)
        return i;
    }
    return std::nullopt;
  };

  const std::uint32_t end = skip_ws_back(dot);
  if (end > 0 && text[end - 1] == ')') {
    const auto lparen = matching_lparen(end);
    if (!lparen)
      return std::nullopt;
    auto chain = parse_receiver_chain(text, *lparen);
    if (!chain || chain->empty())
      return std::nullopt;
    return receiver_expr{*chain, true, {}};
  }

  std::vector<receiver_segment> trailing_rev;
  std::uint32_t pos = dot;
  bool first = true;
  while (true) {
    pos = skip_ws_back(pos);
    const std::uint32_t seg_end = pos;
    while (pos > 0 && is_word_char(text[pos - 1]))
      --pos;
    if (pos == seg_end)
      return std::nullopt;
    if (text[pos] >= '0' && text[pos] <= '9')
      return std::nullopt;
    trailing_rev.push_back(receiver_segment{pos, seg_end});
    pos = skip_ws_back(pos);
    if (pos > 0 && text[pos - 1] == '.') {
      --pos;
      first = false;
      continue;
    }
    if (pos > 0 && text[pos - 1] == ')' && !first) {
      const auto lparen = matching_lparen(pos);
      if (!lparen)
        return std::nullopt;
      auto chain = parse_receiver_chain(text, *lparen);
      if (!chain || chain->empty())
        return std::nullopt;
      std::reverse(trailing_rev.begin(), trailing_rev.end());
      return receiver_expr{*chain, true, trailing_rev};
    }
    break;
  }
  std::reverse(trailing_rev.begin(), trailing_rev.end());
  return receiver_expr{trailing_rev, false, {}};
}

void append_impl_methods(array &out, const program_analysis &prog,
                         pit::sema::file_id current,
                         pit::sema::def_id struct_def, bool want_receiver) {
  const pit::sema::sema_context &cx = *prog.cx;
  for (std::uint32_t i = 1;
       i < static_cast<std::uint32_t>(cx.defs.end_id()); ++i) {
    const pit::sema::def_id impl_id = static_cast<pit::sema::def_id>(i);
    const pit::sema::def &impl = cx.defs.get(impl_id);
    if (impl.kind != pit::sema::def_kind::impl_ ||
        !cx.types.is_compound(impl.type))
      continue;
    const pit::sema::type_info target = cx.types.info(impl.type);
    if (target.kind != pit::sema::type_kind::struct_ ||
        target.def != struct_def)
      continue;
    const auto methods =
        cx.defs.slice(impl.first_child, impl.child_count);
    for (std::size_t mi = 0; mi < methods.size(); ++mi) {
      const pit::sema::def &method = methods[mi];
      if (method.kind != pit::sema::def_kind::fn ||
          method.takes_receiver != want_receiver ||
          !def_visible_from(method, current))
        continue;
      const std::string_view label = cx.names.text(method.name);
      if (label.empty())
        continue;
      const pit::sema::def_id method_id =
          static_cast<pit::sema::def_id>(
              static_cast<std::uint32_t>(impl.first_child) +
              static_cast<std::uint32_t>(mi));
      out.push_back(make_completion_item(
          std::string(label), 2, type_detail(cx, method.type),
          doc_for_def(prog, method_id)));
    }
  }
}

// Fields + receiver methods of one struct def (shared tail of the
// identifier-chain and call-receiver completion paths).
void append_struct_members(array &out, const program_analysis &prog,
                           pit::sema::file_id current,
                           pit::sema::def_id final_def) {
  const pit::sema::sema_context &cx = *prog.cx;
  const pit::sema::def &sd = cx.defs.get(final_def);
  const auto fields = cx.defs.slice(sd.first_child, sd.child_count);
  for (std::size_t fi = 0; fi < fields.size(); ++fi) {
    const pit::sema::def &field = fields[fi];
    if (field.kind != pit::sema::def_kind::field)
      continue;
    const std::string_view label = cx.names.text(field.name);
    if (label.empty())
      continue;
    const pit::sema::def_id field_id =
        static_cast<pit::sema::def_id>(
            static_cast<std::uint32_t>(sd.first_child) +
            static_cast<std::uint32_t>(fi));
    out.push_back(make_completion_item(
        std::string(label), 5, type_detail(cx, field.type),
        doc_for_def(prog, field_id)));
  }
  append_impl_methods(out, prog, current, final_def, true);
}

array member_completion_items(const program_analysis &prog, const unit &u,
                              pit::sema::file_id current,
                              const receiver_segment &root,
                              const std::vector<receiver_segment> &chain) {
  array out;
  if (prog.cx == nullptr || chain.empty())
    return out;
  const pit::sema::sema_context &cx = *prog.cx;

  // Resolution recorded for the root identifier token, if any (last
  // wins, matching resolve_at).
  const resolution *root_res = nullptr;
  for (const auto &res : u.resolutions) {
    const auto i = static_cast<std::uint32_t>(res.token);
    if (i < u.tokens.size() && u.tokens[i].offset == root.begin &&
        u.tokens[i].length == root.end - root.begin)
      root_res = &res;
  }

  pit::sema::def_id struct_def{pit::sema::def_id::none};
  pit::sema::type_id value_type{pit::sema::type_id::invalid};
  bool is_type_name = false;
  if (root_res != nullptr && cx.defs.valid(root_res->def)) {
    const pit::sema::def &d = cx.defs.get(root_res->def);
    if (d.kind == pit::sema::def_kind::struct_) {
      struct_def = root_res->def;
      value_type = d.type;
      is_type_name = true;
    } else {
      value_type = d.type;
      receiver_struct_def(cx, value_type, struct_def);
    }
  } else if (root_res != nullptr &&
             root_res->def_token != ast::token_id::none) {
    // Local/param with no def entry: go through its decl node's type.
    const ast::node_id decl = find_local_decl_node(u, root_res->def_token);
    if (decl != ast::node_id::none &&
        u.tree.tag(decl) != ast::node_tag::self_param) {
      struct_def =
          struct_def_from_type_node(u, cx, u.tree.lhs(decl));
      if (struct_def != pit::sema::def_id::none)
        value_type = cx.defs.get(struct_def).type;
    }
  } else if (root_res == nullptr) {
    // Bare type names record no use at static-call sites (only the
    // method token does), so fall back to a by-name struct lookup.
    const std::string_view name =
        std::string_view(u.text).substr(root.begin, root.end - root.begin);
    struct_def = find_struct_def_by_name(cx, name);
    if (struct_def != pit::sema::def_id::none) {
      value_type = cx.defs.get(struct_def).type;
      is_type_name = true;
    }
  }
  if (struct_def == pit::sema::def_id::none)
    return array{};

  if (is_type_name) {
    if (chain.size() != 1)
      return array{};
    append_impl_methods(out, prog, current, struct_def, false);
    return out;
  }

  // Walk the field chain after the root.
  pit::sema::type_id current_type = value_type;
  for (std::size_t ci = 1; ci < chain.size(); ++ci) {
    pit::sema::def_id owner{pit::sema::def_id::none};
    if (!receiver_struct_def(cx, current_type, owner))
      return array{};
    const pit::sema::def &owner_def = cx.defs.get(owner);
    const std::string_view want = std::string_view(u.text).substr(
        chain[ci].begin, chain[ci].end - chain[ci].begin);
    bool found = false;
    for (const pit::sema::def &field : cx.defs.slice(
             owner_def.first_child, owner_def.child_count)) {
      if (field.kind == pit::sema::def_kind::field &&
          cx.names.text(field.name) == want) {
        current_type = field.type;
        found = true;
        break;
      }
    }
    if (!found)
      return array{};
  }
  pit::sema::def_id final_def{pit::sema::def_id::none};
  if (!receiver_struct_def(cx, current_type, final_def))
    return array{};

  append_struct_members(out, prog, current, final_def);
  return out;
}

// Member completion when the receiver ends in a call:
// `<callee>(...).` or `<callee>(...).field.`. The callee name token's
// recorded resolution gives the fn/method def; its function type's
// elem is the return type the trailing fields walk from.
array member_completion_items_call(const program_analysis &prog,
                                   const unit &u,
                                   pit::sema::file_id current,
                                   const receiver_expr &recv) {
  array out;
  if (prog.cx == nullptr || recv.chain.empty())
    return out;
  const pit::sema::sema_context &cx = *prog.cx;
  const receiver_segment &call_seg = recv.chain.back();
  const resolution *call_res = nullptr;
  for (const auto &res : u.resolutions) {
    const auto i = static_cast<std::uint32_t>(res.token);
    if (i < u.tokens.size() && u.tokens[i].offset == call_seg.begin &&
        u.tokens[i].length == call_seg.end - call_seg.begin)
      call_res = &res;
  }
  if (call_res == nullptr || !cx.defs.valid(call_res->def))
    return out;
  const pit::sema::def &callee = cx.defs.get(call_res->def);
  if (!cx.types.is_compound(callee.type))
    return out;
  const pit::sema::type_info &fn_info = cx.types.info(callee.type);
  if (fn_info.kind != pit::sema::type_kind::fn)
    return out;
  pit::sema::type_id current_type = fn_info.elem;
  for (const receiver_segment &seg : recv.trailing) {
    pit::sema::def_id owner{pit::sema::def_id::none};
    if (!receiver_struct_def(cx, current_type, owner))
      return array{};
    const pit::sema::def &owner_def = cx.defs.get(owner);
    const std::string_view want = std::string_view(u.text).substr(
        seg.begin, seg.end - seg.begin);
    bool found = false;
    for (const pit::sema::def &field : cx.defs.slice(
             owner_def.first_child, owner_def.child_count)) {
      if (field.kind == pit::sema::def_kind::field &&
          cx.names.text(field.name) == want) {
        current_type = field.type;
        found = true;
        break;
      }
    }
    if (!found)
      return array{};
  }
  pit::sema::def_id final_def{pit::sema::def_id::none};
  if (!receiver_struct_def(cx, current_type, final_def))
    return array{};
  append_struct_members(out, prog, current, final_def);
  return out;
}

struct enclosing_fn {
  ast::node_id fn{ast::node_id::none};
  std::uint32_t body_begin{0};
  std::uint32_t body_end{0};
};

std::optional<enclosing_fn> find_enclosing_fn(const unit &u,
                                              std::uint32_t cursor_off) {
  std::optional<enclosing_fn> best;
  if (!u.parsed)
    return best;
  for (std::uint32_t i = 0; i < u.tree.node_count(); ++i) {
    const ast::node_id id = static_cast<ast::node_id>(i);
    if (u.tree.tag(id) != ast::node_tag::fn_decl)
      continue;
    const ast::node_id body = u.tree.rhs(id);
    if (body == ast::node_id::none || u.tree.tag(body) != ast::node_tag::block)
      continue;
    const auto brace_idx =
        static_cast<std::uint32_t>(u.tree.main_token(body));
    if (brace_idx >= u.tokens.size())
      continue;
    const std::uint32_t begin = u.tokens[brace_idx].offset;
    std::uint32_t end = static_cast<std::uint32_t>(u.text.size());
    int depth = 0;
    for (std::size_t ti = brace_idx; ti < u.tokens.size(); ++ti) {
      const auto type = static_cast<pit::lex::token_type>(u.tokens[ti].type);
      if (type == pit::lex::token_type::left_brace) {
        ++depth;
      } else if (type == pit::lex::token_type::right_brace) {
        if (--depth == 0) {
          end = u.tokens[ti].offset + u.tokens[ti].length;
          break;
        }
      }
    }
    if (cursor_off < begin || cursor_off > end)
      continue;
    if (!best.has_value() || begin > best->body_begin)
      best = enclosing_fn{id, begin, end};
  }
  return best;
}

array bare_completion_items(const program_analysis &prog, const unit &u,
                            pit::sema::file_id current,
                            std::uint32_t cursor_off) {
  array out;
  std::set<std::pair<std::string, long long>> seen;
  const auto add = [&](std::string label, long long kind,
                       std::string detail, std::string doc) {
    if (label.empty())
      return;
    if (!seen.emplace(label, kind).second)
      return;
    out.push_back(make_completion_item(std::move(label), kind,
                                       std::move(detail), std::move(doc)));
  };

  // Keywords mirroring pit::lex::keyword_table in token_type.hpp
  // (the `kw_*` entries plus the none/true/false literals that table
  // also carries). Punctuation/logical spellings are not keywords.
  static constexpr std::array<std::string_view, 25> keywords{
      "public",   "private", "const",  "if",       "else",    "while",
      "for",      "fn",      "extern", "return",   "continue", "break",
      "struct",   "impl",    "let",    "static",   "try",     "errdefer",
      "defer",    "error",   "as",     "type",     "none",    "true",
      "false"};
  for (const std::string_view kw : keywords)
    add(std::string(kw), 14, {}, {});

  const pit::sema::sema_context *cx = prog.cx.get();
  if (cx != nullptr) {
    pit::sema::def_id module_id{pit::sema::def_id::none};
    for (std::uint32_t i = 1;
         i < static_cast<std::uint32_t>(cx->defs.end_id()); ++i) {
      const pit::sema::def_id id = static_cast<pit::sema::def_id>(i);
      if (cx->defs.get(id).kind == pit::sema::def_kind::module) {
        module_id = id;
        break;
      }
    }
    if (module_id != pit::sema::def_id::none) {
      for (std::uint32_t i = 1;
           i < static_cast<std::uint32_t>(cx->defs.end_id()); ++i) {
        const pit::sema::def_id id = static_cast<pit::sema::def_id>(i);
        const pit::sema::def &d = cx->defs.get(id);
        if (d.parent != module_id || !def_visible_from(d, current))
          continue;
        long long kind = -1;
        switch (d.kind) {
        case pit::sema::def_kind::fn:
        case pit::sema::def_kind::extern_fn:
          kind = 3; // Function
          break;
        case pit::sema::def_kind::struct_:
          kind = 23; // Struct
          break;
        case pit::sema::def_kind::const_:
        case pit::sema::def_kind::static_:
          kind = 21; // Constant
          break;
        default:
          // v1: impls, type aliases, and error names are not offered
          // in bare context.
          continue;
        }
        add(std::string(cx->names.text(d.name)), kind,
            type_detail(*cx, d.type), doc_for_def(prog, id));
      }
    }
  }

  // Enclosing-function params/locals (heuristic, see block comment).
  const auto enclosing = find_enclosing_fn(u, cursor_off);
  if (enclosing.has_value()) {
    const ast::fn_extra fe = u.tree.extra<ast::fn_extra>(
        u.tree.lhs_extra(enclosing->fn));
    for (const ast::node_id p : u.tree.range<ast::node_id>(fe.params)) {
      const ast::node_tag tag = u.tree.tag(p);
      if (tag != ast::node_tag::param && tag != ast::node_tag::self_param)
        continue;
      std::string detail;
      if (cx != nullptr) {
        const ast::token_id name_tok = u.tree.main_token(p);
        for (std::uint32_t i = 1;
             i < static_cast<std::uint32_t>(cx->defs.end_id()); ++i) {
          const pit::sema::def &pd =
              cx->defs.get(static_cast<pit::sema::def_id>(i));
          if (pd.kind == pit::sema::def_kind::param &&
              pd.file == current && pd.name_token == name_tok) {
            detail = type_detail(*cx, pd.type);
            break;
          }
        }
      }
      add(std::string(unit_token_text(u, u.tree.main_token(p))), 6,
          std::move(detail), {});
    }
    for (std::uint32_t i = 0; i < u.tree.node_count(); ++i) {
      const ast::node_id id = static_cast<ast::node_id>(i);
      const ast::node_tag tag = u.tree.tag(id);
      if (tag != ast::node_tag::let_decl &&
          tag != ast::node_tag::var_decl &&
          tag != ast::node_tag::const_decl)
        continue;
      const ast::token_id name_tok = u.tree.main_token(id);
      const auto ti = static_cast<std::uint32_t>(name_tok);
      if (ti >= u.tokens.size())
        continue;
      const std::uint32_t off = u.tokens[ti].offset;
      if (off < enclosing->body_begin || off > cursor_off ||
          off > enclosing->body_end)
        continue;
      std::string detail;
      const ast::node_id type_node = u.tree.lhs(id);
      if (type_node != ast::node_id::none &&
          u.tree.tag(type_node) == ast::node_tag::type_name)
        detail = std::string(
            unit_token_text(u, u.tree.main_token(type_node)));
      add(std::string(unit_token_text(u, name_tok)), 6, std::move(detail),
          {});
    }
  }
  return out;
}

class server {
public:
  server(std::istream &in, std::ostream &out, std::string_view version)
      : _in(in), _out(out), _version(version) {}

  int run() {
    std::string body;
    while (read_message(body)) {
      bool keep_going = true;
      try {
        keep_going = handle_message(body);
      } catch (...) {
        // Malformed input must never take the server down: drop the
        // offending message and keep serving.
        keep_going = true;
      }
      if (!keep_going)
        break;
    }
    // LSP exit codes: 0 only when shutdown was requested before exit
    // (or the stream ended after shutdown); 1 otherwise.
    return _shutdown_requested ? 0 : 1;
  }

private:
  static constexpr std::size_t kMaxMessageBytes = 16 * 1024 * 1024;
  static constexpr int kInvalidRequest = -32600;
  static constexpr int kServerNotInitialized = -32002;

  std::istream &_in;
  std::ostream &_out;
  std::string _version;
  std::unordered_map<std::string, document> _docs;
  std::vector<std::string> _open_order;
  // One snapshot per project group (see group_key_for_path): open
  // buffers from unrelated projects never share a module scope.
  std::map<std::string, program_analysis> _programs;
  std::optional<std::filesystem::path> _std_root_explicit;
  std::optional<std::filesystem::path> _workspace_root;
  std::optional<std::filesystem::path> _std_root;
  bool _initialized{false};
  bool _shutdown_requested{false};

  // Parse a non-negative decimal length. Returns false on empty,
  // non-numeric, negative, overflowing, or over-cap values.
  static bool parse_content_length(std::string_view raw,
                                   std::size_t &out) {
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t'))
      raw.remove_prefix(1);
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t'))
      raw.remove_suffix(1);
    if (raw.empty())
      return false;
    std::size_t value = 0;
    for (const char c : raw) {
      if (c < '0' || c > '9')
        return false;
      value = value * 10 + static_cast<std::size_t>(c - '0');
      if (value > kMaxMessageBytes)
        return false;
    }
    out = value;
    return true;
  }

  bool read_message(std::string &body) {
    std::size_t length = 0;
    bool have_length = false;
    bool bad_length = false;
    std::string line;
    while (std::getline(_in, line)) {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      if (line.empty())
        break;
      constexpr std::string_view prefix = "Content-Length:";
      if (line.compare(0, prefix.size(), prefix) == 0) {
        std::size_t parsed = 0;
        if (parse_content_length(
                std::string_view(line).substr(prefix.size()), parsed))
          length = parsed;
        else
          bad_length = true;
        have_length = true;
      }
    }
    if (!_in || bad_length || !have_length || length == 0)
      return false;
    body.assign(length, '\0');
    _in.read(body.data(), static_cast<std::streamsize>(length));
    return static_cast<std::size_t>(_in.gcount()) == length;
  }

  void send(const value &msg) {
    const std::string body = json::serialize(msg);
    _out << "Content-Length: " << body.size() << "\r\n\r\n" << body;
    _out.flush();
  }

  void send_response(const value &id, const value &result) {
    send(value(object{{"jsonrpc", value(k_jsonrpc)},
                      {"id", id},
                      {"result", result}}));
  }

  void send_error(const value *id, int code, std::string_view message) {
    value id_value = id != nullptr ? *id : value(nullptr);
    send(value(
        object{{"jsonrpc", value(k_jsonrpc)},
               {"id", id_value},
               {"error", value(object{{"code", value(static_cast<long long>(code))},
                                              {"message", value(message)}})}}));
  }

  void send_diagnostics(const std::string &uri,
                        const std::vector<diagnostic> &diagnostics) {
    array diags;
    for (const auto &d : diagnostics)
      diags.push_back(diagnostic_to_json(d));
    send(value(object{
        {"jsonrpc", value(k_jsonrpc)},
        {"method", value("textDocument/publishDiagnostics")},
        {"params", value(object{{"uri", value(uri)},
                                        {"diagnostics", value(std::move(diags))}})}}));
  }

  // Capture stdRoot / workspace root from `initialize` params. An
  // explicit stdRoot wins; otherwise the workspace root (rootUri, else
  // the first workspace folder) is searched by ancestors for
  // `stdlib/pit/std/src`. The opened-file fallback runs lazily in
  // resolve_std_root, since no file is open yet here.
  void capture_initialize_params(const object &p) {
    if (const value *opts = value_find(p, "initializationOptions");
        opts != nullptr && opts->is_object()) {
      if (const value *std_root = value_find(*opts, "stdRoot");
          std_root != nullptr && std_root->is_string() &&
          !std_root->as_string().empty()) {
        const std::string &text = std_root->as_string();
        if (text.starts_with("file:")) {
          if (auto decoded = uri_to_path(text))
            _std_root_explicit = *decoded;
        } else {
          _std_root_explicit = std::filesystem::path(text);
        }
      }
    }

    std::optional<std::filesystem::path> workspace;
    if (const value *root_uri = value_find(p, "rootUri");
        root_uri != nullptr && root_uri->is_string() &&
        !root_uri->as_string().empty()) {
      workspace = uri_to_path(root_uri->as_string());
    }
    if (!workspace) {
      if (const value *folders = value_find(p, "workspaceFolders");
          folders != nullptr && folders->is_array() &&
          !folders->as_array().empty()) {
        const value &first = folders->as_array().front();
        if (first.is_object()) {
          if (const value *folder_uri = value_find(first, "uri");
              folder_uri != nullptr && folder_uri->is_string())
            workspace = uri_to_path(folder_uri->as_string());
        }
      }
    }
    if (workspace)
      _workspace_root = *workspace;

    if (_std_root_explicit) {
      _std_root = _std_root_explicit;
    } else if (_workspace_root) {
      if (auto found = find_std_root_from(*_workspace_root))
        _std_root = *found;
    }
  }

  std::optional<std::filesystem::path>
  resolve_std_root(const std::vector<unit> &seeds) {
    if (_std_root_explicit)
      return _std_root_explicit;
    if (_std_root)
      return _std_root;
    if (_workspace_root) {
      if (auto found = find_std_root_from(*_workspace_root)) {
        _std_root = *found;
        return *found;
      }
    }
    for (const auto &seed : seeds) {
      if (!seed.has_path)
        continue;
      if (auto found = find_std_root_from(seed.path.parent_path())) {
        _std_root = *found;
        return *found;
      }
    }
    return std::nullopt;
  }

  // Snapshot index of the unit serving `uri` (open buffer or imported
  // from disk), if any.
  std::optional<std::size_t>
  find_unit_index(const program_analysis &prog, std::string_view uri) const {
    for (std::size_t i = 0; i < prog.units.size(); ++i) {
      if (prog.units[i].uri == uri)
        return i;
    }
    return std::nullopt;
  }

  // Declaration location for a resolution target, when its def token
  // is known: the def file's unit uri and the token's range there.
  // File ids are 1-based snapshot indices (see build_program).
  bool def_location(const program_analysis &prog, const resolution &target,
                    std::string &uri_out, range &range_out) const {
    const auto file = static_cast<std::uint32_t>(target.def_file);
    if (file == 0 || file > prog.units.size())
      return false;
    const unit &def_unit = prog.units[file - 1];
    const auto idx = static_cast<std::uint32_t>(target.def_token);
    if (idx >= def_unit.tokens.size())
      return false;
    uri_out = def_unit.uri;
    range_out = token_range(def_unit.tokens[idx], def_unit.text,
                            line_starts(def_unit.text));
    return true;
  }

  // textDocument/position params -> uri + position, or false when any
  // part is absent or mistyped (callers answer null/empty, never an
  // error, matching the hover discipline).
  bool parse_position_params(const object &p, std::string &uri,
                             position &pos) const {
    const value *doc = value_find(p, "textDocument");
    const value *uri_v = doc != nullptr ? value_find(*doc, "uri") : nullptr;
    const value *pos_v = value_find(p, "position");
    if (uri_v == nullptr || !uri_v->is_string() || pos_v == nullptr ||
        !pos_v->is_object())
      return false;
    const value *line = value_find(pos_v->as_object(), "line");
    const value *ch = value_find(pos_v->as_object(), "character");
    std::uint32_t line_no = 0;
    std::uint32_t col_no = 0;
    if (!json_u32(line, line_no) || !json_u32(ch, col_no))
      return false;
    uri = uri_v->as_string();
    pos = position{line_no, col_no};
    return true;
  }

  // Project-group key for a file path: nearest ancestor directory
  // containing build.orchard, else the workspace root when the path
  // is under it, else the file's own directory. Pathless documents
  // share the empty-key group. Open buffers in different groups are
  // analyzed as separate programs (no cross-project name collisions);
  // @import expansion still pulls files into the importer's group.
  std::string group_key_for_path(const std::filesystem::path &path) const {
    if (path.empty())
      return {};
    const auto canon = canonical_key(path);
    for (auto dir = canon.parent_path();; dir = dir.parent_path()) {
      std::error_code ec;
      if (std::filesystem::is_regular_file(dir / "build.orchard", ec))
        return canonical_key(dir).string();
      if (!dir.has_parent_path() || dir.parent_path() == dir)
        break;
    }
    if (_workspace_root) {
      const auto ws = canonical_key(*_workspace_root);
      const auto rel = canon.lexically_relative(ws);
      if (!rel.empty() && *rel.begin() != std::filesystem::path(".."))
        return ws.string();
    }
    return canon.parent_path().string();
  }

  std::string group_key_for_uri(const std::string &uri) const {
    const auto path = uri_to_path(uri);
    if (!path)
      return {};
    return group_key_for_path(*path);
  }

  // Load a never-opened file:// document from disk (hover/definition
  // on an unopened file). Inserted like didOpen (a later didOpen
  // buffer wins); false when the URI has no readable file.
  bool load_document_from_disk(const std::string &uri) {
    if (_docs.contains(uri))
      return true;
    const auto path = uri_to_path(uri);
    if (!path)
      return false;
    std::string text;
    if (!read_file_text(*path, text))
      return false;
    _open_order.push_back(uri);
    _docs[uri].text = std::move(text);
    return true;
  }

  // Snapshot for `uri`'s group, (re)building it when missing or
  // empty. Loads unopened files from disk on demand first.
  const program_analysis *ensure_program_for_uri(const std::string &uri) {
    (void)load_document_from_disk(uri);
    const std::string key = group_key_for_uri(uri);
    auto it = _programs.find(key);
    if (it == _programs.end() || it->second.units.empty()) {
      rebuild_and_publish(key);
      it = _programs.find(key);
    }
    return it == _programs.end() ? nullptr : &it->second;
  }

  // Build a fresh whole-program snapshot from the open buffers:
  // lex/parse each seed, expand `@import`s (disk text for unopened
  // files, buffer text winning for open ones, canonical dedup making
  // cycles terminate), then run the driver's sema phases over one
  // shared context. Missing imports become per-file diagnostics and
  // never stop the remaining units from analyzing.
  program_analysis build_program(const std::string &group_key) {
    program_analysis prog;
    std::set<std::filesystem::path> seen;
    for (const auto &uri : _open_order) {
      if (group_key_for_uri(uri) != group_key)
        continue;
      const auto it = _docs.find(uri);
      if (it == _docs.end())
        continue;
      unit u;
      u.uri = uri;
      u.text = it->second.text;
      u.open = true;
      if (auto decoded = uri_to_path(uri)) {
        u.path = canonical_key(*decoded);
        u.has_path = true;
        seen.insert(u.path);
      }
      prog.units.push_back(std::move(u));
    }

    const auto std_root = resolve_std_root(prog.units);

    for (std::size_t i = 0; i < prog.units.size(); ++i) {
      lex_parse_unit(prog.units[i]);
      if (!prog.units[i].parsed || !prog.units[i].has_path)
        continue;
      const auto importer_dir = prog.units[i].path.parent_path();
      const auto importer_starts = line_starts(prog.units[i].text);
      const auto imports = collect_unit_imports(prog.units[i]);
      const auto add_missing = [&](const import_ref &imp) {
        unit &importer = prog.units[i];
        range r{{0, 0}, {0, 0}};
        const auto idx = static_cast<std::uint32_t>(imp.first_token);
        if (idx < importer.tokens.size())
          r = token_range(importer.tokens[idx], importer.text,
                          importer_starts);
        importer.diagnostics.push_back(
            diagnostic{r, kSevError,
                       "cannot find module '" + join_dotted(imp.segments) +
                           "'"});
      };
      for (const auto &imp : imports) {
        std::vector<std::string_view> segments;
        segments.reserve(imp.segments.size());
        for (const auto &segment : imp.segments)
          segments.push_back(segment);
        auto found = common::io::find_import_file(importer_dir, segments,
                                                  std_root);
        if (!found) {
          add_missing(imp);
          continue;
        }
        const auto canon = canonical_key(*found);
        if (seen.contains(canon))
          continue;
        std::string disk_text;
        if (!read_file_text(canon, disk_text)) {
          add_missing(imp);
          continue;
        }
        seen.insert(canon);
        unit imported;
        imported.uri = path_to_uri(canon);
        imported.path = canon;
        imported.has_path = true;
        imported.open = false;
        imported.text = std::move(disk_text);
        prog.units.push_back(std::move(imported));
      }
    }

    const bool any_parsed =
        std::any_of(prog.units.begin(), prog.units.end(),
                    [](const unit &u) { return u.parsed; });
    if (!any_parsed)
      return prog;

    prog.cx = std::make_unique<pit::sema::sema_context>(64 * 1024);
    pit::sema::sema_context &cx = *prog.cx;
    auto &units = prog.units;

    // One shared module: every file's top-level declarations land in
    // the same scope so cross-file calls resolve (mirrors
    // driver/sema.cpp analyze_all, adapted to per-unit storage).
    pit::sema::def module_def;
    module_def.kind = pit::sema::def_kind::module;
    module_def.file = static_cast<pit::sema::file_id>(1);
    const pit::sema::def_id module_id = cx.defs.add(module_def);

    pit::sema::module_scope scope;
    scope.push();

    std::vector<pit::sema::token_text_fn> text_fns;
    text_fns.reserve(units.size());
    for (const auto &u : units) {
      text_fns.push_back(
          [tokens = std::span<const common::lexing::token>(
               u.tokens.data(), u.tokens.size()),
           text = std::string_view(u.text)](ast::token_id tok) {
            const auto i = static_cast<std::uint32_t>(tok);
            if (i >= tokens.size())
              return std::string_view{};
            return token_text(tokens[i], text);
          });
    }

    for (std::size_t ui = 0; ui < units.size(); ++ui) {
      if (!units[ui].parsed)
        continue;
      const auto file = static_cast<pit::sema::file_id>(ui + 1);
      auto items =
          pit::sema::gather_decl_items(units[ui].tree, cx, text_fns[ui]);
      pit::sema::collect_declarations(cx, file, module_id, items, scope);
    }

    // Validate selective imports now that every unit has contributed
    // its top-level names to the shared module scope.
    for (std::size_t ui = 0; ui < units.size(); ++ui) {
      if (!units[ui].parsed)
        continue;
      const auto file = static_cast<pit::sema::file_id>(ui + 1);
      const auto &tree = units[ui].tree;
      for (ast::node_id n : tree.items()) {
        if (tree.tag(n) != ast::node_tag::import)
          continue;
        const auto extra =
            tree.extra<ast::import_extra>(tree.lhs_extra(n));
        for (ast::node_id s :
             tree.range<ast::node_id>(extra.selected)) {
          const auto name =
              cx.names.intern(text_fns[ui](tree.main_token(s)));
          const auto found = pit::sema::is_valid(name)
                                 ? scope.lookup(name)
                                 : std::optional<pit::sema::def_id>{};
          if (!found) {
            cx.diags.error(file, tree.main_token(s),
                           "imported name '{}' was not found",
                           std::string(text_fns[ui](tree.main_token(s))));
          } else {
            // Selective imports obey file visibility like any other
            // cross-file reference: a private decl cannot be imported.
            const pit::sema::def &d = cx.defs.get(*found);
            if (!d.is_public && d.file != file &&
                d.file != pit::sema::file_id::none) {
              cx.diags.error(file, tree.main_token(s),
                             "imported name '{}' is private to another file",
                             std::string(text_fns[ui](tree.main_token(s))));
            }
          }
        }
      }
      if (cx.diags.has_errors())
        break;
    }

    {
      std::vector<const ast::tree *> trees;
      std::vector<pit::sema::file_id> files;
      std::vector<pit::sema::token_text_fn> texts;
      trees.reserve(units.size());
      files.reserve(units.size());
      texts.reserve(units.size());
      for (std::size_t ui = 0; ui < units.size(); ++ui) {
        if (!units[ui].parsed)
          continue;
        trees.push_back(&units[ui].tree);
        files.push_back(static_cast<pit::sema::file_id>(ui + 1));
        texts.push_back(text_fns[ui]);
      }
      if (!trees.empty())
        pit::sema::resolve_all_signatures(cx, trees, files, module_id,
                                          scope, texts);
    }

    if (!cx.diags.has_errors()) {
      for (std::size_t ui = 0; ui < units.size(); ++ui) {
        if (!units[ui].parsed)
          continue;
        const auto file = static_cast<pit::sema::file_id>(ui + 1);
        std::vector<pit::sema::resolved_use> uses;
        pit::sema::check_bodies(cx, units[ui].tree, file, module_id, scope,
                                text_fns[ui], &uses);
        for (const auto &use : uses)
          units[ui].resolutions.push_back(
              resolution{use.token, use.def, use.def_file, use.def_token,
                         "```pit\n" + use.detail + "\n```"});
      }
    }
    scope.pop();

    std::vector<std::vector<std::uint32_t>> starts_all;
    starts_all.reserve(units.size());
    for (const auto &u : units)
      starts_all.push_back(line_starts(u.text));

    for (const auto &diag : cx.diags.all()) {
      int sev = kSevError;
      if (diag.sev == pit::sema::severity::warning)
        sev = kSevWarning;
      else if (diag.sev == pit::sema::severity::note)
        sev = kSevInformation;
      const auto fi = static_cast<std::size_t>(diag.file);
      std::size_t target_index = 0;
      if (fi >= 1 && fi <= units.size())
        target_index = fi - 1;
      unit *target = &units[target_index];
      const auto idx = static_cast<std::uint32_t>(diag.token);
      range r{{0, 0}, {0, 0}};
      if (idx < target->tokens.size())
        r = token_range(target->tokens[idx], target->text,
                        starts_all[target_index]);
      target->diagnostics.push_back(
          diagnostic{r, sev, std::string(diag.message)});
    }

    return prog;
  }

  // Rebuild the program snapshot and publish diagnostics for every
  // unit (open or imported from disk). URIs published last time that
  // no longer have a unit (closed, or no longer imported) get one
  // final empty publish so the client drops their squiggles.
  void rebuild_and_publish(const std::string &group_key) {
    auto &prog = _programs[group_key];
    std::vector<std::string> old_order = std::move(prog.published_order);
    prog = build_program(group_key);
    std::set<std::string> current;
    std::vector<std::string> current_order;
    for (const auto &u : prog.units) {
      send_diagnostics(u.uri, u.diagnostics);
      if (current.insert(u.uri).second)
        current_order.push_back(u.uri);
    }
    for (const auto &uri : old_order) {
      if (!current.contains(uri))
        send_diagnostics(uri, {});
    }
    prog.published_order = std::move(current_order);
  }

  // Returns false when the server should stop after this message.
  bool handle_message(const std::string &body) {
    auto parsed = json::parse(body);
    if (!parsed) {
      send_error(nullptr, kParseError, "parse error");
      return true;
    }
    const value &msg = *parsed;
    if (!msg.is_object())
      return true;
    const value *method = msg.find("method");
    if (method == nullptr || !method->is_string())
      return true;
    const std::string &name = method->as_string();
    const value *id = msg.find("id");
    const bool is_request = id != nullptr && !id->is_null();
    const value *params = msg.find("params");
    const object empty;
    const object &p =
        params != nullptr && params->is_object() ? params->as_object() : empty;

    // Lifecycle (LSP spec): `exit` is always honored; nothing else is
    // processed before `initialize`, and after `shutdown` only `exit`
    // is. Requests in the wrong state get an error instead of being
    // handled as normal requests.
    if (name == "exit")
      return false;

    if (!_initialized) {
      if (name == "initialize") {
        _initialized = true;
        capture_initialize_params(p);
        // An id-less initialize is a notification: dispatch it (mark
        // initialized) but send no response, mirroring shutdown below.
        if (is_request)
          send_response(*id, value(object{
                                 {"capabilities",
                                  value(object{
                                      {"textDocumentSync", value(1LL)},
                                      {"hoverProvider", value(true)},
                                       {"definitionProvider", value(true)},
                                       {"referencesProvider", value(true)},
                                       {"documentSymbolProvider", value(true)},
                                       {"completionProvider",
                                        value(object{
                                            {"triggerCharacters",
                                             value(array{value(".")})}})},
                                  })},
                                 {"serverInfo",
                                  value(object{{"name", value("pit-lsp")},
                                               {"version", value(_version)}})},
                             }));
      } else if (is_request) {
        send_error(id, kServerNotInitialized, "server not initialized");
      }
      return true;
    }

    if (_shutdown_requested) {
      if (is_request)
        send_error(id, kInvalidRequest, "server has shut down");
      return true;
    }

    if (name == "initialize") {
      if (is_request)
        send_error(id, kInvalidRequest, "server already initialized");
      return true;
    }
    if (name == "shutdown") {
      _shutdown_requested = true;
      if (is_request)
        send_response(*id, value(nullptr));
      return true;
    }
    if (name == "initialized")
      return true;

    if (name == "textDocument/didOpen") {
      const value *doc = value_find(p, "textDocument");
      const auto *uri = doc != nullptr ? value_find(*doc, "uri") : nullptr;
      const auto *text = doc != nullptr ? value_find(*doc, "text") : nullptr;
      if (uri != nullptr && uri->is_string() && text != nullptr &&
          text->is_string()) {
        const std::string &key = uri->as_string();
        if (!_docs.contains(key))
          _open_order.push_back(key);
        _docs[key].text = text->as_string();
        rebuild_and_publish(group_key_for_uri(key));
      }
      return true;
    }
    if (name == "textDocument/didChange") {
      const value *doc = value_find(p, "textDocument");
      const auto *uri = doc != nullptr ? value_find(*doc, "uri") : nullptr;
      const auto *changes = value_find(p, "contentChanges");
      if (uri != nullptr && uri->is_string() && changes != nullptr &&
          changes->is_array()) {
        // Full-sync: every change carries the whole document text, so
        // apply them in order (the last valid one wins) and publish
        // once. Malformed entries are skipped, never thrown on.
        std::string new_text;
        bool changed = false;
        for (const value &change : changes->as_array()) {
          if (!change.is_object())
            continue;
          const auto *text = value_find(change, "text");
          if (text != nullptr && text->is_string()) {
            new_text = text->as_string();
            changed = true;
          }
        }
        auto it = _docs.find(uri->as_string());
        if (changed && it != _docs.end()) {
          it->second.text = std::move(new_text);
          rebuild_and_publish(group_key_for_uri(uri->as_string()));
        }
      }
      return true;
    }
    if (name == "textDocument/didClose") {
      const value *doc = value_find(p, "textDocument");
      const auto *uri = doc != nullptr ? value_find(*doc, "uri") : nullptr;
      if (uri != nullptr && uri->is_string()) {
        // Clearing diagnostics is the client's cue to drop the squiggles;
        // the rebuild publishes an empty set for the closed document
        // (it disappears from the snapshot unless another open file
        // still imports it from disk) before forgetting it here.
        if (_docs.erase(uri->as_string()) != 0) {
          std::erase(_open_order, uri->as_string());
          rebuild_and_publish(group_key_for_uri(uri->as_string()));
        }
      }
      return true;
    }
    if (name == "textDocument/hover") {
      value result(nullptr);
      const value *doc = value_find(p, "textDocument");
      const auto *uri = doc != nullptr ? value_find(*doc, "uri") : nullptr;
      const auto *pos = value_find(p, "position");
      const program_analysis *prog = nullptr;
      const unit *hovered = nullptr;
      if (uri != nullptr && uri->is_string()) {
        prog = ensure_program_for_uri(uri->as_string());
        if (prog != nullptr) {
          for (const auto &candidate : prog->units) {
            if (candidate.uri == uri->as_string()) {
              hovered = &candidate;
              break;
            }
          }
        }
      }
      if (pos != nullptr && pos->is_object() && hovered != nullptr) {
        const auto *line = value_find(pos->as_object(), "line");
        const auto *ch = value_find(pos->as_object(), "character");
        std::uint32_t line_no = 0;
        std::uint32_t col_no = 0;
        // Type-check before converting: as_number() on a non-number
        // throws, and a malformed hover must drop to a null result.
        if (json_u32(line, line_no) && json_u32(ch, col_no)) {
          const resolution *res =
              resolve_at(*hovered, position{line_no, col_no});
          if (res != nullptr) {
            std::string text = res->detail;
            if (std::string doc = doc_for_resolution(*prog, *res);
                !doc.empty())
              text += "\n\n" + doc;
            result = value(object{
                {"contents",
                 value(object{{"kind", value("markdown")},
                                      {"value", value(text)}})}});
          }
        }
      }
      if (is_request)
        send_response(*id, result);
      return true;
    }
    if (name == "textDocument/completion") {
      // Always an array for requests: malformed params, unknown or
      // unopened documents, out-of-range positions, and unresolvable
      // receivers all degrade to empty rather than an error.
      array result;
      const value *doc_value = value_find(p, "textDocument");
      const auto *uri =
          doc_value != nullptr ? value_find(*doc_value, "uri") : nullptr;
      const auto *pos = value_find(p, "position");
      const unit *current_unit = nullptr;
      std::size_t current_index = 0;
      const program_analysis *prog = nullptr;
      if (uri != nullptr && uri->is_string()) {
        prog = ensure_program_for_uri(uri->as_string());
        if (prog != nullptr) {
          for (std::size_t ui = 0; ui < prog->units.size(); ++ui) {
            if (prog->units[ui].uri == uri->as_string()) {
              current_unit = &prog->units[ui];
              current_index = ui;
              break;
            }
          }
        }
      }
      if (pos != nullptr && pos->is_object() && current_unit != nullptr) {
        const auto *line = value_find(pos->as_object(), "line");
        const auto *ch = value_find(pos->as_object(), "character");
        std::uint32_t line_no = 0;
        std::uint32_t col_no = 0;
        if (json_u32(line, line_no) && json_u32(ch, col_no)) {
          const auto starts = line_starts(current_unit->text);
          if (line_no < starts.size()) {
            const std::uint32_t off = position_to_offset(
                position{line_no, col_no}, current_unit->text, starts);
            const auto &text = current_unit->text;
            std::uint32_t prefix_begin = off;
            while (prefix_begin > 0 &&
                   is_word_char(text[prefix_begin - 1]))
              --prefix_begin;
            const auto current_file =
                static_cast<pit::sema::file_id>(current_index + 1);
            if (prefix_begin > 0 && text[prefix_begin - 1] == '.') {
              if (const auto recv = parse_receiver_expr(
                      text, prefix_begin - 1);
                  recv.has_value()) {
                if (recv->has_call)
                  result = member_completion_items_call(
                      *prog, *current_unit, current_file, *recv);
                else if (!recv->chain.empty())
                  result = member_completion_items(*prog, *current_unit,
                                                   current_file,
                                                   recv->chain.front(),
                                                   recv->chain);
              }
            } else {
              result = bare_completion_items(*prog, *current_unit,
                                             current_file, off);
            }
          }
        }
      }
      if (is_request)
        send_response(*id, value(std::move(result)));
      return true;
    }

    if (name == "textDocument/definition") {
      value result(nullptr);
      std::string uri;
      position pos;
      if (parse_position_params(p, uri, pos)) {
        const program_analysis *prog = ensure_program_for_uri(uri);
        if (prog != nullptr) {
          if (const auto idx = find_unit_index(*prog, uri)) {
            if (const auto target =
                    target_at(prog->units[*idx], *idx, pos)) {
              std::string def_uri;
              range def_bounds{{0, 0}, {0, 0}};
              if (def_location(*prog, *target, def_uri, def_bounds))
                result = location_to_json(def_uri, def_bounds);
            }
          }
        }
      }
      if (is_request)
        send_response(*id, result);
      return true;
    }
    if (name == "textDocument/references") {
      array locations;
      std::string uri;
      position pos;
      std::optional<resolution> target;
      const program_analysis *prog = nullptr;
      if (parse_position_params(p, uri, pos)) {
        prog = ensure_program_for_uri(uri);
        if (prog != nullptr) {
          if (const auto idx = find_unit_index(*prog, uri))
            target = target_at(prog->units[*idx], *idx, pos);
        }
      }
      if (prog != nullptr && target &&
          (target->def != pit::sema::def_id::none ||
           target->def_token != ast::token_id::none)) {
        bool include_decl = false;
        if (const value *ctx = value_find(p, "context");
            ctx != nullptr && ctx->is_object()) {
          if (const value *inc = value_find(*ctx, "includeDeclaration");
              inc != nullptr && inc->is_bool())
            include_decl = inc->as_bool();
        }
        struct found_loc {
          std::string uri;
          range bounds;
        };
        std::vector<found_loc> found;
        bool saw_decl = false;
        const auto def_file_no =
            static_cast<std::uint32_t>(target->def_file);
        for (std::size_t ui = 0; ui < prog->units.size(); ++ui) {
          const unit &u = prog->units[ui];
          const auto starts = line_starts(u.text);
          for (const auto &res : u.resolutions) {
            if (!same_target(*target, res))
              continue;
            const bool is_decl =
                static_cast<std::uint32_t>(ui) + 1 == def_file_no &&
                res.token == target->def_token;
            if (is_decl) {
              saw_decl = true;
              if (!include_decl)
                continue;
            }
            const auto ti = static_cast<std::uint32_t>(res.token);
            if (ti >= u.tokens.size())
              continue;
            found.push_back(found_loc{
                u.uri, token_range(u.tokens[ti], u.text, starts)});
          }
        }
        if (include_decl && !saw_decl) {
          std::string def_uri;
          range def_bounds{{0, 0}, {0, 0}};
          if (def_location(*prog, *target, def_uri, def_bounds))
            found.push_back(
                found_loc{std::move(def_uri), def_bounds});
        }
        std::sort(found.begin(), found.end(),
                  [](const found_loc &a, const found_loc &b) {
                    if (a.uri != b.uri)
                      return a.uri < b.uri;
                    if (a.bounds.start.line != b.bounds.start.line)
                      return a.bounds.start.line < b.bounds.start.line;
                    return a.bounds.start.character <
                           b.bounds.start.character;
                  });
        for (auto &loc : found)
          locations.push_back(location_to_json(loc.uri, loc.bounds));
      }
      if (is_request)
        send_response(*id, value(std::move(locations)));
      return true;
    }
    if (name == "textDocument/documentSymbol") {
      value result = value(array{});
      const value *doc = value_find(p, "textDocument");
      const value *uri_v = doc != nullptr ? value_find(*doc, "uri") : nullptr;
      if (uri_v != nullptr && uri_v->is_string()) {
        const program_analysis *prog =
            ensure_program_for_uri(uri_v->as_string());
        if (prog != nullptr) {
          if (const auto idx = find_unit_index(*prog, uri_v->as_string()))
            result = document_symbols_json(prog->units[*idx]);
        }
      }
      if (is_request)
        send_response(*id, result);
      return true;
    }

    if (is_request)
      send_error(id, kMethodNotFound, "method not found");
    return true;
  }

  // A JSON number in [0, UINT32_MAX] as uint32; anything else (wrong
  // type, negative, out of range) is rejected without throwing.
  static bool json_u32(const value *v, std::uint32_t &out) {
    if (v == nullptr || (!v->is_int() && !v->is_double()))
      return false;
    const double d = v->as_number();
    if (d < 0 || d > 4294967295.0)
      return false;
    out = static_cast<std::uint32_t>(d);
    return true;
  }

  static const value *value_find(const object &o, const std::string &key) {
    const auto it = o.find(key);
    return it == o.end() ? nullptr : &it->second;
  }

  static const value *value_find(const value &v, const std::string &key) {
    if (!v.is_object())
      return nullptr;
    return value_find(v.as_object(), key);
  }
};

} // namespace

int run(std::istream &in, std::ostream &out, std::string_view version) {
  server s(in, out, version);
  return s.run();
}

} // namespace pit::lsp
