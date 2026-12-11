#pragma once

#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <variant>

namespace common::io {

// Resolve a dotted `@import` path (`a.b.c`) to an existing file.
// Searches `importer_dir`, then each ancestor (eight bases total,
// importer included), then `std_root` last; at each base tries
// `<base>/a/b/c.pit`, then `<base>/a/b/c/c.pit`. Only regular files
// count. Empty `segments` never resolves; an empty `importer_dir`
// searches only `std_root`. The error payload is empty
// (`std::monostate`): `std::expected<..., void>` is ill-formed.
[[nodiscard]] std::expected<std::filesystem::path, std::monostate>
find_import_file(const std::filesystem::path &importer_dir,
                 std::span<const std::string_view> segments,
                 const std::optional<std::filesystem::path> &std_root);

} // namespace common::io
