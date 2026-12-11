#include <pit/lsp/json.hpp>
#include <pit/lsp/lsp.hpp>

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

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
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

struct resolution {
  ast::token_id token{ast::token_id::none};
  std::string detail;
};

struct document {
  std::string text;
  std::vector<common::lexing::token> tokens;
  pit::ast::tree tree;
  bool parsed{false};
  std::unique_ptr<pit::sema::sema_context> sema;
  std::vector<resolution> resolutions;
  std::vector<diagnostic> diagnostics;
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

void analyze_document(document &doc) {
  doc.tokens.clear();
  doc.tree = pit::ast::tree{};
  doc.parsed = false;
  doc.sema.reset();
  doc.resolutions.clear();
  doc.diagnostics.clear();

  const auto starts = line_starts(doc.text);

  pit::lex::lexer lx(0, {std::string_view{}, doc.text});
  if (const auto lexed = lx.lex(); !lexed) {
    const auto &err = lexed.error();
    std::string message(common::lexing::to_str(err.kind));
    // err.offset is a byte offset; convert through offset_to_position so
    // the column counts UTF-16 units, not bytes.
    std::uint32_t off = err.offset;
    if (off > doc.text.size())
      off = static_cast<std::uint32_t>(doc.text.size());
    const position p = offset_to_position(off, doc.text, starts);
    doc.diagnostics.push_back(
        diagnostic{{p, p}, kSevError, std::move(message)});
    return;
  }
  doc.tokens = lx.tokens();

  pit::parse::parser parser(std::span<const common::lexing::token>(
                                doc.tokens.data(), doc.tokens.size()),
                            doc.text, lx.doc_comments());
  auto parsed = parser.parse();
  if (!parsed) {
    const auto &err = parsed.error();
    std::uint32_t off = err.offset;
    if (off > doc.text.size())
      off = static_cast<std::uint32_t>(doc.text.size());
    const position p = offset_to_position(off, doc.text, starts);
    const position end = offset_to_position(
        off + 1 <= doc.text.size() ? off + 1 : off, doc.text, starts);
    doc.diagnostics.push_back(
        diagnostic{{p, end}, kSevError, err.message});
    return;
  }
  doc.tree = std::move(*parsed);
  doc.parsed = true;

  auto cx = std::make_unique<pit::sema::sema_context>(64 * 1024);
  constexpr pit::sema::file_id file{1};
  const auto token_text_of = [&](ast::token_id tok) -> std::string_view {
    const auto i = static_cast<std::uint32_t>(tok);
    if (i >= doc.tokens.size())
      return {};
    return token_text(doc.tokens[i], doc.text);
  };

  auto items =
      pit::sema::gather_decl_items(doc.tree, *cx, token_text_of);
  pit::sema::def module_def;
  module_def.kind = pit::sema::def_kind::module;
  module_def.file = file;
  const pit::sema::def_id module_id = cx->defs.add(module_def);

  pit::sema::module_scope scope;
  scope.push();
  pit::sema::collect_declarations(*cx, file, module_id, items, scope);
  pit::sema::resolve_signatures(*cx, doc.tree, file, module_id, scope,
                                  token_text_of);

  std::vector<pit::sema::resolved_use> uses;
  if (!cx->diags.has_errors())
    pit::sema::check_bodies(*cx, doc.tree, file, module_id, scope,
                                token_text_of,
                            &uses);
  scope.pop();

  for (const auto &u : uses)
    doc.resolutions.push_back(
        resolution{u.token, "```pit\n" + u.detail + "\n```"});

  for (const auto &diag : cx->diags.all()) {
    int sev = kSevError;
    if (diag.sev == pit::sema::severity::warning)
      sev = kSevWarning;
    else if (diag.sev == pit::sema::severity::note)
      sev = kSevInformation;
    const auto idx = static_cast<std::uint32_t>(diag.token);
    range r{{0, 0}, {0, 0}};
    if (idx < doc.tokens.size())
      r = token_range(doc.tokens[idx], doc.text, starts);
    doc.diagnostics.push_back(
        diagnostic{r, sev, std::string(diag.message)});
  }

  doc.sema = std::move(cx);
}

const resolution *resolve_at(const document &doc, position p) {
  if (!doc.parsed)
    return nullptr;
  const auto starts = line_starts(doc.text);
  const std::uint32_t off = position_to_offset(p, doc.text, starts);
  const resolution *best = nullptr;
  for (const auto &res : doc.resolutions) {
    const auto i = static_cast<std::uint32_t>(res.token);
    if (i >= doc.tokens.size())
      continue;
    const auto &tok = doc.tokens[i];
    if (tok.length == 0)
      continue;
    if (tok.offset <= off && off < tok.offset + tok.length)
      best = &res;
  }
  return best;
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

  void send_diagnostics(const std::string &uri, const document &doc) {
    array diags;
    for (const auto &d : doc.diagnostics)
      diags.push_back(diagnostic_to_json(d));
    send(value(object{
        {"jsonrpc", value(k_jsonrpc)},
        {"method", value("textDocument/publishDiagnostics")},
        {"params", value(object{{"uri", value(uri)},
                                        {"diagnostics", value(std::move(diags))}})}}));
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
        // An id-less initialize is a notification: dispatch it (mark
        // initialized) but send no response, mirroring shutdown below.
        if (is_request)
          send_response(*id, value(object{
                                 {"capabilities",
                                  value(object{
                                      {"textDocumentSync", value(1LL)},
                                      {"hoverProvider", value(true)},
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
        document &d = _docs[uri->as_string()];
        d.text = text->as_string();
        analyze_document(d);
        send_diagnostics(uri->as_string(), d);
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
          analyze_document(it->second);
          send_diagnostics(uri->as_string(), it->second);
        }
      }
      return true;
    }
    if (name == "textDocument/didClose") {
      const value *doc = value_find(p, "textDocument");
      const auto *uri = doc != nullptr ? value_find(*doc, "uri") : nullptr;
      if (uri != nullptr && uri->is_string()) {
        // Clearing diagnostics is the client's cue to drop the squiggles;
        // publish an empty set before forgetting the document.
        if (_docs.erase(uri->as_string()) != 0) {
          const document empty;
          send_diagnostics(uri->as_string(), empty);
        }
      }
      return true;
    }
    if (name == "textDocument/hover") {
      value result(nullptr);
      const value *doc = value_find(p, "textDocument");
      const auto *uri = doc != nullptr ? value_find(*doc, "uri") : nullptr;
      const auto *pos = value_find(p, "position");
      const auto it = uri != nullptr && uri->is_string()
                          ? _docs.find(uri->as_string())
                          : _docs.end();
      if (pos != nullptr && pos->is_object() && it != _docs.end()) {
        const auto *line = value_find(pos->as_object(), "line");
        const auto *ch = value_find(pos->as_object(), "character");
        std::uint32_t line_no = 0;
        std::uint32_t col_no = 0;
        // Type-check before converting: as_number() on a non-number
        // throws, and a malformed hover must drop to a null result.
        if (json_u32(line, line_no) && json_u32(ch, col_no)) {
          const resolution *res =
              resolve_at(it->second, position{line_no, col_no});
          if (res != nullptr) {
            result = value(object{
                {"contents",
                 value(object{{"kind", value("markdown")},
                                      {"value", value(res->detail)}})}});
          }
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
