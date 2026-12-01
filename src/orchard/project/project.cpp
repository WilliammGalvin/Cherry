#include <algorithm>
#include <filesystem>
#include <orchard/config.hpp>
#include <orchard/project/project.hpp>
#include <system_error>

namespace orchard {

std::expected<void, project_error> project::scan() {
  if (!std::filesystem::exists(_root) ||
      !std::filesystem::is_directory(_root))
    return std::unexpected(project_error::invalid_root_path);

  const auto manifest_res = _find_build_manifest();
  if (!manifest_res)
    return std::unexpected(manifest_res.error());
  _manifest_path = manifest_res.value();

  auto doc = dot::load_path(_map, _manifest_path.string());
  if (!doc)
    return std::unexpected(project_error::manifest_parse_error);

  auto model = from_value(dot::tag<project_manifest>{}, *doc);
  if (!model)
    return std::unexpected(project_error::manifest_invalid);
  _manifest = std::move(*model);

  const file_path src_dir = _root / _manifest.source_dir;
  std::error_code ec;
  if (!std::filesystem::exists(src_dir, ec) ||
      !std::filesystem::is_directory(src_dir, ec))
    return std::unexpected(project_error::src_directory_not_found);

  _modules.clear();
  module top;
  top.name = _manifest.project;

  std::error_code iter_ec;
  std::filesystem::recursive_directory_iterator it(src_dir, iter_ec);
  if (iter_ec)
    return std::unexpected(project_error::src_directory_not_found);

  for (const auto &entry : it) {
    if (!entry.is_regular_file())
      continue;
    if (entry.path().extension() != config::pit_extensions[0])
      continue;
    source_file file;
    file.path = entry.path();
    file.type = source_file_type::pit;
    top.files.push_back(std::move(file));
  }

  std::ranges::sort(top.files, [](const source_file &a, const source_file &b) {
    return a.path.string() < b.path.string();
  });
  _modules.push_back(std::move(top));

  std::error_code entry_ec;
  if (!std::filesystem::exists(entry_path(), entry_ec))
    return std::unexpected(project_error::entry_not_found);

  _scanned = true;
  return {};
}

std::expected<project::file_path, project_error>
project::_find_build_manifest() const {
  std::error_code ec;
  std::filesystem::directory_iterator it(_root, ec);
  if (ec)
    return std::unexpected(project_error::invalid_root_path);

  for (const auto &entry : it) {
    if (!entry.is_regular_file())
      continue;

    const auto &path = entry.path();
    if (path.stem().string() != config::project_manifest_filename)
      continue;

    if (path.extension() == ".orchard")
      return path;
  }

  return std::unexpected(project_error::manifest_not_found);
}

} // namespace orchard
