#pragma once

#include <expected>
#include <filesystem>
#include <orchard/dot/load.hpp>
#include <orchard/project/manifest.hpp>
#include <orchard/project/module.hpp>
#include <vector>

namespace orchard {

enum class project_error {
  invalid_root_path,
  manifest_not_found,
  manifest_parse_error,
  manifest_invalid,
  src_directory_not_found,
  entry_not_found,
};

class project {
public:
  using file_path = std::filesystem::path;

  explicit project(file_path root) : _root(std::move(root)) {}

  [[nodiscard]] std::expected<void, project_error> scan();

  const project_manifest &manifest() const { return _manifest; }
  const file_path &manifest_path() const { return _manifest_path; }
  file_path entry_path() const { return _root / _manifest.source_dir / _manifest.entry; }
  const std::vector<module> &modules() const { return _modules; }

  bool scanned() const { return _scanned; }

private:
  file_path _root;
  dot::source_map _map;
  project_manifest _manifest;
  file_path _manifest_path;
  std::vector<module> _modules;
  bool _scanned{false};

  [[nodiscard]] std::expected<file_path, project_error>
  _find_build_manifest() const;
};

} // namespace orchard
