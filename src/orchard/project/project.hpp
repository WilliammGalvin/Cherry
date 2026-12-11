#pragma once

#include <expected>
#include <filesystem>
#include <orchard/dot/pipeline.hpp>
#include <orchard/project/manifest.hpp>
#include <orchard/project/module.hpp>
#include <string>
#include <vector>

namespace orchard {

// A scan failure: a machine-readable kind plus a human-readable message
// (a rendered dotorchard diagnostic for parse/conversion failures, or a
// `path: error: ...` line for filesystem failures). Internal API — the
// only consumers are the orchard CLI handlers.
struct project_error {
  enum class code {
    invalid_root_path,
    manifest_not_found,
    manifest_parse_error,
    manifest_invalid,
    src_directory_not_found,
    entry_not_found,
  };

  code kind{code::manifest_invalid};
  std::string message;
};

class project {
public:
  using file_path = std::filesystem::path;

  explicit project(file_path root) : _root(std::move(root)) {}

  [[nodiscard]] std::expected<void, project_error> scan();

  const project_manifest &manifest() const { return _manifest; }
  const file_path &manifest_path() const { return _manifest_path; }
  file_path entry_path() const { return _root / _manifest.source_dir / _manifest.entry; }
  const std::vector<project_module> &modules() const { return _modules; }

  // Rendered pipeline diagnostics from the last failed manifest load
  // (empty when the last scan succeeded or failed before manifest loading;
  // mirrors the returned project_error message for load failures).
  const std::string &last_error_detail() const { return _last_error_detail; }

  bool scanned() const { return _scanned; }

private:
  file_path _root;
  dot::source_map _map;
  project_manifest _manifest;
  file_path _manifest_path;
  std::vector<project_module> _modules;
  std::string _last_error_detail;
  bool _scanned{false};

  [[nodiscard]] std::expected<file_path, project_error>
  _find_build_manifest() const;
};

} // namespace orchard
