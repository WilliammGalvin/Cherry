#include <pit/lsp/json.hpp>

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace pit::lsp::json {

namespace {

struct parser {
  std::string_view text;
  std::size_t pos{0};
  std::string error;
  unsigned depth{0};

  static constexpr unsigned kMaxDepth = 512;

  struct depth_guard {
    explicit depth_guard(parser &self) : self_(self), ok_(++self_.depth <= kMaxDepth) {}
    ~depth_guard() { --self_.depth; }
    depth_guard(const depth_guard &) = delete;
    depth_guard &operator=(const depth_guard &) = delete;
    parser &self_;
    bool ok_;
  };

  bool fail(std::string_view message) {
    error = std::string(message) + " at offset " + std::to_string(pos);
    return false;
  }

  void skip_ws() {
    while (pos < text.size()) {
      const char c = text[pos];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
        ++pos;
      else
        break;
    }
  }

  char peek() const { return pos < text.size() ? text[pos] : '\0'; }

  bool consume(char c) {
    if (peek() == c) {
      ++pos;
      return true;
    }
    return false;
  }

  std::expected<value, std::string> parse_value() {
    skip_ws();
    const char c = peek();
    if (c == '{')
      return parse_object();
    if (c == '[')
      return parse_array();
    if (c == '"') {
      std::string out;
      if (!parse_string(out))
        return std::unexpected(error);
      return value(std::move(out));
    }
    if (c == 't') {
      if (!parse_literal("true"))
        return std::unexpected(error);
      return value(true);
    }
    if (c == 'f') {
      if (!parse_literal("false"))
        return std::unexpected(error);
      return value(false);
    }
    if (c == 'n') {
      if (!parse_literal("null"))
        return std::unexpected(error);
      return value(nullptr);
    }
    if (c == '-' || (c >= '0' && c <= '9'))
      return parse_number();
    fail("unexpected character");
    return std::unexpected(error);
  }

  bool parse_literal(std::string_view word) {
    if (text.substr(pos, word.size()) != word)
      return fail("invalid literal");
    pos += word.size();
    return true;
  }

  std::expected<value, std::string> parse_object() {
    const depth_guard guard{*this};
    if (!guard.ok_) {
      fail("nesting too deep");
      return std::unexpected(error);
    }
    ++pos; // '{'
    object out;
    skip_ws();
    if (consume('}'))
      return value(std::move(out));
    while (true) {
      skip_ws();
      if (peek() != '"') {
        fail("expected string key");
        return std::unexpected(error);
      }
      std::string key;
      if (!parse_string(key))
        return std::unexpected(error);
      skip_ws();
      if (!consume(':')) {
        fail("expected ':'");
        return std::unexpected(error);
      }
      auto item = parse_value();
      if (!item)
        return item;
      out.emplace(std::move(key), std::move(*item));
      skip_ws();
      if (consume('}'))
        return value(std::move(out));
      if (!consume(',')) {
        fail("expected ',' or '}'");
        return std::unexpected(error);
      }
    }
  }

  std::expected<value, std::string> parse_array() {
    const depth_guard guard{*this};
    if (!guard.ok_) {
      fail("nesting too deep");
      return std::unexpected(error);
    }
    ++pos; // '['
    array out;
    skip_ws();
    if (consume(']'))
      return value(std::move(out));
    while (true) {
      auto item = parse_value();
      if (!item)
        return item;
      out.push_back(std::move(*item));
      skip_ws();
      if (consume(']'))
        return value(std::move(out));
      if (!consume(',')) {
        fail("expected ',' or ']'");
        return std::unexpected(error);
      }
    }
  }

  bool parse_hex4(std::uint32_t &out) {
    if (pos + 4 > text.size())
      return fail("truncated unicode escape");
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      const char c = text[pos + static_cast<std::size_t>(i)];
      v <<= 4;
      if (c >= '0' && c <= '9')
        v += static_cast<std::uint32_t>(c - '0');
      else if (c >= 'a' && c <= 'f')
        v += static_cast<std::uint32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        v += static_cast<std::uint32_t>(c - 'A' + 10);
      else
        return fail("bad unicode escape");
    }
    pos += 4;
    out = v;
    return true;
  }

  void append_utf8(std::string &out, std::uint32_t cp) {
    if (cp < 0x80) {
      out += static_cast<char>(cp);
    } else if (cp < 0x800) {
      out += static_cast<char>(0xC0 | (cp >> 6));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out += static_cast<char>(0xE0 | (cp >> 12));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
      out += static_cast<char>(0xF0 | (cp >> 18));
      out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    }
  }

  bool parse_string(std::string &out) {
    ++pos; // opening quote
    while (true) {
      if (pos >= text.size())
        return fail("unterminated string");
      const char c = text[pos];
      if (c == '"') {
        ++pos;
        return true;
      }
      if (c == '\\') {
        ++pos;
        if (pos >= text.size())
          return fail("unterminated escape");
        switch (text[pos]) {
        case '"':
          out += '"';
          break;
        case '\\':
          out += '\\';
          break;
        case '/':
          out += '/';
          break;
        case 'b':
          out += '\b';
          break;
        case 'f':
          out += '\f';
          break;
        case 'n':
          out += '\n';
          break;
        case 'r':
          out += '\r';
          break;
        case 't':
          out += '\t';
          break;
        case 'u': {
          ++pos;
          std::uint32_t cp = 0;
          if (!parse_hex4(cp))
            return false;
          if (cp >= 0xD800 && cp <= 0xDBFF) {
            // Surrogate pair.
            if (pos + 2 > text.size() || text[pos] != '\\' ||
                text[pos + 1] != 'u')
              return fail("lone surrogate");
            pos += 2;
            std::uint32_t lo = 0;
            if (!parse_hex4(lo))
              return false;
            if (lo < 0xDC00 || lo > 0xDFFF)
              return fail("lone surrogate");
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            return fail("lone surrogate");
          }
          append_utf8(out, cp);
          continue;
        }
        default:
          return fail("bad escape");
        }
        ++pos;
        continue;
      }
      if (static_cast<unsigned char>(c) < 0x20)
        return fail("unescaped control character");
      out += c;
      ++pos;
    }
  }

  std::expected<value, std::string> parse_number() {
    const std::size_t start = pos;
    if (peek() == '-')
      ++pos;
    while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9')
      ++pos;
    bool is_double = false;
    if (pos < text.size() && text[pos] == '.') {
      is_double = true;
      ++pos;
      while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9')
        ++pos;
    }
    if (pos < text.size() && (text[pos] == 'e' || text[pos] == 'E')) {
      is_double = true;
      ++pos;
      if (pos < text.size() && (text[pos] == '+' || text[pos] == '-'))
        ++pos;
      while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9')
        ++pos;
    }
    const std::string_view raw = text.substr(start, pos - start);
    if (raw.empty() || raw == "-") {
      fail("invalid number");
      return std::unexpected(error);
    }
    if (!is_double) {
      long long v = 0;
      const auto r = std::from_chars(raw.data(), raw.data() + raw.size(), v);
      if (r.ec == std::errc{} && r.ptr == raw.data() + raw.size())
        return value(v);
      is_double = true; // overflow: fall through to double
    }
    double d = 0;
    // from_chars for double is used when available; strtod fallback below.
    const auto r = std::from_chars(raw.data(), raw.data() + raw.size(), d);
    if (r.ec == std::errc{} && r.ptr == raw.data() + raw.size())
      return value(d);
    std::string owned(raw);
    char *end = nullptr;
    d = std::strtod(owned.c_str(), &end);
    if (end != owned.c_str() + owned.size()) {
      fail("invalid number");
      return std::unexpected(error);
    }
    return value(d);
  }
};

void serialize_into(const value &v, std::string &out) {
  if (v.is_null()) {
    out += "null";
  } else if (v.is_bool()) {
    out += v.as_bool() ? "true" : "false";
  } else if (v.is_int()) {
    out += std::to_string(v.as_int());
  } else if (v.is_double()) {
    char buf[32];
    const auto r = std::to_chars(buf, buf + sizeof(buf), v.as_double());
    if (r.ec == std::errc{}) {
      const std::size_t begin = out.size();
      out.append(buf, r.ptr);
      if (out.find_first_of(".eE", begin) == std::string::npos)
        out += ".0";
    } else {
      char fallback[32];
      std::snprintf(fallback, sizeof(fallback), "%.17g", v.as_double());
      out += fallback;
    }
  } else if (v.is_string()) {
    out += '"';
    for (const char c : v.as_string()) {
      switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out += c;
        }
        break;
      }
    }
    out += '"';
  } else if (v.is_array()) {
    out += '[';
    bool first = true;
    for (const auto &item : v.as_array()) {
      if (!first)
        out += ',';
      first = false;
      serialize_into(item, out);
    }
    out += ']';
  } else {
    out += '{';
    bool first = true;
    for (const auto &[key, item] : v.as_object()) {
      if (!first)
        out += ',';
      first = false;
      serialize_into(value(key), out);
      out += ':';
      serialize_into(item, out);
    }
    out += '}';
  }
}

} // namespace

std::expected<value, std::string> parse(std::string_view text) {
  parser p{text, 0, {}};
  auto v = p.parse_value();
  if (!v)
    return v;
  p.skip_ws();
  if (p.pos != text.size()) {
    p.fail("trailing characters");
    return std::unexpected(p.error);
  }
  return v;
}

std::string serialize(const value &v) {
  std::string out;
  serialize_into(v, out);
  return out;
}

} // namespace pit::lsp::json
