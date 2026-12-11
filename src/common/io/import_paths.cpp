#include <common/io/import_paths.hpp>

#include <system_error>
#include <variant>
#include <vector>

namespace common::io {

std::expected<std::filesystem::path, std::monostate> find_import_file(
    const std::filesystem::path &importer_dir,
    std::span<const std::string_view> segments,
    const std::optional<std::filesystem::path> &std_root) {
  if (segments.empty())
    return std::unexpected(std::monostate{});

  std::vector<std::filesystem::path> bases;
  auto dir = importer_dir;
  for (int i = 0; i < 8 && !dir.empty(); ++i) {
    bases.push_back(dir);
    if (dir == dir.parent_path())
      break;
    dir = dir.parent_path();
  }
  if (std_root.has_value())
    bases.push_back(*std_root);

  for (const auto &base : bases) {
    if (base.empty())
      continue;
    auto direct = base;
    for (const auto segment : segments)
      direct /= std::filesystem::path(segment);
    direct.replace_extension(".pit");
    std::error_code ec;
    if (std::filesystem::is_regular_file(direct, ec))
      return direct;
    auto nested = direct;
    nested.replace_extension("");
    nested /= std::filesystem::path(segments.back());
    nested.replace_extension(".pit");
    if (std::filesystem::is_regular_file(nested, ec))
      return nested;
  }
  return std::unexpected(std::monostate{});
}

} // namespace common::io
