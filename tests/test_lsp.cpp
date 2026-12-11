#include "support/test.hpp"

#include <pit/lsp/json.hpp>
#include <pit/lsp/lsp.hpp>

#include <sstream>
#include <string>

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

} // namespace

int main() {
  int failures = 0;
  failures += test_json_round_trip();
  failures += test_session();
  failures += test_hover();
  failures += test_parse_diagnostic_location();
  failures += test_hex_array_lengths();
  return failures == 0 ? 0 : 1;
}
