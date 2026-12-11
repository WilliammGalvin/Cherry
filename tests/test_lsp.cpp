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
  return failures == 0 ? 0 : 1;
}
