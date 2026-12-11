#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace pit::sema {

// The one unsigned-integer-literal parser shared by declaration-time
// type resolution (resolve.cpp) and body checking (check.cpp): decimal
// or `0x`/`0X` hex, single '_' separators between digits. Returns
// nullopt for empty/malformed text and on overflow past uint64.
inline std::optional<std::uint64_t>
parse_unsigned_literal(std::string_view text) noexcept {
  std::string cleaned;
  cleaned.reserve(text.size());
  for (const char c : text)
    if (c != '_')
      cleaned += c;
  if (cleaned.empty())
    return std::nullopt;

  int base = 10;
  const char *begin = cleaned.data();
  const char *end = begin + cleaned.size();
  if (cleaned.size() > 2 && cleaned[0] == '0' &&
      (cleaned[1] == 'x' || cleaned[1] == 'X')) {
    base = 16;
    begin += 2;
  }
  if (begin == end)
    return std::nullopt;

  std::uint64_t value = 0;
  const auto r = std::from_chars(begin, end, value, base);
  if (r.ec != std::errc{} || r.ptr != end)
    return std::nullopt;
  return value;
}

} // namespace pit::sema
