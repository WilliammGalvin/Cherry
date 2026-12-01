// Minimal JSON value model, parser, and serializer for LSP transport.
// Supports the full JSON grammar (objects, arrays, strings with escapes
// including \\uXXXX, numbers, true/false/null). Errors are human-readable
// with a byte offset.
#pragma once

#include <cstdint>
#include <expected>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace pit::lsp::json {

struct value;

using array = std::vector<value>;
using object = std::map<std::string, value>;

struct value {
  using storage =
      std::variant<std::nullptr_t, bool, long long, double, std::string,
                   array, object>;

  storage data{nullptr};

  value() = default;
  value(std::nullptr_t) : data(nullptr) {}
  value(bool b) : data(b) {}
  value(int i) : data(static_cast<long long>(i)) {}
  value(long long i) : data(i) {}
  value(double d) : data(d) {}
  value(const char *s) : data(std::string(s)) {}
  value(std::string_view s) : data(std::string(s)) {}
  value(std::string s) : data(std::move(s)) {}
  value(array a) : data(std::move(a)) {}
  value(object o) : data(std::move(o)) {}

  bool is_null() const { return std::holds_alternative<std::nullptr_t>(data); }
  bool is_bool() const { return std::holds_alternative<bool>(data); }
  bool is_int() const { return std::holds_alternative<long long>(data); }
  bool is_double() const { return std::holds_alternative<double>(data); }
  bool is_string() const { return std::holds_alternative<std::string>(data); }
  bool is_array() const { return std::holds_alternative<array>(data); }
  bool is_object() const { return std::holds_alternative<object>(data); }

  bool as_bool() const { return std::get<bool>(data); }
  long long as_int() const { return std::get<long long>(data); }
  double as_double() const { return std::get<double>(data); }
  const std::string &as_string() const { return std::get<std::string>(data); }
  const array &as_array() const { return std::get<array>(data); }
  const object &as_object() const { return std::get<object>(data); }

  double as_number() const {
    if (is_int())
      return static_cast<double>(as_int());
    return as_double();
  }

  const value *find(const std::string &key) const {
    if (!is_object())
      return nullptr;
    const auto it = as_object().find(key);
    return it == as_object().end() ? nullptr : &it->second;
  }
};

[[nodiscard]] std::expected<value, std::string>
parse(std::string_view text);

[[nodiscard]] std::string serialize(const value &v);

} // namespace pit::lsp::json
