#include "support/test.hpp"

#include <pit/lsp/json.hpp>
#include <pit/lsp/lsp.hpp>

#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

using pit::lsp::json::value;

std::string frame(const std::string &body) {
  return "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

std::string request(long long id, const std::string &method,
                    const std::string &params = "") {
  std::string body = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                     ",\"method\":\"" + method + "\"";
  if (!params.empty())
    body += ",\"params\":" + params;
  return frame(body + "}");
}

std::string notify(const std::string &method, const std::string &params = "") {
  std::string body =
      "{\"jsonrpc\":\"2.0\",\"method\":\"" + method + "\"";
  if (!params.empty())
    body += ",\"params\":" + params;
  return frame(body + "}");
}

int test_json_round_trip() {
  cherry_test::counter c;
  cherry_test::active = &c;

  auto v = pit::lsp::json::parse(
      R"({"a":[1,-2.5,true,false,null,"x\ny\u00e9"],"b":{}})");
  CHERRY_CHECK(v.has_value());
  if (v) {
    CHERRY_CHECK(v->find("a") != nullptr);
    CHERRY_CHECK(v->find("missing") == nullptr);
    const auto &arr = v->find("a")->as_array();
    CHERRY_CHECK(arr.size() == 6);
    if (arr.size() == 6) {
      CHERRY_CHECK(arr[0].as_int() == 1);
      CHERRY_CHECK(arr[2].as_bool() == true);
      CHERRY_CHECK(arr[4].is_null());
      CHERRY_CHECK(arr[5].as_string() == "x\ny\xc3\xa9");
    }
    const std::string again = pit::lsp::json::serialize(*v);
    auto v2 = pit::lsp::json::parse(again);
    CHERRY_CHECK(v2.has_value());
    if (v2)
      CHERRY_CHECK(pit::lsp::json::serialize(*v2) == again);
  }

  {
    // Deeply nested JSON is an error, not a stack overflow.
    std::string deep(200000, '[');
    deep.append(200000, ']');
    CHERRY_CHECK(!pit::lsp::json::parse(deep).has_value());
    std::string deep_obj;
    for (int i = 0; i < 100000; ++i)
      deep_obj += "{\"a\":";
    deep_obj += "1";
    for (int i = 0; i < 100000; ++i)
      deep_obj += "}";
    CHERRY_CHECK(!pit::lsp::json::parse(deep_obj).has_value());
    // Modest nesting still parses.
    CHERRY_CHECK(pit::lsp::json::parse("[[[[1]]]]").has_value());
  }

  CHERRY_CHECK(!pit::lsp::json::parse("{bad}").has_value());
  CHERRY_CHECK(!pit::lsp::json::parse("[1,]").has_value());
  CHERRY_CHECK(!pit::lsp::json::parse("\"\\q\"").has_value());
  CHERRY_CHECK(pit::lsp::json::parse("  42  ").has_value());

  return cherry_test::report("lsp-json");
}

constexpr std::string_view kBad =
    "fn f(): nosuch {\n"
    "  return;\n"
    "}\n";

constexpr std::string_view kGood =
    "extern fn puts(*u8 s): i32;\n"
    "fn add(i32 a, i32 b): i32 {\n"
    "  return a + b;\n"
    "}\n"
    "fn main(): i32 {\n"
    "  puts(\"hi\");\n"
    "  return add(1, 2);\n"
    "}\n";

// --- multi-file fixtures (whole-program analysis) ---

void write_lsp_file(const std::filesystem::path &path, std::string_view text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
}

std::filesystem::path make_lsp_dir(const char *name) {
  const auto root =
      std::filesystem::temp_directory_path() / "cherry-lsp" / name;
  std::error_code ec;
  std::filesystem::remove_all(root, ec);
  std::filesystem::create_directories(root);
  return root;
}

std::string uri_for_path(const std::filesystem::path &path) {
  std::error_code ec;
  const auto canon =
      std::filesystem::weakly_canonical(
          std::filesystem::absolute(path, ec), ec)
          .string();
  std::string escaped;
  for (const char ch : canon) {
    if (ch == '%')
      escaped += "%25";
    else if (ch == ' ')
      escaped += "%20";
    else
      escaped += ch;
  }
  return "file://" + escaped;
}

std::string hover_request(long long id, const std::string &uri, int line,
                          int character) {
  return request(id, "textDocument/hover",
                 "{\"textDocument\":{\"uri\":" +
                     pit::lsp::json::serialize(pit::lsp::json::value(uri)) +
                     "},\"position\":{\"line\":" + std::to_string(line) +
                     ",\"character\":" + std::to_string(character) + "}}");
}

std::string position_params(const std::string &uri, int line, int character) {
  return "{\"textDocument\":{\"uri\":" +
         pit::lsp::json::serialize(pit::lsp::json::value(uri)) +
         "},\"position\":{\"line\":" + std::to_string(line) +
         ",\"character\":" + std::to_string(character) + "}}";
}

std::string definition_request(long long id, const std::string &uri, int line,
                               int character) {
  return request(id, "textDocument/definition",
                 position_params(uri, line, character));
}

std::string references_request(long long id, const std::string &uri, int line,
                               int character, bool include_declaration) {
  return request(id, "textDocument/references",
                 "{\"textDocument\":{\"uri\":" +
                     pit::lsp::json::serialize(
                         pit::lsp::json::value(uri)) +
                     "},\"position\":{\"line\":" + std::to_string(line) +
                     ",\"character\":" + std::to_string(character) +
                     "},\"context\":{\"includeDeclaration\":" +
                     (include_declaration ? "true" : "false") + "}}");
}

std::string document_symbol_request(long long id, const std::string &uri) {
  return request(id, "textDocument/documentSymbol",
                 "{\"textDocument\":{\"uri\":" +
                     pit::lsp::json::serialize(
                         pit::lsp::json::value(uri)) +
                     "}}");
}

// The `result` of the response carrying `id` in the framed output log,
// or nullopt when no such response arrived.
std::optional<value> result_for_id(const std::string &log, long long id) {
  std::size_t pos = 0;
  while (true) {
    const std::size_t header = log.find("Content-Length:", pos);
    if (header == std::string::npos)
      break;
    const std::size_t body_at = log.find("\r\n\r\n", header);
    if (body_at == std::string::npos)
      break;
    const std::size_t len_begin = header + 15;
    std::size_t len_end = body_at;
    while (len_end > len_begin &&
           (log[len_end - 1] == ' ' || log[len_end - 1] == '\r'))
      --len_end;
    std::size_t length = 0;
    try {
      length = static_cast<std::size_t>(
          std::stoul(log.substr(len_begin, len_end - len_begin)));
    } catch (...) {
      break;
    }
    const std::size_t body_begin = body_at + 4;
    if (body_begin + length > log.size())
      break;
    auto parsed =
        pit::lsp::json::parse(log.substr(body_begin, length));
    if (parsed && parsed->is_object()) {
      const auto *rid = parsed->find("id");
      const auto *result = parsed->find("result");
      if (rid != nullptr && rid->is_int() && rid->as_int() == id &&
          result != nullptr)
        return *result;
    }
    pos = body_begin + length;
  }
  return std::nullopt;
}

struct test_loc {
  std::string uri;
  long long sline{-1};
  long long schar{-1};
  long long eline{-1};
  long long echar{-1};
};

bool read_loc(const value &v, test_loc &out) {
  if (!v.is_object())
    return false;
  const auto *uri = v.find("uri");
  const auto *range = v.find("range");
  if (uri == nullptr || !uri->is_string() || range == nullptr ||
      !range->is_object())
    return false;
  const auto *start = range->find("start");
  const auto *end = range->find("end");
  if (start == nullptr || !start->is_object() || end == nullptr ||
      !end->is_object())
    return false;
  const auto *sl = start->find("line");
  const auto *sc = start->find("character");
  const auto *el = end->find("line");
  const auto *ec = end->find("character");
  if (sl == nullptr || !sl->is_int() || sc == nullptr || !sc->is_int() ||
      el == nullptr || !el->is_int() || ec == nullptr || !ec->is_int())
    return false;
  out.uri = uri->as_string();
  out.sline = sl->as_int();
  out.schar = sc->as_int();
  out.eline = el->as_int();
  out.echar = ec->as_int();
  return true;
}

// A single Location object or a Location array -> locations; anything
// else yields nullopt.
std::optional<std::vector<test_loc>> read_locs(const value &v) {
  if (v.is_object()) {
    test_loc one;
    if (!read_loc(v, one))
      return std::nullopt;
    return std::vector<test_loc>{one};
  }
  if (!v.is_array())
    return std::nullopt;
  std::vector<test_loc> out;
  for (const auto &item : v.as_array()) {
    test_loc one;
    if (!read_loc(item, one))
      return std::nullopt;
    out.push_back(std::move(one));
  }
  return out;
}

bool loc_is(const test_loc &loc, long long sline, long long schar,
            long long eline, long long echar) {
  return loc.sline == sline && loc.schar == schar && loc.eline == eline &&
         loc.echar == echar;
}

// Messages from the last publishDiagnostics published for `uri` in the
// framed output log, or nullopt if none was ever published for it.
std::optional<std::vector<std::string>>
diagnostics_for(const std::string &log, const std::string &uri) {
  std::optional<std::vector<std::string>> found;
  std::size_t pos = 0;
  while (true) {
    const std::size_t header = log.find("Content-Length:", pos);
    if (header == std::string::npos)
      break;
    const std::size_t body_at = log.find("\r\n\r\n", header);
    if (body_at == std::string::npos)
      break;
    const std::size_t len_begin = header + 15;
    // Header is "Content-Length: <n>".
    std::size_t len_end = body_at;
    while (len_end > len_begin &&
           (log[len_end - 1] == ' ' || log[len_end - 1] == '\r'))
      --len_end;
    std::size_t length = 0;
    try {
      length = static_cast<std::size_t>(
          std::stoul(log.substr(len_begin, len_end - len_begin)));
    } catch (...) {
      break;
    }
    const std::size_t body_begin = body_at + 4;
    if (body_begin + length > log.size())
      break;
    auto parsed =
        pit::lsp::json::parse(log.substr(body_begin, length));
    if (parsed && parsed->is_object()) {
      const auto *method = parsed->find("method");
      const auto *params = parsed->find("params");
      if (method != nullptr && method->is_string() &&
          method->as_string() == "textDocument/publishDiagnostics" &&
          params != nullptr && params->is_object()) {
        const auto *published_uri = params->find("uri");
        const auto *diags = params->find("diagnostics");
        if (published_uri != nullptr && published_uri->is_string() &&
            published_uri->as_string() == uri && diags != nullptr &&
            diags->is_array()) {
          std::vector<std::string> messages;
          for (const auto &d : diags->as_array()) {
            if (!d.is_object())
              continue;
            const auto *message = d.find("message");
            if (message != nullptr && message->is_string())
              messages.push_back(message->as_string());
          }
          found = std::move(messages);
        }
      }
    }
    pos = body_begin + length;
  }
  return found;
}

bool has_message_containing(const std::optional<std::vector<std::string>> &msgs,
                            const std::string &needle) {
  if (!msgs)
    return false;
  for (const auto &m : *msgs)
    if (m.find(needle) != std::string::npos)
      return true;
  return false;
}

std::string did_open(const std::string &uri, std::string_view text) {
  // Minimal JSON string escaping for the test sources (no quotes inside).
  return notify("textDocument/didOpen",
                std::string("{\"textDocument\":{\"uri\":\"") + uri +
                    "\",\"text\":" +
                    pit::lsp::json::serialize(pit::lsp::json::value(
                        std::string(text))) +
                    "}}");
}

std::string completion_request(long long id, const std::string &uri, int line,
                               int character) {
  return request(id, "textDocument/completion",
                 "{\"textDocument\":{\"uri\":" +
                     pit::lsp::json::serialize(pit::lsp::json::value(uri)) +
                     "},\"position\":{\"line\":" + std::to_string(line) +
                     ",\"character\":" + std::to_string(character) + "}}");
}

// (line, character) just after `advance` bytes of the first occurrence of
// `needle` in `text`. The fixtures using this helper are pure ASCII, so
// byte columns equal LSP UTF-16 columns.
std::pair<int, int> cursor_after(std::string_view text,
                                 std::string_view needle,
                                 std::size_t advance) {
  const std::size_t found = text.find(needle);
  if (found == std::string_view::npos)
    return {-1, -1};
  const std::size_t pos = found + advance;
  int line = 0;
  std::size_t line_start = 0;
  for (std::size_t i = 0; i < pos; ++i) {
    if (text[i] == '\n') {
      ++line;
      line_start = i + 1;
    }
  }
  return {line, static_cast<int>(pos - line_start)};
}


std::optional<std::string> hover_value_for_id(const std::string &log,
                                              long long id) {
  const auto result = result_for_id(log, id);
  if (!result || !result->is_object())
    return std::nullopt;
  const auto *contents = result->find("contents");
  if (contents == nullptr || !contents->is_object())
    return std::nullopt;
  const auto *text = contents->find("value");
  if (text == nullptr || !text->is_string())
    return std::nullopt;
  return text->as_string();
}

const value *completion_item(const value &result, const std::string &label) {
  if (!result.is_array())
    return nullptr;
  for (const auto &item : result.as_array()) {
    if (!item.is_object())
      continue;
    const auto *text = item.find("label");
    if (text != nullptr && text->is_string() && text->as_string() == label)
      return &item;
  }
  return nullptr;
}

bool completion_has(const value &result, const std::string &label) {
  return completion_item(result, label) != nullptr;
}

std::string completion_field(const value *item, const std::string &key) {
  if (item == nullptr)
    return {};
  const auto *field = item->find(key);
  if (field == nullptr || !field->is_string())
    return {};
  return field->as_string();
}

long long completion_kind(const value *item) {
  if (item == nullptr)
    return -1;
  const auto *field = item->find("kind");
  if (field == nullptr || !field->is_int())
    return -1;
  return field->as_int();
}

int test_session() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///bad.pit", kBad);
  input << request(2, "textDocument/hover",
                   "{\"textDocument\":{\"uri\":\"file:///bad.pit\"},"
                   "\"position\":{\"line\":0,\"character\":0}}");
  input << request(3, "whatever/unknown", "{}");
  // Fix the file: unknown type disappears.
  input << notify("textDocument/didChange",
                  "{\"textDocument\":{\"uri\":\"file:///bad.pit\"},"
                  "\"contentChanges\":[{\"text\":" +
                      pit::lsp::json::serialize(pit::lsp::json::value(
                          std::string("fn f(): void {\n  return;\n}\n"))) +
                      "}]}");
  input << request(4, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);

  const std::string log = out.str();
  // initialize result echoes the id and advertises hover.
  CHERRY_CHECK(log.find("\"id\":1") != std::string::npos);
  CHERRY_CHECK(log.find("hoverProvider") != std::string::npos);
  // Broken file produces an unknown-type diagnostic.
  CHERRY_CHECK(log.find("unknown type") != std::string::npos);
  CHERRY_CHECK(log.find("publishDiagnostics") != std::string::npos);
  // Nothing resolves in the broken file (sema bailed before checking).
  CHERRY_CHECK(log.find("\"id\":2") != std::string::npos);
  // Unknown methods get MethodNotFound.
  CHERRY_CHECK(log.find("-32601") != std::string::npos);
  // After the fix the diagnostics clear (empty array published).
  const std::size_t last_diag = log.rfind("publishDiagnostics");
  CHERRY_CHECK(last_diag != std::string::npos);
  if (last_diag != std::string::npos)
    CHERRY_CHECK(log.find("\"diagnostics\":[]", last_diag) != std::string::npos);

  return cherry_test::report("lsp-session");
}

int test_hover() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///good.pit", kGood);
  // Hover over the `puts` call on line 5 ("  puts(\"hi\");", col 3).
  input << request(2, "textDocument/hover",
                   "{\"textDocument\":{\"uri\":\"file:///good.pit\"},"
                   "\"position\":{\"line\":5,\"character\":4}}");
  // Hover over the `add` definition name on line 1 (col 4).
  input << request(3, "textDocument/hover",
                   "{\"textDocument\":{\"uri\":\"file:///good.pit\"},"
                   "\"position\":{\"line\":1,\"character\":4}}");
  input << request(4, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);

  const std::string log = out.str();
  CHERRY_CHECK(log.find("extern fn puts(s: *u8): i32") != std::string::npos);
  CHERRY_CHECK(log.find("fn add(a: i32, b: i32): i32") != std::string::npos);

  return cherry_test::report("lsp-hover");
}

int test_parse_diagnostic_location() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // A parse error on line 2 (0-based line 1) must not report (0,0).
  const std::string_view bad_parse =
      "fn f(): void {\n"
      "  x = ;\n"
      "}\n";

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///p.pit", bad_parse);
  input << request(2, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  CHERRY_CHECK(log.find("\"line\":1") != std::string::npos);

  return cherry_test::report("lsp-parse-loc");
}

int test_hex_array_lengths() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Hex/underscore array lengths agree between resolve (signature) and
  // check (body): the document is clean, diagnostics publish empty.
  const std::string_view text =
      "fn f(u8[0x10] x): void {\n"
      "  let y = 0 as u8[1_0]*;\n"
      "  let z = 0 as u8[0x8]*;\n"
      "}\n";

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///arr.pit", text);
  input << request(2, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  CHERRY_CHECK(log.find("\"diagnostics\":[]") != std::string::npos);
  CHERRY_CHECK(log.find("array length") == std::string::npos);

  return cherry_test::report("lsp-array-len");
}


// --- hardening probes (Task 9): malformed input must never crash ---

int test_idless_initialize() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::ostringstream input;
  input << notify("initialize", "{}"); // no id: a notification, not a request
  input << did_open("file:///good.pit", kGood);
  input << request(2, "textDocument/hover",
                   "{\"textDocument\":{\"uri\":\"file:///good.pit\"},"
                   "\"position\":{\"line\":5,\"character\":4}}");
  input << request(4, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  // No response was sent for the id-less initialize, but the server
  // counts itself initialized and answers the hover.
  CHERRY_CHECK(log.find("\"id\":null") == std::string::npos);
  CHERRY_CHECK(log.find("extern fn puts(s: *u8): i32") != std::string::npos);
  CHERRY_CHECK(log.find("\"id\":4") != std::string::npos);

  return cherry_test::report("lsp-idless-initialize");
}

int test_malformed_hover_and_changes() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///good.pit", kGood);
  // String-typed line: must drop to a null result, not throw.
  input << request(2, "textDocument/hover",
                   "{\"textDocument\":{\"uri\":\"file:///good.pit\"},"
                   "\"position\":{\"line\":\"5\",\"character\":4}}");
  // Negative line: likewise.
  input << request(3, "textDocument/hover",
                   "{\"textDocument\":{\"uri\":\"file:///good.pit\"},"
                   "\"position\":{\"line\":-1,\"character\":4}}");
  // A valid hover still works afterwards.
  input << request(4, "textDocument/hover",
                   "{\"textDocument\":{\"uri\":\"file:///good.pit\"},"
                   "\"position\":{\"line\":5,\"character\":4}}");
  input << did_open("file:///bad.pit", kBad);
  // contentChanges[0] is not an object; the valid second entry applies.
  input << notify("textDocument/didChange",
                  "{\"textDocument\":{\"uri\":\"file:///bad.pit\"},"
                  "\"contentChanges\":[42,{\"text\":" +
                      pit::lsp::json::serialize(pit::lsp::json::value(
                          std::string("fn f(): void {\n  return;\n}\n"))) +
                      "}]}");
  input << request(5, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  CHERRY_CHECK(log.find("\"id\":2,\"jsonrpc\":\"2.0\",\"result\":null") !=
               std::string::npos);
  CHERRY_CHECK(log.find("\"id\":3,\"jsonrpc\":\"2.0\",\"result\":null") !=
               std::string::npos);
  CHERRY_CHECK(log.find("extern fn puts(s: *u8): i32") != std::string::npos);
  // The bad.pit fix (second change) cleared its diagnostics.
  const std::size_t last_diag = log.rfind("publishDiagnostics");
  CHERRY_CHECK(last_diag != std::string::npos);
  if (last_diag != std::string::npos)
    CHERRY_CHECK(log.find("\"diagnostics\":[]", last_diag) !=
                 std::string::npos);

  return cherry_test::report("lsp-malformed-params");
}

int test_all_content_changes_applied() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Two valid changes: first keeps the file good, second breaks it.
  // Applying only the first (old behavior) would leave empty diagnostics;
  // applying all leaves the unknown-type diagnostic from the second.
  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///x.pit", "fn f(): void {\n  return;\n}\n");
  input << notify("textDocument/didChange",
                  "{\"textDocument\":{\"uri\":\"file:///x.pit\"},"
                  "\"contentChanges\":[{\"text\":" +
                      pit::lsp::json::serialize(pit::lsp::json::value(
                          std::string("fn f(): void {\n  return;\n}\n"))) +
                      "},{\"text\":" +
                      pit::lsp::json::serialize(pit::lsp::json::value(
                          std::string(kBad))) +
                      "}]}");
  input << request(2, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  CHERRY_CHECK(log.find("unknown type") != std::string::npos);

  return cherry_test::report("lsp-all-changes");
}

int test_bad_content_length() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Negative length: the stream is closed (rc 1, no shutdown seen).
  {
    std::ostringstream input;
    input << request(1, "initialize", "{}");
    input << "Content-Length: -1\r\n\r\n{}";
    std::istringstream in(input.str());
    std::ostringstream out;
    CHERRY_CHECK(pit::lsp::run(in, out, "test") == 1);
  }
  // Non-numeric length.
  {
    std::ostringstream input;
    input << request(1, "initialize", "{}");
    input << "Content-Length: abc\r\n\r\n{}";
    std::istringstream in(input.str());
    std::ostringstream out;
    CHERRY_CHECK(pit::lsp::run(in, out, "test") == 1);
  }
  // Over the 16 MiB cap: rejected without allocating.
  {
    std::ostringstream input;
    input << request(1, "initialize", "{}");
    input << "Content-Length: 99999999999\r\n\r\n{}";
    std::istringstream in(input.str());
    std::ostringstream out;
    CHERRY_CHECK(pit::lsp::run(in, out, "test") == 1);
  }

  return cherry_test::report("lsp-bad-content-length");
}

int test_exit_codes_and_lifecycle() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Exit without shutdown: rc 1 (LSP spec).
  {
    std::ostringstream input;
    input << request(1, "initialize", "{}");
    input << notify("exit", "{}");
    std::istringstream in(input.str());
    std::ostringstream out;
    CHERRY_CHECK(pit::lsp::run(in, out, "test") == 1);
  }
  // Stream ends with neither shutdown nor exit: rc 1.
  {
    std::ostringstream input;
    input << request(1, "initialize", "{}");
    std::istringstream in(input.str());
    std::ostringstream out;
    CHERRY_CHECK(pit::lsp::run(in, out, "test") == 1);
  }
  // Request before initialize: ServerNotInitialized, then normal flow.
  // Request after shutdown: InvalidRequest. Exit still honored (rc 0).
  {
    std::ostringstream input;
    input << request(7, "textDocument/hover",
                     "{\"textDocument\":{\"uri\":\"file:///good.pit\"},"
                     "\"position\":{\"line\":0,\"character\":0}}");
    input << request(1, "initialize", "{}");
    input << request(2, "shutdown", "{}");
    input << request(3, "textDocument/hover",
                     "{\"textDocument\":{\"uri\":\"file:///good.pit\"},"
                     "\"position\":{\"line\":0,\"character\":0}}");
    input << notify("exit", "{}");
    std::istringstream in(input.str());
    std::ostringstream out;
    CHERRY_CHECK(pit::lsp::run(in, out, "test") == 0);
    const std::string log = out.str();
    CHERRY_CHECK(log.find("-32002") != std::string::npos);
    CHERRY_CHECK(log.find("\"id\":3") != std::string::npos);
    CHERRY_CHECK(log.find("-32600") != std::string::npos);
  }

  return cherry_test::report("lsp-exit-and-lifecycle");
}

int test_didclose_clears() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///bad.pit", kBad);
  input << notify("textDocument/didClose",
                  "{\"textDocument\":{\"uri\":\"file:///bad.pit\"}}");
  input << request(2, "textDocument/hover",
                   "{\"textDocument\":{\"uri\":\"file:///bad.pit\"},"
                   "\"position\":{\"line\":0,\"character\":0}}");
  input << request(3, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  CHERRY_CHECK(log.find("unknown type") != std::string::npos);
  // didClose published an empty diagnostic set, and it is the last
  // publishDiagnostics in the log.
  const std::size_t last_diag = log.rfind("publishDiagnostics");
  CHERRY_CHECK(last_diag != std::string::npos);
  if (last_diag != std::string::npos)
    CHERRY_CHECK(log.find("\"diagnostics\":[]", last_diag) !=
                 std::string::npos);
  // The document is gone: hover answers null.
  CHERRY_CHECK(log.find("\"id\":2,\"jsonrpc\":\"2.0\",\"result\":null") !=
               std::string::npos);

  return cherry_test::report("lsp-didclose-clears");
}

int test_utf16_positions() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // `nosuchvar` starts at byte 44 but UTF-16 column 40 (two emoji before
  // it on the same line: 4 bytes each, 2 UTF-16 units each).
  constexpr std::string_view kEmojiErr =
      "fn main(): i32 { let s = \"\xf0\x9f\x98\x80\xf0\x9f\x98\x80\"; "
      "return nosuchvar; }\n";
  // `puts` on line 1 starts at UTF-16 column 34 (byte 38). The entry
  // point is named `entry`, not `main`: both buffers now form one
  // whole-program snapshot with a single shared module scope, where
  // two `main` definitions would be a genuine duplicate definition.
  constexpr std::string_view kEmojiHover =
      "extern fn puts(*u8 s): i32;\n"
      "fn entry(): i32 { let s = \"\xf0\x9f\x98\x80\xf0\x9f\x98\x80\"; "
      "puts(\"hi\"); return 0; }\n";

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///e.pit", kEmojiErr);
  input << did_open("file:///e2.pit", kEmojiHover);
  // Hover at UTF-16 column 36 (two units into `puts`).
  input << request(2, "textDocument/hover",
                   "{\"textDocument\":{\"uri\":\"file:///e2.pit\"},"
                   "\"position\":{\"line\":1,\"character\":36}}");
  input << request(3, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  CHERRY_CHECK(log.find("unknown variable 'nosuchvar'") !=
               std::string::npos);
  CHERRY_CHECK(log.find("\"start\":{\"character\":40,\"line\":0}") !=
               std::string::npos);
  CHERRY_CHECK(log.find("\"end\":{\"character\":49,\"line\":0}") !=
               std::string::npos);
  CHERRY_CHECK(log.find("extern fn puts(s: *u8): i32") != std::string::npos);

  return cherry_test::report("lsp-utf16-positions");
}

int test_punctuation_range() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // The `==` operator token (byte 27) carries its real length: the
  // diagnostic range spans columns 27..29.
  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///p.pit", "fn f(): void { let x = \"a\" == true; }\n");
  input << request(2, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  CHERRY_CHECK(log.find("comparisons need numbers") != std::string::npos);
  CHERRY_CHECK(log.find("\"start\":{\"character\":27,\"line\":0}") !=
               std::string::npos);
  CHERRY_CHECK(log.find("\"end\":{\"character\":29,\"line\":0}") !=
               std::string::npos);

  return cherry_test::report("lsp-punctuation-range");
}

int test_deep_json_nesting() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::string deep = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\","
                     "\"params\":";
  for (int i = 0; i < 600; ++i)
    deep += "[";
  for (int i = 0; i < 600; ++i)
    deep += "]";

  std::ostringstream input;
  input << frame(deep + "}");
  input << request(2, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  // The over-deep message is a parse error and the server was never
  // initialized (its shutdown is refused), so exit yields rc 1.
  CHERRY_CHECK(rc == 1);
  const std::string log = out.str();
  CHERRY_CHECK(log.find("-32700") != std::string::npos);

  return cherry_test::report("lsp-deep-json");
}

int test_multifile_helper_diagnostics_and_hover() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = make_lsp_dir("two-file");
  const auto helper_path = dir / "helper.pit";
  const auto main_path = dir / "main.pit";
  write_lsp_file(helper_path,
                 "public fn answer(): i32 {\n"
                 "  return nosuchvar;\n"
                 "}\n");
  const std::string main_text =
      "@import helper;\n"
      "fn main(): i32 { return answer(); }\n";
  write_lsp_file(main_path, main_text);
  const std::string helper_uri = uri_for_path(helper_path);
  const std::string main_uri = uri_for_path(main_path);

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open(main_uri, main_text);
  // Hover over the `answer` call on line 1 (column 25).
  input << hover_request(2, main_uri, 1, 25);
  input << request(3, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  // The helper (only on disk) gets its own publishDiagnostics with the
  // body error, attributed to the helper file.
  const auto helper_diags = diagnostics_for(log, helper_uri);
  CHERRY_CHECK(helper_diags.has_value());
  CHERRY_CHECK(has_message_containing(helper_diags, "nosuchvar"));
  // The cross-file call in main hovers to the helper's signature.
  CHERRY_CHECK(log.find("fn answer(): i32") != std::string::npos);
  // Main itself is clean.
  const auto main_diags = diagnostics_for(log, main_uri);
  CHERRY_CHECK(main_diags.has_value() && main_diags->empty());

  return cherry_test::report("lsp-multifile-helper");
}

int test_multifile_buffer_wins() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = make_lsp_dir("buffer-wins");
  const auto helper_path = dir / "helper.pit";
  const auto main_path = dir / "main.pit";
  // On disk the helper is broken...
  write_lsp_file(helper_path,
                 "public fn answer(): i32 {\n"
                 "  return nosuchvar;\n"
                 "}\n");
  const std::string helper_text = "public fn answer(): i32 { return 42; }\n";
  const std::string main_text =
      "@import helper;\n"
      "fn main(): i32 { return answer(); }\n";
  write_lsp_file(main_path, main_text);
  const std::string helper_uri = uri_for_path(helper_path);
  const std::string main_uri = uri_for_path(main_path);

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  // ...but the open buffer has the fixed text, and buffer wins.
  input << did_open(helper_uri, helper_text);
  input << did_open(main_uri, main_text);
  input << hover_request(2, main_uri, 1, 25);
  input << request(3, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  CHERRY_CHECK(log.find("nosuchvar") == std::string::npos);
  const auto helper_diags = diagnostics_for(log, helper_uri);
  CHERRY_CHECK(helper_diags.has_value() && helper_diags->empty());
  CHERRY_CHECK(log.find("fn answer(): i32") != std::string::npos);

  return cherry_test::report("lsp-multifile-buffer-wins");
}

int test_multifile_cyclic_imports() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = make_lsp_dir("cyclic");
  const auto a_path = dir / "a.pit";
  const auto b_path = dir / "b.pit";
  const std::string a_text =
      "@import b;\n"
      "public fn fa(): i32 { return fb(); }\n";
  const std::string b_text =
      "@import a;\n"
      "public fn fb(): i32 { return fa(); }\n";
  write_lsp_file(a_path, a_text);
  write_lsp_file(b_path, b_text);
  const std::string a_uri = uri_for_path(a_path);
  const std::string b_uri = uri_for_path(b_path);

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open(a_uri, a_text);
  // Hover over the `fb` call on line 1 (column 30).
  input << hover_request(2, a_uri, 1, 30);
  input << request(3, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  // Cycle-safe: analysis completes, both files publish clean, hover works.
  const auto a_diags = diagnostics_for(log, a_uri);
  const auto b_diags = diagnostics_for(log, b_uri);
  CHERRY_CHECK(a_diags.has_value() && a_diags->empty());
  CHERRY_CHECK(b_diags.has_value() && b_diags->empty());
  CHERRY_CHECK(log.find("fn fb(): i32") != std::string::npos);

  return cherry_test::report("lsp-multifile-cyclic");
}

int test_multifile_selective_private() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = make_lsp_dir("selective-private");
  write_lsp_file(dir / "helper.pit", "fn secret(): i32 { return 1; }\n");
  const auto main_path = dir / "main.pit";
  const std::string main_text =
      "@import helper.{ secret };\n"
      "fn main(): i32 { return secret(); }\n";
  write_lsp_file(main_path, main_text);
  const std::string main_uri = uri_for_path(main_path);

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open(main_uri, main_text);
  input << request(2, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  const auto main_diags = diagnostics_for(log, main_uri);
  CHERRY_CHECK(has_message_containing(
      main_diags, "imported name 'secret' is private to another file"));

  return cherry_test::report("lsp-multifile-selective-private");
}

int test_multifile_missing_import() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = make_lsp_dir("missing-import");
  const auto main_path = dir / "main.pit";
  const std::string main_text =
      "@import nosuchmod;\n"
      "fn seven(): i32 { return 7; }\n"
      "fn main(): i32 { return seven(); }\n";
  write_lsp_file(main_path, main_text);
  const std::string main_uri = uri_for_path(main_path);

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open(main_uri, main_text);
  // Hover over the `seven` call on line 2 (column 25): still works.
  input << hover_request(2, main_uri, 2, 25);
  input << request(3, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  const auto main_diags = diagnostics_for(log, main_uri);
  CHERRY_CHECK(has_message_containing(main_diags,
                                      "cannot find module 'nosuchmod'"));
  CHERRY_CHECK(log.find("fn seven(): i32") != std::string::npos);

  return cherry_test::report("lsp-multifile-missing-import");
}

int test_multifile_std_root_option() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = make_lsp_dir("std-root-option");
  const auto std_root = dir / "stdsrc";
  const auto mod_path = std_root / "mystd.pit";
  write_lsp_file(mod_path, "public fn magic(): i32 { return 42; }\n");
  const auto main_path = dir / "app" / "main.pit";
  const std::string main_text =
      "@import mystd;\n"
      "fn main(): i32 { return magic(); }\n";
  write_lsp_file(main_path, main_text);
  const std::string main_uri = uri_for_path(main_path);
  const std::string mod_uri = uri_for_path(mod_path);

  const std::string init_params =
      "{\"initializationOptions\":{\"stdRoot\":" +
      pit::lsp::json::serialize(pit::lsp::json::value(std_root.string())) +
      "}}";

  std::ostringstream input;
  input << request(1, "initialize", init_params);
  input << did_open(main_uri, main_text);
  // Hover over the `magic` call on line 1 (column 25).
  input << hover_request(2, main_uri, 1, 25);
  input << request(3, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  CHERRY_CHECK(log.find("cannot find module") == std::string::npos);
  CHERRY_CHECK(log.find("fn magic(): i32") != std::string::npos);
  const auto mod_diags = diagnostics_for(log, mod_uri);
  CHERRY_CHECK(mod_diags.has_value() && mod_diags->empty());

  return cherry_test::report("lsp-multifile-std-root-option");
}

int test_multifile_std_root_ancestor() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = make_lsp_dir("std-root-ancestor");
  const auto mod_path =
      dir / "stdlib" / "pit" / "std" / "src" / "ancmod.pit";
  write_lsp_file(mod_path, "public fn ancient(): i32 { return 3; }\n");
  const auto workspace = dir / "proj";
  const auto main_path = workspace / "main.pit";
  const std::string main_text =
      "@import ancmod;\n"
      "fn main(): i32 { return ancient(); }\n";
  write_lsp_file(main_path, main_text);
  const std::string main_uri = uri_for_path(main_path);

  const std::string init_params =
      "{\"workspaceFolders\":[{\"uri\":" +
      pit::lsp::json::serialize(pit::lsp::json::value(uri_for_path(workspace))) +
      "}]}";

  std::ostringstream input;
  input << request(1, "initialize", init_params);
  input << did_open(main_uri, main_text);
  // Hover over the `ancient` call on line 1 (column 25).
  input << hover_request(2, main_uri, 1, 25);
  input << request(3, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  CHERRY_CHECK(log.find("cannot find module") == std::string::npos);
  CHERRY_CHECK(log.find("fn ancient(): i32") != std::string::npos);

  return cherry_test::report("lsp-multifile-std-root-ancestor");
}

// --- definition / references / document symbols (Task T6) ---

int test_definition_same_file_and_capabilities() {
  cherry_test::counter c;
  cherry_test::active = &c;

  constexpr std::string_view text =
      "fn helper(): i32 { return 1; }\n"
      "fn main(): i32 { return helper() + helper(); }\n";

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///defs.pit", text);
  // Definition on the first `helper` call (line 1, column 24).
  input << definition_request(2, "file:///defs.pit", 1, 24);
  // References for `helper` from a call, with and without declaration.
  input << references_request(3, "file:///defs.pit", 1, 24, true);
  input << references_request(4, "file:///defs.pit", 1, 24, false);
  // References invoked on the declaration token itself.
  input << references_request(5, "file:///defs.pit", 0, 3, false);
  input << request(6, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  CHERRY_CHECK(log.find("\"definitionProvider\":true") != std::string::npos);
  CHERRY_CHECK(log.find("\"referencesProvider\":true") != std::string::npos);
  CHERRY_CHECK(log.find("\"documentSymbolProvider\":true") !=
               std::string::npos);

  const auto def = result_for_id(log, 2);
  CHERRY_CHECK(def.has_value());
  if (def) {
    const auto locs = read_locs(*def);
    CHERRY_CHECK(locs.has_value() && locs->size() == 1);
    if (locs && locs->size() == 1) {
      CHERRY_CHECK((*locs)[0].uri == "file:///defs.pit");
      CHERRY_CHECK(loc_is((*locs)[0], 0, 3, 0, 9));
    }
  }

  const auto refs_incl = result_for_id(log, 3);
  CHERRY_CHECK(refs_incl.has_value());
  if (refs_incl) {
    const auto locs = read_locs(*refs_incl);
    CHERRY_CHECK(locs.has_value() && locs->size() == 3);
    if (locs && locs->size() == 3) {
      // Sorted by (uri, line, character): declaration first.
      CHERRY_CHECK(loc_is((*locs)[0], 0, 3, 0, 9));
      CHERRY_CHECK(loc_is((*locs)[1], 1, 24, 1, 30));
      CHERRY_CHECK(loc_is((*locs)[2], 1, 35, 1, 41));
    }
  }

  const auto refs_excl = result_for_id(log, 4);
  CHERRY_CHECK(refs_excl.has_value());
  if (refs_excl) {
    const auto locs = read_locs(*refs_excl);
    CHERRY_CHECK(locs.has_value() && locs->size() == 2);
    if (locs && locs->size() == 2) {
      CHERRY_CHECK(loc_is((*locs)[0], 1, 24, 1, 30));
      CHERRY_CHECK(loc_is((*locs)[1], 1, 35, 1, 41));
    }
  }

  const auto refs_from_decl = result_for_id(log, 5);
  CHERRY_CHECK(refs_from_decl.has_value());
  if (refs_from_decl) {
    const auto locs = read_locs(*refs_from_decl);
    CHERRY_CHECK(locs.has_value() && locs->size() == 2);
    if (locs && locs->size() == 2) {
      CHERRY_CHECK(loc_is((*locs)[0], 1, 24, 1, 30));
      CHERRY_CHECK(loc_is((*locs)[1], 1, 35, 1, 41));
    }
  }

  return cherry_test::report("lsp-definition-same-file");
}

int test_definition_local() {
  cherry_test::counter c;
  cherry_test::active = &c;

  constexpr std::string_view text =
      "fn f(): i32 {\n"
      "  let total = 1;\n"
      "  return total + total;\n"
      "}\n";

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///local.pit", text);
  // Definition on the first `total` use (line 2, column 9).
  input << definition_request(2, "file:///local.pit", 2, 9);
  // References from a use, with and without the declaration.
  input << references_request(3, "file:///local.pit", 2, 9, true);
  input << references_request(4, "file:///local.pit", 2, 9, false);
  // References invoked on the local declaration token itself.
  input << references_request(5, "file:///local.pit", 1, 6, true);
  input << request(6, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();

  const auto def = result_for_id(log, 2);
  CHERRY_CHECK(def.has_value());
  if (def) {
    const auto locs = read_locs(*def);
    CHERRY_CHECK(locs.has_value() && locs->size() == 1);
    if (locs && locs->size() == 1) {
      CHERRY_CHECK((*locs)[0].uri == "file:///local.pit");
      CHERRY_CHECK(loc_is((*locs)[0], 1, 6, 1, 11));
    }
  }

  const auto refs_incl = result_for_id(log, 3);
  CHERRY_CHECK(refs_incl.has_value());
  if (refs_incl) {
    const auto locs = read_locs(*refs_incl);
    CHERRY_CHECK(locs.has_value() && locs->size() == 3);
    if (locs && locs->size() == 3) {
      CHERRY_CHECK(loc_is((*locs)[0], 1, 6, 1, 11));
      CHERRY_CHECK(loc_is((*locs)[1], 2, 9, 2, 14));
      CHERRY_CHECK(loc_is((*locs)[2], 2, 17, 2, 22));
    }
  }

  const auto refs_excl = result_for_id(log, 4);
  CHERRY_CHECK(refs_excl.has_value());
  if (refs_excl) {
    const auto locs = read_locs(*refs_excl);
    CHERRY_CHECK(locs.has_value() && locs->size() == 2);
    if (locs && locs->size() == 2) {
      CHERRY_CHECK(loc_is((*locs)[0], 2, 9, 2, 14));
      CHERRY_CHECK(loc_is((*locs)[1], 2, 17, 2, 22));
    }
  }

  const auto refs_from_decl = result_for_id(log, 5);
  CHERRY_CHECK(refs_from_decl.has_value());
  if (refs_from_decl) {
    const auto locs = read_locs(*refs_from_decl);
    CHERRY_CHECK(locs.has_value() && locs->size() == 3);
    if (locs && locs->size() == 3) {
      CHERRY_CHECK(loc_is((*locs)[0], 1, 6, 1, 11));
      CHERRY_CHECK(loc_is((*locs)[1], 2, 9, 2, 14));
      CHERRY_CHECK(loc_is((*locs)[2], 2, 17, 2, 22));
    }
  }

  return cherry_test::report("lsp-definition-local");
}

int test_definition_cross_file() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = make_lsp_dir("def-cross-file");
  const auto helper_path = dir / "helper.pit";
  const auto main_path = dir / "main.pit";
  write_lsp_file(helper_path,
                 "public fn answer(): i32 { return 42; }\n");
  const std::string main_text =
      "@import helper;\n"
      "fn main(): i32 { return answer(); }\n";
  write_lsp_file(main_path, main_text);
  const std::string helper_uri = uri_for_path(helper_path);
  const std::string main_uri = uri_for_path(main_path);

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open(main_uri, main_text);
  // Definition on the `answer` call (line 1, column 24) lands in helper.
  input << definition_request(2, main_uri, 1, 24);
  input << references_request(3, main_uri, 1, 24, true);
  input << request(4, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();

  const auto def = result_for_id(log, 2);
  CHERRY_CHECK(def.has_value());
  if (def) {
    const auto locs = read_locs(*def);
    CHERRY_CHECK(locs.has_value() && locs->size() == 1);
    if (locs && locs->size() == 1) {
      CHERRY_CHECK((*locs)[0].uri == helper_uri);
      CHERRY_CHECK(loc_is((*locs)[0], 0, 10, 0, 16));
    }
  }

  const auto refs = result_for_id(log, 3);
  CHERRY_CHECK(refs.has_value());
  if (refs) {
    const auto locs = read_locs(*refs);
    CHERRY_CHECK(locs.has_value() && locs->size() == 2);
    if (locs && locs->size() == 2) {
      bool saw_helper = false;
      bool saw_main = false;
      for (const auto &loc : *locs) {
        if (loc.uri == helper_uri && loc_is(loc, 0, 10, 0, 16))
          saw_helper = true;
        if (loc.uri == main_uri && loc_is(loc, 1, 24, 1, 30))
          saw_main = true;
      }
      CHERRY_CHECK(saw_helper);
      CHERRY_CHECK(saw_main);
    }
  }

  return cherry_test::report("lsp-definition-cross-file");
}

int test_document_symbols() {
  cherry_test::counter c;
  cherry_test::active = &c;

  constexpr std::string_view text =
      "struct Point { x: i32; y: i32; }\n"
      "impl Point {\n"
      "  fn norm(self): i32 { return self.x; }\n"
      "}\n"
      "const LIMIT: i32 = 10;\n"
      "fn main(): i32 { return LIMIT; }\n";

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///symbols.pit", text);
  input << document_symbol_request(2, "file:///symbols.pit");
  // Unknown document: empty result, not an error.
  input << document_symbol_request(3, "file:///nope.pit");
  input << request(4, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();

  const auto symbols = result_for_id(log, 2);
  CHERRY_CHECK(symbols.has_value());
  if (symbols && symbols->is_array()) {
    const auto &top = symbols->as_array();
    CHERRY_CHECK(top.size() == 3);
    if (top.size() == 3) {
      const auto read_symbol = [](const value &v, std::string &name,
                                  long long &kind) {
        if (!v.is_object())
          return false;
        const auto *n = v.find("name");
        const auto *k = v.find("kind");
        if (n == nullptr || !n->is_string() || k == nullptr || !k->is_int())
          return false;
        name = n->as_string();
        kind = k->as_int();
        return true;
      };
      const auto symbol_loc = [](const value &v, const char *key,
                                 test_loc &loc) {
        if (!v.is_object())
          return false;
        const auto *r = v.find(key);
        if (r == nullptr || !r->is_object())
          return false;
        const auto *start = r->find("start");
        const auto *end = r->find("end");
        if (start == nullptr || !start->is_object() || end == nullptr ||
            !end->is_object())
          return false;
        const auto *sl = start->find("line");
        const auto *sc = start->find("character");
        const auto *el = end->find("line");
        const auto *ec = end->find("character");
        if (sl == nullptr || !sl->is_int() || sc == nullptr ||
            !sc->is_int() || el == nullptr || !el->is_int() ||
            ec == nullptr || !ec->is_int())
          return false;
        loc.sline = sl->as_int();
        loc.schar = sc->as_int();
        loc.eline = el->as_int();
        loc.echar = ec->as_int();
        return true;
      };

      std::string name;
      long long kind = 0;
      test_loc loc;
      // Point (Struct) with method `norm` nested as a child.
      CHERRY_CHECK(read_symbol(top[0], name, kind) && name == "Point" &&
                   kind == 23);
      CHERRY_CHECK(symbol_loc(top[0], "selectionRange", loc) &&
                   loc_is(loc, 0, 7, 0, 12));
      CHERRY_CHECK(symbol_loc(top[0], "range", loc) &&
                   loc_is(loc, 0, 7, 0, 12));
      const auto *children = top[0].find("children");
      CHERRY_CHECK(children != nullptr && children->is_array() &&
                   children->as_array().size() == 1);
      if (children != nullptr && children->is_array() &&
          children->as_array().size() == 1) {
        const auto &method = children->as_array().front();
        CHERRY_CHECK(read_symbol(method, name, kind) && name == "norm" &&
                     kind == 6);
        CHERRY_CHECK(symbol_loc(method, "selectionRange", loc) &&
                     loc_is(loc, 2, 5, 2, 9));
      }
      // LIMIT (Constant) and main (Function) as top-level siblings.
      CHERRY_CHECK(read_symbol(top[1], name, kind) && name == "LIMIT" &&
                   kind == 14);
      CHERRY_CHECK(symbol_loc(top[1], "selectionRange", loc) &&
                   loc_is(loc, 4, 6, 4, 11));
      CHERRY_CHECK(read_symbol(top[2], name, kind) && name == "main" &&
                   kind == 12);
      CHERRY_CHECK(symbol_loc(top[2], "selectionRange", loc) &&
                   loc_is(loc, 5, 3, 5, 7));
    }
  }

  const auto unknown = result_for_id(log, 3);
  CHERRY_CHECK(unknown.has_value());
  if (unknown)
    CHERRY_CHECK(unknown->is_array() && unknown->as_array().empty());

  return cherry_test::report("lsp-document-symbols");
}

int test_malformed_definition() {
  cherry_test::counter c;
  cherry_test::active = &c;

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///good.pit", kGood);
  // String-typed line: null result, not an error.
  input << request(2, "textDocument/definition",
                   "{\"textDocument\":{\"uri\":\"file:///good.pit\"},"
                   "\"position\":{\"line\":\"5\",\"character\":4}}");
  // Unknown document: null result.
  input << definition_request(3, "file:///missing.pit", 0, 0);
  // Out-of-range position: null result.
  input << definition_request(4, "file:///good.pit", 999, 0);
  // Malformed references position: empty array, not an error.
  input << request(
      5, "textDocument/references",
      "{\"textDocument\":{\"uri\":\"file:///good.pit\"},"
      "\"position\":{\"line\":\"5\",\"character\":4},"
      "\"context\":{\"includeDeclaration\":true}}");
  // A valid hover afterwards still works (server survived).
  input << hover_request(6, "file:///good.pit", 5, 4);
  input << request(7, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();

  const auto def_bad = result_for_id(log, 2);
  CHERRY_CHECK(def_bad.has_value() && def_bad->is_null());
  const auto def_missing = result_for_id(log, 3);
  CHERRY_CHECK(def_missing.has_value() && def_missing->is_null());
  const auto def_far = result_for_id(log, 4);
  CHERRY_CHECK(def_far.has_value() && def_far->is_null());
  const auto refs_bad = result_for_id(log, 5);
  CHERRY_CHECK(refs_bad.has_value());
  if (refs_bad)
    CHERRY_CHECK(refs_bad->is_array() && refs_bad->as_array().empty());
  CHERRY_CHECK(log.find("extern fn puts(s: *u8): i32") != std::string::npos);

  return cherry_test::report("lsp-malformed-definition");
}

int test_hover_doc_local() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const std::string text =
      "/// Adds two integers.\n"
      "/// The result is their sum.\n"
      "fn add(i32 a, i32 b): i32 {\n"
      "  return a + b;\n"
      "}\n"
      "/** Multiplies two integers.\n"
      " * Uses block documentation.\n"
      " */\n"
      "fn mul(i32 a, i32 b): i32 {\n"
      "  return a * b;\n"
      "}\n"
      "fn main(): i32 {\n"
      "  return add(mul(2, 3), 4);\n"
      "}\n";
  const auto add_call = cursor_after(text, "add(mul", 1);
  const auto mul_call = cursor_after(text, "mul(2", 1);
  const auto param_use = cursor_after(text, "return a + b", 7);

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///doc.pit", text);
  input << hover_request(2, "file:///doc.pit", add_call.first,
                         add_call.second);
  input << hover_request(3, "file:///doc.pit", mul_call.first,
                         mul_call.second);
  input << hover_request(4, "file:///doc.pit", param_use.first,
                         param_use.second);
  input << request(5, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();

  // Line-doc fn: signature block, blank line, then the rendered doc.
  const auto add_hover = hover_value_for_id(log, 2);
  CHERRY_CHECK(add_hover.has_value());
  if (add_hover)
    CHERRY_CHECK(*add_hover ==
                 "```pit\nfn add(a: i32, b: i32): i32\n```\n\n"
                 "Adds two integers.\nThe result is their sum.");
  // Block-doc fn: `/**`/`*/` and interior `*` markers stripped.
  const auto mul_hover = hover_value_for_id(log, 3);
  CHERRY_CHECK(mul_hover.has_value());
  if (mul_hover)
    CHERRY_CHECK(*mul_hover ==
                 "```pit\nfn mul(a: i32, b: i32): i32\n```\n\n"
                 "Multiplies two integers.\nUses block documentation.");
  // A param/local keeps its signature-only hover (no doc appended).
  const auto param_hover = hover_value_for_id(log, 4);
  CHERRY_CHECK(param_hover.has_value());
  if (param_hover)
    CHERRY_CHECK(*param_hover == "```pit\nlocal a: i32\n```");

  return cherry_test::report("lsp-hover-doc-local");
}

int test_hover_doc_std_stub() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = make_lsp_dir("hover-doc-std");
  const auto std_root = dir / "stdsrc";
  write_lsp_file(std_root / "mystd.pit",
                 "public {\n"
                 "  /// Magic stdlib number.\n"
                 "  /// Exactly forty-two.\n"
                 "  fn magic(): i32 { return 42; }\n"
                 "}\n");
  const auto main_path = dir / "app" / "main.pit";
  const std::string main_text =
      "@import mystd;\n"
      "fn main(): i32 { return magic(); }\n";
  write_lsp_file(main_path, main_text);
  const std::string main_uri = uri_for_path(main_path);
  const auto call = cursor_after(main_text, "magic()", 1);

  const std::string init_params =
      "{\"initializationOptions\":{\"stdRoot\":" +
      pit::lsp::json::serialize(pit::lsp::json::value(std_root.string())) +
      "}}";

  std::ostringstream input;
  input << request(1, "initialize", init_params);
  input << did_open(main_uri, main_text);
  input << hover_request(2, main_uri, call.first, call.second);
  input << request(3, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  CHERRY_CHECK(log.find("cannot find module") == std::string::npos);

  // The doc lives in the imported std unit, reached via def_file.
  const auto hover = hover_value_for_id(log, 2);
  CHERRY_CHECK(hover.has_value());
  if (hover)
    CHERRY_CHECK(*hover ==
                 "```pit\nfn magic(): i32\n```\n\n"
                 "Magic stdlib number.\nExactly forty-two.");

  return cherry_test::report("lsp-hover-doc-std");
}

int test_completion_members() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const std::string text =
      "/// A simple counter.\n"
      "struct Counter {\n"
      "  value: i32;\n"
      "  count: i32;\n"
      "}\n"
      "impl Counter {\n"
      "  /// Increases the counter by one.\n"
      "  fn inc(self: Counter*): void {\n"
      "    self.value = self.value + 1;\n"
      "  }\n"
      "  fn create(): Counter {\n"
      "    return Counter{ value: 0, count: 0 };\n"
      "  }\n"
      "}\n"
      "fn use_it(c: Counter, counter: Counter*): i32 {\n"
      "  return c.value + counter.count;\n"
      "}\n"
      "fn main(): i32 {\n"
      "  let local: Counter = Counter.create();\n"
      "  local.inc();\n"
      "  Counter.create().value;\n"
      "  return local.value;\n"
      "}\n";
  const auto inst = cursor_after(text, "c.value", 2);
  const auto ptr = cursor_after(text, "counter.count", 8);
  const auto local = cursor_after(text, "local.value", 6);
  const auto assoc = cursor_after(text, "Counter.create", 8);
  const auto call_result = cursor_after(text, "create().value", 9);
  const auto bare_counter = cursor_after(text, "local.inc", 4);

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open("file:///members.pit", text);
  input << completion_request(2, "file:///members.pit", inst.first,
                              inst.second);
  input << completion_request(3, "file:///members.pit", ptr.first,
                              ptr.second);
  input << completion_request(4, "file:///members.pit", local.first,
                              local.second);
  input << completion_request(5, "file:///members.pit", assoc.first,
                              assoc.second);
  input << completion_request(6, "file:///members.pit", call_result.first,
                              call_result.second);
  input << completion_request(7, "file:///members.pit", bare_counter.first,
                              bare_counter.second);
  input << request(8, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  // initialize advertises completion triggered by `.`.
  CHERRY_CHECK(log.find("completionProvider") != std::string::npos);
  CHERRY_CHECK(log.find("triggerCharacters") != std::string::npos);

  // `c.` on a struct-valued param: fields + receiver methods, with the
  // method's doc and type detail; associated fns are excluded.
  const auto inst_result = result_for_id(log, 2);
  CHERRY_CHECK(inst_result.has_value());
  if (inst_result) {
    CHERRY_CHECK(inst_result->is_array());
    const value *value_item = completion_item(*inst_result, "value");
    CHERRY_CHECK(value_item != nullptr);
    CHERRY_CHECK(completion_kind(value_item) == 5);
    CHERRY_CHECK(completion_field(value_item, "detail") == "i32");
    CHERRY_CHECK(completion_has(*inst_result, "count"));
    const value *inc = completion_item(*inst_result, "inc");
    CHERRY_CHECK(inc != nullptr);
    CHERRY_CHECK(completion_kind(inc) == 2);
    CHERRY_CHECK(completion_field(inc, "documentation") ==
                 "Increases the counter by one.");
    CHERRY_CHECK(!completion_has(*inst_result, "create"));
  }
  // `counter.` on a pointer param unwraps to the same struct.
  const auto ptr_result = result_for_id(log, 3);
  CHERRY_CHECK(ptr_result.has_value());
  if (ptr_result) {
    CHERRY_CHECK(completion_has(*ptr_result, "value"));
    CHERRY_CHECK(completion_has(*ptr_result, "inc"));
  }
  // `local.` on a let-bound struct local (no def-table entry) resolves
  // through the local declaration's type node.
  const auto local_result = result_for_id(log, 4);
  CHERRY_CHECK(local_result.has_value());
  if (local_result) {
    CHERRY_CHECK(completion_has(*local_result, "value"));
    CHERRY_CHECK(completion_has(*local_result, "inc"));
  }
  // `Counter.` on the type name: associated fns only, no fields and no
  // receiver methods.
  const auto assoc_result = result_for_id(log, 5);
  CHERRY_CHECK(assoc_result.has_value());
  if (assoc_result) {
    const value *create = completion_item(*assoc_result, "create");
    CHERRY_CHECK(create != nullptr);
    CHERRY_CHECK(completion_kind(create) == 2);
    CHERRY_CHECK(!completion_has(*assoc_result, "value"));
    CHERRY_CHECK(!completion_has(*assoc_result, "count"));
    CHERRY_CHECK(!completion_has(*assoc_result, "inc"));
  }
  // Call-result receiver (`Counter.create().`): members of the
  // returned Counter value (fields + receiver methods, no
  // associated fns).
  const auto call_result_items = result_for_id(log, 6);
  CHERRY_CHECK(call_result_items.has_value());
  if (call_result_items) {
    CHERRY_CHECK(call_result_items->is_array());
    CHERRY_CHECK(completion_has(*call_result_items, "value"));
    CHERRY_CHECK(completion_has(*call_result_items, "inc"));
    CHERRY_CHECK(!completion_has(*call_result_items, "create"));
  }
  // Bare context lists the (documented) struct def itself.
  const auto bare_result = result_for_id(log, 7);
  CHERRY_CHECK(bare_result.has_value());
  if (bare_result) {
    const value *counter = completion_item(*bare_result, "Counter");
    CHERRY_CHECK(counter != nullptr);
    CHERRY_CHECK(completion_kind(counter) == 23);
    CHERRY_CHECK(completion_field(counter, "documentation") ==
                 "A simple counter.");
  }

  return cherry_test::report("lsp-completion-members");
}

int test_completion_bare_and_malformed() {
  cherry_test::counter c;
  cherry_test::active = &c;

  const auto dir = make_lsp_dir("completion-bare");
  write_lsp_file(dir / "helper.pit",
                 "public {\n"
                 "  /// The public answer.\n"
                 "  fn answer(): i32 { return 42; }\n"
                 "}\n"
                 "fn secret(): i32 { return 1; }\n");
  const std::string main_text =
      "@import helper;\n"
      "fn compute(value: i32): i32 {\n"
      "  let total: i32 = value;\n"
      "  return answer() + secret() + total;\n"
      "}\n"
      "fn main(): i32 { return compute(1); }\n";
  const auto main_path = dir / "main.pit";
  write_lsp_file(main_path, main_text);
  const std::string main_uri = uri_for_path(main_path);
  const auto in_compute = cursor_after(main_text, "answer()", 5);
  const auto in_main = cursor_after(main_text, "compute(1)", 7);

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open(main_uri, main_text);
  input << completion_request(2, main_uri, in_compute.first,
                              in_compute.second);
  input << completion_request(3, main_uri, in_main.first, in_main.second);
  // Malformed position (string line): empty array, never an error.
  input << request(4, "textDocument/completion",
                   "{\"textDocument\":{\"uri\":" +
                       pit::lsp::json::serialize(
                           pit::lsp::json::value(main_uri)) +
                       "},\"position\":{\"line\":\"0\",\"character\":0}}");
  // Out-of-range line: also empty.
  input << completion_request(5, main_uri, 9999, 0);
  // The server is still alive: hover over the `answer` call works.
  input << hover_request(6, main_uri, in_compute.first, in_compute.second);
  input << request(7, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();

  // Inside `compute`: enclosing param + let local, the public imported
  // fn (with doc), keywords — and not the private other-file fn.
  const auto bare = result_for_id(log, 2);
  CHERRY_CHECK(bare.has_value());
  if (bare) {
    CHERRY_CHECK(bare->is_array());
    const value *answer = completion_item(*bare, "answer");
    CHERRY_CHECK(answer != nullptr);
    CHERRY_CHECK(completion_kind(answer) == 3);
    CHERRY_CHECK(completion_field(answer, "documentation") ==
                 "The public answer.");
    const value *param = completion_item(*bare, "value");
    CHERRY_CHECK(param != nullptr);
    CHERRY_CHECK(completion_kind(param) == 6);
    CHERRY_CHECK(completion_has(*bare, "total"));
    const value *kw = completion_item(*bare, "fn");
    CHERRY_CHECK(kw != nullptr);
    CHERRY_CHECK(completion_kind(kw) == 14);
    CHERRY_CHECK(!completion_has(*bare, "secret"));
  }
  // Inside `main` the other function's param is not offered.
  const auto bare_main = result_for_id(log, 3);
  CHERRY_CHECK(bare_main.has_value());
  if (bare_main) {
    CHERRY_CHECK(completion_has(*bare_main, "answer"));
    CHERRY_CHECK(!completion_has(*bare_main, "value"));
    CHERRY_CHECK(!completion_has(*bare_main, "secret"));
  }
  const auto malformed = result_for_id(log, 4);
  CHERRY_CHECK(malformed.has_value());
  if (malformed)
    CHERRY_CHECK(malformed->is_array() && malformed->as_array().empty());
  const auto far = result_for_id(log, 5);
  CHERRY_CHECK(far.has_value());
  if (far)
    CHERRY_CHECK(far->is_array() && far->as_array().empty());
  // Hover still answers after the malformed completion requests (and
  // carries the imported fn's doc).
  const auto hover = hover_value_for_id(log, 6);
  CHERRY_CHECK(hover.has_value());
  if (hover)
    CHERRY_CHECK(*hover ==
                 "```pit\nfn answer(): i32\n```\n\nThe public answer.");

  return cherry_test::report("lsp-completion-bare");
}

int test_multifile_unrelated_buffers() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Two unrelated projects open at once: each defines its own
  // top-level `helper`, which must NOT collide across projects.
  const auto dir_a = make_lsp_dir("unrelated-a");
  const auto dir_b = make_lsp_dir("unrelated-b");
  const std::string text_a =
      "fn helper(): i32 { return 1; }\n"
      "fn main(): i32 { return helper(); }\n";
  const std::string text_b =
      "fn helper(): i32 { return 2; }\n"
      "fn main(): i32 { return helper(); }\n";
  write_lsp_file(dir_a / "build.orchard",
                 "@orchard\nproject = \"a\";\nentry = \"main.pit\";\n");
  write_lsp_file(dir_b / "build.orchard",
                 "@orchard\nproject = \"b\";\nentry = \"main.pit\";\n");
  write_lsp_file(dir_a / "main.pit", text_a);
  write_lsp_file(dir_b / "main.pit", text_b);
  const std::string uri_a = uri_for_path(dir_a / "main.pit");
  const std::string uri_b = uri_for_path(dir_b / "main.pit");

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << did_open(uri_a, text_a);
  input << did_open(uri_b, text_b);
  input << hover_request(2, uri_b, 1, 25);
  input << request(3, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const std::string log = out.str();
  CHERRY_CHECK(log.find("duplicate") == std::string::npos);
  const auto hover = hover_value_for_id(log, 2);
  CHERRY_CHECK(hover.has_value());
  if (hover)
    CHERRY_CHECK(hover->find("fn helper") != std::string::npos);

  return cherry_test::report("lsp-multifile-unrelated-buffers");
}

int test_hover_unopened_file() {
  cherry_test::counter c;
  cherry_test::active = &c;

  // Hover for a file that was never didOpen'ed: the server loads it
  // from disk on demand (with its @import) and answers.
  const auto dir = make_lsp_dir("unopened");
  write_lsp_file(dir / "build.orchard",
                 "@orchard\nproject = \"u\";\nentry = \"main.pit\";\n");
  write_lsp_file(dir / "helper.pit",
                 "public fn answer(): i32 { return 42; }\n");
  write_lsp_file(dir / "main.pit",
                 "@import helper;\nfn main(): i32 { return answer(); }\n");
  const std::string main_uri = uri_for_path(dir / "main.pit");

  std::ostringstream input;
  input << request(1, "initialize", "{}");
  input << hover_request(2, main_uri, 1, 25);
  input << request(3, "shutdown", "{}");
  input << notify("exit", "{}");

  std::istringstream in(input.str());
  std::ostringstream out;
  const int rc = pit::lsp::run(in, out, "test");
  CHERRY_CHECK(rc == 0);
  const auto hover = hover_value_for_id(out.str(), 2);
  CHERRY_CHECK(hover.has_value());
  if (hover)
    CHERRY_CHECK(hover->find("fn answer") != std::string::npos);

  return cherry_test::report("lsp-hover-unopened");
}

} // namespace

int main() {
  int failures = 0;
  failures += test_json_round_trip();
  failures += test_session();
  failures += test_hover();
  failures += test_parse_diagnostic_location();
  failures += test_hex_array_lengths();
  failures += test_idless_initialize();
  failures += test_malformed_hover_and_changes();
  failures += test_all_content_changes_applied();
  failures += test_bad_content_length();
  failures += test_exit_codes_and_lifecycle();
  failures += test_didclose_clears();
  failures += test_utf16_positions();
  failures += test_punctuation_range();
  failures += test_deep_json_nesting();
  failures += test_multifile_helper_diagnostics_and_hover();
  failures += test_multifile_buffer_wins();
  failures += test_multifile_cyclic_imports();
  failures += test_multifile_selective_private();
  failures += test_multifile_missing_import();
  failures += test_multifile_std_root_option();
  failures += test_multifile_std_root_ancestor();
  failures += test_definition_same_file_and_capabilities();
  failures += test_definition_local();
  failures += test_definition_cross_file();
  failures += test_document_symbols();
  failures += test_malformed_definition();
  failures += test_hover_doc_local();
  failures += test_hover_doc_std_stub();
  failures += test_completion_members();
  failures += test_completion_bare_and_malformed();
  failures += test_multifile_unrelated_buffers();
  failures += test_hover_unopened_file();
  return failures == 0 ? 0 : 1;
}
